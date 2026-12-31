#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Make an Essplode Linux machine: sh tools/linux/make-disk.sh path/to/installer.iso
# Creates <machine>/disk.img (blank and sparse), vars.fd (a writable copy of the firmware template when
# there is one, else a blank 540672-byte store, via tools/make-vars.sh) and machine.json whose `cd` is
# the ISO (so Essplode passes it to superfast as -c, the first CD drive).
# Nothing is downloaded and an existing machine is never overwritten. See tools/linux/README.md.
set -eu
name=${NAME-}; name_set=0; [ -n "$name" ] && name_set=1
size=${SIZE:-64g}; cores=${P:-4}; mem=${M:-4096}; dir=; fw=${FIRMWARE-}
sound=false; network=true
pos1=; pos2=
usage() {
    cat <<'EOF'
Usage: sh tools/linux/make-disk.sh [options] installer.iso
       sh tools/linux/make-disk.sh [options] NAME installer.iso

Creates disk.img (blank, sparse), vars.fd and machine.json in the machine folder. No download.

Options (environment equivalents in brackets):
  --name NAME     machine name [NAME]; default: from the ISO file name, or the --dir folder name
  --dir DIR       machine folder itself; default is the Essplode Machines folder (below)
  --size SIZE     disk.img size for mkfile [SIZE, default 64g]
  --cores N       [P, default 4]
  --memory MB     [M, default 4096]
  --sound         sound in machine.json (default off: the Linux HDA driver is untested)
  --no-sound      no sound (the default)
  --network       network in machine.json (the default)
  --no-network    no network (installers usually want it on, for packages)
  -h, --help      this text

Default folder: $CUM_PUTE_SUPPORT/Machines/NAME if CUM_PUTE_SUPPORT is set (as the Essplode app
reads it), else ~/Library/Application Support/Cumpute/Machines/NAME.
Firmware variables: tools/make-vars.sh copies $FIRMWARE/edk2-i386-vars.fd if FIRMWARE is set (and it
is there), else the first of /opt/homebrew/share/qemu/edk2-i386-vars.fd (as in windows.sh) and a
Essplode.app bundle's edk2-i386-vars.fd; with no template anywhere it makes a blank 540672-byte store
(0xff, erased flash) that the firmware formats on first boot. Refuses to overwrite an existing
disk.img, vars.fd or machine.json.
EOF
}
die() { echo "make-disk.sh: $*" >&2; exit 1; }
usage_die() { echo "make-disk.sh: $*" >&2; usage >&2; exit 2; }
collect() {
    if [ -z "$pos1" ]; then pos1=$1;
    elif [ -z "$pos2" ]; then pos2=$1;
    else usage_die "too many arguments"; fi
}
need_arg() { [ $# -ge 2 ] || usage_die "option $1 needs a value"; }
while [ $# -gt 0 ]; do
    case $1 in
    -h|--help) usage; exit 0 ;;
    --name) need_arg "$@"; name=$2; name_set=1; shift 2 ;;
    --name=*) name=${1#--name=}; name_set=1; shift ;;
    --dir) need_arg "$@"; dir=$2; shift 2 ;;
    --dir=*) dir=${1#--dir=}; shift ;;
    --size) need_arg "$@"; size=$2; shift 2 ;;
    --size=*) size=${1#--size=}; shift ;;
    --cores) need_arg "$@"; cores=$2; shift 2 ;;
    --cores=*) cores=${1#--cores=}; shift ;;
    --memory) need_arg "$@"; mem=$2; shift 2 ;;
    --memory=*) mem=${1#--memory=}; shift ;;
    --sound) sound=true; shift ;;
    --no-sound) sound=false; shift ;;
    --network) network=true; shift ;;
    --no-network) network=false; shift ;;
    --) shift; while [ $# -gt 0 ]; do collect "$1"; shift; done ;;
    -*) usage_die "unknown option: $1" ;;
    *) collect "$1"; shift ;;
    esac
done
if [ -n "$pos2" ]; then
    [ "$name_set" = 0 ] || usage_die "name given twice (option and positional)"
    name=$pos1; name_set=1; iso=$pos2
elif [ -n "$pos1" ]; then
    iso=$pos1
else
    usage_die "an installer ISO is required"
fi
expand() { # a leading ~ or ~/ only, as Essplode's resolveInputPath expands
    case $1 in
    "~") printf '%s\n' "$HOME" ;;
    "~/"*) printf '%s/%s\n' "$HOME" "${1#~/}" ;;
    *) printf '%s\n' "$1" ;;
    esac
}
[ -n "${HOME-}" ] || die "HOME is not set"
iso=$(expand "$iso")
[ -f "$iso" ] || die "ISO not found: $iso"
iso_dir=$(cd "$(dirname "$iso")" && pwd -P) || die "cannot enter the ISO's folder: $iso"
iso=$iso_dir/$(basename "$iso")
bytes=$(stat -f %z "$iso" 2>/dev/null || wc -c < "$iso" | tr -d ' ')
case $bytes in ''|*[!0-9]*) die "cannot size the ISO: $iso" ;; esac
[ "$bytes" -ge 2048 ] || die "ISO is smaller than 2048 bytes (superfast's CD check): $iso"
case $cores in ''|*[!0-9]*) die "cores must be a number, got '$cores'" ;; esac
case $mem in ''|*[!0-9]*) die "memory must be a number, got '$mem'" ;; esac
[ "$cores" -ge 1 ] && [ "$cores" -le 8 ] || die "cores must be 1 to 8, got $cores"
[ "$mem" -ge 2048 ] && [ "$mem" -le 32768 ] || die "memory must be 2048 to 32768 MiB, got $mem"
digits=$(printf '%s' "$size" | tr -d '0-9bkmgtBKMGT')
case $size in ''|*[!0-9bkmgtBKMGT]*) digits=x ;; esac
[ -z "$digits" ] || die "size must look like 64g or 8192m, got '$size'"
case $(printf '%s' "$size" | tr -d 'bkmgtBKMGT') in *[!0]*) ;; *) die "size must be positive, got '$size'" ;; esac
# Warn only: an El Torito ISO has an ISO 9660 primary volume descriptor ("CD001") in sector 16.
sig=$(dd if="$iso" bs=1 skip=32769 count=5 2>/dev/null | od -An -tx1 | tr -d ' \n')
[ "$sig" = 4344303031 ] || echo "make-disk.sh: warning: no ISO 9660 volume descriptor at sector 16; check the ISO has an x86_64 EFI boot entry" >&2
command -v mkfile >/dev/null 2>&1 || die "mkfile not found (this script is for macOS, like windows.sh)"
command -v python3 >/dev/null 2>&1 || die "python3 not found (used to write machine.json)"
# fwdir only steers the terminal command printed at the end (it needs the code file); the vars file
# itself comes from tools/make-vars.sh below, which falls back to a blank store with no template.
if [ -n "$fw" ]; then
    fwdir=$(expand "$fw")
else
    fwdir=
    for d in /opt/homebrew/share/qemu /Applications/Essplode.app/Contents/Resources "$HOME/Applications/Essplode.app/Contents/Resources" /Applications/Cumpute.app/Contents/Resources; do
        if [ -f "$d/edk2-x86_64-code.fd" ] || [ -f "$d/edk2-i386-vars.fd" ]; then fwdir=$d; break; fi
    done
fi
fwdir=${fwdir%/}
vars_template= # what make-vars.sh will copy, for the message at the end; empty means it makes a blank store
if [ -n "$fw" ]; then
    [ -s "$fwdir/edk2-i386-vars.fd" ] && vars_template=$fwdir/edk2-i386-vars.fd
else
    for d in /opt/homebrew/share/qemu /Applications/Essplode.app/Contents/Resources "$HOME/Applications/Essplode.app/Contents/Resources" /Applications/Cumpute.app/Contents/Resources; do
        if [ -s "$d/edk2-i386-vars.fd" ]; then vars_template=$d/edk2-i386-vars.fd; break; fi
    done
fi
if [ -n "$dir" ]; then
    dir=$(expand "$dir")
    case $dir in /*) ;; *) dir=$PWD/$dir ;; esac
    while [ "$dir" != "/" ]; do case $dir in */) dir=${dir%/} ;; *) break ;; esac; done
    [ "$dir" != "/" ] && [ "$dir" != "$HOME" ] || die "refusing to make a machine in $dir"
    [ "$name_set" = 1 ] || name=$(basename "$dir")
else
    if [ -n "${CUM_PUTE_SUPPORT-}" ]; then
        support=$(expand "$CUM_PUTE_SUPPORT")
    else
        support=$HOME/Library/Application\ Support/Cumpute
    fi
    if [ "$name_set" = 0 ]; then
        name=$(basename "$iso"); name=${name%.*}
        name=$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '-')
        while case $name in -*|.*) true ;; *) false ;; esac; do name=${name#?}; done
        while case $name in *-|*.) true ;; *) false ;; esac; do name=${name%?}; done
        [ -n "$name" ] || name=linux
    fi
    dir=${support%/}/Machines/$name
fi
case $name in
'') die "the machine name is empty (give --name)" ;;
.|..|-*|.*|*/*|*:*) die "bad machine name '$name' (no leading dot or dash, no '/' or ':')" ;;
esac
[ ! -e "$dir" ] || [ -d "$dir" ] || die "machine folder is not a directory: $dir"
for f in disk.img vars.fd machine.json; do
    [ ! -e "$dir/$f" ] || die "$dir/$f already exists; refusing to overwrite (choose another --name or --dir)"
done
ok=0; started=0; created_dir=0
cleanup() {
    if [ "$started" = 1 ] && [ "$ok" != 1 ]; then
        rm -f "$dir/vars.fd" "$dir/disk.img" "$dir/.machine.json.tmp.$$"
        [ "$created_dir" = 1 ] && rmdir "$dir" 2>/dev/null
        true
    fi
}
trap cleanup EXIT
trap 'exit 1' INT TERM
started=1
[ -d "$dir" ] || created_dir=1
mkdir -p "$dir" || die "cannot create $dir"
make_vars=$(dirname "$0")/../make-vars.sh
if [ -f "$make_vars" ]; then
    FIRMWARE=$fw sh "$make_vars" "$dir/vars.fd" || die "cannot make $dir/vars.fd with $make_vars"
else
    : > "$dir/vars.fd" || die "cannot create $dir/vars.fd" # superfast expands an empty -v file to the blank store
fi
chmod u+w "$dir/vars.fd" || die "cannot make $dir/vars.fd writable"
mkfile -n "$size" "$dir/disk.img" || die "mkfile -n $size $dir/disk.img failed"
python3 - "$dir/.machine.json.tmp.$$" "$name" "$iso" "$cores" "$mem" "$size" "$sound" "$network" <<'PY' || die "cannot write machine.json"
import json, sys
path, name, iso, cores, mem, size, sound, network = sys.argv[1:9]
d = {
    "cd": iso,
    "cores": int(cores),
    "diskSize": size,
    "display": "1280x800",
    "hz": 60,
    "memory": int(mem),
    "name": name,
    "network": network == "true",
    "os": "Linux",
    "sound": sound == "true",
}
with open(path, "w", encoding="utf-8") as f:
    json.dump(d, f, indent=2, sort_keys=True)
    f.write("\n")
PY
mv "$dir/.machine.json.tmp.$$" "$dir/machine.json" || die "cannot finish $dir/machine.json"
ok=1
trap - EXIT INT TERM
echo "Created Linux machine \"$name\" in $dir"
echo "  disk.img      $size, blank and sparse (the installer partitions it)"
if [ -n "$vars_template" ]; then
    echo "  vars.fd       writable copy of $vars_template"
else
    echo "  vars.fd       blank 540672-byte store (no firmware template found; the firmware formats it on first boot)"
fi
echo "  machine.json  cd is $iso"
echo "Start it in Essplode (\"$name\" > Start). After installing, clear the CD image in its"
echo "Settings while it is stopped, so the firmware boots the installed system, not the ISO again."
if [ -f "$fwdir/edk2-x86_64-code.fd" ]; then
    opt=
    [ "$sound" = true ] && opt=" -a"
    [ "$network" = true ] && opt="$opt -n"
    echo "From a terminal instead (control commands on stdin; mkfifo ctl and use <> ctl for a fifo):"
    echo "  build/superfast$opt -w -s -p $cores -m $mem -f \"$fwdir/edk2-x86_64-code.fd\" -v \"$dir/vars.fd\" -d \"$dir/disk.img\" -c \"$iso\""
fi
