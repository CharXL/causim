#!/usr/bin/env python3
"""Process-isolated Delta Debugging (ddmin) action-script shrinker for causim.

Takes a failing causim.report.v1 JSON report (from --report-on-fail) and
minimizes its scenario.action_script down to a 1-minimal reproducing sequence
across any backend:
  - Zephyr native_sim (--native-sim -> --causim-seed=N --causim-script=...)
  - Standalone causim binary (--seed N --script ...)
  - QEMU Co-Sim / custom wrapper (--cmd-template "{bin} --seed {seed} --script {script}")
"""

import argparse
import json
import os
import shlex
import subprocess
import sys
import tempfile
import time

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


def format_script_csv(script: list[int]) -> str:
    return ",".join(str(x) for x in script)


def build_cmd(
    binary: str,
    seed: int,
    script: list[int],
    native_sim: bool,
    cmd_template: str | None,
    mode: str | None,
    report_path: str | None = None,
    trace_path: str | None = None,
    profile_path: str | None = None,
) -> list[str]:
    script_csv = format_script_csv(script)
    if cmd_template:
        rendered = cmd_template.format(
            bin=binary,
            mode=mode or "",
            seed=seed,
            script=script_csv,
            report=report_path or "",
            trace=trace_path or "",
            profile=profile_path or "",
        )
        return shlex.split(rendered)

    if native_sim:
        cmd = [binary, f"--causim-seed={seed}", f"--causim-script={script_csv}"]
        if profile_path:
            cmd.append(f"--causim-config={profile_path}")
        if report_path:
            cmd.append(f"--causim-report={report_path}")
        if trace_path:
            cmd.append(f"--causim-trace={trace_path}")
        return cmd

    cmd = [binary]
    if mode:
        cmd.extend(["--mode", mode])
    cmd.extend(["--seed", str(seed), "--script", script_csv])
    if profile_path:
        cmd.extend(["--causim-config", profile_path])
    if report_path:
        cmd.extend(["--report", report_path])
    if trace_path:
        cmd.extend(["--trace", trace_path])
    return cmd


def trial_fails(
    binary: str,
    seed: int,
    script: list[int],
    native_sim: bool,
    cmd_template: str | None,
    mode: str | None,
    match_reason: str | None,
    match_bucket: str | None = None,
    profile_path: str | None = None,
) -> tuple[bool, str]:
    if not script:
        return False, ""
    report_tmp = None
    try:
        if match_reason or match_bucket:
            fd, report_tmp = tempfile.mkstemp(prefix="causim_shrink_", suffix=".json")
            os.close(fd)
        cmd = build_cmd(
            binary,
            seed,
            script,
            native_sim,
            cmd_template,
            mode,
            report_path=report_tmp,
            profile_path=profile_path,
        )
        proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
        if proc.returncode == 0:
            return False, ""

        raw_out = f"{proc.stdout}\n{proc.stderr}"
        crash = detect_crash(proc.returncode, raw_out)

        rep_doc = None
        reason = ""
        if report_tmp and os.path.exists(report_tmp) and os.path.getsize(report_tmp) > 0:
            try:
                with open(report_tmp, "r", encoding="utf-8") as fp:
                    rep_doc = json.load(fp)
                    if not rep_doc.get("passed", True):
                        reason = str(rep_doc.get("reason", ""))
            except (OSError, json.JSONDecodeError):
                rep_doc = None
                reason = ""

        if crash and (not reason or reason == "PASS"):
            reason = crash.summary

        if match_bucket:
            sig = classify_failure(proc.returncode, raw_out, rep_doc)
            if sig.bucket_id != match_bucket:
                return False, sig.reason
            return True, sig.reason

        crash_token = crash.match_token if crash else ""
        combined = f"{reason}\n{crash_token}\n{raw_out}"
        if match_reason and match_reason not in combined:
            return False, reason
        return True, reason or (proc.stderr.strip() or proc.stdout.strip())
    finally:
        if report_tmp and os.path.exists(report_tmp):
            os.unlink(report_tmp)


def ddmin_shrink(
    initial: list[int],
    predicate,
    max_trials: int = 0,
) -> tuple[list[int], int, str]:
    trials = 0

    def check(cand: list[int]) -> tuple[bool, str]:
        nonlocal trials
        trials += 1
        return predicate(cand)

    def under_budget() -> bool:
        return max_trials <= 0 or trials < max_trials

    cur = list(initial)
    ok, last_reason = check(cur)
    if not ok:
        raise RuntimeError("Initial script did not reproduce the target failure.")

    if len(cur) > 0 and under_budget():
        ok_empty, r_empty = check([])
        if ok_empty:
            return [], trials, r_empty

    n = 2
    while len(cur) >= 2 and under_budget():
        n = min(n, len(cur))
        reduced = False

        # Phase 1: try subsets (keep only chunk i)
        for i in range(n):
            if not under_budget():
                break
            start = (i * len(cur)) // n
            end = ((i + 1) * len(cur)) // n
            cand = cur[start:end]
            if not cand or len(cand) >= len(cur):
                continue
            ok, reason = check(cand)
            if ok:
                cur = cand
                last_reason = reason
                n = 2
                reduced = True
                break
        if reduced:
            continue

        # Phase 2: try complements (delete chunk i)
        for i in range(n):
            if not under_budget():
                break
            start = (i * len(cur)) // n
            end = ((i + 1) * len(cur)) // n
            cand = cur[:start] + cur[end:]
            if not cand or len(cand) >= len(cur):
                continue
            ok, reason = check(cand)
            if ok:
                cur = cand
                last_reason = reason
                n = max(n - 1, 2)
                reduced = True
                break
        if reduced:
            continue

        if n >= len(cur):
            break
        n = min(n * 2, len(cur))

    return cur, trials, last_reason


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Delta-Debugging (ddmin) action-script shrinker for causim"
    )
    parser.add_argument("--bin", required=True, help="Target binary path")
    parser.add_argument("--report", required=True, help="Failing causim.report.v1 JSON path")
    parser.add_argument("--mode", default="", help="Optional --mode argument")
    parser.add_argument("--profile", default="", help="Optional declarative JSON profile (--causim-config)")
    parser.add_argument(
        "--native-sim",
        action="store_true",
        help="Target is a Zephyr native_sim binary (--causim-seed / --causim-script)",
    )
    parser.add_argument(
        "--cmd-template",
        default="",
        help="Custom template using {bin}, {seed}, {script}, {mode}, {report}, {trace}, {profile}",
    )
    parser.add_argument(
        "--match-reason",
        default="",
        help="Substring required in failure reason/output so shrinking stays on the same bug",
    )
    parser.add_argument(
        "--match-bucket",
        default="",
        help="Exact canonical bucket_id (from causim triage) so shrinking stays on this exact bug",
    )
    parser.add_argument(
        "--match-sanitizer",
        action="store_true",
        help="Pin shrinking to the report's sanitizer/signal crash signature (e.g. 'ASan: heap-buffer-overflow')",
    )
    parser.add_argument(
        "--max-trials",
        type=int,
        default=0,
        help="Optional cap on ddmin replay trials (0 = unlimited)",
    )
    parser.add_argument("--out-report", default="", help="Write shrunk JSON report here")
    parser.add_argument("--out-trace", default="", help="Write shrunk Perfetto trace here")
    parser.add_argument(
        "--out-script",
        default="",
        help="Write a replayable causim.regression.v1 .script JSON file here",
    )
    args = parser.parse_args()

    with open(args.report, "r", encoding="utf-8") as fp:
        rep = json.load(fp)

    seed = int(rep.get("seed", 1))
    sc = rep.get("scenario")
    if not sc or "action_script" not in sc:
        print(
            "[causim shrink_runner] Error: report does not contain scenario.action_script",
            file=sys.stderr,
        )
        return 2

    initial_script = [int(x) for x in sc["action_script"]]
    action_names = {int(a["id"]): str(a["name"]) for a in sc.get("actions", [])}
    crash_meta = rep.get("crash") if isinstance(rep.get("crash"), dict) else None
    match_reason = args.match_reason or None
    match_bucket = args.match_bucket or None
    if not match_reason and not match_bucket and args.match_sanitizer and crash_meta:
        match_reason = str(crash_meta.get("match_token") or "") or None
    mode = args.mode or None
    cmd_template = args.cmd_template or None
    profile_path = os.path.abspath(args.profile) if args.profile else None

    t0 = time.monotonic()
    try:
        shrunk, trials, final_reason = ddmin_shrink(
            initial_script,
            lambda cand: trial_fails(
                args.bin,
                seed,
                cand,
                args.native_sim,
                cmd_template,
                mode,
                match_reason,
                match_bucket=match_bucket,
                profile_path=profile_path,
            ),
            max_trials=args.max_trials,
        )
    except RuntimeError as exc:
        print(f"[causim shrink_runner] {exc}", file=sys.stderr)
        return 1

    elapsed = time.monotonic() - t0
    named = [f"{aid}:{action_names.get(aid, '?')}" for aid in shrunk]
    reduction = (
        100.0 * (1.0 - (len(shrunk) / len(initial_script)))
        if initial_script
        else 0.0
    )

    print(
        f"[causim shrink_runner] seed={seed} shrunk {len(initial_script)} -> {len(shrunk)} steps "
        f"({reduction:.1f}% reduction) in {trials} trials ({elapsed:.3f}s)"
    )
    print(f"  script_csv : {format_script_csv(shrunk)}")
    print(f"  actions    : [{', '.join(named)}]")
    if final_reason:
        print(f"  reason     : {final_reason.splitlines()[0]}")

    if args.out_script:
        reg_doc = {
            "schema": "causim.regression.v1",
            "seed": seed,
            "backend": "zephyr-nsi" if args.native_sim else ("custom" if cmd_template else "standalone"),
            "mode": mode or "",
            "script": shrunk,
            "script_csv": format_script_csv(shrunk),
            "actions": named,
            "original_steps": len(initial_script),
            "shrunk_steps": len(shrunk),
            "reason": final_reason.splitlines()[0] if final_reason else "",
        }
        if crash_meta:
            reg_doc["crash_kind"] = str(crash_meta.get("match_token", ""))
        if match_bucket:
            reg_doc["bucket_id"] = match_bucket
        if profile_path:
            reg_doc["profile"] = profile_path
        os.makedirs(os.path.dirname(os.path.abspath(args.out_script)), exist_ok=True)
        with open(args.out_script, "w", encoding="utf-8") as fp:
            json.dump(reg_doc, fp, indent=2)
            fp.write("\n")
        print(f"  out_script : {args.out_script}")

    if args.out_report or args.out_trace:
        cmd = build_cmd(
            args.bin,
            seed,
            shrunk,
            args.native_sim,
            cmd_template,
            mode,
            report_path=args.out_report or None,
            trace_path=args.out_trace or None,
            profile_path=profile_path,
        )
        out_proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
        if args.out_report:
            enrich_crash_report(
                args.out_report, seed, out_proc.returncode, out_proc.stdout + out_proc.stderr
            )
            print(f"  out_report : {args.out_report}")
        if args.out_trace:
            print(f"  out_trace  : {args.out_trace}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
