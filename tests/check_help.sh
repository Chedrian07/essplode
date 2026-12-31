#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Every command in control_loop's dispatcher must appear in its help text and in
# docs/CONTROL.md, and vice versa. Docs and help must also agree on the full
# command signature (command + arguments): a docs entry is a "### `signature`"
# heading, and ctl_help pads each entry's signature into the first 20 columns
# with the description after it. Every docs entry must also have Arguments,
# Output and Example bullets, the example sending to build/ctl.
cd "$(dirname "$0")/.." || exit 1

cmds=$(grep -o 'strcmp(l, "[^"]*")' src/control.c | cut -d'"' -f2 | sort -u)
help=$(sed -n '/ctl_help\[\] = {/,/^};/p' src/control.c | sed -n 's/^[[:space:]]*"\([^ "]*\)[[:space:]].*/\1/p')
fail=0
[ -n "$cmds" ] || { echo "check_help: no commands found in the dispatcher"; fail=1; }
[ -n "$help" ] || { echo "check_help: no commands found in the help text"; fail=1; }
for c in $cmds; do
    printf '%s\n' "$help" | grep -qx "$c" || { echo "check_help: $c is in the dispatcher but not in the help text"; fail=1; }
done
for c in $help; do
    printf '%s\n' "$cmds" | grep -qx "$c" || { echo "check_help: $c is in the help text but not in the dispatcher"; fail=1; }
done

docs=$(sed -n 's/^### `\([^`]*\)`.*/\1/p' docs/CONTROL.md)
help_sigs=$(sed -n '/ctl_help\[\] = {/,/^};/p' src/control.c | sed -n 's/^[[:space:]]*"\([^"]*\)".*/\1/p' | cut -c1-20 | sed 's/[[:space:]]*$//')
[ -n "$docs" ] || { echo "check_help: no command entries found in docs/CONTROL.md"; fail=1; }
[ -n "$help_sigs" ] || { echo "check_help: no command signatures found in the help text"; fail=1; }
dup=$(printf '%s\n' "$docs" | sort | uniq -d)
[ -z "$dup" ] || { echo "check_help: duplicate entries in docs/CONTROL.md: $dup"; fail=1; }
dup=$(printf '%s\n' "$help_sigs" | sort | uniq -d)
[ -z "$dup" ] || { echo "check_help: duplicate entries in the help text: $dup"; fail=1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/check_help.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
printf '%s\n' "$docs" > "$tmp/docs"
printf '%s\n' "$help_sigs" > "$tmp/help"
while IFS= read -r s; do
    grep -Fqx "$s" "$tmp/help" || { echo "check_help: $s is in docs/CONTROL.md but not in the help text"; fail=1; }
done < "$tmp/docs"
while IFS= read -r s; do
    grep -Fqx "$s" "$tmp/docs" || { echo "check_help: $s is in the help text but not in docs/CONTROL.md"; fail=1; }
done < "$tmp/help"

doc_errors=$(awk '
    function bad(msg) { print "check_help: docs entry `" cur "` " msg }
    function finish() { if (cur != "" && (!arg || !out || !ex)) bad("must have Arguments, Output and Example bullets") }
    /^### `/ {
        finish()
        cur = substr($0, 6, index(substr($0, 6), sprintf("%c", 96)) - 1); arg = out = ex = 0; next
    }
    /^## / { finish(); cur = "" }
    cur != "" && /^- \*\*Arguments:\*\*/ { arg = 1; next }
    cur != "" && /^- \*\*Output:\*\*/ { out = 1; next }
    cur != "" && /^- \*\*Example:\*\*/ {
        ex = 1
        if (index($0, "build/ctl") == 0) bad("example must send to build/ctl")
        next
    }
    END { finish() }
' docs/CONTROL.md)
if [ -n "$doc_errors" ]; then
    printf '%s\n' "$doc_errors"
    fail=1
fi
exit $fail
