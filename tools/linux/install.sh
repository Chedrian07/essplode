#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Run inside the Linux guest. Never fetch packages or change group memberships.
set -eu
cd "$(dirname "$0")"
user=${1:-${SUDO_USER:-}}
if [ "$(uname -s)" != Linux ] || [ "$(id -u)" != 0 ] || [ -z "$user" ]; then
    echo "Usage in Linux: sudo ./install.sh DESKTOP_USER" >&2
    exit 1
fi
uid=$(id -u -- "$user")
gid=$(id -g -- "$user")
[ "$uid" -ne 0 ] || { echo "Choose a non-root user" >&2; exit 1; }
if ! command -v cc >/dev/null; then
    if command -v dnf >/dev/null; then
        echo "No C compiler found; install with: sudo dnf install -y gcc glibc-devel kernel-headers" >&2
    elif command -v apt-get >/dev/null; then
        echo "No C compiler found; install with: sudo apt install -y build-essential linux-libc-dev" >&2
    else
        echo "No C compiler (cc) found" >&2
    fi
    exit 1
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -O2 -Wall -Wextra -pthread sfagent.c -o "$tmp/sfagent"
install -d /usr/local/libexec /etc/modules-load.d
install -m 755 "$tmp/sfagent" sfresize sfresize-gnome /usr/local/libexec/
# GNOME Files shows the Mac's changes in an open folder with this extension; it loads when Files next starts.
for dir in /usr/lib64/nautilus/extensions-4 /usr/lib/*/nautilus/extensions-4 /usr/lib/nautilus/extensions-4; do
    [ -d "$dir" ] || continue
    if cc -std=c11 -O2 -Wall -Wextra -shared -fPIC nautilus-superfast.c -o "$tmp/nautilus-superfast.so"; then
        install -m 644 "$tmp/nautilus-superfast.so" "$dir/libnautilus-superfast.so"
        if command -v restorecon >/dev/null; then restorecon "$dir/libnautilus-superfast.so" 2>/dev/null || :; fi
    fi
    break
done
printf 'DESKTOP_USER=%s\n' "$uid" > /etc/sfagent.conf
echo uinput > /etc/modules-load.d/sfagent.conf
modprobe uinput || echo "uinput unavailable, using relative mouse" >&2
install -m 644 sfagent.service /etc/systemd/system/
# The agent asks the desktop to reread the display (whose EDID follows the window) with a synthetic uevent; udev
# passes its argument on as SYNTH_ARG_HOTPLUG, and mutter and Xorg only act on HOTPLUG=1.
install -d /etc/udev/rules.d
cat > /etc/udev/rules.d/71-superfast-display.rules <<'RULE'
ACTION=="change", SUBSYSTEM=="drm", ENV{SYNTH_ARG_HOTPLUG}=="1", ENV{HOTPLUG}="1"
RULE
# When the optional 2D virtio-gpu device (1af4:1050) is present, have mutter ignore the Bochs display so GNOME
# uses virtio_gpu (with hardware cursor). Firmware (OVMF) and boot splash still use Bochs.
cat > /etc/udev/rules.d/72-superfast-vgpu.rules <<'RULE'
SUBSYSTEM=="drm", KERNEL=="card[0-9]*", DRIVERS=="bochs-drm", TEST=="/sys/bus/pci/devices/0000:00:04.0/virtio0", TAG+="mutter-device-ignore"
RULE
rm -f /etc/modprobe.d/superfast-display.conf
udevadm control --reload 2>/dev/null || :
if command -v mount.davfs >/dev/null; then
    # Tools before 2026-12-21 mounted the share at /mnt/superfast: stop and remove that mount and its bookmark.
    if [ -e /etc/systemd/system/mnt-superfast.mount ]; then
        systemctl stop mnt-superfast.mount 2>/dev/null || :
        rm -f /etc/systemd/system/mnt-superfast.mount
        rmdir /mnt/superfast 2>/dev/null || :
        systemctl daemon-reload 2>/dev/null || :
        # The old bookmark goes too, edited as the user (never root in a user's folder) and never through a link.
        bm="$(getent passwd "$user" | cut -d: -f6)/.config/gtk-3.0/bookmarks"
        if [ -f "$bm" ] && [ ! -L "$bm" ]; then
            runuser -u "$user" -- sed -i '\#^file:///mnt/superfast Mac$#d' "$bm" 2>/dev/null || :
        fi
    fi
    mkdir -p /mnt/Mac
    cat > /etc/systemd/system/mnt-Mac.mount <<UNIT
[Unit]
Description=Shared folder from the Mac
After=network-online.target
Wants=network-online.target

[Mount]
What=http://10.0.2.2/
Where=/mnt/Mac
Type=davfs
Options=_netdev,nosuid,nodev,noexec,uid=$uid,gid=$gid,file_mode=0600,dir_mode=0700
TimeoutSec=20
UNIT
    # Anonymous endpoint. Do not prompt on a system service's closed stdin.
    conf=/etc/davfs2/davfs2.conf
    if ! grep -Fxq '[/mnt/Mac]' "$conf"; then
        printf '\n[/mnt/Mac]\nask_auth 0\nuse_locks 0\n' >> "$conf"
    fi
    # Files written in the guest reach the Mac a second after they are closed, not davfs2's default 10 s.
    if ! sed -n '/^\[\/mnt\/Mac\]$/,/^\[/p' "$conf" | grep -Eq '^[[:space:]]*delay_upload([[:space:]]|$)'; then
        sed -i '/^\[\/mnt\/Mac\]$/a delay_upload 1' "$conf"
    fi
    # Changes made on the Mac are looked for after a second, not davfs2's default minute.
    if ! sed -n '/^\[\/mnt\/Mac\]$/,/^\[/p' "$conf" | grep -Eq '^[[:space:]]*dir_refresh([[:space:]]|$)'; then
        sed -i '/^\[\/mnt\/Mac\]$/a dir_refresh 1' "$conf"
    fi
    # davfs2's local recovery folder is not on the Mac: hidden, not a "lost+found" in the shared folder.
    if ! sed -n '/^\[\/mnt\/Mac\]$/,/^\[/p' "$conf" | grep -Eq '^[[:space:]]*backup_dir([[:space:]]|$)'; then
        sed -i '/^\[\/mnt\/Mac\]$/a backup_dir .lost+found' "$conf"
    fi
else
    if command -v dnf >/dev/null; then
        echo "davfs2 absent, skipping /mnt/Mac (GNOME falls back to gvfs; install with: sudo dnf install -y davfs2)" >&2
    else
        echo "davfs2 absent, skipping shared folder" >&2
    fi
fi
# GNOME Shell sends every key through ibus-daemon and loses keys when the reply is late, which in an emulated
# desktop drawn without a GPU it often is (Ubuntu 26.04: about half the keys right after login, 4% later; 1 in
# 208 at typing speed without it). Without IBus the shell delivers keys itself. KEEP_IBUS=1 keeps it, for CJK and other input methods.
# Undo: sudo dpkg-divert --rename --remove /usr/bin/ibus-daemon
# On RPM/Fedora (no dpkg-divert), mask GNOME's IBus systemd user unit instead.
# Undo (Fedora/RPM): sudo systemctl --global unmask org.freedesktop.IBus.session.GNOME.service
if [ "${KEEP_IBUS:-0}" != 1 ] && [ -e /usr/bin/ibus-daemon ]; then
    if command -v dpkg-divert >/dev/null; then
        if [ -z "$(dpkg-divert --list /usr/bin/ibus-daemon)" ]; then
            dpkg-divert --local --rename --divert /usr/bin/ibus-daemon.sfoff --add /usr/bin/ibus-daemon >/dev/null
            echo "IBus turned off (keys were lost through it); log out and back in. KEEP_IBUS=1 keeps it" >&2
        fi
    elif command -v systemctl >/dev/null && [ -e /usr/lib/systemd/user/org.freedesktop.IBus.session.GNOME.service ]; then
        if [ ! -L /etc/systemd/user/org.freedesktop.IBus.session.GNOME.service ]; then
            if systemctl --global mask org.freedesktop.IBus.session.GNOME.service; then
                echo "IBus turned off (keys were lost through it); log out and back in. KEEP_IBUS=1 keeps it" >&2
            else
                echo "IBus left on: failed to mask org.freedesktop.IBus.session.GNOME.service" >&2
            fi
        fi
    else
        echo "IBus left on: no dpkg-divert or GNOME IBus user unit here (typing may lose keys)" >&2
    fi
fi
if command -v restorecon >/dev/null; then
    restorecon -F /usr/local/libexec/sfagent /usr/local/libexec/sfresize /usr/local/libexec/sfresize-gnome \
        /etc/sfagent.conf /etc/systemd/system/sfagent.service /etc/modules-load.d/sfagent.conf \
        /etc/udev/rules.d/71-superfast-display.rules /etc/udev/rules.d/72-superfast-vgpu.rules 2>/dev/null || :
    [ -d /mnt/Mac ] && restorecon /mnt/Mac /etc/systemd/system/mnt-Mac.mount 2>/dev/null || :
    [ -L /etc/systemd/user/org.freedesktop.IBus.session.GNOME.service ] && \
        restorecon /etc/systemd/user/org.freedesktop.IBus.session.GNOME.service 2>/dev/null || :
fi
systemctl daemon-reload
systemctl enable sfagent.service
systemctl restart sfagent.service
