#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Robust noise estimates and paired comparisons for PK-11 timing runs.

import argparse
import json
import math
from pathlib import Path
from statistics import median


def p95(values):
    return sorted(values)[math.ceil(len(values) * 0.95) - 1]


def read_runs(folder, case, label):
    # A second run of the same executable may be stored under e.g. control/R.
    path = Path(folder) / label
    prefix = case + "-"
    suffix = path.name + ".dat"
    runs = {}
    for f in path.parent.glob(prefix + "*" + suffix):
        index = f.name[len(prefix):-len(suffix)]
        if not index.isdigit() or int(index) in runs:
            raise ValueError(f"Ambiguous run number in {f}")
        ns = [int(s) for s in f.read_text(encoding="ascii").splitlines()]
        if len(ns) != 1000 or min(ns) <= 0:
            raise ValueError(f"Expected 1000 positive frame times in {f}")
        runs[int(index)] = (sum(ns), p95(ns))
    if not runs or sorted(runs) != list(range(len(runs))):
        raise ValueError(f"Missing runs for {case} {label} in {folder}")
    return [runs[j] for j in range(len(runs))]


def paired_changes(case, folder, reference, candidate, minimum):
    a = read_runs(folder, case, reference)
    b = read_runs(folder, case, candidate)
    if len(a) != len(b) or len(a) < minimum:
        raise ValueError(f"{case} requires at least {minimum} complete pairs, got {len(a)}/{len(b)}")
    return {key: [100 * (y[i] / x[i] - 1) for x, y in zip(a, b)]
            for i, key in enumerate(("total", "frame_p95"))}


def noise(changes):
    """Signed A/A changes in percent. Flags are diagnostic, never exclusions."""
    center = median(changes)
    distances = [abs(x - center) for x in changes]
    mad = median(distances)
    radius = 3 * 1.4826 * mad
    return dict(center=center, mad=mad, threshold=abs(center) + radius if mad else None,
                raw_p95=p95(list(map(abs, changes))),
                flagged=[i for i, x in enumerate(distances) if x > radius],
                changes=changes)


def compare(changes, threshold):
    # Even and odd blocks have opposite run orders. Ties are not wins.
    change = median(changes)
    orders = [median(changes[i::2]) for i in (0, 1)]
    wins = sum(x < 0 for x in changes)
    losses = sum(x > 0 for x in changes)
    faster = (threshold is not None and change < -threshold
              and wins * 5 >= len(changes) * 4 and max(orders) < 0)
    slower = (threshold is not None and change > threshold
              and losses * 5 >= len(changes) * 4 and min(orders) > 0)
    return dict(median=change, wins=wins, losses=losses, orders=orders,
                faster=faster, slower=slower, changes=changes)


def evaluate(case, controls, comparisons):
    calibration = []
    for spec in controls:
        series = paired_changes(case, *spec, minimum=10)
        calibration.append(dict(source=spec, **{k: noise(v) for k, v in series.items()}))
    thresholds = {}
    for metric in ("total", "frame_p95"):
        limits = [c[metric]["threshold"] for c in calibration]
        thresholds[metric] = None if None in limits else max(limits)
    results = []
    for spec in comparisons:
        series = paired_changes(case, *spec, minimum=5)
        result = {k: compare(v, thresholds[k]) for k, v in series.items()}
        results.append(dict(source=spec, **result))
    return dict(case=case, controls=calibration, thresholds=thresholds, comparisons=results)


def main():
    parser = argparse.ArgumentParser(description="Compare alternating pairs of 1000-frame timing runs.")
    parser.add_argument("case", help="build and workload, e.g. R-app")
    args = dict(action="append", nargs=3, metavar=("DIR", "REF", "RUN"))
    parser.add_argument("--control", required=True, **args, help="A/A calibration, at least 10 pairs")
    parser.add_argument("--compare", default=[], **args, help="A/B trial, at least 5 pairs")
    options = parser.parse_args()
    try:
        report = evaluate(options.case, options.control, options.compare)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
