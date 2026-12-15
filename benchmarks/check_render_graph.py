"""Report CPU benchmark repetition percentiles and flag sustained superlinear growth."""

import json
import math
import re
import statistics
import sys
from collections import defaultdict


def check(rows):
    samples = defaultdict(list)
    for row in rows:
        if row.get("error_occurred") or row.get("skipped"):
            raise ValueError(f"{row['name']} failed: {row.get('error_message', 'skipped')}")
        if row.get("run_type") == "aggregate":
            continue
        scale = {"s": 1e6, "ms": 1e3, "us": 1, "ns": 1e-3}[row["time_unit"]]
        samples[row["name"]].append(row["real_time"] * scale)

    scaling = defaultdict(dict)
    print("case,samples,median_us,p95_us,p99_us")
    for name, times in samples.items():
        times.sort()
        median = statistics.median(times)
        p95 = times[math.ceil(0.95 * len(times)) - 1]
        p99 = times[math.ceil(0.99 * len(times)) - 1]
        print(f"{name},{len(times)},{median:.3f},{p95:.3f},{p99:.3f}")
        match = re.fullmatch(r"BM_RenderGraph(\w+)/(2500|5000|10000)/real_time", name)
        if match and len(times) >= 3:
            scaling[match[1]][int(match[2])] = median

    failures = []
    for case in ("FanOut", "DeepChain", "Dead", "Lookahead", "MixedReaders", "Build"):
        series = scaling[case]
        if len(series) != 3:
            failures.append(f"{case} needs at least 3 raw repetitions per size")
        elif series[10000] > 3 * series[5000] and series[5000] > 3 * series[2500]:
            failures.append(f"{case} grew by over 3x on two successive doublings")
    if failures:
        sys.exit("\n".join(failures))


if __name__ == "__main__":
    with open(sys.argv[1], encoding="utf-8") as file:
        check(json.load(file)["benchmarks"])
