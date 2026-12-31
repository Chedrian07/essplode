#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Grow a raw disk image (the main disk, DISK2 or DISK3) while its machine is off:
#   sh tools/disk-grow.sh IMG SIZE        e.g. sh tools/disk-grow.sh win/disk.img 128G
# SIZE is a byte count or a number with a K, M, G or T suffix (KB/MB/GB/TB and KiB/MiB/GiB/TiB too).
# Refuses to shrink the image and refuses while a running superfast holds the image's flock.
# The partition inside Windows does not grow by itself; see the steps printed at the end.
set -eu
if [ $# -ne 2 ]; then
    echo "usage: sh tools/disk-grow.sh IMG SIZE   (e.g. sh tools/disk-grow.sh win/disk.img 128G)" >&2
    exit 2
fi
img=$1
size=$2
case $img in
    /*) ;;
    *) img=$PWD/$img ;;
esac
[ -f "$img" ] || { echo "$img: no such file" >&2; exit 1; }

# The new size in bytes: a plain count, or a number with a K/M/G/T suffix (optional B, iB).
want=$(python3 -c '
import re, sys
s = sys.argv[1].strip().upper()
m = re.fullmatch(r"([0-9]+)(KIB|MIB|GIB|TIB|KB|MB|GB|TB|K|M|G|T)?", s)
if not m:
    sys.exit(1)
n = int(m.group(1))
unit = m.group(2) or ""
n *= 1024 ** ("KMGT".index(unit[0]) + 1) if unit else 1
sys.exit(1) if n <= 0 else print(n)
' "$size") || { echo "disk-grow: bad size '$size' (a byte count, or e.g. 512M, 64G, 2T)" >&2; exit 2; }

# No running superfast may have the image open: superfast holds an exclusive flock on
# each disk it maps (map_file in src/q35.c), so try to take the same lock here.
python3 - "$img" "$want" <<'PYGROW'
import fcntl, os, sys
img, want = sys.argv[1], int(sys.argv[2])
with open(img, "r+b") as disk:
    fd = disk.fileno()
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        sys.exit(f"{img} is in use by a running machine; shut it down first")
    have = os.fstat(fd).st_size
    if want % 512:
        sys.exit("disk-grow: size must be a multiple of 512 bytes")
    if want < have:
        sys.exit(f"disk-grow: refusing to shrink {img} from {have} to {want} bytes")
    if want == have:
        print(f"{img} is already {have} bytes; nothing to do")
        sys.exit(0)
    os.ftruncate(fd, want)
    now = os.fstat(fd).st_size
    if now != want:
        sys.exit(f"disk-grow: {img} is {now} bytes after growing, expected {want}")
print(f"grew {img} from {have} to {want} bytes")
print("""To use the new space in Windows:
  1. Start the machine as usual (with DISK2=/DISK3= or -2/-3 if this is an extra disk).
  2. In Windows, open Disk Management: press Win+X and choose Disk Management,
     or run diskmgmt.msc.
  3. Right-click the volume (partition) you want to extend and choose Extend Volume...
  4. Accept the amount of unallocated space Disk Management offers and finish the wizard.
     Extend Volume only works when the unallocated space sits immediately after that
     partition; on a disk with no partition yet, right-click the unallocated space and
     choose New Simple Volume instead.
In Windows the extra space is unallocated until you do this: growing the image alone
does not extend any partition.""")
PYGROW
