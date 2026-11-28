#!/usr/bin/env python3
"""The host's side of the SPICE agent protocol, for testing vm_agent.

QEMU gives the guest's com.redhat.spice.0 and org.spice-space.webdav.0 ports
to UNIX sockets (run the VM with
  -chardev socket,id=agent,path=agent.sock,server=on,wait=off
  -device virtserialport,chardev=agent,name=com.redhat.spice.0
and the same for webdav.sock and org.spice-space.webdav.0); this module talks
to them the way a SPICE client (spice-gtk) does through QEMU's SPICE server:
vdagent messages in chunks, and a WebDAV server multiplexed by client number.

Used by vm_agent_test.py; see README.md.
"""

import os
import queue
import socket
import struct
import threading
import time
import urllib.parse

VD_AGENT_PROTOCOL = 1
MAX_CHUNK = 2048

(MOUSE_STATE, MONITORS_CONFIG, REPLY, CLIPBOARD, DISPLAY_CONFIG,
 ANNOUNCE_CAPABILITIES, CLIPBOARD_GRAB, CLIPBOARD_REQUEST, CLIPBOARD_RELEASE,
 FILE_XFER_START, FILE_XFER_STATUS, FILE_XFER_DATA, CLIENT_DISCONNECTED,
 MAX_CLIPBOARD) = range(1, 15)

TYPE_NONE, TYPE_TEXT, TYPE_PNG, TYPE_BMP, TYPE_TIFF, TYPE_JPG, TYPE_FILE_LIST = range(7)

CAP_CLIPBOARD_BY_DEMAND = 5
CAP_CLIPBOARD_SELECTION = 6
CAP_GUEST_LINEEND_LF = 8
CAP_MAX_CLIPBOARD = 10
CAP_CLIPBOARD_GRAB_SERIAL = 17

XFER_CAN_SEND_DATA, XFER_CANCELLED, XFER_ERROR, XFER_SUCCESS = range(4)


class Agent:
    """The client end of the agent port."""

    def __init__(self, path, selection=True):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(path)
        self.selection = selection
        self.messages = queue.Queue()
        self.guest_caps = None
        self.lock = threading.Lock()
        threading.Thread(target=self._reader, daemon=True).start()

    def _read(self, n):
        data = b""
        while len(data) < n:
            part = self.sock.recv(n - len(data))
            if not part:
                raise EOFError
            data += part
        return data

    def _reader(self):
        stream = b""
        try:
            while True:
                port, size = struct.unpack("<II", self._read(8))
                stream += self._read(size)
                while len(stream) >= 20:
                    protocol, mtype, opaque, msize = struct.unpack("<IIQI", stream[:20])
                    assert protocol == VD_AGENT_PROTOCOL, protocol
                    if len(stream) < 20 + msize:
                        break
                    self.messages.put((mtype, stream[20:20 + msize]))
                    stream = stream[20 + msize:]
        except (EOFError, OSError):
            self.messages.put((None, b""))

    def send(self, mtype, data=b""):
        message = struct.pack("<IIQI", VD_AGENT_PROTOCOL, mtype, 0, len(data)) + data
        with self.lock:
            for i in range(0, len(message), MAX_CHUNK):
                part = message[i:i + MAX_CHUNK]
                self.sock.sendall(struct.pack("<II", 1, len(part)) + part)

    def receive(self, want=None, timeout=10):
        """The next message (of type want), skipping others."""
        deadline = time.time() + timeout
        while True:
            left = deadline - time.time()
            if left <= 0:
                raise TimeoutError("no message %s" % want)
            try:
                mtype, data = self.messages.get(timeout=left)
            except queue.Empty:
                raise TimeoutError("no message %s" % want)
            if mtype is None:
                raise EOFError("agent port closed")
            if mtype == ANNOUNCE_CAPABILITIES:
                request, caps = struct.unpack("<II", data[:8])
                self.guest_caps = caps
                if request:
                    self.announce(False)
            if want is None or mtype == want:
                return mtype, data

    def drain(self):
        while not self.messages.empty():
            self.messages.get()

    def caps(self):
        # as QEMU and spice-gtk: the grab serial is announced, but only used
        # when the guest announces it too
        caps = ((1 << CAP_CLIPBOARD_BY_DEMAND) | (1 << CAP_GUEST_LINEEND_LF)
                | (1 << CAP_MAX_CLIPBOARD) | (1 << CAP_CLIPBOARD_GRAB_SERIAL))
        if self.selection:
            caps |= 1 << CAP_CLIPBOARD_SELECTION
        return caps

    def announce(self, request=True):
        self.send(ANNOUNCE_CAPABILITIES, struct.pack("<II", 1 if request else 0, self.caps()))

    def _sel(self):
        return struct.pack("<I", 0) if self.selection else b""

    def _strip_sel(self, data):
        return data[4:] if self.selection else data

    # host -> guest
    def grab(self, *types):
        self.send(CLIPBOARD_GRAB, self._sel() + b"".join(struct.pack("<I", t) for t in types))

    def expect_request(self, timeout=10):
        _, data = self.receive(CLIPBOARD_REQUEST, timeout)
        return struct.unpack("<I", self._strip_sel(data)[:4])[0]

    def clipboard(self, ctype, payload):
        self.send(CLIPBOARD, self._sel() + struct.pack("<I", ctype) + payload)

    # guest -> host
    def expect_grab(self, timeout=10):
        _, data = self.receive(CLIPBOARD_GRAB, timeout)
        data = self._strip_sel(data)
        return [struct.unpack("<I", data[i:i + 4])[0] for i in range(0, len(data), 4)]

    def request(self, ctype, timeout=20):
        self.send(CLIPBOARD_REQUEST, self._sel() + struct.pack("<I", ctype))
        _, data = self.receive(CLIPBOARD, timeout)
        data = self._strip_sel(data)
        return struct.unpack("<I", data[:4])[0], data[4:]

    # files dropped onto the client's window
    def send_file(self, xfer_id, name, payload, piece=4096):
        keyfile = "[vdagent-file-xfer]\nname=%s\nsize=%d\n" % (name, len(payload))
        self.send(FILE_XFER_START, struct.pack("<I", xfer_id) + keyfile.encode())
        _, data = self.receive(FILE_XFER_STATUS)
        xid, result = struct.unpack("<II", data[:8])
        if result != XFER_CAN_SEND_DATA:
            return result
        for i in range(0, len(payload), piece):
            part = payload[i:i + piece]
            self.send(FILE_XFER_DATA, struct.pack("<IQ", xfer_id, len(part)) + part)
        _, data = self.receive(FILE_XFER_STATUS, timeout=60)
        return struct.unpack("<II", data[:8])[1]


class WebDAVServer:
    """A WebDAV server for the guest's org.spice-space.webdav.0 port: GET
    and PROPFIND of the files in root, as spice-gtk's phodav serves them."""

    def __init__(self, path, root, chunked_propfind=True):
        self.root = root
        self.chunked = chunked_propfind
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(path)
        self.clients = {}
        self.lock = threading.Lock()
        self.requests = []
        threading.Thread(target=self._reader, daemon=True).start()

    def _read(self, n):
        data = b""
        while len(data) < n:
            part = self.sock.recv(n - len(data))
            if not part:
                raise EOFError
            data += part
        return data

    def _send(self, client, data):
        with self.lock:
            for i in range(0, len(data), 65535):
                part = data[i:i + 65535]
                self.sock.sendall(struct.pack("<qH", client, len(part)) + part)
            if not data:
                self.sock.sendall(struct.pack("<qH", client, 0))

    def _reader(self):
        try:
            while True:
                client, size = struct.unpack("<qH", self._read(10))
                data = self._read(size) if size else b""
                if size == 0:
                    self.clients.pop(client, None)
                    continue
                buf = self.clients.get(client, b"") + data
                self.clients[client] = buf
                head_end = buf.find(b"\r\n\r\n")
                if head_end < 0:
                    continue
                head = buf[:head_end].decode()
                length = 0
                for line in head.split("\r\n")[1:]:
                    k, _, v = line.partition(":")
                    if k.strip().lower() == "content-length":
                        length = int(v)
                if len(buf) < head_end + 4 + length:
                    continue
                self.clients[client] = b""
                method, target, _ = head.split("\r\n")[0].split(" ")
                self.requests.append((method, target))
                self._send(client, self._respond(method, target, head))
                self._send(client, b"")  # Connection: close
        except (EOFError, OSError):
            pass

    def _local(self, target):
        path = urllib.parse.unquote(target)
        local = os.path.normpath(os.path.join(self.root, path.lstrip("/")))
        return path, local if local.startswith(os.path.normpath(self.root)) else None

    def _respond(self, method, target, head):
        path, local = self._local(target)
        if local is None or not os.path.exists(local):
            return b"HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nnot found"
        if method == "GET":
            if os.path.isdir(local):
                return b"HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n\r\n"
            body = open(local, "rb").read()
            return b"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %d\r\n\r\n" % len(body) + body
        if method == "PROPFIND":
            depth = "1"
            for line in head.split("\r\n")[1:]:
                k, _, v = line.partition(":")
                if k.strip().lower() == "depth":
                    depth = v.strip()
            entries = [(path, local)]
            if os.path.isdir(local) and depth != "0":
                for name in sorted(os.listdir(local)):
                    entries.append((path.rstrip("/") + "/" + name, os.path.join(local, name)))
            xml = '<?xml version="1.0" encoding="utf-8"?>\n<D:multistatus xmlns:D="DAV:">'
            for p, l in entries:
                href = urllib.parse.quote(p) + ("/" if os.path.isdir(l) else "")
                if os.path.isdir(l):
                    prop = "<D:resourcetype><D:collection/></D:resourcetype>"
                else:
                    prop = "<D:resourcetype/><D:getcontentlength>%d</D:getcontentlength>" % os.path.getsize(l)
                xml += ("<D:response><D:href>%s</D:href><D:propstat><D:prop>%s</D:prop>"
                        "<D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>" % (href, prop))
            xml += "</D:multistatus>\n"
            body = xml.encode()
            if self.chunked:
                chunks = b""
                for i in range(0, len(body), 100):
                    part = body[i:i + 100]
                    chunks += b"%x\r\n" % len(part) + part + b"\r\n"
                chunks += b"0\r\n\r\n"
                return (b"HTTP/1.1 207 Multi-Status\r\nContent-Type: application/xml; charset=utf-8\r\n"
                        b"Transfer-Encoding: chunked\r\n\r\n" + chunks)
            return (b"HTTP/1.1 207 Multi-Status\r\nContent-Type: application/xml; charset=utf-8\r\n"
                    b"Content-Length: %d\r\n\r\n" % len(body) + body)
        return b"HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n\r\n"
