# Speed over time

`sh tools/perf/bench.sh` adds a line to `history.csv` for each benchmark: when it ran, on which commit, its name, and the median
time in seconds. A Mac that is busy with something else gives slower times, so compare builds run in turns.
