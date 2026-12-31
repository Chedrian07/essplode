#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Summarize the last session in a Superfast windows.log."""

import re
import sys


DROPOUT_RE = re.compile(
    r"(\d+)\s+dropouts\b.*?\bat most\s+(\d+(?:\.\d+)?)\s*ms\s+late"
)
HOLES_RE = re.compile(r"(\d+)\s+holes in what Windows sent\b")
LATE_RE = re.compile(r"the Mac asked for more after\s+(\d+(?:\.\d+)?)\s*ms")
STALL_RE = re.compile(
    r"core\s+(\d+)\s+stalled\s+(\d+(?:\.\d+)?)\s*ms\s*"
    r"\(exit\s+([^\s)]+)\s+rip\s+([^\s)]+)\)"
)
MADE_RE = re.compile(r"\bmade\s+(\d+(?:\.\d+)?)\b")
SHOWED_RE = re.compile(r"\bshowed\s+(\d+(?:\.\d+)?)\b")
WAIT_RE = re.compile(r"longest wait\b[^0-9]*(\d+(?:\.\d+)?)\s*ms")
RUNTIME_RE = re.compile(
    r"(?<![\w.])(\d+(?:\.\d+)?)\s*s,\s*core\s+0:\s*\d+\s+exceptions\b"
)


def fmt_avg(value):
    text = f"{value:.1f}"
    if text.endswith(".0"):
        text = text[:-2]
    return text


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "build/windows.log"
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError as e:
        print(f"logsum: {e}", file=sys.stderr)
        return 1

    start = None
    for i, line in enumerate(lines):
        if line.startswith("== started"):
            start = i

    if start is None:
        session_lines = lines
        session_label = "whole file"
    else:
        session_lines = lines[start + 1:]
        session_label = lines[start][len("== started"):].strip()

    dropout_lines = []
    holes_seconds = 0
    holes_total = 0
    late_times = []
    stalls = []
    screens = []
    runtime = None

    for line in session_lines:
        m = DROPOUT_RE.search(line)
        if m:
            dropout_lines.append((int(m.group(1)), m.group(2), float(m.group(2))))
            continue

        m = HOLES_RE.search(line)
        if m:
            holes_seconds += 1
            holes_total += int(m.group(1))
            continue

        m = LATE_RE.search(line)
        if m:
            late_times.append((m.group(1), float(m.group(1))))
            continue

        m = STALL_RE.search(line)
        if m:
            stalls.append(
                (int(m.group(1)), m.group(2), float(m.group(2)), m.group(4))
            )
            continue

        if line.startswith("screen:"):
            made = MADE_RE.search(line)
            showed = SHOWED_RE.search(line)
            wait = WAIT_RE.search(line)
            if made and showed and wait:
                screens.append(
                    (
                        float(made.group(1)),
                        float(showed.group(1)),
                        wait.group(1),
                        float(wait.group(1)),
                    )
                )
            continue

        m = RUNTIME_RE.search(line)
        if m:
            runtime = m.group(1)

    print(f"session: {session_label}")

    kept_dropouts = []
    ignored = 0
    for idx, (count, worst_text, worst_val) in enumerate(dropout_lines, 1):
        if count == 8 and idx <= 3:
            ignored += 1
        else:
            kept_dropouts.append((worst_text, worst_val))

    if kept_dropouts:
        worst_dropout = max(kept_dropouts, key=lambda x: x[1])[0]
    else:
        worst_dropout = "0"
    line = (
        f"sound dropouts: {len(kept_dropouts)} seconds with dropouts, "
        f"worst {worst_dropout} ms late"
    )
    if ignored:
        line += f" ({ignored} start-up lines ignored)"
    print(line)

    print(
        f"sound holes from Windows: {holes_seconds} seconds, "
        f"total {holes_total} holes"
    )

    if late_times:
        worst_late = max(late_times, key=lambda x: x[1])[0]
    else:
        worst_late = "0"
    print(f"Mac asked late: {len(late_times)} times, worst {worst_late} ms")

    if stalls:
        worst_stall = max(stalls, key=lambda x: x[2])[1]
    else:
        worst_stall = "0"
    print(f"stalls: {len(stalls)}, worst {worst_stall} ms")
    for core, ms_text, ms_val, rip in sorted(
        stalls, key=lambda x: x[2], reverse=True
    )[:5]:
        print(f"  {ms_text} ms core {core} rip {rip}")

    if screens:
        avg_made = sum(x[0] for x in screens) / len(screens)
        avg_showed = sum(x[1] for x in screens) / len(screens)
        max_wait = max(screens, key=lambda x: x[3])[2]
        print(
            f"screen: Windows made {fmt_avg(avg_made)} frames/s on average, "
            f"the window showed {fmt_avg(avg_showed)}, longest wait "
            f"{max_wait} ms ({len(screens)} samples)"
        )
    else:
        print("screen: no samples")

    if runtime is not None:
        print(f"run time: {runtime} s")
    else:
        print("run time: unknown (no clean exit line)")

    return 0


if __name__ == "__main__":
    sys.exit(main())
