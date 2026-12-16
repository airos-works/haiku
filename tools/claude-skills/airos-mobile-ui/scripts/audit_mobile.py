#!/usr/bin/env python3
"""Locate Mobile Kit sources and report how an application adopts the shell."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess


def header(path):
    data = path.read_bytes()
    match = re.search(rb"^#define\s+B_MOBILE_KIT_VERSION\s+(\d+)", data, re.M)
    return (int(match[1]) if match else None, hashlib.sha256(data).hexdigest())


def files(root):
    listing = subprocess.run(
        ["git", "-C", str(root), "ls-files", "-co", "--exclude-standard", "-z", "--", "."],
        capture_output=True,
    )
    if listing.returncode == 0:
        for name in listing.stdout.split(b"\0"):
            if name:
                yield root / name.decode(errors="surrogateescape")
    else:
        yield from root.rglob("*")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("--kit", type=Path, help="canonical MobileKit.h")
    args = parser.parse_args()
    if not args.app.is_dir():
        parser.error("app must be a project directory")
    canonical = header(args.kit) if args.kit else None
    if canonical:
        print("Kit", *canonical)
    hooks = re.compile(r"\b(MOBV|DeclareSupport|PrepareWindow|TouchPresentation|"
                       r"B_MOBILE_VIEW_CHANGED|WatchIdiom|B_MOBILE_IDIOM_CHANGED|"
                       r"WindowIdiom|IsCompactWidth|ModelWindowPresentation|SetDirectTouch)\b")
    copies = 0
    for path in files(args.app):
        if path.is_symlink() or not path.is_file():
            continue
        relative = path.relative_to(args.app)
        if path.name == "MobileKit.h":
            copies += 1
            info = header(path)
            state = "" if not canonical else "matches" if info == canonical else "differs"
            print(relative, *info, state)
        elif path.suffix in {".cpp", ".cc", ".cxx", ".h", ".hpp", ".rdef", ".rs"}:
            for i, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                match = hooks.search(line)
                if match:
                    print(f"{relative}:{i}", match[0])
    if not copies:
        print("No vendored header found. Check SDK and generated include paths.")


if __name__ == "__main__":
    main()
