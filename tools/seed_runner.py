#!/usr/bin/env python3
"""Parallel multi-process deterministic Seed runner for causim targets.

Supports all three execution backends:
  1. Standalone causim binaries (--seed N --fuzz K)
  2. Zephyr native_sim ELF binaries (--native-sim -> --causim-seed=N, 1 seed/process)
  3. QEMU Co-Sim wrappers or custom commands (--cmd-template "{bin} --seed {seed}")
"""

import argparse
import os
import shlex
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor, as_completed

try:
    from tools.sanitizer_parse import detect_crash, enrich_crash_report, sanitizer_env
except ImportError:
    from sanitizer_parse import detect_crash, enrich_crash_report, sanitizer_env


def build_cmd(
    binary: str,
    mode: str | None,
    start_seed: int,
    count: int,
    native_sim: bool,
    cmd_template: str | None,
    trace_path: str | None = None,
    report_path: str | None = None,
) -> list[str]:
    if cmd_template:
        rendered = cmd_template.format(
            bin=binary,
            mode=mode or "",
            seed=start_seed,
            count=count,
            trace=trace_path or "",
            report=report_path or "",
        )
        return shlex.split(rendered)

    if native_sim:
        cmd = [binary, f"--causim-seed={start_seed}"]
        if trace_path:
            cmd.append(f"--causim-trace={trace_path}")
        if report_path:
            cmd.append(f"--causim-report={report_path}")
        return cmd

    cmd = [binary]
    if mode:
        cmd.extend(["--mode", mode])
    cmd.extend(["--seed", str(start_seed), "--fuzz", str(count)])
    if trace_path:
        cmd.extend(["--trace", trace_path])
    if report_path:
        cmd.extend(["--report", report_path])
    return cmd


def run_batch(
    binary: str,
    mode: str | None,
    start_seed: int,
    count: int,
    native_sim: bool,
    cmd_template: str | None,
) -> tuple[int, str]:
    cmd = build_cmd(binary, mode, start_seed, count, native_sim, cmd_template)
    proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
    return proc.returncode, proc.stdout + proc.stderr


def main() -> int:
    parser = argparse.ArgumentParser(description="Parallel Seed Fuzzer for causim")
    parser.add_argument("--bin", default="./build/ring_bug_zoo", help="Path to target binary")
    parser.add_argument("--mode", default="", help="Optional --mode argument passed to target")
    parser.add_argument("--seeds", type=int, default=1000, help="Total number of seeds to run")
    parser.add_argument("--start-seed", type=int, default=1, help="Starting seed")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Worker processes")
    parser.add_argument("--batch", type=int, default=50, help="Seeds per worker batch")
    parser.add_argument(
        "--isolate",
        action="store_true",
        help="Run 1 seed per fresh process (isolates static globals in firmware binaries)",
    )
    parser.add_argument(
        "--native-sim",
        action="store_true",
        help="Invoke a Zephyr native_sim binary using --causim-seed=<N> (implies --isolate)",
    )
    parser.add_argument(
        "--cmd-template",
        default="",
        help="Custom command template with {bin}, {seed}, {count}, {mode}, {trace}, {report}",
    )
    parser.add_argument(
        "--trace-on-fail",
        default="",
        help="Re-run the first failing seed and write a Perfetto JSON trace to this path",
    )
    parser.add_argument(
        "--report-on-fail",
        default="",
        help="Re-run the first failing seed and write a structured JSON failure report to this path",
    )
    args = parser.parse_args()

    isolate = args.isolate or args.native_sim or bool(args.cmd_template)
    batch_size = 1 if isolate else max(1, args.batch)
    mode = args.mode if args.mode else None
    cmd_template = args.cmd_template if args.cmd_template else None

    t0 = time.monotonic()
    batches = []
    cur = args.start_seed
    rem = args.seeds
    while rem > 0:
        n = min(rem, batch_size)
        batches.append((cur, n))
        cur += n
        rem -= n

    failures = []
    completed_seeds = 0

    with ProcessPoolExecutor(max_workers=args.jobs) as pool:
        futs = {
            pool.submit(run_batch, args.bin, mode, s, n, args.native_sim, cmd_template): (s, n)
            for s, n in batches
        }
        for fut in as_completed(futs):
            rc, out = fut.result()
            s, n = futs[fut]
            completed_seeds += n
            if rc != 0:
                failures.append((s, n, rc, out.strip()))

    elapsed = time.monotonic() - t0
    rate = completed_seeds / elapsed if elapsed > 0 else 0.0
    iso_tag = " isolated=on" if isolate else ""
    mode_tag = f" mode={mode}" if mode else ""
    print(
        f"[causim seed_runner]{mode_tag}{iso_tag} seeds={completed_seeds} "
        f"elapsed={elapsed:.3f}s throughput={rate:.1f} sims/sec "
        f"failed_batches={len(failures)}"
    )
    if failures:
        failures.sort(key=lambda item: item[0])
        first_seed, first_count, first_rc, first_out = failures[0]
        first_crash = detect_crash(first_rc, first_out)
        print(f"\nFirst failure (batch start seed={first_seed}, rc={first_rc}):")
        if first_crash:
            print(f"[causim seed_runner] Detected crash: {first_crash.summary}")
        print(first_out)
        if args.trace_on_fail or args.report_on_fail:
            repro_seed = first_seed
            repro_proc = None
            repro_out = ""
            # In batched standalone mode, locate the exact failing seed within the batch
            for cand_seed in range(first_seed, first_seed + max(1, first_count)):
                repro_cmd = build_cmd(
                    args.bin,
                    mode,
                    cand_seed,
                    1,
                    args.native_sim,
                    cmd_template,
                    args.trace_on_fail or None,
                    args.report_on_fail or None,
                )
                repro_proc = subprocess.run(
                    repro_cmd, capture_output=True, text=True, env=sanitizer_env()
                )
                repro_out = repro_proc.stdout + repro_proc.stderr
                repro_seed = cand_seed
                if repro_proc.returncode != 0:
                    break
            assert repro_proc is not None
            if args.report_on_fail:
                crash = enrich_crash_report(
                    args.report_on_fail, repro_seed, repro_proc.returncode, repro_out
                )
                if crash:
                    print(
                        f"[causim seed_runner] Enriched crash report "
                        f"(seed={repro_seed}, {crash.match_token})"
                    )
            if args.trace_on_fail:
                print(f"[causim seed_runner] Repro trace saved to {args.trace_on_fail}")
            if args.report_on_fail:
                print(f"[causim seed_runner] Failure report saved to {args.report_on_fail}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
