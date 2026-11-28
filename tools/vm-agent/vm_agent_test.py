#!/usr/bin/env python3
"""End-to-end test of vm_agent's SPICE side, from the host.

    vm_agent_test.py <socket dir> <ssh command...>

The VM runs air/OS with com.redhat.spice.0 on <socket dir>/agent.sock and
org.spice-space.webdav.0 on <socket dir>/webdav.sock, its desktop session
started (vm_agent runs) and cliptool in the PATH of the ssh shell.
See README.md.
"""

import hashlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spice_host as sh

sockets = sys.argv[1]
ssh = sys.argv[2:]
failures = []


def guest(command, check=True, binary=False):
    result = subprocess.run(ssh + [command], capture_output=True, timeout=120)
    if check and result.returncode != 0:
        raise RuntimeError("%s: %s" % (command, result.stderr.decode()))
    return result.stdout if binary else result.stdout.decode(errors="replace")


def check(name, condition, detail=""):
    print("%s %s %s" % ("PASS" if condition else "FAIL", name, detail))
    if not condition:
        failures.append(name)


def wait_for(predicate, timeout=10):
    deadline = time.time() + timeout
    while time.time() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.3)
    return predicate()


def png_bytes(width, height, color):
    from PIL import Image
    out = io.BytesIO()
    Image.new("RGB", (width, height), color).save(out, "PNG")
    return out.getvalue()


agent = sh.Agent(os.path.join(sockets, "agent.sock"))
root = tempfile.mkdtemp(prefix="vm_agent_dav_")
dav = sh.WebDAVServer(os.path.join(sockets, "webdav.sock"), root)

# 1. hello: the guest announces itself (and asks for ours) when the host
# side connects
agent.receive(sh.ANNOUNCE_CAPABILITIES)
check("capabilities", agent.guest_caps is not None
      and agent.guest_caps & (1 << sh.CAP_CLIPBOARD_BY_DEMAND),
      "caps %#x" % (agent.guest_caps or 0))
agent.announce(True)
time.sleep(1)
agent.drain()

# 2. host -> guest text
text = "Grüße from the host ✓ " + str(time.time())
agent.grab(sh.TYPE_TEXT)
requested = agent.expect_request()
check("host text: requested", requested == sh.TYPE_TEXT, str(requested))
agent.clipboard(sh.TYPE_TEXT, text.encode())
got = wait_for(lambda: guest("cliptool text", check=False) == text and text)
check("host text: on the guest's clipboard", got == text, repr(guest("cliptool text", check=False)))
# no echo: the guest must not grab back what came from the host
try:
    agent.expect_grab(timeout=2)
    check("host text: not sent back", False)
except TimeoutError:
    check("host text: not sent back", True)

# 3. guest -> host text
text = "copied in air/OS " + str(time.time())
guest("cliptool set-text '%s'" % text)
types = agent.expect_grab()
check("guest text: grabbed", types == [sh.TYPE_TEXT], str(types))
ctype, data = agent.request(sh.TYPE_TEXT)
check("guest text: data", ctype == sh.TYPE_TEXT and data.decode() == text, repr(data))

# 4. host -> guest image
png = png_bytes(64, 48, (200, 30, 90))
agent.grab(sh.TYPE_TEXT, sh.TYPE_PNG)
first = agent.expect_request()
agent.clipboard(first, b"" if first == sh.TYPE_TEXT else png)
second = agent.expect_request()
agent.clipboard(second, png if second == sh.TYPE_PNG else b"")
check("host image: both types asked for", {first, second} == {sh.TYPE_TEXT, sh.TYPE_PNG}, "%d %d" % (first, second))
shown = wait_for(lambda: "image/bitmap" in guest("cliptool show", check=False)
                 and guest("cliptool show", check=False))
check("host image: guest has image/png and image/bitmap",
      shown and "image/png" in shown and "image/bitmap" in shown, repr(shown))
guest("cliptool get-image /tmp/vmclip.png")
back = guest("cat /tmp/vmclip.png", binary=True)
check("host image: bytes intact", back == png, "%d/%d bytes" % (len(back), len(png)))

# 5. guest -> host image (as Haiku's apps copy one: an archived BBitmap)
from PIL import Image
local = os.path.join(root, "guest-image.png")
Image.new("RGB", (40, 30), (10, 220, 40)).save(local)
subprocess.run(ssh + ["cat > /tmp/guest-image.png"], input=open(local, "rb").read(), check=True)
os.remove(local)
guest("cliptool set-image /tmp/guest-image.png")
types = agent.expect_grab()
check("guest image: grabbed as PNG", sh.TYPE_PNG in types, str(types))
ctype, data = agent.request(sh.TYPE_PNG)
ok = False
try:
    image = Image.open(io.BytesIO(data))
    ok = image.size == (40, 30) and image.convert("RGB").getpixel((5, 5)) == (10, 220, 40)
except Exception as error:
    data = repr(error).encode()
check("guest image: a PNG of the picture", ctype == sh.TYPE_PNG and ok, "%d bytes" % len(data))

# 6. a file dropped onto the client's window
payload = os.urandom(300 * 1024 + 17)
name = "dropped file %d.bin" % os.getpid()
result = agent.send_file(7, name, payload)
check("file drop: success status", result == sh.XFER_SUCCESS, str(result))
md5 = guest("md5sum '/boot/home/Desktop/%s'" % name, check=False).split(" ")[0]
check("file drop: on the Desktop, intact", md5 == hashlib.md5(payload).hexdigest(), md5)

# 7. files copied on the host: promised on the clipboard, fetched on paste
os.makedirs(os.path.join(root, "share/1/folder/sub"))
files = {
    "share/1/héllo wörld.txt": "hello from the host\n".encode() * 100,
    "share/1/folder/a.txt": b"a" * 70000,
    "share/1/folder/sub/b.bin": os.urandom(2 * 1024 * 1024 + 3),
}
for path, content in files.items():
    with open(os.path.join(root, path), "wb") as f:
        f.write(content)
agent.grab(sh.TYPE_TEXT, sh.TYPE_FILE_LIST)
requested = []
for _ in range(2):
    ctype = agent.expect_request()
    requested.append(ctype)
    if ctype == sh.TYPE_FILE_LIST:
        agent.clipboard(ctype, b"copy\0/share/1/h\xc3\xa9llo w\xc3\xb6rld.txt\0/share/1/folder\0")
    else:
        agent.clipboard(ctype, b"file:///tmp/whatever")
check("host files: file list asked for first", requested[:1] == [sh.TYPE_FILE_LIST], str(requested))
shown = wait_for(lambda: "promised-files" in guest("cliptool show", check=False)
                 and guest("cliptool show", check=False))
check("host files: promised on the clipboard", bool(shown), repr(shown))
check("host files: nothing fetched before the paste", not any(m == "GET" for m, _ in dav.requests),
      str(dav.requests))
guest("rm -rf /tmp/pastehere; mkdir /tmp/pastehere; cliptool paste /tmp/pastehere")
want = {
    "héllo wörld.txt": hashlib.md5(files["share/1/héllo wörld.txt"]).hexdigest(),
    "folder/a.txt": hashlib.md5(files["share/1/folder/a.txt"]).hexdigest(),
    "folder/sub/b.bin": hashlib.md5(files["share/1/folder/sub/b.bin"]).hexdigest(),
}


def pasted():
    out = guest("cd /tmp/pastehere && find . -type f -exec md5sum {} +", check=False)
    have = {}
    for line in out.splitlines():
        digest, _, path = line.partition("  ")
        have[path[2:]] = digest
    return have


have = wait_for(lambda: pasted() == want and want, timeout=30) or pasted()
check("host files: pasted, intact", have == want, str(have))

# a second paste of the same files gets new names
guest("cliptool paste /tmp/pastehere")
names = wait_for(lambda: "folder copy" in guest("ls /tmp/pastehere", check=False)
                 and guest("ls /tmp/pastehere", check=False), timeout=30)
check("host files: second paste beside the first", bool(names) and "héllo wörld copy.txt" in names, repr(names))

print("vm_agent_test: %d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
