#!/usr/bin/env python3
# Copyright (C) 2024 T. Zachary Laine
#
# Distributed under the Boost Software License, Version 1.0. (See
# accompanying file LICENSE_1_0.txt or copy at
# http://www.boost.org/LICENSE_1_0.txt)

# Compares the output of several runs of json_benchmark.
#
# Usage: compare.py <baseline-label> <new-label> <results.csv>...
#
# For each file and kind of input, the best (minimum) time of all the runs
# with each label is used.  Writes a Markdown table to stdout.  Fails if the
# two labels did not produce the same parse results.

import csv
import math
import sys


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__ or 'Usage: compare.py <baseline-label> <new-label> <results.csv>...')
    baseline, new = sys.argv[1], sys.argv[2]

    best = {}    # (file, input) -> {label: min_ms}
    hashes = {}  # (file, input) -> {label: set of hashes}
    for filename in sys.argv[3:]:
        with open(filename, newline='') as f:
            for row in csv.reader(f):
                if not row or row[0] == 'label':
                    continue
                label, file, _, input_kind, _, min_ms, _, _, hash_ = row
                key = (file, input_kind)
                times = best.setdefault(key, {})
                times[label] = min(times.get(label, math.inf), float(min_ms))
                hashes.setdefault(key, {}).setdefault(label, set()).add(hash_)

    print('| file | input | %s (ms) | %s (ms) | speedup |' % (baseline, new))
    print('|---|---|---:|---:|---:|')
    ok = True
    speedups = []
    for key in best:
        times = best[key]
        if baseline not in times or new not in times:
            continue
        speedup = times[baseline] / times[new]
        speedups.append(speedup)
        print('| %s | %s | %.1f | %.1f | %.2fx |' %
              (key[0], key[1], times[baseline], times[new], speedup))
        if hashes[key][baseline] != hashes[key][new] or len(hashes[key][new]) != 1:
            ok = False
            print('| | **parse results differ!** | | | |')
    if speedups:
        geomean = math.exp(sum(math.log(x) for x in speedups) / len(speedups))
        print('| geometric mean | | | | %.2fx |' % geomean)
    if not ok:
        sys.exit(1)


if __name__ == '__main__':
    main()
