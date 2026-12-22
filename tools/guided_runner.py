#!/usr/bin/env python3
"""Coverage & State-Space Guided DST Runner for Causim (tools/guided_runner.py).

Evolves beyond blind random seed sweeps using deterministic corpus-guided
exploration driven by:
  1. Compiler edge coverage (-fsanitize-coverage=trace-pc on GCC or
     trace-pc-guard on Clang, exported in causim.report.v1 `coverage.edge_ids`)
  2. Explicit firmware state-space hashes (`causim_cov_record_state()`,
     exported in `coverage.state_hashes`)
  3. Fault-gate firing bits (`fault_gates[].fired_mask64`) and fallback
     action-transition bigrams when no code/state instrumentation is active.

Works identically across Standalone, Zephyr native_sim, and QEMU Co-Sim targets
using only the Python standard library.
"""

from __future__ import annotations

import argparse
import json
import os
import random
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from typing import Any

try:
    from tools.sanitizer_parse import (
        classify_failure,
        enrich_crash_report,
        sanitizer_env,
    )
except ImportError:
    from sanitizer_parse import (
        classify_failure,
        enrich_crash_report,
        sanitizer_env,
    )


def format_script_csv(script: list[int]) -> str:
    return ",".join(str(x) for x in script)


def build_eval_cmd(
    binary: str,
    seed: int,
    script: list[int] | None,
    native_sim: bool,
    cmd_template: str | None,
    mode: str | None,
    profile_path: str | None,
    report_path: str,
    trace_path: str | None = None,
) -> list[str]:
    script_csv = format_script_csv(script) if script is not None else ""
    if cmd_template:
        rendered = cmd_template.format(
            bin=binary,
            mode=mode or "",
            seed=seed,
            count=1,
            script=script_csv,
            report=report_path,
            trace=trace_path or "",
            profile=profile_path or "",
        )
        return shlex.split(rendered)

    if native_sim:
        cmd = [binary, f"--causim-seed={seed}"]
        if profile_path:
            cmd.append(f"--causim-config={profile_path}")
        if script is not None:
            cmd.append(f"--causim-script={script_csv}")
        cmd.append(f"--causim-report={report_path}")
        if trace_path:
            cmd.append(f"--causim-trace={trace_path}")
        return cmd

    cmd = [binary]
    if mode:
        cmd.extend(["--mode", mode])
    cmd.extend(["--seed", str(seed)])
    if profile_path:
        cmd.extend(["--causim-config", profile_path])
    if script is not None:
        cmd.extend(["--script", script_csv])
    cmd.extend(["--report", report_path])
    if trace_path:
        cmd.extend(["--trace", trace_path])
    return cmd


def _eval_worker(task: tuple[Any, ...]) -> dict[str, Any]:
    """Run one isolated candidate evaluation in a worker process."""
    (
        idx,
        binary,
        seed,
        script,
        native_sim,
        cmd_template,
        mode,
        profile_path,
        report_path,
    ) = task
    cmd = build_eval_cmd(
        binary=binary,
        seed=seed,
        script=script,
        native_sim=native_sim,
        cmd_template=cmd_template,
        mode=mode,
        profile_path=profile_path,
        report_path=report_path,
        trace_path=None,
    )
    proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env())
    out = proc.stdout + proc.stderr
    if proc.returncode != 0:
        enrich_crash_report(report_path, seed, proc.returncode, out)

    rep_doc: dict[str, Any] | None = None
    rp = Path(report_path)
    if rp.is_file() and rp.stat().st_size > 0:
        try:
            rep_doc = json.loads(rp.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            rep_doc = None

    return {
        "idx": idx,
        "seed": seed,
        "script": script,
        "rc": proc.returncode,
        "out": out,
        "report": rep_doc,
        "report_path": report_path,
    }


def extract_features(report_doc: dict[str, Any] | None) -> tuple[set[str], set[int], set[str], bool]:
    """Return (all_features, edge_ids, state_hashes, has_primary_cov)."""
    edges: set[int] = set()
    states: set[str] = set()
    features: set[str] = set()
    has_primary = False

    if not isinstance(report_doc, dict):
        return features, edges, states, False

    cov = report_doc.get("coverage")
    if isinstance(cov, dict):
        for e in cov.get("edge_ids") or []:
            try:
                ei = int(e)
                edges.add(ei)
                features.add(f"E:{ei}")
            except (TypeError, ValueError):
                pass
        for s in cov.get("state_hashes") or []:
            ss = str(s)
            states.add(ss)
            features.add(f"S:{ss}")
        if edges or states:
            has_primary = True

    sc = report_doc.get("scenario")
    if isinstance(sc, dict):
        for g in sc.get("fault_gates") or []:
            if not isinstance(g, dict):
                continue
            gname = str(g.get("name") or "gate")
            try:
                mask = int(str(g.get("fired_mask64", "0")), 0)
            except ValueError:
                mask = 0
            for b in range(64):
                if (mask >> b) & 1:
                    features.add(f"G:{gname}:{b}")

        # Fallback structural signal only when neither compiler edges nor state hashes exist
        if not has_primary:
            script = sc.get("action_script") or []
            for i in range(len(script)):
                features.add(f"A:{script[i]}")
                if i > 0:
                    features.add(f"B:{script[i - 1]}->{script[i]}")

    return features, edges, states, has_primary


def mutate_candidate(
    rng: random.Random,
    corpus: list[dict[str, Any]],
    action_ids: list[int],
    max_script_len: int,
    next_seed: int,
) -> tuple[int, list[int]]:
    """Deterministically pick a high-value corpus frontier and produce a mutated (seed, script)."""
    # Frontier-weighted selection: favor recently discovered, shortest-witness, rarely mutated entries
    weights: list[float] = []
    max_gen = max((c["gen"] for c in corpus), default=1)
    for c in corpus:
        recency = 1.0 + 3.0 * (c["gen"] / max(1, max_gen))
        novelty = 1.0 + min(4.0, 0.5 * c["new_count"])
        favored = 2.5 if c.get("favored") else 1.0
        shortness = 2.0 if len(c["script"]) <= 12 else 1.0
        energy = (recency * novelty * favored * shortness) / (1.0 + 0.45 * c["picks"])
        weights.append(energy)

    parent = rng.choices(corpus, weights=weights, k=1)[0]
    parent["picks"] += 1
    base_seed = int(parent["seed"])
    base_script = list(parent["script"])
    if not base_script:
        return next_seed, [rng.choice(action_ids)]

    roll = rng.random()

    if roll < 0.38:
        # 1) Extend frontier tail by 1..3 actions (strongly favors +1 for sequential FSM locks)
        add_n = 1 if rng.random() < 0.65 else rng.randint(2, 3)
        cand = base_script + [rng.choice(action_ids) for _ in range(add_n)]
        seed = base_seed if rng.random() < 0.7 else next_seed
    elif roll < 0.56:
        # 2) Sub-prefix slice + extend (shed noisy suffix after unlocking an earlier state)
        cut = rng.randint(1, len(base_script))
        add_n = rng.randint(1, 2)
        cand = base_script[:cut] + [rng.choice(action_ids) for _ in range(add_n)]
        seed = base_seed if rng.random() < 0.7 else next_seed
    elif roll < 0.72:
        # 3) Point mutation (replace 1..2 actions)
        cand = list(base_script)
        n_mut = 1 if len(cand) == 1 or rng.random() < 0.75 else 2
        for _ in range(n_mut):
            pos = rng.randrange(len(cand))
            cand[pos] = rng.choice(action_ids)
        seed = base_seed if rng.random() < 0.6 else next_seed
    elif roll < 0.83:
        # 4) Insert or duplicate an action (catches double-alloc / double-free / burst bugs)
        cand = list(base_script)
        pos = rng.randint(0, len(cand))
        if rng.random() < 0.5 and cand:
            val = cand[min(pos, len(cand) - 1)]
        else:
            val = rng.choice(action_ids)
        cand.insert(pos, val)
        seed = base_seed
    elif roll < 0.91 and len(corpus) >= 2:
        # 5) Splice / crossover two corpus entries
        other = rng.choice(corpus)
        s2 = other["script"] or base_script
        k1 = rng.randint(1, len(base_script))
        k2 = rng.randrange(len(s2))
        cand = base_script[:k1] + s2[k2:]
        seed = base_seed
    elif roll < 0.96 and len(base_script) > 1:
        # 6) Delete a random step/slice to discover leaner frontiers
        cand = list(base_script)
        pos = rng.randrange(len(cand))
        del cand[pos]
        seed = base_seed
    else:
        # 7) Seed perturbation on the exact same high-value action path (explores PRNG faults/IRQs)
        cand = list(base_script)
        seed = next_seed

    if len(cand) > max_script_len:
        cand = cand[:max_script_len]
    if not cand:
        cand = [rng.choice(action_ids)]
    return seed, cand


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Coverage & State-Space Guided DST Fuzzer for Causim"
    )
    parser.add_argument("--bin", required=True, help="Path to target binary")
    parser.add_argument("--mode", default="", help="Optional --mode argument")
    parser.add_argument("--profile", default="", help="Optional declarative JSON profile")
    parser.add_argument("--runs", type=int, default=400, help="Total guided runs budget (default: 400)")
    parser.add_argument("--init-seeds", type=int, default=16, help="Initial random exploration seeds (default: 16)")
    parser.add_argument("--start-seed", type=int, default=1, help="First initial seed (default: 1)")
    parser.add_argument("--fuzzer-seed", type=int, default=1337, help="Deterministic PRNG seed for mutations")
    parser.add_argument("--max-script-len", type=int, default=64, help="Maximum mutated action-script length")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Parallel worker processes")
    parser.add_argument("--native-sim", action="store_true", help="Target is a Zephyr native_sim binary")
    parser.add_argument(
        "--cmd-template",
        default="",
        help="Custom command template with {bin}, {seed}, {script}, {mode}, {report}, {trace}, {profile}",
    )
    parser.add_argument("--out-dir", default="", help="Directory for corpus.json, stats.json, and triage.json")
    parser.add_argument("--corpus-in", default="", help="Optional existing corpus.json to warm-start from")
    parser.add_argument("--report-on-fail", default="", help="Write first failing report here")
    parser.add_argument("--trace-on-fail", default="", help="Capture Perfetto trace on failure")
    parser.add_argument(
        "--continue-on-fail",
        action="store_true",
        help="Keep fuzzing after first failure and deduplicate unique bug buckets",
    )
    parser.add_argument("--max-failures", type=int, default=0, help="Cap failing runs in --continue-on-fail mode")
    args = parser.parse_args(argv)

    mode = args.mode or None
    cmd_template = args.cmd_template or None
    profile_path = str(Path(args.profile).resolve()) if args.profile else None
    out_dir = Path(args.out_dir).resolve() if args.out_dir else None
    if out_dir is not None:
        out_dir.mkdir(parents=True, exist_ok=True)
        for stale in out_dir.glob("bucket_*"):
            if stale.is_file():
                stale.unlink()

    rng = random.Random(args.fuzzer_seed)
    t0 = time.monotonic()

    global_features: set[str] = set()
    feature_min_len: dict[str, int] = {}
    feature_owner: dict[str, int] = {}
    global_edges: set[int] = set()
    global_states: set[str] = set()
    corpus: list[dict[str, Any]] = []
    seen_scripts: set[tuple[int, ...]] = set()
    queued_scripts: set[tuple[int, ...]] = set()
    frontier_queue: list[tuple[int, list[int]]] = []
    action_ids: list[int] = []
    action_names: dict[int, str] = {}
    compiler_cov_seen = False

    buckets_by_id: dict[str, dict[str, Any]] = {}
    ordered_buckets: list[dict[str, Any]] = []
    total_runs = 0
    total_failures = 0
    first_bug_run = 0
    next_seed_counter = args.start_seed + max(1, args.init_seeds)

    # Optional warm-start corpus
    if args.corpus_in and Path(args.corpus_in).is_file():
        try:
            cdoc = json.loads(Path(args.corpus_in).read_text(encoding="utf-8"))
            for item in cdoc.get("entries") or []:
                sc = [int(x) for x in (item.get("script") or [])]
                if sc:
                    corpus.append(
                        {
                            "id": len(corpus),
                            "seed": int(item.get("seed", 1)),
                            "script": sc,
                            "gen": 0,
                            "picks": 0,
                            "new_count": 1,
                        }
                    )
                    seen_scripts.add(tuple(sc))
        except (OSError, json.JSONDecodeError, ValueError):
            pass

    def ingest_results(results: list[dict[str, Any]], gen: int) -> bool:
        """Process batch results in deterministic idx order. Returns True if should stop."""
        nonlocal total_runs, total_failures, first_bug_run, compiler_cov_seen
        results.sort(key=lambda r: r["idx"])

        for res in results:
            total_runs += 1
            rep = res["report"]
            if isinstance(rep, dict):
                cov_obj = rep.get("coverage")
                if isinstance(cov_obj, dict) and cov_obj.get("compiler_active"):
                    compiler_cov_seen = True
                sc_obj = rep.get("scenario")
                if isinstance(sc_obj, dict) and not action_ids:
                    acts = sc_obj.get("actions") or []
                    for a in acts:
                        if isinstance(a, dict) and "id" in a:
                            aid = int(a["id"])
                            action_ids.append(aid)
                            action_names[aid] = str(a.get("name", f"a{aid}"))

            feats, edges, states, _ = extract_features(rep)
            new_feats = feats - global_features
            global_features.update(feats)
            global_edges.update(edges)
            global_states.update(states)

            actual_script = res["script"]
            if actual_script is None and isinstance(rep, dict):
                raw_sc = (rep.get("scenario") or {}).get("action_script")
                if isinstance(raw_sc, list) and raw_sc:
                    actual_script = [int(x) for x in raw_sc]

            # Shortest-witness corpus minimization (AFL favored-entry principle):
            # Accept a candidate if it hits a brand-new feature OR reaches an existing
            # feature with a strictly shorter action script (shedding noisy prefixes/suffixes).
            shorter_feats: list[str] = []
            if actual_script:
                slen = len(actual_script)
                for f in feats:
                    prev_len = feature_min_len.get(f)
                    if prev_len is None or slen < prev_len:
                        shorter_feats.append(f)

            if (new_feats or shorter_feats) and actual_script:
                key = tuple(actual_script)
                slen = len(actual_script)
                if key not in seen_scripts:
                    seen_scripts.add(key)
                    entry_id = len(corpus)
                    entry = {
                        "id": entry_id,
                        "seed": res["seed"],
                        "script": list(actual_script),
                        "gen": gen,
                        "picks": 0,
                        "new_count": len(new_feats) + len(shorter_feats),
                        "favored": True,
                    }
                    corpus.append(entry)
                    for f in shorter_feats:
                        old_owner = feature_owner.get(f)
                        feature_min_len[f] = slen
                        feature_owner[f] = entry_id
                        if old_owner is not None and old_owner != entry_id:
                            # Re-check if old owner still owns any shortest witness
                            if old_owner not in feature_owner.values():
                                corpus[old_owner]["favored"] = False

                    # Deterministic 1-step frontier expansion for compact novel/shorter frontiers
                    if action_ids and len(action_ids) <= 24 and slen < args.max_script_len and slen <= 24:
                        order = list(action_ids)
                        rng.shuffle(order)
                        for a in order:
                            ext = list(actual_script) + [a]
                            ekey = tuple(ext)
                            if ekey not in seen_scripts and ekey not in queued_scripts:
                                queued_scripts.add(ekey)
                                frontier_queue.append((res["seed"], ext))
                        # Keep queue bounded to prioritize newest deepest frontiers
                        if len(frontier_queue) > 256:
                            frontier_queue[:] = frontier_queue[-256:]

            if res["rc"] != 0:
                total_failures += 1
                if first_bug_run == 0:
                    first_bug_run = total_runs
                sig = classify_failure(res["rc"], res["out"], rep)
                bucket = buckets_by_id.get(sig.bucket_id)
                if bucket is None:
                    b_idx = len(ordered_buckets) + 1
                    saved_rep = ""
                    saved_tr = ""
                    src_rep = Path(res["report_path"])
                    if out_dir is not None and src_rep.is_file() and src_rep.stat().st_size > 0:
                        dst_rep = out_dir / f"bucket_{b_idx:02d}.json"
                        shutil.copyfile(src_rep, dst_rep)
                        saved_rep = str(dst_rep)
                    if args.trace_on_fail and out_dir is not None:
                        dst_tr = out_dir / f"bucket_{b_idx:02d}_trace.json"
                        tr_cmd = build_eval_cmd(
                            binary=args.bin,
                            seed=res["seed"],
                            script=actual_script,
                            native_sim=args.native_sim,
                            cmd_template=cmd_template,
                            mode=mode,
                            profile_path=profile_path,
                            report_path=saved_rep or str(src_rep),
                            trace_path=str(dst_tr),
                        )
                        subprocess.run(tr_cmd, capture_output=True, text=True, env=sanitizer_env())
                        if dst_tr.is_file() and dst_tr.stat().st_size > 0:
                            saved_tr = str(dst_tr)
                    bucket = {
                        "index": b_idx,
                        "bucket_id": sig.bucket_id,
                        "status": sig.status,
                        "is_crash": sig.is_crash,
                        "match_token": sig.match_token,
                        "sample_reason": sig.reason,
                        "representative_seed": res["seed"],
                        "representative_script": actual_script or [],
                        "found_at_run": total_runs,
                        "count": 1,
                        "seeds": [res["seed"]],
                        "report": saved_rep or (str(src_rep) if src_rep.is_file() else ""),
                        "trace": saved_tr,
                    }
                    buckets_by_id[sig.bucket_id] = bucket
                    ordered_buckets.append(bucket)

                    # Copy first failing report/trace to standard single-failure paths
                    if b_idx == 1:
                        if args.report_on_fail and src_rep.is_file() and src_rep.stat().st_size > 0:
                            Path(args.report_on_fail).parent.mkdir(parents=True, exist_ok=True)
                            shutil.copyfile(src_rep, args.report_on_fail)
                        if args.trace_on_fail and saved_tr and Path(saved_tr).is_file():
                            Path(args.trace_on_fail).parent.mkdir(parents=True, exist_ok=True)
                            shutil.copyfile(saved_tr, args.trace_on_fail)
                        elif args.trace_on_fail and not saved_tr:
                            Path(args.trace_on_fail).parent.mkdir(parents=True, exist_ok=True)
                            tr_cmd = build_eval_cmd(
                                binary=args.bin,
                                seed=res["seed"],
                                script=actual_script,
                                native_sim=args.native_sim,
                                cmd_template=cmd_template,
                                mode=mode,
                                profile_path=profile_path,
                                report_path=args.report_on_fail or str(src_rep),
                                trace_path=args.trace_on_fail,
                            )
                            subprocess.run(tr_cmd, capture_output=True, text=True, env=sanitizer_env())
                else:
                    bucket["count"] += 1
                    if len(bucket["seeds"]) < 64:
                        bucket["seeds"].append(res["seed"])

                if not args.continue_on_fail:
                    return True
                if args.max_failures > 0 and total_failures >= args.max_failures:
                    return True

        return False

    batch_width = max(4, min(16, args.jobs * 2))

    with tempfile.TemporaryDirectory(prefix="causim_guided_") as tmp_dir, ProcessPoolExecutor(
        max_workers=args.jobs
    ) as pool:
        tmp_root = Path(tmp_dir)
        stop = False

        # Phase 1: Initial random seed exploration
        init_n = min(args.runs, max(1, args.init_seeds))
        init_tasks = [
            (
                i,
                args.bin,
                args.start_seed + i,
                None,
                args.native_sim,
                cmd_template,
                mode,
                profile_path,
                str(tmp_root / f"init_{i}.json"),
            )
            for i in range(init_n)
        ]
        init_results = list(pool.map(_eval_worker, init_tasks))
        stop = ingest_results(init_results, gen=0)

        # Phase 1b: Probe every single 1-step action [a] to seed clean minimal frontiers
        if not stop and action_ids and total_runs < args.runs:
            probe_budget = min(len(action_ids), args.runs - total_runs)
            probe_tasks = [
                (
                    i,
                    args.bin,
                    args.start_seed,
                    [action_ids[i]],
                    args.native_sim,
                    cmd_template,
                    mode,
                    profile_path,
                    str(tmp_root / f"probe_{i}.json"),
                )
                for i in range(probe_budget)
            ]
            probe_results = list(pool.map(_eval_worker, probe_tasks))
            stop = ingest_results(probe_results, gen=1)

        # Ensure corpus has at least one seed entry if actions were discovered
        if not corpus and action_ids:
            corpus.append(
                {
                    "id": 0,
                    "seed": args.start_seed,
                    "script": [action_ids[0]],
                    "gen": 0,
                    "picks": 0,
                    "new_count": 1,
                }
            )

        # Phase 2: Deterministic corpus-guided mutation batches
        gen = 2
        while not stop and total_runs < args.runs:
            rem = args.runs - total_runs
            n_batch = min(rem, batch_width)
            tasks = []
            for i in range(n_batch):
                next_seed_counter += 1
                # Interleave deterministic frontier 1-step expansions with stochastic mutations
                if frontier_queue and (i % 2 == 0 or not corpus):
                    cand_seed, cand_script = frontier_queue.pop()
                elif corpus and action_ids:
                    cand_seed, cand_script = mutate_candidate(
                        rng, corpus, action_ids, args.max_script_len, next_seed_counter
                    )
                else:
                    cand_seed, cand_script = next_seed_counter, None
                tasks.append(
                    (
                        i,
                        args.bin,
                        cand_seed,
                        cand_script,
                        args.native_sim,
                        cmd_template,
                        mode,
                        profile_path,
                        str(tmp_root / f"g{gen}_{i}.json"),
                    )
                )
            batch_results = list(pool.map(_eval_worker, tasks))
            stop = ingest_results(batch_results, gen=gen)
            gen += 1

    elapsed = time.monotonic() - t0
    rate = total_runs / elapsed if elapsed > 0 else 0.0

    cov_mode = []
    if global_edges:
        cov_mode.append(f"edges={len(global_edges)}")
    if global_states:
        cov_mode.append(f"states={len(global_states)}")
    if not cov_mode:
        cov_mode.append(f"features={len(global_features)}")
    cov_str = " ".join(cov_mode)

    print(
        f"[causim guided_runner] runs={total_runs} elapsed={elapsed:.3f}s "
        f"throughput={rate:.1f} sims/sec corpus={len(corpus)} {cov_str} "
        f"failures={total_failures} unique_bugs={len(ordered_buckets)}"
    )

    stats_doc = {
        "schema": "causim.guided_stats.v1",
        "runs": total_runs,
        "elapsed_s": round(elapsed, 4),
        "throughput_sims_per_sec": round(rate, 2),
        "fuzzer_seed": args.fuzzer_seed,
        "compiler_coverage": compiler_cov_seen,
        "edges_discovered": len(global_edges),
        "states_discovered": len(global_states),
        "features_discovered": len(global_features),
        "corpus_size": len(corpus),
        "total_failures": total_failures,
        "unique_bugs": len(ordered_buckets),
        "first_bug_run": first_bug_run,
    }

    triage_doc = {
        "schema": "causim.triage.v1",
        "total_seeds": total_runs,
        "total_failures": total_failures,
        "unique_buckets": len(ordered_buckets),
        "buckets": ordered_buckets,
    }

    if out_dir is not None:
        (out_dir / "stats.json").write_text(json.dumps(stats_doc, indent=2) + "\n", encoding="utf-8")
        corpus_doc = {
            "schema": "causim.corpus.v1",
            "fuzzer_seed": args.fuzzer_seed,
            "action_names": {str(k): v for k, v in action_names.items()},
            "entries": [
                {"seed": c["seed"], "script": c["script"], "gen": c["gen"], "new_count": c["new_count"]}
                for c in corpus
            ],
        }
        (out_dir / "corpus.json").write_text(json.dumps(corpus_doc, indent=2) + "\n", encoding="utf-8")
        if ordered_buckets:
            (out_dir / "triage.json").write_text(json.dumps(triage_doc, indent=2) + "\n", encoding="utf-8")

    if ordered_buckets:
        print(
            f"\n[causim guided_runner] Found {len(ordered_buckets)} unique bug(s) "
            f"(first bug at run #{first_bug_run}):"
        )
        for b in ordered_buckets:
            sc_csv = format_script_csv(b["representative_script"])
            print(
                f"  [Bug #{b['index']:02d}] count={b['count']:<4d} found_at=#{b['found_at_run']:<4d} "
                f"seed={b['representative_seed']} status={b['status']} reason={b['sample_reason']}"
            )
            if sc_csv:
                print(f"             script={sc_csv}")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
