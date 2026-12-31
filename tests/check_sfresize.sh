#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Simulate one output and force both custom-mode fallbacks. Never use a real display.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export PATH="$tmp:$PATH" LOG="$tmp/log"
cat > "$tmp/xrandr" <<'MOCK'
#!/bin/sh
echo "$*" >> "$LOG"
case "$1" in
    --query) echo "Virtual-1 connected primary" ;;
    --addmode) touch "$LOG.mode" ;;
    --output) test -e "$LOG.mode" ;;
esac
MOCK
cat > "$tmp/cvt" <<'MOCK'
#!/bin/sh
echo 'Modeline "1000x700_60.00" 56.75 1000 1048 1152 1304 700 703 713 727 -hsync +vsync'
MOCK
cat > "$tmp/wlr-randr" <<'MOCK'
#!/bin/sh
echo "$*" >> "$LOG"
if [ "$#" = 0 ]; then echo 'Virtual-2 "Bochs"'; else test "$3" = --custom-mode; fi
MOCK
chmod +x "$tmp/xrandr" "$tmp/cvt" "$tmp/wlr-randr"
unset WAYLAND_DISPLAY
sh tools/linux/sfresize 1000 700
grep -qx -- '--newmode sf-1000x700 56.75 1000 1048 1152 1304 700 703 713 727 -hsync +vsync' "$LOG"
grep -qx -- '--addmode Virtual-1 sf-1000x700' "$LOG"
WAYLAND_DISPLAY=wayland-test sh tools/linux/sfresize 1600 900
grep -qx -- '--output Virtual-2 --custom-mode 1600x900@60Hz' "$LOG"
echo 'Linux resize helpers passed'
