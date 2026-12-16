#!/usr/bin/env python3
"""Parallel multi-process deterministic Seed runner for detbus targets."""

import argparse
import os
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor, as_completed


def run_batch(binary: str, mode: str, start_seed: int, count: int) -> tuple[int, str]:
    cmd = [binary, "--mode", mode, "--seed", str(start_seed), "--fuzz", str(count)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def main() -> int:
    parser = argparse.ArgumentParser(description="Parallel Seed Fuzzer for detbus")
    parser.add_argument("--bin", default="./build/ring_bug_zoo", help="Path to target binary")
    parser.add_argument("--mode", default="clean", help="Target mode")
    parser.add_argument("--seeds", type=int, default=1000, help="Total number of seeds to run")
    parser.add_argument("--start-seed", type=int, default=1, help="Starting seed")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Worker processes")
    parser.add_argument("--batch", type=int, default=50, help="Seeds per worker batch")
    args = parser.parse_args()

    t0 = time.monotonic()
    batches = []
    cur = args.start_seed
    rem = args.seeds
    while rem > 0:
        n = min(rem, args.batch)
        batches.append((cur, n))
        cur += n
        rem -= n

    failures = []
    completed_seeds = 0

    with ProcessPoolExecutor(max_workers=args.jobs) as pool:
        futs = {
            pool.submit(run_batch, args.bin, args.mode, s, n): (s, n)
            for s, n in batches
        }
        for fut in as_completed(futs):
            rc, out = fut.result()
            s, n = futs[fut]
            completed_seeds += n
            if rc != 0:
                failures.append((s, out.strip()))

    elapsed = time.monotonic() - t0
    rate = completed_seeds / elapsed if elapsed > 0 else 0.0
    print(
        f"[detbus seed_runner] mode={args.mode} seeds={completed_seeds} "
        f"elapsed={elapsed:.3f}s throughput={rate:.1f} sims/sec "
        f"failed_batches={len(failures)}"
    )
    if failures:
        print("\nFirst failure:")
        print(failures[0][1])
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
