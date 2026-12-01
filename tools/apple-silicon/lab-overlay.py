#!/usr/bin/env python3
"""Make the files that put a lab machine on the network at boot.

  lab-overlay.py --credentials wifi-credentials.txt --token mcp.token --out DIR

Writes into DIR, all of it readable by the owner only:

  wireless_networks     the saved Wi-Fi network net_server joins at its start
                        (/boot/system/settings/network/wireless_networks)
  mcp_server_settings   mcp_server's settings with the service on and the
                        lab's token (~/config/settings/mcp_server/settings)

The credentials file has "ssid=" and "psk=" lines. The token file holds 64
hexadecimal digits; it is made if it is not there. Nothing is printed of
either. The build directory's UserBuildConfig names the two results
(APPLE_LAB_WIRELESS_NETWORKS, APPLE_LAB_MCP_SETTINGS): they are a lab's own,
never part of the tree or of an image that leaves the lab.
"""
import argparse
import os
import struct
import sys


def write_private(path, data):
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.fchmod(fd, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(data)


def hash_name(name):
    # BMessage::_HashName()
    result = 0
    for ch in name.encode():
        result = ((result << 7) ^ (result >> 24)) & 0xffffffff
        result ^= ch
    result ^= (result << 12) & 0xffffffff
    return result


def flatten_message(what, fields):
    """A flattened BMessage (the format '1FMH' of src/kits/app/Message.cpp).

    fields: a list of (name, type code, fixed size?, data of the one item)
    """
    hash_table = [-1] * 5
    headers = []
    data = b""
    for index, (name, type_code, fixed, value) in enumerate(fields):
        raw_name = name.encode() + b"\0"
        item = value if fixed else struct.pack("<I", len(value)) + value
        headers.append([3 if fixed else 1, len(raw_name), type_code, 1,
            len(item), len(data), -1])
        data += raw_name + item
        # the chain of the name's hash bucket ends with the new field
        bucket = hash_name(name) % 5
        if hash_table[bucket] < 0:
            hash_table[bucket] = index
        else:
            last = hash_table[bucket]
            while headers[last][6] >= 0:
                last = headers[last][6]
            headers[last][6] = index
    out = struct.pack("<4sIIiiiiiiIII5i", b"HMF1", what, 1, -1, -1, -1, -1, -1,
        -1, len(data), len(fields), 5, *hash_table)
    for h in headers:
        out += struct.pack("<HH4sIIIi", h[0], h[1], h[2], h[3], h[4], h[5],
            h[6])
    return out + data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--credentials", required=True)
    parser.add_argument("--token", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    values = {}
    with open(args.credentials) as f:
        for line in f:
            key, sep, value = line.rstrip("\n").partition("=")
            if sep:
                values[key.strip()] = value
    if "ssid" not in values or "psk" not in values:
        sys.exit("the credentials file needs ssid= and psk= lines")

    if not os.path.exists(args.token):
        write_private(args.token, os.urandom(32).hex().encode() + b"\n")
    with open(args.token) as f:
        token = f.read().strip()
    if len(token) != 64 or token.strip("0123456789abcdef"):
        sys.exit("the token file does not hold 64 hexadecimal digits")

    os.makedirs(args.out, mode=0o700, exist_ok=True)
    os.chmod(args.out, 0o700)

    def quoted(text):
        # as driver_settings wants it: quotes only where a word would end
        if text and all(c.isalnum() or c in "_.@+-" for c in text):
            return text
        return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'

    network = ("network %s {\n\tpassword %s\n\tauthentication\twpa2\n"
        "\tcipher\tccmp\n\tgroup_cipher\tccmp\n}\n"
        % (quoted(values["ssid"]), quoted(values["psk"])))
    write_private(os.path.join(args.out, "wireless_networks"),
        network.encode())

    settings = flatten_message(0, [
        ("enabled", b"LOOB", True, b"\1"),
        ("ui_access", b"LOOB", True, b"\1"),
        ("token", b"RTSC", False, token.encode() + b"\0"),
    ])
    write_private(os.path.join(args.out, "mcp_server_settings"), settings)


if __name__ == "__main__":
    main()
