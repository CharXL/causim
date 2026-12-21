#!/usr/bin/env python3
"""Parallel multi-process deterministic Seed runner for causim targets.

Supports all three execution backends:
  1. Standalone causim binaries (--seed N --fuzz K)
  2. Zephyr native_sim ELF binaries (--native-sim -> --causim-seed=N, 1 seed/process)
  3. QEMU Co-Sim wrappers or custom commands (--cmd-template "{bin} --seed {seed}")

Also supports declarative scenario/fault JSON profiles (--profile) and multi-bug
failure deduplication/bucketing (--continue-on-fail --triage-dir <dir>).
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path
from typing import Any

try:
    from tools.sanitizer_parse import (
        classify_failure,
        detect_crash,
        enrich_crash_report,
        sanitizer_env,
    )
except ImportError:
    from sanitizer_parse import (
        classify_failure,
        detect_crash,
        enrich_crash_report,
        sanitizer_env,
    )


def build_cmd(
    binary: str,
    mode: str | None,
    start_seed: int,
    count: int,
    native_sim: bool,
    cmd_template: str | None,
    trace_path: str | None = None,
    report_path: str | None = None,
    profile_path: str | None = None,
) -> list[str]:
    if cmd_template:
        rendered = cmd_template.format(
            bin=binary,
            mode=mode or "",
            seed=start_seed,
            count=count,
            trace=trace_path or "",
            report=report_path or "",
            profile=profile_path or "",
        )
        return shlex.split(rendered)

    if native_sim:
        cmd = [binary, f"--causim-seed={start_seed}"]
        if profile_path:
            cmd.append(f"--causim-config={profile_path}")
        if trace_path:
            cmd.append(f"--causim-trace={trace_path}")
        if report_path:
            cmd.append(f"--causim-report={report_path}")
        return cmd

    cmd = [binary]
    if mode:
        cmd.extend(["--mode", mode])
    cmd.extend(["--seed", str(start_seed), "--fuzz", str(count)])
    if profile_path:
        cmd.extend(["--causim-config", profile_path])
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
    profile_path: str | None = None,
) -> tuple[int, str]:
    cmd = build_cmd(
        binary,
        mode,
        start_seed,
        count,
        native_sim,
        cmd_template,
        profile_path=profile_path,
    )
    proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
    return proc.returncode, proc.stdout + proc.stderr


def _repro_single_seed(
    binary: str,
    mode: str | None,
    seed: int,
    native_sim: bool,
    cmd_template: str | None,
    profile_path: str | None,
    report_path: str | None,
    trace_path: str | None,
) -> tuple[int, str, dict[str, Any] | None]:
    cmd = build_cmd(
        binary,
        mode,
        seed,
        1,
        native_sim,
        cmd_template,
        trace_path=trace_path,
        report_path=report_path,
        profile_path=profile_path,
    )
    proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
    out = proc.stdout + proc.stderr
    rep_doc: dict[str, Any] | None = None
    if report_path and proc.returncode != 0:
        enrich_crash_report(report_path, seed, proc.returncode, out)
        rp = Path(report_path)
        if rp.is_file() and rp.stat().st_size > 0:
            try:
                rep_doc = json.loads(rp.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                rep_doc = None
    return proc.returncode, out, rep_doc


def _collect_triage_buckets(
    args: argparse.Namespace,
    mode: str | None,
    cmd_template: str | None,
    profile_path: str | None,
    failures: list[tuple[int, int, int, str]],
    completed_seeds: int,
) -> dict[str, Any]:
    triage_dir = Path(args.triage_dir).resolve() if args.triage_dir else None
    if triage_dir is not None:
        triage_dir.mkdir(parents=True, exist_ok=True)
        for stale in triage_dir.glob("bucket_*"):
            if stale.is_file():
                stale.unlink()

    max_failures = args.max_failures if args.max_failures > 0 else 0
    buckets_by_id: dict[str, dict[str, Any]] = {}
    ordered_buckets: list[dict[str, Any]] = []
    total_failing_seeds = 0
    stop_early = False

    with tempfile.TemporaryDirectory(prefix="causim_triage_") as tmp_dir:
        tmp_root = Path(tmp_dir)

        for start_seed, count, batch_rc, batch_out in failures:
            if stop_early:
                break

            if count <= 1:
                candidates = [(start_seed, batch_rc, batch_out)]
            else:
                candidates = []
                for cand_seed in range(start_seed, start_seed + count):
                    rc, out, _ = _repro_single_seed(
                        args.bin, mode, cand_seed, args.native_sim, cmd_template,
                        profile_path, None, None
                    )
                    if rc != 0:
                        candidates.append((cand_seed, rc, out))
                        if max_failures > 0 and (total_failing_seeds + len(candidates)) >= max_failures:
                            break

            for seed, rc, out in candidates:
                total_failing_seeds += 1
                prelim_sig = classify_failure(rc, out, None)

                # If this looks like a new bucket (or stdout lacked a structured reason),
                # run a single repro with --report (+ optional --trace) for authoritative classification.
                if prelim_sig.bucket_id not in buckets_by_id or prelim_sig.reason.startswith("exit_code="):
                    tmp_rep = str(tmp_root / f"seed_{seed}.json")
                    tmp_tr = str(tmp_root / f"seed_{seed}_trace.json") if args.trace_on_fail else None
                    rep_rc, rep_out, rep_doc = _repro_single_seed(
                        args.bin,
                        mode,
                        seed,
                        args.native_sim,
                        cmd_template,
                        profile_path,
                        tmp_rep,
                        tmp_tr,
                    )
                    sig = classify_failure(rep_rc if rep_rc != 0 else rc, rep_out or out, rep_doc)
                    bucket = buckets_by_id.get(sig.bucket_id)
                    if bucket is None:
                        b_idx = len(ordered_buckets) + 1
                        saved_rep = ""
                        saved_tr = ""
                        if triage_dir is not None:
                            if Path(tmp_rep).is_file() and Path(tmp_rep).stat().st_size > 0:
                                dst_rep = triage_dir / f"bucket_{b_idx:02d}.json"
                                shutil.copyfile(tmp_rep, dst_rep)
                                saved_rep = str(dst_rep)
                            if tmp_tr and Path(tmp_tr).is_file() and Path(tmp_tr).stat().st_size > 0:
                                dst_tr = triage_dir / f"bucket_{b_idx:02d}_trace.json"
                                shutil.copyfile(tmp_tr, dst_tr)
                                saved_tr = str(dst_tr)
                        bucket = {
                            "index": b_idx,
                            "bucket_id": sig.bucket_id,
                            "status": sig.status,
                            "is_crash": sig.is_crash,
                            "match_token": sig.match_token,
                            "sample_reason": sig.reason,
                            "representative_seed": seed,
                            "count": 1,
                            "seeds": [seed],
                            "report": saved_rep,
                            "trace": saved_tr,
                        }
                        buckets_by_id[sig.bucket_id] = bucket
                        ordered_buckets.append(bucket)
                    else:
                        bucket["count"] += 1
                        if len(bucket["seeds"]) < 64:
                            bucket["seeds"].append(seed)
                else:
                    bucket = buckets_by_id[prelim_sig.bucket_id]
                    bucket["count"] += 1
                    if len(bucket["seeds"]) < 64:
                        bucket["seeds"].append(seed)

                if max_failures > 0 and total_failing_seeds >= max_failures:
                    stop_early = True
                    break

    triage_doc = {
        "schema": "causim.triage.v1",
        "total_seeds": completed_seeds,
        "total_failures": total_failing_seeds,
        "unique_buckets": len(ordered_buckets),
        "buckets": ordered_buckets,
    }

    if triage_dir is not None:
        (triage_dir / "triage.json").write_text(
            json.dumps(triage_doc, indent=2) + "\n", encoding="utf-8"
        )

    # Keep compatibility with single-failure consumers (--report-on-fail / --trace-on-fail)
    if ordered_buckets:
        first_b = ordered_buckets[0]
        if args.report_on_fail and first_b.get("report") and Path(first_b["report"]).is_file():
            Path(args.report_on_fail).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(first_b["report"], args.report_on_fail)
        if args.trace_on_fail and first_b.get("trace") and Path(first_b["trace"]).is_file():
            Path(args.trace_on_fail).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(first_b["trace"], args.trace_on_fail)

    return triage_doc


def main() -> int:
    parser = argparse.ArgumentParser(description="Parallel Seed Fuzzer for causim")
    parser.add_argument("--bin", default="./build/ring_bug_zoo", help="Path to target binary")
    parser.add_argument("--mode", default="", help="Optional --mode argument passed to target")
    parser.add_argument("--profile", default="", help="Optional declarative JSON profile (--causim-config)")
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
        help="Custom command template with {bin}, {seed}, {count}, {mode}, {trace}, {report}, {profile}",
    )
    parser.add_argument(
        "--trace-on-fail",
        default="",
        help="Re-run the first failing seed (or each unique bucket) and write a Perfetto JSON trace",
    )
    parser.add_argument(
        "--report-on-fail",
        default="",
        help="Re-run the first failing seed and write a structured JSON failure report to this path",
    )
    parser.add_argument(
        "--continue-on-fail",
        action="store_true",
        help="Classify and deduplicate all failing seeds across the sweep into unique bug buckets",
    )
    parser.add_argument(
        "--max-failures",
        type=int,
        default=0,
        help="Max failing seeds to classify in --continue-on-fail mode (0 = unlimited)",
    )
    parser.add_argument(
        "--triage-dir",
        default="",
        help="Directory for per-bucket representative reports and triage.json (used with --continue-on-fail)",
    )
    args = parser.parse_args()

    isolate = args.isolate or args.native_sim or bool(args.cmd_template)
    batch_size = 1 if isolate else max(1, args.batch)
    mode = args.mode if args.mode else None
    cmd_template = args.cmd_template if args.cmd_template else None
    profile_path = str(Path(args.profile).resolve()) if args.profile else None

    t0 = time.monotonic()
    batches = []
    cur = args.start_seed
    rem = args.seeds
    while rem > 0:
        n = min(rem, batch_size)
        batches.append((cur, n))
        cur += n
        rem -= n

    failures: list[tuple[int, int, int, str]] = []
    completed_seeds = 0

    with ProcessPoolExecutor(max_workers=args.jobs) as pool:
        futs = {
            pool.submit(
                run_batch,
                args.bin,
                mode,
                s,
                n,
                args.native_sim,
                cmd_template,
                profile_path,
            ): (s, n)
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
    prof_tag = f" profile={Path(profile_path).name}" if profile_path else ""
    print(
        f"[causim seed_runner]{mode_tag}{prof_tag}{iso_tag} seeds={completed_seeds} "
        f"elapsed={elapsed:.3f}s throughput={rate:.1f} sims/sec "
        f"failed_batches={len(failures)}"
    )
    if failures:
        failures.sort(key=lambda item: item[0])

        if args.continue_on_fail:
            triage = _collect_triage_buckets(
                args, mode, cmd_template, profile_path, failures, completed_seeds
            )
            print(
                f"\n[causim triage] {triage['total_failures']} failing seed(s) deduplicated into "
                f"{triage['unique_buckets']} unique bug bucket(s):"
            )
            for b in triage["buckets"]:
                print(
                    f"  [Bucket #{b['index']:02d}] count={b['count']:<4d} "
                    f"rep_seed={b['representative_seed']:<6d} status={b['status']} "
                    f"reason={b['sample_reason']}"
                )
            if args.triage_dir:
                print(f"[causim triage] Summary written to {Path(args.triage_dir).resolve() / 'triage.json'}")
            return 1

        first_seed, first_count, first_rc, first_out = failures[0]
        first_crash = detect_crash(first_rc, first_out)
        print(f"\nFirst failure (batch start seed={first_seed}, rc={first_rc}):")
        if first_crash:
            print(f"[causim seed_runner] Detected crash: {first_crash.summary}")
        print(first_out)
        if args.trace_on_fail or args.report_on_fail:
            repro_seed = first_seed
            repro_rc = first_rc
            repro_out = ""
            # In batched standalone mode, locate the exact failing seed within the batch
            for cand_seed in range(first_seed, first_seed + max(1, first_count)):
                repro_rc, repro_out, _ = _repro_single_seed(
                    args.bin,
                    mode,
                    cand_seed,
                    args.native_sim,
                    cmd_template,
                    profile_path,
                    args.report_on_fail or None,
                    args.trace_on_fail or None,
                )
                repro_seed = cand_seed
                if repro_rc != 0:
                    break
            if args.report_on_fail:
                crash = detect_crash(repro_rc, repro_out)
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
