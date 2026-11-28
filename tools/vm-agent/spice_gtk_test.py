#!/usr/bin/env python3
"""vm_agent with a real SPICE client: spice-gtk, as in virt-viewer,
remote-viewer and virt-manager, under an X server (Xvfb).

    spice_gtk_test.py <spice://host:port> <ssh command...>

The VM runs QEMU's SPICE server with the agent and WebDAV channels:
  -spice port=N,addr=127.0.0.1,disable-ticketing=on
  -device virtio-serial-pci
  -chardev spicevmc,id=vdagent,name=vdagent
  -device virtserialport,chardev=vdagent,name=com.redhat.spice.0
  -chardev spiceport,id=webdav,name=org.spice-space.webdav.0
  -device virtserialport,chardev=webdav,name=org.spice-space.webdav.0
The host's clipboard is driven with xclip, which must be in the PATH; the
guest's ssh shell has cliptool.
"""

import hashlib
import os
import subprocess
import sys
import tempfile
import threading
import time

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("SpiceClientGLib", "2.0")
gi.require_version("SpiceClientGtk", "3.0")
from gi.repository import Gio, GLib, GObject, Gtk, SpiceClientGLib, SpiceClientGtk

uri = sys.argv[1]
ssh = sys.argv[2:]
failures = []
share = tempfile.mkdtemp(prefix="spice_share_")


def check(name, ok, detail=""):
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)
    if not ok:
        failures.append(name)


def guest(command):
    return subprocess.run(ssh + [command], capture_output=True, timeout=120).stdout.decode()


def xclip_out(target="UTF8_STRING"):
    return subprocess.run(["xclip", "-selection", "clipboard", "-o", "-t", target],
                          capture_output=True, timeout=10).stdout


def xclip_in(data, target="UTF8_STRING"):
    # xclip stays to serve the selection; it quits when another takes it
    proc = subprocess.Popen(["xclip", "-selection", "clipboard", "-i", "-t", target],
                            stdin=subprocess.PIPE)
    proc.stdin.write(data)
    proc.stdin.close()


def poll(predicate, timeout=20):
    deadline = time.time() + timeout
    while time.time() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.5)
    return predicate()


session = SpiceClientGLib.Session(uri=uri, shared_dir=share, read_only=False)
gtk_session = SpiceClientGtk.GtkSession.get(session)
gtk_session.props.auto_clipboard = True
main_channel = {}


def channel_new(session, channel):
    if isinstance(channel, SpiceClientGLib.MainChannel):
        main_channel["main"] = channel
    channel.connect()


# Session.connect() is SPICE's: the signal is connected through GObject's
GObject.Object.connect(session, "channel-new", channel_new)
window = Gtk.Window()
display = SpiceClientGtk.Display.new(session, 0)
window.add(display)
window.show_all()
session.connect()


def agent_connected():
    channel = main_channel.get("main")
    return channel is not None and channel.props.agent_connected


def tests():
    check("spice-gtk: the agent is connected", poll(agent_connected, 60))
    time.sleep(2)

    # host -> guest text
    text = "spice-gtk → air/OS %d" % time.time()
    xclip_in(text.encode())
    got = poll(lambda: guest("cliptool text") == text and text)
    check("spice-gtk: host text reaches the guest", got == text, repr(guest("cliptool text")))

    # guest -> host text
    text = "air/OS → spice-gtk %d" % time.time()
    guest("cliptool set-text '%s'" % text)
    got = poll(lambda: xclip_out().decode(errors="replace") == text and text)
    check("spice-gtk: guest text reaches the host", got == text, repr(xclip_out()))

    # guest -> host image
    subprocess.run(["python3", "-c",
                    "from PIL import Image; Image.new('RGB',(33,21),(250,120,0)).save('%s/g.png')" % share], check=True)
    subprocess.run(ssh + ["cat > /tmp/g.png"], input=open(share + "/g.png", "rb").read(), check=True)
    os.remove(share + "/g.png")
    guest("cliptool set-image /tmp/g.png")
    png = poll(lambda: xclip_out("image/png"))
    ok = False
    if png:
        from PIL import Image
        import io
        image = Image.open(io.BytesIO(png))
        ok = image.size == (33, 21) and image.convert("RGB").getpixel((3, 3)) == (250, 120, 0)
    check("spice-gtk: guest image reaches the host", ok, "%d bytes" % len(png or b""))

    # host -> guest image
    import io
    from PIL import Image
    out = io.BytesIO()
    Image.new("RGB", (57, 31), (20, 40, 200)).save(out, "PNG")
    xclip_in(out.getvalue(), "image/png")
    shown = poll(lambda: "image/bitmap" in guest("cliptool show") and "image/png" in guest("cliptool show"))
    guest("cliptool get-image /tmp/h.png")
    back = subprocess.run(ssh + ["cat /tmp/h.png"], capture_output=True).stdout
    ok = False
    try:
        image = Image.open(io.BytesIO(back))
        ok = image.size == (57, 31) and image.convert("RGB").getpixel((2, 2)) == (20, 40, 200)
    except Exception:
        pass
    check("spice-gtk: host image reaches the guest", bool(shown) and ok, "%d bytes" % len(back))

    # a file dropped onto the window (spice_main_channel_file_copy_async)
    guest("rm -f /boot/home/Desktop/dropped*")
    payload = os.urandom(1024 * 1024 + 5)
    dropped = os.path.join(share, "dropped from spice-gtk.bin")
    open(dropped, "wb").write(payload)
    done = {}

    def copied(channel, result):
        try:
            done["ok"] = channel.file_copy_finish(result)
        except GLib.Error as error:
            done["error"] = error.message
    GLib.idle_add(lambda: main_channel["main"].file_copy_async(
        [Gio.File.new_for_path(dropped)], Gio.FileCopyFlags.NONE, None, None, None, copied) and False)
    poll(lambda: done, 60)
    md5 = guest("md5sum '/boot/home/Desktop/dropped from spice-gtk.bin'").split(" ")[0]
    check("spice-gtk: dropped file on the Desktop", done.get("ok") and md5 == hashlib.md5(payload).hexdigest(),
          "%s %s" % (done, md5))

    # files copied on the host: text/uri-list, served by phodav
    folder = os.path.join(share, "copied folder")
    os.makedirs(os.path.join(folder, "inner"), exist_ok=True)
    files = {"copied folder/one.txt": b"one\n" * 3000,
             "copied folder/inner/two.bin": os.urandom(3 * 1024 * 1024 + 1),
             "single ü.txt": b"single\n"}
    for path, content in files.items():
        open(os.path.join(share, path), "wb").write(content)
    uris = "\r\n".join(Gio.File.new_for_path(os.path.join(share, p)).get_uri()
                       for p in ("copied folder", "single ü.txt"))
    xclip_in(uris.encode(), "text/uri-list")
    shown = poll(lambda: "promised-files:name" in guest("cliptool show") and guest("cliptool show"))
    check("spice-gtk: copied files promised on the guest's clipboard", bool(shown), repr(guest("cliptool show")))
    guest("rm -rf /tmp/spicepaste; mkdir /tmp/spicepaste; cliptool paste /tmp/spicepaste")

    def pasted():
        out = guest("cd /tmp/spicepaste && find . -type f -exec md5sum {} +")
        return {line.partition("  ")[2][2:]: line.partition("  ")[0] for line in out.splitlines()}
    want = {p: hashlib.md5(c).hexdigest() for p, c in files.items()}
    have = poll(lambda: pasted() == want and want, 60) or pasted()
    check("spice-gtk: copied files pasted, intact", have == want, str(have))

    print("spice_gtk_test: %d failure(s)" % len(failures), flush=True)
    GLib.idle_add(Gtk.main_quit)


def run_tests():
    try:
        tests()
    except Exception as error:
        import traceback
        traceback.print_exc()
        failures.append(repr(error))
        GLib.idle_add(Gtk.main_quit)


threading.Thread(target=run_tests, daemon=True).start()
GLib.timeout_add_seconds(600, Gtk.main_quit)
Gtk.main()
sys.exit(1 if failures else 0)
