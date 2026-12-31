#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Summarize PROFPC sample lines as module+offset hot spots."""

import collections
import sys


def read_modules(path):
    mods = []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(None, 2)
            if len(parts) != 3:
                continue
            try:
                base = int(parts[0], 16)
                size = int(parts[1], 16)
            except ValueError:
                continue
            mods.append((base, base + size, size, parts[2].strip()))
    return mods


def resolve(address, mods):
    best = None
    for base, end, size, name in mods:
        if base <= address < end and (best is None or size < best[0]):
            best = (size, name, address - base)
    if best is not None:
        return best[1], best[2]
    return "?", address


def read_log(path):
    spots = collections.Counter()
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if line.startswith("prof: "):
                line = line[6:]
            if not line.startswith("PROFPC "):
                continue
            parts = line.split()
            if len(parts) < 5:
                continue
            try:
                count = int(parts[1])
                page = int(parts[-1], 16)
                int(parts[-2])
            except ValueError:
                continue
            if count <= 0:
                continue
            spots[page << 12] += count
    return spots


def main():
    if len(sys.argv) not in (2, 3):
        print("usage: prof.py LOG [MODULES]", file=sys.stderr)
        return 2
    try:
        spots = read_log(sys.argv[1])
    except OSError as e:
        print(f"prof: {e}", file=sys.stderr)
        return 1
    mods = []
    if len(sys.argv) == 3:
        try:
            mods = read_modules(sys.argv[2])
        except OSError as e:
            print(f"prof: {e}", file=sys.stderr)
            return 1

    total = sum(spots.values())
    if not total:
        print("prof: no PROFPC samples", file=sys.stderr)
        return 1

    cache = {}
    resolved = {}
    module_totals = collections.Counter()
    for address, count in spots.items():
        if address not in cache:
            cache[address] = resolve(address, mods)
        name, offset = cache[address]
        resolved[address] = (name, offset)
        module_totals[name] += count

    print(f"samples {total}")
    print("hot spots:")
    for address, count in sorted(spots.items(), key=lambda x: (-x[1], x[0]))[:40]:
        name, offset = resolved[address]
        print(
            f"{count * 100 / total:7.2f}% {count:9d}  "
            f"{name}+0x{offset:x}"
        )
    print("modules:")
    for name, count in sorted(
        module_totals.items(), key=lambda x: (-x[1], x[0])
    ):
        print(f"{count * 100 / total:7.2f}% {count:9d}  {name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
