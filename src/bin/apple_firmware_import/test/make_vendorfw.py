#!/usr/bin/env python3
# Makes a "vendorfw" directory as the Asahi Linux installer leaves it on the
# EFI system partition of an Apple Silicon Mac: firmware.tar, firmware.cpio
# and manifest.txt, for the importer's test (run.sh).
#
# usage: make_vendorfw.py <output directory> [<directory with real files>]
#
# The layout follows the installer's packaging code (asahi_firmware/core.py
# and cpio.py, MIT): the tar comes from Python's tarfile, a file whose
# contents are in the archive already is a hard link to the first one; the
# cpio ("newc") has "vendorfw/" in front of every name, and a link is an
# entry without data that shares the first one's inode.
#
# The files are made up (Apple's firmware is in no tree), unless a directory
# with a Mac's real "brcmfmac*" and "brcmbt*" files is given: those then
# take the place of the made-up ones of the same name.
#
# Next to the archives: expected.txt, "<kind> <name> <sha256>" for every
# file the importer has to install for the board "apple,santorini" (kinds
# wifi, bluetooth, aop, isp).

import hashlib
import io
import os
import sys
import tarfile

BOARD = "santorini"


def blob(seed, size):
    out = bytearray()
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(f"{seed}:{counter}".encode()).digest()
        counter += 1
    return bytes(out[:size])


def made_up_files():
    files = {}
    # Wi-Fi: three boards with the same chip. The regulatory table is the
    # same for all of them, so "santorini" is a link to another board's
    # file that sorts in front of it.
    clm = blob("clm", 34241)
    for board in ("maldives", "santorini", "tokara"):
        base = f"brcm/brcmfmac4378b1-pcie.apple,{board}"
        files[base + ".bin"] = blob("bin" + board, 1376358 if board == BOARD
            else 70001)
        files[base + ".clm_blob"] = clm
        files[base + ".txcap_blob"] = blob("txcap" + board, 304)
        # the two radio module vendors; the M one twice (two versions with
        # the same contents: a link inside the board)
        files[base + "-RASP-m.txt"] = blob("nvram m" + board, 7666)
        files[base + "-RASP-m-6.11.txt"] = files[base + "-RASP-m.txt"]
        files[base + "-RASP-u.txt"] = blob("nvram u" + board, 7605)
    # a board whose name starts like ours
    files["brcm/brcmfmac4378b1-pcie.apple,santorinix.bin"] = blob("x", 999)
    # another chip
    files["brcm/brcmfmac4387c2-pcie.apple,maui.bin"] = blob("4387", 50000)
    files["brcm/brcmfmac4387c2-pcie.apple,maui-HRPN-u.txt"] = blob("n", 800)
    # Bluetooth
    for board in ("maldives", "santorini"):
        for vendor in ("m", "u"):
            base = f"brcm/brcmbt4378b1-apple,{board}-{vendor}"
            files[base + ".bin"] = blob("btbin" + board + vendor, 300123)
            # the same table for both vendors of a board
            files[base + ".ptb"] = blob("ptb" + board, 13579)
    # what other drivers get: the light sensor's calibration (193 bytes on
    # the M1 iMac), and things nothing here takes
    files["apple/aop-als-cal.bin"] = blob("als", 193)
    # the camera modules' calibration files, all of them (two sizes of the
    # M1 iMac's archive; their contents here are made up)
    files["apple/isp_8720_01XX.dat"] = blob("isp8720", 14016)
    files["apple/isp_1921_01XX.dat"] = blob("isp1921", 44352)
    files["apple/dcp-j457.bin"] = blob("dcp", 4096)
    files["asmedia/asm2214a-apple.bin"] = blob("asm", 131072)
    # a name too long for a plain tar header
    files["brcm/" + "long" * 30 + ".bin"] = blob("long", 100)
    return files


def write_tar(path, files):
    manifest = []
    hashes = {}
    with tarfile.open(path, mode="w") as tar:
        for name in sorted(files):
            data = files[name]
            sha = hashlib.sha256(data).hexdigest()
            info = tarfile.TarInfo(name)
            if sha in hashes:
                info.type = tarfile.LNKTYPE
                info.linkname = hashes[sha]
                manifest.append(f"LINK {name} {info.linkname}")
                tar.addfile(info)
            else:
                info.type = tarfile.REGTYPE
                info.size = len(data)
                hashes[sha] = name
                manifest.append(f"FILE {name} SHA256 {sha}")
                tar.addfile(info, io.BytesIO(data))
    return manifest


class Cpio:
    DIR = 0o040755
    FILE = 0o100644

    def __init__(self, path):
        self.out = open(path, "wb")
        self.inode = 1
        self.inodes = {}
        self.links = {}
        self.link_fields = {}
        self.dirs = set()

    def header(self, name, mode, size, target=None):
        if target is not None:
            inode = self.inodes[target]
            self.links[inode] += 1
            position = self.out.tell()
            for offset in self.link_fields[inode]:
                self.out.seek(offset)
                self.out.write(b"%08x" % self.links[inode])
            self.out.seek(position)
        else:
            inode = self.inode
            self.inode += 1
            self.links[inode] = 1
            self.link_fields[inode] = []
        self.inodes[name] = inode

        self.pad()
        self.out.write(b"070701")
        self.link_fields[inode].append(self.out.tell() + 8 * 4)
        fields = [inode, mode, 0, 0, self.links[inode], 0, size, 0, 0, 0, 0,
            len(name) + 1, 0]
        self.out.write(b"".join(b"%08x" % field for field in fields))
        self.out.write(name.encode("ascii") + b"\0")
        self.pad()

    def pad(self):
        position = self.out.tell()
        if position & 3:
            self.out.write(bytes(4 - (position & 3)))

    def add(self, name, data, target=None):
        path = ""
        for part in name.split("/")[:-1]:
            path = os.path.join(path, part)
            if path not in self.dirs:
                self.header(path, self.DIR, 0)
                self.dirs.add(path)
        if target is not None:
            self.header(name, self.FILE, 0, target)
        else:
            self.header(name, self.FILE, len(data))
            self.out.write(data)

    def close(self):
        self.header("TRAILER!!!", self.FILE, 0)
        self.out.close()


def write_cpio(path, files, manifest):
    cpio = Cpio(path)
    hashes = {}
    for name in sorted(files):
        data = files[name]
        sha = hashlib.sha256(data).hexdigest()
        full = "vendorfw/" + name
        if sha in hashes:
            cpio.add(full, None, hashes[sha])
        else:
            hashes[sha] = full
            cpio.add(full, data)
    text = "".join(line + "\n" for line in manifest).encode("ascii")
    cpio.add("vendorfw/.vendorfw.manifest", text)
    cpio.close()


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    files = made_up_files()

    if len(sys.argv) > 2:
        real = sys.argv[2]
        for entry in sorted(os.listdir(real)):
            if entry.startswith(("brcmfmac", "brcmbt")):
                with open(os.path.join(real, entry), "rb") as source:
                    files["brcm/" + entry] = source.read()

    manifest = write_tar(os.path.join(out, "firmware.tar"), files)
    write_cpio(os.path.join(out, "firmware.cpio"), files, manifest)
    with open(os.path.join(out, "manifest.txt"), "w") as target:
        for line in manifest:
            target.write(line + "\n")

    with open(os.path.join(out, "expected.txt"), "w") as target:
        for name in sorted(files):
            if name == "apple/aop-als-cal.bin":
                sha = hashlib.sha256(files[name]).hexdigest()
                target.write(f"aop aop-als-cal.bin {sha}\n")
                continue
            if name.startswith("apple/isp_") and name.endswith(".dat"):
                sha = hashlib.sha256(files[name]).hexdigest()
                target.write(f"isp {name[len('apple/'):]} {sha}\n")
                continue
            base = name[len("brcm/"):]
            if not name.startswith("brcm/"):
                continue
            if base.startswith("brcmfmac") and (f"apple,{BOARD}." in base
                    or f"apple,{BOARD}-" in base):
                kind = "wifi"
            elif base.startswith("brcmbt") and f"apple,{BOARD}-" in base:
                kind = "bluetooth"
            else:
                continue
            sha = hashlib.sha256(files[name]).hexdigest()
            target.write(f"{kind} {base} {sha}\n")


main()
