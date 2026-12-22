#!/usr/bin/env python3
"""Run every benchmark 3 times, report best time. Usage: ./run.py [vela]"""
import glob, subprocess, sys, time
vela = sys.argv[1] if len(sys.argv) > 1 else "../vela"
for f in sorted(glob.glob("bench_*.vel")):
    best, out = None, ""
    for _ in range(3):
        t0 = time.perf_counter()
        r = subprocess.run([vela, f], capture_output=True, text=True)
        dt = time.perf_counter() - t0
        if r.returncode != 0:
            print(f"{f} FAILED\n{r.stderr}"); sys.exit(1)
        out = r.stdout.strip()
        best = dt if best is None else min(best, dt)
    print(f"{f:<20} {best:6.3f} s   {out}")
