#!/usr/bin/env python3
"""vm_agent with QEMU's own agent ("qemu-vdagent"), through QEMU's VNC server.

    vnc_clipboard_test.py <vnc host:port> <ssh command...>

The VM runs with
  -device virtio-serial-pci
  -chardev qemu-vdagent,id=vdagent,clipboard=on
  -device virtserialport,chardev=vdagent,name=com.redhat.spice.0
and a VNC display; this script is a VNC client with the extended clipboard
(as TigerVNC's and others are) that copies text into the guest and reads
text copied in the guest. The guest's ssh shell has cliptool.
"""

import socket
import struct
import subprocess
import sys
import threading
import time
import zlib

ENCODING_EXTENDED_CLIPBOARD = -1063131698  # 0xc0a1e5ce
TEXT = 1 << 0
CAPS, REQUEST, PEEK, NOTIFY, PROVIDE = (1 << 24, 1 << 25, 1 << 26, 1 << 27, 1 << 28)

host, port = sys.argv[1].rsplit(":", 1)
ssh = sys.argv[2:]
failures = []


def check(name, ok, detail=""):
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail))
    if not ok:
        failures.append(name)


def guest(command):
    return subprocess.run(ssh + [command], capture_output=True, timeout=60).stdout.decode()


sock = socket.create_connection((host, int(port)))


def read(n):
    data = b""
    while len(data) < n:
        part = sock.recv(n - len(data))
        if not part:
            raise EOFError
        data += part
    return data


# handshake, no authentication
assert read(12).startswith(b"RFB 003.")
sock.sendall(b"RFB 003.008\n")
types = read(read(1)[0])
assert 1 in types, types
sock.sendall(b"\x01")
assert struct.unpack(">I", read(4))[0] == 0
sock.sendall(b"\x01")  # shared
width, height = struct.unpack(">HH", read(4))
read(16)
read(struct.unpack(">I", read(4))[0])
encodings = [0, ENCODING_EXTENDED_CLIPBOARD]
sock.sendall(struct.pack(">BxH", 2, len(encodings)) + b"".join(struct.pack(">i", e) for e in encodings))

events = []
lock = threading.Condition()
host_text = {"value": b""}


def send_ext(flags, payload=b""):
    sock.sendall(struct.pack(">BxxxiI", 6, -(4 + len(payload)), flags) + payload)


def reader():
    try:
        while True:
            mtype = read(1)[0]
            if mtype == 3:
                read(3)
                length = struct.unpack(">i", read(4))[0]
                if length >= 0:
                    data = read(length)
                    with lock:
                        events.append(("plain", data)); lock.notify_all()
                    continue
                body = read(-length)
                flags = struct.unpack(">I", body[:4])[0]
                if flags & CAPS:
                    continue
                if flags & REQUEST and flags & TEXT:
                    # the guest wants the host's text
                    text = host_text["value"] + b"\0"
                    send_ext(PROVIDE | TEXT, zlib.compress(struct.pack(">I", len(text)) + text))
                elif flags & NOTIFY and flags & TEXT:
                    with lock:
                        events.append(("notify", b"")); lock.notify_all()
                    send_ext(REQUEST | TEXT)
                elif flags & PROVIDE and flags & TEXT:
                    data = zlib.decompress(body[4:])
                    size = struct.unpack(">I", data[:4])[0]
                    with lock:
                        events.append(("text", data[4:4 + size])); lock.notify_all()
            elif mtype == 2:
                pass
            else:
                raise RuntimeError("unexpected message %d" % mtype)
    except EOFError:
        pass


threading.Thread(target=reader, daemon=True).start()
time.sleep(1)


def wait_event(kind, timeout=10):
    deadline = time.time() + timeout
    with lock:
        while True:
            for i, (k, data) in enumerate(events):
                if k == kind:
                    del events[i]
                    return data
            left = deadline - time.time()
            if left <= 0:
                return None
            lock.wait(left)


# host -> guest
text = "über VNC → air/OS %d" % time.time()
host_text["value"] = text.encode()
send_ext(NOTIFY | TEXT)
got = None
for _ in range(30):
    got = guest("cliptool text")
    if got == text:
        break
    time.sleep(0.3)
check("qemu-vdagent: host text reaches the guest", got == text, repr(got))

# guest -> host
text = "from air/OS to VNC %d" % time.time()
guest("cliptool set-text '%s'" % text)
data = wait_event("text", 15)
check("qemu-vdagent: guest text reaches the host",
      data is not None and data.rstrip(b"\0").decode() == text, repr(data))

print("vnc_clipboard_test: %d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
