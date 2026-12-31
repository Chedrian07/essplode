#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Summarize JIT wipes, sound dropouts, core stalls and -s JIT stats in a Superfast log.

Usage: python3 tools/perf/jitsum.py LOG [LOG2]
       python3 tools/perf/jitsum.py --all LOG

A log can hold several runs separated by lines starting with "== started"
(build/windows.log, an Essplode machine's log.txt, a test run's build/NAME.txt).
Without --all only the last run is summarized, or the whole file if it has no
"== started" line. With two logs the last run of each is printed side by side
with the percent change from the first log to the second.
"""

import argparse
import re
import sys
from collections import OrderedDict

WIPE_RE = re.compile(
    r"^jit: code cache full \((?P<reason>[^)]+)\), wiped: (?P<blocks>\d+) blocks, "
    r"(?P<links>\d+) links, (?P<maps>\d+) maps, (?P<mb>\d+(?:\.\d+)?) MB of code$"
)
# src/hda.c: "sound: %llu dropouts of 5 ms in the last second; core 0 was at most %llu ms late"
DROPOUT_RE = re.compile(
    r"^sound: (\d+) dropouts of 5 ms in the last second; core 0 was at most (\d+(?:\.\d+)?) ms late$"
)
# src/hda.c: "hda: stall at %.2f s: rip %llx cpl %d halted %d exit %llx irq %d interp %llu flushes?"
STALL_RE = re.compile(
    r"^hda: stall at (?P<at>\d+(?:\.\d+)?) s: rip (?P<rip>[0-9a-fA-F]+) "
    r"cpl -?\d+ halted -?\d+ exit [0-9a-fA-F]+ irq -?\d+ interp \d+ flushes\?$"
)
EXIT_RE = re.compile(r"^main: .*core \d+: \d+ exceptions\b")
PERIODIC_RE = re.compile(r"^jit: == core \d+ at \d+ s$")
NUM_RE = re.compile(r"\d+\.\d+|\d+")

# jit_stats() lines from src/jit.c (the -s exit statistics). Most counters are
# _Thread_local or per-CPU, so they are summed across cores ("s"); nblocks,
# code_used() KB, st_chunks and lk_st[] are shared by all cores, so the last
# value is kept ("l"). Numbers are summed in the same position.
STATS_RAW = [
    ("blocks", "jit: {0} blocks, {1} x86 instructions, {2} KB of ARM code, {3} ms translating, {4} flushes, {5} renumberings, {6} blocks lost to writes, {7} found stale", "lslsssss"),
    ("granule", "jit: granule kills: {0} blocks on the written page, {1} on other pages; {2} writes to granules with no code; {3} hot translations", "ssss"),
    ("vm_miss", "jit: vm_miss gave up: walk {0}, no block {1}, second page {2}, local full {3}", "ssss"),
    ("vm_invlpg", "jit: vm_invlpg gave up: kernel far links {0}, no ASID {1}", "ss"),
    ("find", "jit: find: {0} here, {1} from the store, {2} translated", "sss"),
    ("churn", "jit: translation churn: all wipes {0}, flushes {1}, dead re-translations {2}, same pa other va {3}", "ssss"),
    ("sh_lock", "jit: sh_lock: {0} calls, {1} ms waiting for the mutex; {2} code chunks reserved", "ssl"),
    ("ex_link", "jit: EX_LINK exits by reason: linked {0}, already linked {1}, kernel local {2}, branch too far {3}, dead {4}, no block {5}, flushed {6}", "lllllll"),
    ("links_vm", "jit: links made in the VM: near {0}, far {1}", "ss"),
    ("pf", "jit: guest #PF: delivered in the VM {0}, host fallback {1}", "ss"),
    ("exits", "jit: exits: link {0}, jump miss {1}, interpret {2}, irq {3}, fault {4}, stage 2 {5}, io {6}; MMIO in place {7}, all {8}; in the VM: pages mapped {9}, jumps found {10}, links made {11}, address space switches {12} ({13} records, {14} walks)", "sssssssssssssss"),
]

# Other "jit:" lines in src/jit.c that are diagnostics, not jit_stats() output.
GENERIC_EXCLUDE = (
    "jit: code cache full", "jit: flush took", "jit: interpreted:",
    "jit: == core", "jit: TBLOCK", "jit: X86", "jit: ARM", "jit: block ",
    "jit: odd ", "jit: exit ", "jit: links:", "jit: cross ",
    "jit: stale ", "jit: fault outside",
)
REASON_ORDER = ("blocks", "links", "maps", "code")


def _template_parts(template):
    regex = re.sub(r"\\\{(\d+)\\\}", r"(\\d+(?:\\.\\d+)?)", re.escape(template))
    return re.compile("^" + regex + "$"), re.split(r"\{\d+\}", template)


def _compile_stats():
    out = []
    for key, template, modes in STATS_RAW:
        regex, segments = _template_parts(template)
        if len(modes) != len(segments) - 1:
            raise ValueError(f"jitsum: bad modes for {key}")
        out.append((key, regex, segments, modes))
    return out


STATS = _compile_stats()


class Stat:
    def __init__(self, segments, modes, values, decimals):
        self.segments = segments
        self.modes = modes
        self.values = list(values)
        self.decimals = list(decimals)

    def add(self, values, decimals):
        for i, mode in enumerate(self.modes):
            self.values[i] = self.values[i] + values[i] if mode == "s" else values[i]
            self.decimals[i] = max(self.decimals[i], decimals[i])

    def render(self):
        out = self.segments[0]
        for seg, val, dec in zip(self.segments[1:], self.values, self.decimals):
            out += (f"{val:.{dec}f}" if dec else str(int(val))) + seg
        return out


class Summary:
    def __init__(self, label):
        self.label = label
        self.wipes = []  # (reason, blocks, links, maps, mb, raw line)
        self.dropouts = []  # (dropouts, worst late ms, raw line)
        self.stalls = []  # (at s, rip, raw line)
        self.stats = OrderedDict()

    def add_stat(self, key, segments, modes, values, decimals):
        stat = self.stats.get(key)
        if stat is None:
            self.stats[key] = Stat(segments, modes, values, decimals)
        else:
            stat.add(values, decimals)

    def wipe_counts(self):
        counts = {}
        for reason, *_ in self.wipes:
            counts[reason] = counts.get(reason, 0) + 1
        return counts


def ordered_reasons(counts):
    return [r for r in REASON_ORDER if r in counts] + sorted(r for r in counts if r not in REASON_ORDER)


def _numbers(tokens):
    values = [float(t) if "." in t else int(t) for t in tokens]
    decimals = [len(t.split(".")[1]) if "." in t else 0 for t in tokens]
    return values, decimals


def parse_run(label, lines):
    summ = Summary(label)
    has_exit = any(EXIT_RE.match(line.strip()) for line in lines)
    context = None  # None, "exit" (after a "main: ... core N:" line) or "periodic"
    for raw in lines:
        line = raw.strip()
        if EXIT_RE.match(line):
            context = "exit"
            continue
        if PERIODIC_RE.match(line):
            context = "periodic"
            continue
        m = WIPE_RE.match(line)
        if m:
            summ.wipes.append((m.group("reason"), int(m.group("blocks")), int(m.group("links")),
                               int(m.group("maps")), float(m.group("mb")), line))
            continue
        m = DROPOUT_RE.match(line)
        if m:
            summ.dropouts.append((int(m.group(1)), float(m.group(2)), line))
            continue
        m = STALL_RE.match(line)
        if m:
            summ.stalls.append((float(m.group("at")), m.group("rip"), line))
            continue
        if not line.startswith("jit: "):
            continue
        # Exit statistics only: in a run with "main:" exit lines, count stats
        # in an exit block, not the periodic "jit: == core ..." snapshots
        # (src/jit.c prints those every 20 s under JIT_HIST). Logs without a
        # "main:" line (e.g. check_jit) count every non-periodic block.
        if context == "periodic" or (has_exit and context != "exit"):
            continue
        for key, regex, segments, modes in STATS:
            m = regex.match(line)
            if m:
                values, decimals = _numbers(m.groups())
                summ.add_stat(key, segments, modes, values, decimals)
                break
        else:
            if line.startswith(GENERIC_EXCLUDE):
                continue
            tokens = NUM_RE.findall(line)
            if not tokens:
                continue
            segments = NUM_RE.split(line)
            values, decimals = _numbers(tokens)
            summ.add_stat(("generic", tuple(segments)), segments, "s" * len(tokens), values, decimals)
    return summ


def split_runs(lines):
    starts = [i for i, line in enumerate(lines) if line.startswith("== started")]
    if not starts:
        return [("whole file", lines)]
    runs = []
    for i, start in enumerate(starts):
        label = lines[start][len("== started"):].strip() or "(unnamed run)"
        end = starts[i + 1] if i + 1 < len(starts) else len(lines)
        runs.append((label, lines[start + 1:end]))
    return runs


def fmt_plain(value):
    return str(int(value)) if float(value).is_integer() else "%g" % value


def fmt_pct(old, new):
    if old is None or new is None:
        return "-"
    if old == 0:
        return "0.0%" if new == 0 else "new"
    text = f"{(new - old) / old * 100:+.1f}%"
    return "0.0%" if text in ("+0.0%", "-0.0%") else text


def print_summary(path, summ, index, total):
    print(f"log: {path}")
    print(f"run {index}/{total}: {summ.label}" if total > 1 else f"run: {summ.label}")
    counts = summ.wipe_counts()
    if summ.wipes:
        by = ", ".join(f"{r} {counts[r]}" for r in ordered_reasons(counts))
        print(f"code cache wipes: {len(summ.wipes)} ({by})")
        for i, wipe in enumerate(summ.wipes, 1):
            print(f"  {i}: {wipe[5]}")
    else:
        print("code cache wipes: 0")
    total_drop = sum(c for c, _, _ in summ.dropouts)
    worst_drop = max((late for _, late, _ in summ.dropouts), default=0)
    print(f"sound dropouts: {len(summ.dropouts)} lines, {total_drop} dropouts, worst {fmt_plain(worst_drop)} ms late")
    for _, _, raw in summ.dropouts:
        print(f"  {raw}")
    print(f"core stalls: {len(summ.stalls)}")
    for at, rip, _ in sorted(summ.stalls, key=lambda s: s[0], reverse=True)[:5]:
        print(f"  at {at:.2f} s rip {rip}")
    if summ.stats:
        print("jit exit stats:")
        print("  per-core counters summed across cores; shared counters are the last value")
        for stat in summ.stats.values():
            print(stat.render())
    else:
        print("jit exit stats: none")


def _fmt(value, kind):
    if value is None:
        return "-"
    if kind == "f1":
        return f"{value:.1f}"
    if kind == "plain":
        return fmt_plain(value)
    return str(int(value))


def print_compare(path_a, summ_a, path_b, summ_b):
    print(f"A: {path_a} ({summ_a.label})")
    print(f"B: {path_b} ({summ_b.label})")
    rows = [("code cache wipes", len(summ_a.wipes), len(summ_b.wipes), "int")]
    counts_a, counts_b = summ_a.wipe_counts(), summ_b.wipe_counts()
    for reason in ordered_reasons({**counts_a, **counts_b}):
        rows.append((f"wipes ({reason})", counts_a.get(reason, 0), counts_b.get(reason, 0), "int"))
    for i in range(max(len(summ_a.wipes), len(summ_b.wipes))):
        wa = summ_a.wipes[i] if i < len(summ_a.wipes) else None
        wb = summ_b.wipes[i] if i < len(summ_b.wipes) else None
        for j, name, kind in ((1, "blocks", "int"), (2, "links", "int"), (3, "maps", "int"), (4, "MB", "f1")):
            rows.append((f"wipe {i + 1} {name}", wa[j] if wa else None, wb[j] if wb else None, kind))
    rows.append(("sound dropout lines", len(summ_a.dropouts), len(summ_b.dropouts), "int"))
    rows.append(("sound dropouts", sum(c for c, _, _ in summ_a.dropouts), sum(c for c, _, _ in summ_b.dropouts), "int"))
    rows.append(("sound worst late (ms)", max((x[1] for x in summ_a.dropouts), default=0),
                 max((x[1] for x in summ_b.dropouts), default=0), "plain"))
    rows.append(("core stalls", len(summ_a.stalls), len(summ_b.stalls), "int"))

    cells = [(label, _fmt(a, kind), _fmt(b, kind), fmt_pct(a, b)) for label, a, b, kind in rows]
    width = max([len("metric")] + [len(c[0]) for c in cells])
    wa = max([1] + [len(c[1]) for c in cells])
    wb = max([1] + [len(c[2]) for c in cells])
    print(f"{'metric':<{width}} {'A':>{wa}} {'B':>{wb}} {'change':>8}")
    for label, a_text, b_text, pct in cells:
        print(f"{label:<{width}} {a_text:>{wa}} {b_text:>{wb}} {pct:>8}")

    print()
    keys = list(summ_a.stats) + [k for k in summ_b.stats if k not in summ_a.stats]
    if not keys:
        print("jit exit stats: none")
        return
    print("jit exit stats:")
    for key in keys:
        stat_a, stat_b = summ_a.stats.get(key), summ_b.stats.get(key)
        print(f"A: {stat_a.render() if stat_a else '-'}")
        print(f"B: {stat_b.render() if stat_b else '-'}")
        if stat_a and stat_b:
            print("change: " + ", ".join(fmt_pct(a, b) for a, b in zip(stat_a.values, stat_b.values)))
        else:
            print("change: -")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Summarize code cache wipes, sound dropouts, core stalls and -s JIT stats in a Superfast log."
    )
    parser.add_argument("--all", action="store_true", help="print every run in the log (single log only)")
    parser.add_argument("logs", nargs="+", metavar="LOG")
    args = parser.parse_args(argv)
    if len(args.logs) > 2:
        parser.error("at most two logs")
    if len(args.logs) == 2 and args.all:
        parser.error("--all takes a single log")

    picked = []
    for path in args.logs:
        try:
            with open(path, encoding="utf-8", errors="replace") as f:
                lines = f.read().splitlines()
        except OSError as e:
            print(f"jitsum: {e}", file=sys.stderr)
            return 1
        runs = [parse_run(label, chunk) for label, chunk in split_runs(lines)]
        picked.append((path, runs if args.all else runs[-1:]))

    if len(picked) == 2:
        print_compare(picked[0][0], picked[0][1][0], picked[1][0], picked[1][1][0])
    else:
        path, runs = picked[0]
        for i, summ in enumerate(runs, 1):
            if i > 1:
                print()
            print_summary(path, summ, i, len(runs))
    return 0


if __name__ == "__main__":
    sys.exit(main())
