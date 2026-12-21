#!/usr/bin/env python3
"""Generic offline interactive causal timeline visualizer for Causim (tools/causim_viz.py).

Reads any `causim.report.v1` JSON report and/or Perfetto/Chrome Trace JSON
exported by `causim_trace_export_perfetto()` and generates a self-contained,
zero-dependency interactive HTML timeline.

Usage:
  python3 tools/causim_viz.py --report report.json --trace trace.json --out timeline.html
  python3 tools/causim_viz.py --report report.json --out timeline.html
  python3 tools/causim_viz.py --trace trace.json --out timeline.html
"""

from __future__ import annotations

import argparse
import json
import sys
import webbrowser
from pathlib import Path
from typing import Any

MAX_RENDER_EVENTS = 25000

GROUP_MAP: dict[str, str] = {
    "ACTION": "ACTION",
    "ACTION_FAULT": "ACTION",
    "MMIO_RD": "BUS",
    "MMIO_WR": "BUS",
    "SHM_RD": "BUS",
    "SHM_WR": "BUS",
    "SHM_DRAIN": "BUS",
    "BARRIER_WMB": "SYNC",
    "BARRIER_RMB": "SYNC",
    "DMA_FLUSH": "SYNC",
    "DMA_INV": "SYNC",
    "IRQ_RAISE": "IRQ",
    "IRQ_DELIVER": "IRQ",
    "IRQ_DROP": "IRQ",
    "IRQ_STORM": "IRQ",
    "FSM": "STATE",
    "HEALTH": "STATE",
    "USER": "STATE",
    "flow": "FLOW",
    "FLOW": "FLOW",
    "sched": "SCHED",
    "SCHED": "SCHED",
    "FAIL": "FAIL",
}

HIGH_PRIORITY_CATS = {
    "ACTION",
    "ACTION_FAULT",
    "IRQ_DROP",
    "IRQ_STORM",
    "HEALTH",
    "FAIL",
    "flow",
    "FLOW",
}


def _safe_int(value: Any, default: int = 0) -> int:
    if isinstance(value, bool):
        return int(value)
    if isinstance(value, int):
        return value
    if isinstance(value, float):
        return int(value)
    if isinstance(value, str):
        s = value.strip()
        if not s:
            return default
        try:
            return int(s, 0)
        except ValueError:
            return default
    return default


def _load_json(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as fp:
        data = json.load(fp)
    if not isinstance(data, dict):
        raise ValueError(f"Expected JSON object in {path}")
    return data


def _build_replay_cmd(report: dict[str, Any] | None, meta: dict[str, Any]) -> str:
    seed = meta.get("seed")
    if seed is None and report:
        seed = report.get("seed")
    seed_val = _safe_int(seed, 1)
    parts = ["causim", "run", "--seed", str(seed_val)]
    scenario = (report or {}).get("scenario")
    if isinstance(scenario, dict):
        script = scenario.get("action_script")
        if isinstance(script, list) and script:
            csv = ",".join(str(_safe_int(x)) for x in script)
            parts.extend(["--script", csv])
    return " ".join(parts)


def build_viz_payload(
    report: dict[str, Any] | None = None,
    trace: dict[str, Any] | None = None,
    title: str = "",
    replay_cmd: str = "",
    report_path: str = "",
    trace_path: str = "",
) -> dict[str, Any]:
    """Normalize a Causim report and/or Perfetto trace into one visualization payload."""
    if report is None and trace is None:
        raise ValueError("At least one of report or trace must be provided")

    trace_meta: dict[str, Any] = {}
    trace_events_raw: list[dict[str, Any]] = []
    if trace is not None:
        if isinstance(trace.get("causimMeta"), dict):
            trace_meta = trace["causimMeta"]
        if isinstance(trace.get("traceEvents"), list):
            trace_events_raw = [e for e in trace["traceEvents"] if isinstance(e, dict)]

    # --- 1. Summary metadata ---
    seed = _safe_int(
        (report or {}).get("seed", trace_meta.get("seed", 0)),
        0,
    )
    status = str(
        (report or {}).get("status")
        or trace_meta.get("status")
        or "UNKNOWN"
    )
    if report is not None and "passed" in report:
        passed = bool(report["passed"])
    else:
        passed = status in ("OK", "PASS")
    reason = str(
        (report or {}).get("reason")
        or trace_meta.get("reason")
        or ("PASS" if passed else "FAILED")
    )
    sim_steps = _safe_int(
        (report or {}).get("sim_steps", trace_meta.get("steps", 0)),
        0,
    )
    now_ns = _safe_int(
        (report or {}).get("now_ns", trace_meta.get("now_ns", 0)),
        0,
    )
    crash = (report or {}).get("crash") if isinstance((report or {}).get("crash"), dict) else None

    # --- 2. Agents & Thread names ---
    pid_to_agent: dict[int, str] = {}
    tid_to_name: dict[tuple[int, int], str] = {}
    agents_by_name: dict[str, dict[str, Any]] = {}
    agent_order: list[str] = []

    def register_agent(name: str, domain: str = "default", health: str = "HEALTHY", agent_id: int | None = None) -> None:
        key = name or "AGENT"
        if key not in agents_by_name:
            agents_by_name[key] = {
                "id": agent_id if agent_id is not None else len(agent_order),
                "name": key,
                "domain": domain or "default",
                "health": health or "HEALTHY",
            }
            agent_order.append(key)
        else:
            if domain and agents_by_name[key]["domain"] == "default":
                agents_by_name[key]["domain"] = domain
            if health and agents_by_name[key]["health"] == "HEALTHY":
                agents_by_name[key]["health"] = health

    for src_agents in ((report or {}).get("agents"), trace_meta.get("agents")):
        if isinstance(src_agents, list):
            for idx, ag in enumerate(src_agents):
                if not isinstance(ag, dict):
                    continue
                aid = _safe_int(ag.get("id"), idx)
                name = str(ag.get("name") or f"AGENT_{aid}")
                domain = str(ag.get("domain") or "default")
                health = str(ag.get("health") or ag.get("final_health") or "HEALTHY")
                register_agent(name, domain, health, aid)
                pid_to_agent[aid + 1] = name

    for ev in trace_events_raw:
        if ev.get("ph") != "M":
            continue
        ev_name = ev.get("name")
        args = ev.get("args") if isinstance(ev.get("args"), dict) else {}
        pid = _safe_int(ev.get("pid"), 0)
        tid = _safe_int(ev.get("tid"), 0)
        if ev_name == "process_name" and pid > 0:
            pname = str(args.get("name") or f"AGENT_{pid - 1}")
            domain = str(args.get("domain") or "default")
            pid_to_agent[pid] = pname
            register_agent(pname, domain, "HEALTHY", pid - 1)
        elif ev_name == "thread_name" and pid > 0 and tid > 0:
            tid_to_name[(pid, tid)] = str(args.get("name") or f"fiber_{tid - 1}")

    # --- 3. Scenario actions, fault gates, and history ---
    scenario_out: dict[str, Any] | None = None
    action_is_fault: dict[int, bool] = {}
    action_names: dict[int, str] = {}
    events: list[dict[str, Any]] = []
    seq = 0

    raw_scenario = (report or {}).get("scenario")
    if isinstance(raw_scenario, dict):
        actions_list: list[dict[str, Any]] = []
        for idx, act in enumerate(raw_scenario.get("actions") or []):
            if not isinstance(act, dict):
                continue
            aid = _safe_int(act.get("id"), idx)
            aname = str(act.get("name") or f"action_{aid}")
            is_fault = bool(act.get("is_fault", False))
            action_is_fault[aid] = is_fault
            action_names[aid] = aname
            actions_list.append(
                {
                    "id": aid,
                    "name": aname,
                    "weight": _safe_int(act.get("weight"), 0),
                    "is_fault": is_fault,
                    "count": _safe_int(act.get("count"), 0),
                }
            )

        gates_list: list[dict[str, Any]] = []
        for gate in raw_scenario.get("fault_gates") or []:
            if not isinstance(gate, dict):
                continue
            mask_val = _safe_int(gate.get("fired_mask64"), 0)
            gates_list.append(
                {
                    "name": str(gate.get("name") or "gate"),
                    "calls": _safe_int(gate.get("calls"), 0),
                    "hits": _safe_int(gate.get("hits"), 0),
                    "fired_mask64": f"0x{mask_val:x}",
                    "fired_bits": [b for b in range(64) if (mask_val >> b) & 1],
                }
            )

        action_script = [_safe_int(x) for x in (raw_scenario.get("action_script") or [])]
        history_raw = raw_scenario.get("history") or []
        history_out: list[dict[str, Any]] = []

        for idx, rec in enumerate(history_raw):
            if not isinstance(rec, dict):
                continue
            aid = _safe_int(rec.get("action_id"), 0)
            aname = str(rec.get("action") or action_names.get(aid) or f"action_{aid}")
            ts_ns = _safe_int(rec.get("ts_ns"), 0)
            step = _safe_int(rec.get("step"), idx)
            is_fault = action_is_fault.get(aid, False)
            history_out.append(
                {
                    "idx": idx,
                    "step": step,
                    "ts_ns": ts_ns,
                    "action_id": aid,
                    "action": aname,
                    "is_fault": is_fault,
                }
            )
            cat = "ACTION_FAULT" if is_fault else "ACTION"
            events.append(
                {
                    "seq": seq,
                    "ts_ns": ts_ns,
                    "step": step,
                    "lane": "Scenario",
                    "agent": "Scenario",
                    "fiber": "",
                    "cat": cat,
                    "group": "ACTION",
                    "name": f"#{idx} {aname}",
                    "label": aname,
                    "ph": "i",
                    "flow_id": 0,
                    "action_id": aid,
                    "action_idx": idx,
                    "is_fault": is_fault,
                    "addr": "",
                    "val": "",
                    "aux": 0,
                    "extra": {},
                }
            )
            seq += 1

        scenario_out = {
            "name": str(raw_scenario.get("name") or "scenario"),
            "executed_steps": _safe_int(raw_scenario.get("executed_steps"), len(history_out)),
            "history_truncated": bool(raw_scenario.get("history_truncated", False)),
            "actions": actions_list,
            "fault_gates": gates_list,
            "action_script": action_script,
            "history": history_out,
        }

    # --- 4. Parse Perfetto traceEvents ---
    counters_map: dict[str, dict[str, Any]] = {}
    flows_seen: dict[int, int] = {}

    for ev in trace_events_raw:
        ph = str(ev.get("ph") or "")
        if ph == "M":
            continue

        ts_us = ev.get("ts", 0)
        try:
            ts_ns = int(round(float(ts_us) * 1000.0))
        except (TypeError, ValueError):
            ts_ns = 0

        pid = _safe_int(ev.get("pid"), 0)
        tid = _safe_int(ev.get("tid"), 0)
        args = ev.get("args") if isinstance(ev.get("args"), dict) else {}
        agent = str(args.get("agent") or pid_to_agent.get(pid) or (f"AGENT_{pid - 1}" if pid > 0 else "SYSTEM"))
        register_agent(agent)
        fiber = tid_to_name.get((pid, tid), f"t{tid}" if tid > 0 else "")
        cat = str(ev.get("cat") or "USER")
        name = str(ev.get("name") or cat)
        step = _safe_int(args.get("step"), 0)

        if ph == "C" or cat == "counter":
            val = _safe_int(args.get("value"), 0)
            ckey = f"{agent}:{name}"
            if ckey not in counters_map:
                counters_map[ckey] = {
                    "key": ckey,
                    "name": name,
                    "agent": agent,
                    "points": [],
                }
            counters_map[ckey]["points"].append({"ts_ns": ts_ns, "step": step, "value": val})
            continue

        flow_id = _safe_int(ev.get("id") if ph in ("s", "t", "f") else args.get("flow_id"), 0)
        if flow_id > 0:
            flows_seen[flow_id] = flows_seen.get(flow_id, 0) + 1

        group = GROUP_MAP.get(cat, "STATE")
        if cat == "IRQ_DROP" or cat == "IRQ_STORM":
            is_fault_ev = True
        else:
            is_fault_ev = False

        extra: dict[str, Any] = {}
        if cat == "HEALTH":
            extra["from"] = str(args.get("from", ""))
            extra["to"] = str(args.get("to", ""))
            extra["reason"] = str(args.get("reason", ""))
        elif ph in ("s", "t", "f"):
            extra["flow_phase"] = {"s": "start", "t": "step", "f": "end"}[ph]

        events.append(
            {
                "seq": seq,
                "ts_ns": ts_ns,
                "step": step,
                "lane": agent,
                "agent": agent,
                "fiber": fiber,
                "cat": cat,
                "group": group,
                "name": name,
                "label": name,
                "ph": ph,
                "flow_id": flow_id,
                "action_id": -1,
                "action_idx": -1,
                "is_fault": is_fault_ev,
                "addr": str(args.get("addr", "")),
                "val": str(args.get("val", "")),
                "aux": _safe_int(args.get("aux"), 0),
                "extra": extra,
            }
        )
        seq += 1

    # If failed and no explicit FAIL trace event exists (e.g., report-only or mid-action crash),
    # append a synthetic FAIL marker at now_ns so the failure is always pinned on the timeline.
    has_fail_ev = any(e["cat"] == "FAIL" for e in events)
    if not passed and not has_fail_ev:
        max_ts = max((e["ts_ns"] for e in events), default=0)
        fail_ts = max(now_ns, max_ts)
        fail_lane = "Scenario" if scenario_out and scenario_out["history"] else (agent_order[0] if agent_order else "SYSTEM")
        if fail_lane != "Scenario":
            register_agent(fail_lane)
        fail_label = (crash or {}).get("summary") or f"{status}: {reason}"
        events.append(
            {
                "seq": seq,
                "ts_ns": fail_ts,
                "step": sim_steps,
                "lane": fail_lane,
                "agent": fail_lane,
                "fiber": "",
                "cat": "FAIL",
                "group": "FAIL",
                "name": f"FAIL:{status}",
                "label": fail_label,
                "ph": "i",
                "flow_id": 0,
                "action_id": -1,
                "action_idx": -1,
                "is_fault": True,
                "addr": "",
                "val": "",
                "aux": 0,
                "extra": {"reason": reason, "synthetic": True},
            }
        )
        seq += 1

    # Stable chronological sort
    events.sort(key=lambda e: (e["ts_ns"], e["seq"]))

    # Optional downsampling only for enormous traces (> MAX_RENDER_EVENTS)
    truncated_events = False
    total_events_raw = len(events)
    if len(events) > MAX_RENDER_EVENTS:
        truncated_events = True
        tail_keep = 4000
        head_events = events[:-tail_keep]
        tail_events = events[-tail_keep:]
        kept_head: list[dict[str, Any]] = []
        budget = MAX_RENDER_EVENTS - tail_keep
        priority_head = [e for e in head_events if e["cat"] in HIGH_PRIORITY_CATS]
        if len(priority_head) >= budget:
            stride = max(1, len(priority_head) // budget)
            kept_head = priority_head[::stride][:budget]
        else:
            other_head = [e for e in head_events if e["cat"] not in HIGH_PRIORITY_CATS]
            rem = budget - len(priority_head)
            stride = max(1, len(other_head) // max(1, rem))
            kept_head = sorted(
                priority_head + other_head[::stride][:rem],
                key=lambda e: (e["ts_ns"], e["seq"]),
            )
        events = kept_head + tail_events

    for i, ev in enumerate(events):
        ev["id"] = i

    # Determine lane list (Scenario first if present, then registered agents that have events or are declared)
    lanes: list[str] = []
    if any(e["lane"] == "Scenario" for e in events):
        lanes.append("Scenario")
    for ag_name in agent_order:
        if ag_name not in lanes:
            lanes.append(ag_name)
    for ev in events:
        if ev["lane"] not in lanes:
            lanes.append(ev["lane"])
    if not lanes:
        lanes = ["SYSTEM"]

    min_ts = min((e["ts_ns"] for e in events), default=0)
    max_ts = max((e["ts_ns"] for e in events), default=now_ns)
    if max_ts < now_ns:
        max_ts = now_ns

    resolved_title = title
    if not resolved_title:
        if scenario_out and scenario_out.get("name"):
            resolved_title = f"{scenario_out['name']} (seed {seed})"
        elif report_path:
            resolved_title = f"{Path(report_path).stem} (seed {seed})"
        elif trace_path:
            resolved_title = f"{Path(trace_path).stem} (seed {seed})"
        else:
            resolved_title = f"Causim Timeline (seed {seed})"

    resolved_replay = replay_cmd or _build_replay_cmd(report, trace_meta)

    return {
        "schema": "causim.viz.v1",
        "title": resolved_title,
        "sources": {
            "report": report_path,
            "trace": trace_path,
        },
        "summary": {
            "seed": seed,
            "passed": passed,
            "status": status,
            "reason": reason,
            "sim_steps": sim_steps,
            "now_ns": now_ns,
            "min_ts_ns": min_ts,
            "max_ts_ns": max_ts,
            "total_events": len(events),
            "total_events_raw": total_events_raw,
            "truncated_events": truncated_events,
            "flow_count": len(flows_seen),
            "replay_cmd": resolved_replay,
        },
        "crash": crash,
        "agents": [agents_by_name[n] for n in agent_order],
        "lanes": lanes,
        "scenario": scenario_out,
        "counters": list(counters_map.values()),
        "events": events,
    }


HTML_TEMPLATE = r"""<!DOCTYPE html>
<html lang="en" data-theme="dark">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>__TITLE__ — Causim Timeline</title>
<style>
  :root, [data-theme="dark"] {
    --bg: #0d1117;
    --panel: #161b22;
    --panel-alt: #1c222b;
    --border: #30363d;
    --text: #e6edf3;
    --muted: #8b949e;
    --accent: #58a6ff;
    --pass: #2ea043;
    --fail: #f85149;
    --warn: #d29922;
    --purple: #a371f7;
    --teal: #39c5cf;
    --pink: #f778ba;
    --lane-odd: rgba(255,255,255,0.015);
    --grid: rgba(255,255,255,0.06);
    --sel-bg: rgba(88,166,255,0.18);
  }
  [data-theme="light"] {
    --bg: #f6f8fa;
    --panel: #ffffff;
    --panel-alt: #f0f3f6;
    --border: #d0d7de;
    --text: #1f2328;
    --muted: #656d76;
    --accent: #0969da;
    --pass: #1a7f37;
    --fail: #cf222e;
    --warn: #9a6700;
    --purple: #8250df;
    --teal: #1b7c83;
    --pink: #bf3989;
    --lane-odd: rgba(0,0,0,0.02);
    --grid: rgba(0,0,0,0.07);
    --sel-bg: rgba(9,105,218,0.12);
  }
  * { box-sizing: border-box; }
  html, body {
    margin: 0;
    height: 100%;
    background: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, "Helvetica Neue", Arial, sans-serif;
    font-size: 13px;
  }
  code, pre, .mono {
    font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
  }
  .app {
    display: flex;
    flex-direction: column;
    height: 100vh;
    overflow: hidden;
  }
  header {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    padding: 10px 16px;
    background: var(--panel);
    border-bottom: 1px solid var(--border);
    flex-wrap: wrap;
  }
  .brand {
    display: flex;
    align-items: center;
    gap: 10px;
    min-width: 0;
  }
  .logo {
    font-weight: 800;
    font-size: 14px;
    letter-spacing: 0.4px;
    padding: 3px 8px;
    border-radius: 6px;
    background: var(--accent);
    color: #fff;
  }
  .title {
    font-weight: 600;
    font-size: 15px;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .badge {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    padding: 2px 9px;
    border-radius: 999px;
    font-weight: 700;
    font-size: 11px;
    letter-spacing: 0.3px;
    text-transform: uppercase;
  }
  .badge-pass { background: rgba(46,160,67,0.2); color: var(--pass); border: 1px solid var(--pass); }
  .badge-fail { background: rgba(248,81,73,0.2); color: var(--fail); border: 1px solid var(--fail); }
  .badge-warn { background: rgba(210,153,34,0.2); color: var(--warn); border: 1px solid var(--warn); }
  .badge-muted { background: var(--panel-alt); color: var(--muted); border: 1px solid var(--border); }
  .metrics {
    display: flex;
    align-items: center;
    gap: 14px;
    flex-wrap: wrap;
    color: var(--muted);
    font-size: 12px;
  }
  .metrics b { color: var(--text); font-weight: 600; }
  .callout {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    padding: 8px 16px;
    border-bottom: 1px solid var(--border);
    background: rgba(248,81,73,0.10);
    flex-wrap: wrap;
  }
  .callout.pass {
    background: rgba(46,160,67,0.08);
  }
  .callout-main {
    display: flex;
    flex-direction: column;
    gap: 2px;
    min-width: 0;
    flex: 1;
  }
  .callout-reason {
    font-weight: 600;
    color: var(--fail);
    word-break: break-word;
  }
  .callout.pass .callout-reason { color: var(--pass); }
  .callout-sub { color: var(--muted); font-size: 12px; }
  .callout-actions { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
  button, select, input[type="text"] {
    background: var(--panel-alt);
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 4px 10px;
    font-size: 12px;
    outline: none;
  }
  button { cursor: pointer; font-weight: 500; }
  button:hover { border-color: var(--accent); }
  button.primary { background: var(--accent); color: #fff; border-color: var(--accent); }
  button.danger { background: rgba(248,81,73,0.18); color: var(--fail); border-color: var(--fail); }
  .toolbar {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
    padding: 7px 16px;
    background: var(--panel);
    border-bottom: 1px solid var(--border);
    flex-wrap: wrap;
  }
  .chip-group { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
  .chip {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    padding: 3px 8px;
    border-radius: 999px;
    border: 1px solid var(--border);
    background: var(--panel-alt);
    font-size: 11px;
    cursor: pointer;
    user-select: none;
    opacity: 0.45;
  }
  .chip.active { opacity: 1; border-color: var(--accent); }
  .dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; }
  .timeline-wrap {
    flex: 0 0 auto;
    max-height: 44vh;
    min-height: 170px;
    display: flex;
    flex-direction: column;
    background: var(--bg);
    border-bottom: 1px solid var(--border);
    overflow: hidden;
  }
  .timeline-scroll {
    flex: 1;
    overflow: auto;
    position: relative;
  }
  .counters-strip {
    display: flex;
    gap: 12px;
    padding: 6px 16px;
    background: var(--panel);
    border-top: 1px solid var(--border);
    overflow-x: auto;
  }
  .counter-card {
    flex: 0 0 220px;
    padding: 5px 8px;
    border: 1px solid var(--border);
    border-radius: 6px;
    background: var(--panel-alt);
  }
  .counter-hdr {
    display: flex;
    justify-content: space-between;
    font-size: 11px;
    color: var(--muted);
    margin-bottom: 3px;
  }
  .counter-hdr b { color: var(--text); }
  .bottom {
    flex: 1;
    min-height: 180px;
    display: grid;
    grid-template-columns: 1.35fr 1fr;
    overflow: hidden;
  }
  @media (max-width: 960px) {
    .bottom { grid-template-columns: 1fr; }
  }
  .pane {
    display: flex;
    flex-direction: column;
    overflow: hidden;
    border-right: 1px solid var(--border);
    background: var(--panel);
  }
  .pane:last-child { border-right: none; }
  .pane-hdr {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 6px 12px;
    border-bottom: 1px solid var(--border);
    background: var(--panel-alt);
    font-weight: 600;
    font-size: 12px;
  }
  .tabs { display: flex; gap: 4px; }
  .tab {
    padding: 3px 10px;
    border-radius: 5px;
    cursor: pointer;
    color: var(--muted);
    border: 1px solid transparent;
  }
  .tab.active {
    color: var(--text);
    background: var(--panel);
    border-color: var(--border);
  }
  .pane-body {
    flex: 1;
    overflow: auto;
    padding: 0;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    font-size: 12px;
  }
  thead th {
    position: sticky;
    top: 0;
    background: var(--panel-alt);
    color: var(--muted);
    text-align: left;
    padding: 5px 8px;
    border-bottom: 1px solid var(--border);
    font-weight: 600;
    z-index: 2;
  }
  tbody tr {
    border-bottom: 1px solid var(--grid);
    cursor: pointer;
  }
  tbody tr:hover { background: var(--lane-odd); }
  tbody tr.selected { background: var(--sel-bg); }
  tbody tr.fail-row { background: rgba(248,81,73,0.14); }
  tbody tr.flow-hi { outline: 1px solid var(--purple); background: rgba(163,113,247,0.14); }
  td {
    padding: 4px 8px;
    vertical-align: top;
    white-space: nowrap;
  }
  td.wrap { white-space: normal; word-break: break-word; }
  .inspector-box { padding: 12px; display: flex; flex-direction: column; gap: 12px; }
  .kv-grid {
    display: grid;
    grid-template-columns: 110px 1fr;
    gap: 5px 10px;
    font-size: 12px;
  }
  .kv-k { color: var(--muted); }
  .kv-v { word-break: break-all; }
  .section-title {
    font-weight: 700;
    font-size: 11px;
    text-transform: uppercase;
    letter-spacing: 0.5px;
    color: var(--muted);
    margin: 6px 0 4px;
  }
  .script-ribbon {
    display: flex;
    flex-wrap: wrap;
    gap: 5px;
  }
  .step-pill {
    padding: 3px 7px;
    border-radius: 5px;
    border: 1px solid var(--border);
    background: var(--panel-alt);
    font-size: 11px;
    cursor: pointer;
  }
  .step-pill.fault {
    border-color: var(--warn);
    color: var(--warn);
    background: rgba(210,153,34,0.12);
  }
  .step-pill.selected {
    border-color: var(--accent);
    background: var(--sel-bg);
    font-weight: 700;
  }
  .bitstrip {
    display: inline-grid;
    grid-template-columns: repeat(32, 7px);
    gap: 1px;
    vertical-align: middle;
  }
  .bit {
    width: 7px;
    height: 7px;
    border-radius: 1px;
    background: var(--grid);
  }
  .bit.on { background: var(--warn); }
  .bar-bg {
    width: 80px;
    height: 7px;
    border-radius: 4px;
    background: var(--grid);
    display: inline-block;
    overflow: hidden;
    vertical-align: middle;
  }
  .bar-fg { height: 100%; background: var(--accent); }
  .bar-fg.fault { background: var(--warn); }
  .empty { padding: 20px; color: var(--muted); text-align: center; }
</style>
</head>
<body>
<div class="app">
  <header>
    <div class="brand">
      <span class="logo">CAUSIM</span>
      <span class="title" id="hdr-title"></span>
      <span class="badge" id="hdr-status"></span>
    </div>
    <div class="metrics" id="hdr-metrics"></div>
    <div style="display:flex;gap:6px;align-items:center;">
      <button id="btn-theme" title="Toggle dark/light theme">Theme</button>
    </div>
  </header>

  <div class="callout" id="callout">
    <div class="callout-main">
      <div class="callout-reason" id="callout-reason"></div>
      <div class="callout-sub mono" id="callout-sub"></div>
    </div>
    <div class="callout-actions">
      <button id="btn-jump-fail" class="danger" style="display:none;">Jump to Failure (f)</button>
      <button id="btn-copy-replay" class="primary">Copy Replay Cmd</button>
    </div>
  </div>

  <div class="toolbar">
    <div class="chip-group" id="filter-chips"></div>
    <div style="display:flex;align-items:center;gap:6px;flex-wrap:wrap;">
      <input type="text" id="search-box" placeholder="Filter events, labels, agents, 0xaddr..." style="width:220px;" />
      <select id="scale-mode" title="Horizontal axis layout">
        <option value="index">Axis: Event Order</option>
        <option value="time">Axis: Virtual Time</option>
      </select>
      <button id="btn-zoom-out" title="Zoom out">−</button>
      <button id="btn-zoom-in" title="Zoom in">+</button>
      <button id="btn-zoom-reset" title="Reset zoom">Fit</button>
      <button id="btn-prev" title="Previous event (Left arrow)">◀ Prev</button>
      <button id="btn-next" title="Next event (Right arrow)">Next ▶</button>
    </div>
  </div>

  <div class="timeline-wrap">
    <div class="timeline-scroll" id="timeline-scroll">
      <svg id="timeline-svg"></svg>
    </div>
    <div class="counters-strip" id="counters-strip" style="display:none;"></div>
  </div>

  <div class="bottom">
    <div class="pane">
      <div class="pane-hdr">
        <span>Causal Event Log</span>
        <span class="mono" id="log-count" style="color:var(--muted);font-weight:400;"></span>
      </div>
      <div class="pane-body" id="log-scroll">
        <table>
          <thead>
            <tr>
              <th style="width:46px;">#</th>
              <th style="width:92px;">Time</th>
              <th style="width:110px;">Lane</th>
              <th style="width:110px;">Category</th>
              <th>Event / Details</th>
            </tr>
          </thead>
          <tbody id="log-tbody"></tbody>
        </table>
      </div>
    </div>

    <div class="pane">
      <div class="pane-hdr">
        <div class="tabs">
          <div class="tab active" data-tab="inspector">Inspector</div>
          <div class="tab" data-tab="scenario">Scenario &amp; Gates</div>
          <div class="tab" data-tab="agents">Agents</div>
        </div>
        <span class="mono" id="sel-badge" style="color:var(--muted);font-weight:400;"></span>
      </div>
      <div class="pane-body" id="right-body"></div>
    </div>
  </div>
</div>

<script>
const DATA = __PAYLOAD_JSON__;

const GROUP_META = {
  ACTION: { label: "Actions", color: "#58a6ff" },
  BUS:    { label: "Bus/MMIO/SHM", color: "#39c5cf" },
  SYNC:   { label: "Barriers/DMA", color: "#f778ba" },
  IRQ:    { label: "IRQ", color: "#d29922" },
  STATE:  { label: "FSM/Health", color: "#2ea043" },
  FLOW:   { label: "Flows", color: "#a371f7" },
  SCHED:  { label: "Sched", color: "#8b949e" },
  FAIL:   { label: "Failures", color: "#f85149" }
};

const state = {
  activeGroups: new Set(["ACTION", "BUS", "SYNC", "IRQ", "STATE", "FLOW", "FAIL"]),
  search: "",
  scaleMode: "index",
  zoom: 1,
  selectedId: null,
  activeTab: "inspector",
  filtered: []
};

function fmtNs(ns) {
  if (ns === 0) return "0 ns";
  if (ns < 1000) return ns + " ns";
  if (ns < 1e6) return (ns / 1e3).toFixed(2) + " µs";
  if (ns < 1e9) return (ns / 1e6).toFixed(3) + " ms";
  return (ns / 1e9).toFixed(3) + " s";
}

function esc(s) {
  return String(s ?? "").replace(/[&<>"']/g, c => (
    {"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]
  ));
}

function eventColor(ev) {
  if (ev.cat === "FAIL") return "#f85149";
  if (ev.cat === "ACTION_FAULT" || ev.cat === "IRQ_DROP" || ev.cat === "IRQ_STORM") return "#d29922";
  return (GROUP_META[ev.group] || { color: "#8b949e" }).color;
}

function initHeader() {
  const s = DATA.summary;
  document.getElementById("hdr-title").textContent = DATA.title;
  const stEl = document.getElementById("hdr-status");
  stEl.textContent = s.passed ? "PASS" : s.status;
  stEl.className = "badge " + (s.passed ? "badge-pass" : "badge-fail");

  const scLen = DATA.scenario && DATA.scenario.action_script ? DATA.scenario.action_script.length : 0;
  const metrics = [
    `Seed: <b class="mono">${s.seed}</b>`,
    `Virtual Time: <b class="mono">${fmtNs(s.now_ns)}</b>`,
    `Steps: <b class="mono">${s.sim_steps}</b>`,
    `Events: <b class="mono">${s.total_events}${s.truncated_events ? " / " + s.total_events_raw : ""}</b>`
  ];
  if (scLen > 0) metrics.push(`Script: <b class="mono">${scLen} steps</b>`);
  if (s.flow_count > 0) metrics.push(`Flows: <b class="mono">${s.flow_count}</b>`);
  document.getElementById("hdr-metrics").innerHTML = metrics.join("<span>·</span>");

  const callout = document.getElementById("callout");
  if (s.passed) callout.classList.add("pass");
  const reasonEl = document.getElementById("callout-reason");
  const subEl = document.getElementById("callout-sub");

  if (DATA.crash && DATA.crash.summary) {
    reasonEl.textContent = DATA.crash.summary;
    const parts = [];
    if (DATA.crash.tool) parts.push("tool=" + DATA.crash.tool);
    if (DATA.crash.kind) parts.push("kind=" + DATA.crash.kind);
    if (DATA.crash.location) parts.push("at " + DATA.crash.location);
    if (DATA.crash.returncode !== undefined) parts.push("rc=" + DATA.crash.returncode);
    subEl.textContent = parts.join(" | ") + "   |   " + s.replay_cmd;
  } else {
    reasonEl.textContent = s.passed ? "Simulation Passed — All invariants & oracles satisfied" : `${s.status}: ${s.reason}`;
    subEl.textContent = s.replay_cmd;
  }

  const failEv = DATA.events.find(e => e.cat === "FAIL");
  if (failEv) {
    const btn = document.getElementById("btn-jump-fail");
    btn.style.display = "inline-block";
    btn.onclick = () => selectEvent(failEv.id, true);
  }

  document.getElementById("btn-copy-replay").onclick = () => {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(s.replay_cmd).then(() => {
        const b = document.getElementById("btn-copy-replay");
        const old = b.textContent;
        b.textContent = "Copied!";
        setTimeout(() => b.textContent = old, 1200);
      });
    } else {
      window.prompt("Copy replay command:", s.replay_cmd);
    }
  };
}

function initFilters() {
  const counts = {};
  for (const ev of DATA.events) {
    counts[ev.group] = (counts[ev.group] || 0) + 1;
  }
  const container = document.getElementById("filter-chips");
  container.innerHTML = "";
  for (const [grp, meta] of Object.entries(GROUP_META)) {
    const cnt = counts[grp] || 0;
    if (cnt === 0) continue;
    const chip = document.createElement("span");
    chip.className = "chip" + (state.activeGroups.has(grp) ? " active" : "");
    chip.innerHTML = `<span class="dot" style="background:${meta.color}"></span>${meta.label} <span class="mono">(${cnt})</span>`;
    chip.onclick = () => {
      if (state.activeGroups.has(grp)) state.activeGroups.delete(grp);
      else state.activeGroups.add(grp);
      chip.classList.toggle("active");
      applyFiltersAndRender();
    };
    container.appendChild(chip);
  }
}

function applyFiltersAndRender() {
  const q = state.search.trim().toLowerCase();
  state.filtered = DATA.events.filter(ev => {
    if (!state.activeGroups.has(ev.group)) return false;
    if (!q) return true;
    const hay = `${ev.name} ${ev.label} ${ev.cat} ${ev.agent} ${ev.fiber} ${ev.addr} ${ev.val} flow:${ev.flow_id}`.toLowerCase();
    return hay.includes(q);
  });
  document.getElementById("log-count").textContent = `${state.filtered.length} / ${DATA.events.length} events`;
  renderTimeline();
  renderLog();
  renderRightPane();
}

function renderCounters() {
  const strip = document.getElementById("counters-strip");
  if (!DATA.counters || DATA.counters.length === 0) {
    strip.style.display = "none";
    return;
  }
  strip.style.display = "flex";
  strip.innerHTML = DATA.counters.map(c => {
    const pts = c.points || [];
    if (pts.length === 0) return "";
    const vals = pts.map(p => p.value);
    const minV = Math.min(...vals);
    const maxV = Math.max(...vals);
    const spanV = Math.max(1, maxV - minV);
    const W = 200, H = 34;
    const path = pts.map((p, i) => {
      const x = pts.length === 1 ? W / 2 : (i / (pts.length - 1)) * (W - 4) + 2;
      const y = H - 3 - ((p.value - minV) / spanV) * (H - 6);
      return `${i === 0 ? "M" : "L"}${x.toFixed(1)},${y.toFixed(1)}`;
    }).join(" ");
    const last = vals[vals.length - 1];
    return `
      <div class="counter-card">
        <div class="counter-hdr"><span>${esc(c.agent)} · ${esc(c.name)}</span><b class="mono">max=${maxV} last=${last}</b></div>
        <svg width="${W}" height="${H}" viewBox="0 0 ${W} ${H}">
          <path d="${path}" fill="none" stroke="var(--accent)" stroke-width="1.6" />
        </svg>
      </div>`;
  }).join("");
}

function renderTimeline() {
  const svg = document.getElementById("timeline-svg");
  const scrollEl = document.getElementById("timeline-scroll");
  const evs = state.filtered;
  const lanes = DATA.lanes;
  const labelW = 135;
  const padR = 36;
  const topH = 26;
  const laneH = 34;
  const baseW = Math.max(scrollEl.clientWidth - 4, 720);
  const contentW = Math.max(baseW - labelW - padR, Math.min(evs.length * 14, 6000)) * state.zoom;
  const totalW = Math.ceil(labelW + contentW + padR);
  const totalH = topH + lanes.length * laneH + 14;

  svg.setAttribute("width", totalW);
  svg.setAttribute("height", totalH);
  svg.setAttribute("viewBox", `0 0 ${totalW} ${totalH}`);

  const laneY = {};
  lanes.forEach((ln, i) => { laneY[ln] = topH + i * laneH + laneH / 2; });

  const minTs = evs.length ? evs[0].ts_ns : DATA.summary.min_ts_ns;
  const maxTs = evs.length ? evs[evs.length - 1].ts_ns : DATA.summary.max_ts_ns;
  const spanTs = Math.max(1, maxTs - minTs);

  function xFor(ev, idx) {
    if (evs.length <= 1) return labelW + contentW / 2;
    if (state.scaleMode === "time" && maxTs > minTs) {
      return labelW + ((ev.ts_ns - minTs) / spanTs) * contentW;
    }
    return labelW + (idx / (evs.length - 1)) * contentW;
  }

  const selEv = DATA.events.find(e => e.id === state.selectedId);
  const selFlow = selEv && selEv.flow_id > 0 ? selEv.flow_id : 0;

  let out = [];

  // Lane backgrounds & labels
  lanes.forEach((ln, i) => {
    const y = topH + i * laneH;
    if (i % 2 === 1) {
      out.push(`<rect x="0" y="${y}" width="${totalW}" height="${laneH}" fill="var(--lane-odd)" />`);
    }
    out.push(`<line x1="0" y1="${y + laneH}" x2="${totalW}" y2="${y + laneH}" stroke="var(--grid)" />`);
    out.push(`<text x="10" y="${y + laneH / 2 + 4}" fill="var(--text)" font-size="12" font-weight="${ln === 'Scenario' ? '700' : '500'}">${esc(ln)}</text>`);
  });

  // Vertical time/index grid lines
  const ticks = Math.min(12, Math.max(4, Math.floor(contentW / 120)));
  for (let t = 0; t <= ticks; t++) {
    const frac = t / ticks;
    const x = labelW + frac * contentW;
    out.push(`<line x1="${x.toFixed(1)}" y1="${topH}" x2="${x.toFixed(1)}" y2="${totalH}" stroke="var(--grid)" stroke-dasharray="2,3" />`);
    let tickLbl = "";
    if (evs.length > 0) {
      if (state.scaleMode === "time" && maxTs > minTs) {
        tickLbl = fmtNs(Math.round(minTs + frac * spanTs));
      } else {
        const ei = Math.min(evs.length - 1, Math.round(frac * (evs.length - 1)));
        tickLbl = `#${evs[ei].id} (${fmtNs(evs[ei].ts_ns)})`;
      }
    }
    out.push(`<text x="${(x + 3).toFixed(1)}" y="17" fill="var(--muted)" font-size="10" class="mono">${esc(tickLbl)}</text>`);
  }
  out.push(`<line x1="${labelW}" y1="0" x2="${labelW}" y2="${totalH}" stroke="var(--border)" />`);

  // Precompute positions & draw causal flow curves
  const pos = new Map();
  const byFlow = new Map();
  evs.forEach((ev, idx) => {
    const x = xFor(ev, idx);
    const y = laneY[ev.lane] ?? (topH + laneH / 2);
    pos.set(ev.id, { x, y });
    if (ev.flow_id > 0) {
      if (!byFlow.has(ev.flow_id)) byFlow.set(ev.flow_id, []);
      byFlow.get(ev.flow_id).push({ ev, x, y });
    }
  });

  for (const [fid, chain] of byFlow.entries()) {
    if (chain.length < 2) continue;
    const isHi = fid === selFlow;
    for (let i = 0; i < chain.length - 1; i++) {
      const a = chain[i], b = chain[i + 1];
      const mx = (a.x + b.x) / 2;
      const d = `M${a.x.toFixed(1)},${a.y.toFixed(1)} C${mx.toFixed(1)},${a.y.toFixed(1)} ${mx.toFixed(1)},${b.y.toFixed(1)} ${b.x.toFixed(1)},${b.y.toFixed(1)}`;
      out.push(`<path d="${d}" fill="none" stroke="${isHi ? '#a371f7' : 'rgba(163,113,247,0.38)'}" stroke-width="${isHi ? 2.4 : 1.2}" />`);
    }
  }

  // Event markers
  const showLabels = contentW / Math.max(1, evs.length) >= 48;
  evs.forEach((ev) => {
    const p = pos.get(ev.id);
    const col = eventColor(ev);
    const isSel = ev.id === state.selectedId;
    const isFlowHi = selFlow > 0 && ev.flow_id === selFlow;

    if (ev.cat === "FAIL") {
      out.push(`<line x1="${p.x.toFixed(1)}" y1="${topH}" x2="${p.x.toFixed(1)}" y2="${totalH}" stroke="#f85149" stroke-width="1.4" stroke-dasharray="4,3" />`);
    }
    if (isSel) {
      out.push(`<circle cx="${p.x.toFixed(1)}" cy="${p.y.toFixed(1)}" r="10" fill="none" stroke="var(--accent)" stroke-width="2" />`);
    } else if (isFlowHi) {
      out.push(`<circle cx="${p.x.toFixed(1)}" cy="${p.y.toFixed(1)}" r="8" fill="none" stroke="#a371f7" stroke-width="1.6" />`);
    }

    const r = ev.cat === "FAIL" ? 6.5 : (ev.group === "ACTION" ? 5.2 : 4.2);
    const titleTip = `#${ev.id} [${fmtNs(ev.ts_ns)}] ${ev.lane} · ${ev.cat}: ${ev.name}`;
    if (ev.group === "ACTION") {
      out.push(`<rect data-id="${ev.id}" x="${(p.x - r).toFixed(1)}" y="${(p.y - r).toFixed(1)}" width="${(r * 2).toFixed(1)}" height="${(r * 2).toFixed(1)}" rx="2.5" fill="${col}" style="cursor:pointer;"><title>${esc(titleTip)}</title></rect>`);
    } else if (ev.cat === "FAIL") {
      const pts = `${p.x.toFixed(1)},${(p.y - 7).toFixed(1)} ${(p.x + 7).toFixed(1)},${p.y.toFixed(1)} ${p.x.toFixed(1)},${(p.y + 7).toFixed(1)} ${(p.x - 7).toFixed(1)},${p.y.toFixed(1)}`;
      out.push(`<polygon data-id="${ev.id}" points="${pts}" fill="${col}" style="cursor:pointer;"><title>${esc(titleTip)}</title></polygon>`);
    } else {
      out.push(`<circle data-id="${ev.id}" cx="${p.x.toFixed(1)}" cy="${p.y.toFixed(1)}" r="${r}" fill="${col}" style="cursor:pointer;"><title>${esc(titleTip)}</title></circle>`);
    }

    if (showLabels || ev.cat === "FAIL" || isSel) {
      const lbl = ev.name.length > 18 ? ev.name.slice(0, 17) + "…" : ev.name;
      out.push(`<text x="${(p.x + 7).toFixed(1)}" y="${(p.y + 3.5).toFixed(1)}" fill="${ev.cat === 'FAIL' ? '#f85149' : 'var(--muted)'}" font-size="10" style="pointer-events:none;">${esc(lbl)}</text>`);
    }
  });

  svg.innerHTML = out.join("");
  svg.onclick = (e) => {
    const idAttr = e.target && e.target.getAttribute && e.target.getAttribute("data-id");
    if (idAttr !== null && idAttr !== undefined) {
      selectEvent(Number(idAttr), false);
    }
  };
}

function renderLog() {
  const tbody = document.getElementById("log-tbody");
  const selEv = DATA.events.find(e => e.id === state.selectedId);
  const selFlow = selEv && selEv.flow_id > 0 ? selEv.flow_id : 0;

  if (state.filtered.length === 0) {
    tbody.innerHTML = `<tr><td colspan="5" class="empty">No matching events</td></tr>`;
    return;
  }

  const maxRows = 2000;
  const rows = state.filtered.length > maxRows ? state.filtered.slice(0, maxRows) : state.filtered;
  const html = rows.map(ev => {
    const cls = [
      ev.id === state.selectedId ? "selected" : "",
      ev.cat === "FAIL" ? "fail-row" : "",
      selFlow > 0 && ev.flow_id === selFlow && ev.id !== state.selectedId ? "flow-hi" : ""
    ].filter(Boolean).join(" ");
    const col = eventColor(ev);
    const details = [];
    if (ev.addr && ev.addr !== "0x0") details.push(`addr=${ev.addr}`);
    if (ev.val && ev.val !== "0x0") details.push(`val=${ev.val}`);
    if (ev.flow_id > 0) details.push(`flow=${ev.flow_id}`);
    if (ev.extra && ev.extra.reason) details.push(ev.extra.reason);
    const detStr = details.length ? ` <span style="color:var(--muted)" class="mono">(${esc(details.join(" "))})</span>` : "";
    return `<tr data-id="${ev.id}" class="${cls}">
      <td class="mono" style="color:var(--muted)">${ev.id}</td>
      <td class="mono">${fmtNs(ev.ts_ns)}</td>
      <td>${esc(ev.lane)}</td>
      <td><span class="dot" style="background:${col};margin-right:5px;"></span><span class="mono">${esc(ev.cat)}</span></td>
      <td class="wrap">${esc(ev.name)}${detStr}</td>
    </tr>`;
  }).join("");

  const truncNote = state.filtered.length > maxRows
    ? `<tr><td colspan="5" class="empty">Showing first ${maxRows} of ${state.filtered.length} filtered events. Use search/filters to narrow down.</td></tr>`
    : "";
  tbody.innerHTML = html + truncNote;

  tbody.onclick = (e) => {
    const tr = e.target.closest("tr[data-id]");
    if (tr) selectEvent(Number(tr.getAttribute("data-id")), false);
  };
}

function renderRightPane() {
  const body = document.getElementById("right-body");
  const selEv = DATA.events.find(e => e.id === state.selectedId);
  document.getElementById("sel-badge").textContent = selEv ? `Event #${selEv.id}` : "";

  if (state.activeTab === "inspector") {
    if (!selEv) {
      body.innerHTML = `<div class="empty">Click any event on the timeline or table to inspect its details.</div>`;
      return;
    }
    const kv = [
      ["Event #", selEv.id],
      ["Virtual Time", `${fmtNs(selEv.ts_ns)} (${selEv.ts_ns} ns)`],
      ["Sim Step", selEv.step],
      ["Lane / Agent", selEv.agent],
      ["Fiber / Thread", selEv.fiber || "—"],
      ["Category", `${selEv.cat} (${selEv.group})`],
      ["Name", selEv.name],
    ];
    if (selEv.action_id >= 0) kv.push(["Action ID", `${selEv.action_id} (script idx #${selEv.action_idx})`]);
    if (selEv.addr) kv.push(["Address", selEv.addr]);
    if (selEv.val) kv.push(["Value", selEv.val]);
    if (selEv.flow_id > 0) kv.push(["Flow ID", selEv.flow_id]);
    if (selEv.aux) kv.push(["Aux", selEv.aux]);
    if (selEv.extra) {
      for (const [k, v] of Object.entries(selEv.extra)) {
        if (v !== "" && v !== undefined && v !== null) kv.push([k, String(v)]);
      }
    }

    let flowHtml = "";
    if (selEv.flow_id > 0) {
      const chain = DATA.events.filter(e => e.flow_id === selEv.flow_id);
      flowHtml = `<div class="section-title">Causal Flow Chain (flow_id=${selEv.flow_id})</div>` +
        `<div class="script-ribbon">` +
        chain.map(c => `<span class="step-pill ${c.id === selEv.id ? 'selected' : ''}" onclick="selectEvent(${c.id}, true)">#${c.id} ${esc(c.agent)}:${esc(c.name)}</span>`).join("") +
        `</div>`;
    }

    let crashHtml = "";
    if (DATA.crash && selEv.cat === "FAIL") {
      crashHtml = `<div class="section-title">Crash / Sanitizer Metadata</div>` +
        `<pre style="margin:0;padding:8px;background:var(--panel-alt);border:1px solid var(--border);border-radius:6px;overflow:auto;font-size:11px;">${esc(JSON.stringify(DATA.crash, null, 2))}</pre>`;
    }

    body.innerHTML = `
      <div class="inspector-box">
        <div class="kv-grid">
          ${kv.map(([k, v]) => `<div class="kv-k">${esc(k)}</div><div class="kv-v mono">${esc(v)}</div>`).join("")}
        </div>
        ${flowHtml}
        ${crashHtml}
      </div>`;
  } else if (state.activeTab === "scenario") {
    const sc = DATA.scenario;
    if (!sc) {
      body.innerHTML = `<div class="empty">No scenario metadata in input (pass a causim.report.v1 JSON via --report).</div>`;
      return;
    }
    const totalCount = Math.max(1, sc.actions.reduce((a, b) => a + b.count, 0));
    const ribbon = sc.history.map(h => {
      const ev = DATA.events.find(e => e.action_idx === h.idx);
      const isSel = ev && ev.id === state.selectedId;
      return `<span class="step-pill ${h.is_fault ? 'fault' : ''} ${isSel ? 'selected' : ''}" title="step #${h.idx} @ ${fmtNs(h.ts_ns)} (action_id=${h.action_id})" onclick="${ev ? `selectEvent(${ev.id}, true)` : ''}">${h.idx}:${esc(h.action)}</span>`;
    }).join("");

    const actionRows = sc.actions.map(a => {
      const pct = Math.round((a.count / totalCount) * 100);
      return `<tr>
        <td class="mono">${a.id}</td>
        <td>${esc(a.name)} ${a.is_fault ? '<span class="badge badge-warn">FAULT</span>' : ''}</td>
        <td class="mono">${a.weight}</td>
        <td class="mono">${a.count} <span class="bar-bg"><span class="bar-fg ${a.is_fault ? 'fault' : ''}" style="width:${pct}%"></span></span></td>
      </tr>`;
    }).join("");

    const gateRows = sc.fault_gates.length ? sc.fault_gates.map(g => {
      const bits = new Set(g.fired_bits || []);
      let strip = '<span class="bitstrip" title="64-bit fired_mask64 (bit 0..63)">';
      for (let b = 0; b < 64; b++) strip += `<span class="bit ${bits.has(b) ? 'on' : ''}"></span>`;
      strip += '</span>';
      return `<tr>
        <td class="mono">${esc(g.name)}</td>
        <td class="mono">${g.hits}/${g.calls}</td>
        <td class="mono">${esc(g.fired_mask64)}</td>
        <td>${strip}</td>
      </tr>`;
    }).join("") : `<tr><td colspan="4" class="empty">No fault gates registered</td></tr>`;

    body.innerHTML = `
      <div class="inspector-box">
        <div>
          <div class="section-title">Action Script (${sc.action_script.length} steps${sc.history_truncated ? ', truncated' : ''})</div>
          <div class="mono" style="font-size:11px;color:var(--muted);margin-bottom:6px;word-break:break-all;">[${sc.action_script.join(", ")}]</div>
          <div class="script-ribbon">${ribbon || '<span style="color:var(--muted)">No recorded steps</span>'}</div>
        </div>
        <div>
          <div class="section-title">Registered Actions</div>
          <table>
            <thead><tr><th>ID</th><th>Action</th><th>Weight</th><th>Executions</th></tr></thead>
            <tbody>${actionRows}</tbody>
          </table>
        </div>
        <div>
          <div class="section-title">Fault Gates (fired_mask64)</div>
          <table>
            <thead><tr><th>Gate</th><th>Hits/Calls</th><th>Mask</th><th>Fired Bits (0..63)</th></tr></thead>
            <tbody>${gateRows}</tbody>
          </table>
        </div>
      </div>`;
  } else {
    if (!DATA.agents || DATA.agents.length === 0) {
      body.innerHTML = `<div class="empty">No agents recorded.</div>`;
      return;
    }
    const rows = DATA.agents.map(ag => {
      const cls = ag.health === "HEALTHY" ? "badge-pass" : (ag.health === "DEGRADED" || ag.health === "RESETTING" ? "badge-warn" : "badge-fail");
      return `<tr>
        <td class="mono">${ag.id}</td>
        <td><b>${esc(ag.name)}</b></td>
        <td class="mono" style="color:var(--muted)">${esc(ag.domain)}</td>
        <td><span class="badge ${cls}">${esc(ag.health)}</span></td>
      </tr>`;
    }).join("");
    body.innerHTML = `
      <div class="inspector-box">
        <table>
          <thead><tr><th>ID</th><th>Agent</th><th>Domain</th><th>Final Health</th></tr></thead>
          <tbody>${rows}</tbody>
        </table>
      </div>`;
  }
}

function selectEvent(id, scrollIntoView) {
  state.selectedId = id;
  renderTimeline();
  renderLog();
  renderRightPane();
  if (scrollIntoView) {
    const tr = document.querySelector(`#log-tbody tr[data-id="${id}"]`);
    if (tr) tr.scrollIntoView({ block: "center", behavior: "smooth" });
    const marker = document.querySelector(`#timeline-svg [data-id="${id}"]`);
    if (marker) {
      const scroller = document.getElementById("timeline-scroll");
      const box = marker.getBBox();
      scroller.scrollTo({ left: Math.max(0, box.x - scroller.clientWidth / 2), behavior: "smooth" });
    }
  }
}

function stepSelection(delta) {
  if (state.filtered.length === 0) return;
  const idx = state.filtered.findIndex(e => e.id === state.selectedId);
  let next = idx === -1 ? (delta > 0 ? 0 : state.filtered.length - 1) : idx + delta;
  next = Math.max(0, Math.min(state.filtered.length - 1, next));
  selectEvent(state.filtered[next].id, true);
}

document.getElementById("search-box").oninput = (e) => {
  state.search = e.target.value;
  applyFiltersAndRender();
};
document.getElementById("scale-mode").onchange = (e) => {
  state.scaleMode = e.target.value;
  renderTimeline();
};
document.getElementById("btn-zoom-in").onclick = () => { state.zoom = Math.min(12, state.zoom * 1.4); renderTimeline(); };
document.getElementById("btn-zoom-out").onclick = () => { state.zoom = Math.max(0.5, state.zoom / 1.4); renderTimeline(); };
document.getElementById("btn-zoom-reset").onclick = () => { state.zoom = 1; renderTimeline(); };
document.getElementById("btn-prev").onclick = () => stepSelection(-1);
document.getElementById("btn-next").onclick = () => stepSelection(1);
document.getElementById("btn-theme").onclick = () => {
  const cur = document.documentElement.getAttribute("data-theme");
  document.documentElement.setAttribute("data-theme", cur === "light" ? "dark" : "light");
};

document.querySelectorAll(".tab").forEach(tab => {
  tab.onclick = () => {
    document.querySelectorAll(".tab").forEach(t => t.classList.remove("active"));
    tab.classList.add("active");
    state.activeTab = tab.getAttribute("data-tab");
    renderRightPane();
  };
});

window.addEventListener("keydown", (e) => {
  if (document.activeElement && document.activeElement.tagName === "INPUT") return;
  if (e.key === "ArrowLeft") { e.preventDefault(); stepSelection(-1); }
  else if (e.key === "ArrowRight") { e.preventDefault(); stepSelection(1); }
  else if (e.key === "f" || e.key === "F") {
    const failEv = DATA.events.find(ev => ev.cat === "FAIL");
    if (failEv) selectEvent(failEv.id, true);
  }
});

window.addEventListener("resize", () => renderTimeline());

initHeader();
initFilters();
renderCounters();
const initialFail = DATA.events.find(e => e.cat === "FAIL");
state.selectedId = initialFail ? initialFail.id : (DATA.events.length ? DATA.events[0].id : null);
applyFiltersAndRender();
</script>
</body>
</html>
"""


def render_html(payload: dict[str, Any]) -> str:
    """Render a standalone offline HTML document for a visualization payload."""
    # Prevent </script> inside JSON strings from prematurely closing the script tag
    json_blob = json.dumps(payload, separators=(",", ":")).replace("</", "<\\/")
    safe_title = (
        str(payload.get("title") or "Causim")
        .replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
    )
    return HTML_TEMPLATE.replace("__TITLE__", safe_title).replace("__PAYLOAD_JSON__", json_blob)


def generate_viz_html(
    report_path: Path | None,
    trace_path: Path | None,
    out_path: Path,
    title: str = "",
    replay_cmd: str = "",
) -> dict[str, Any]:
    """Load report/trace JSON files, build payload, and write standalone HTML."""
    report = _load_json(report_path) if report_path else None
    trace = _load_json(trace_path) if trace_path else None
    payload = build_viz_payload(
        report=report,
        trace=trace,
        title=title,
        replay_cmd=replay_cmd,
        report_path=str(report_path) if report_path else "",
        trace_path=str(trace_path) if trace_path else "",
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(render_html(payload), encoding="utf-8")
    return payload


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate a standalone offline HTML causal timeline from a Causim report and/or Perfetto trace."
    )
    parser.add_argument("--report", default="", help="Path to causim.report.v1 JSON report")
    parser.add_argument("--trace", default="", help="Path to Perfetto JSON trace")
    parser.add_argument("-o", "--out", default="", help="Output HTML file path")
    parser.add_argument("--title", default="", help="Custom timeline page title")
    parser.add_argument("--replay-cmd", default="", help="Custom replay command shown in banner")
    parser.add_argument("--open", action="store_true", help="Open generated HTML in default browser")
    args = parser.parse_args(argv)

    report_path = Path(args.report).resolve() if args.report else None
    trace_path = Path(args.trace).resolve() if args.trace else None

    if not report_path and not trace_path:
        print("[causim viz] Error: pass at least one of --report or --trace.", file=sys.stderr)
        return 2
    if report_path and not report_path.is_file():
        print(f"[causim viz] Error: report file not found: {report_path}", file=sys.stderr)
        return 2
    if trace_path and not trace_path.is_file():
        print(f"[causim viz] Error: trace file not found: {trace_path}", file=sys.stderr)
        return 2

    if args.out:
        out_path = Path(args.out).resolve()
    else:
        anchor = report_path or trace_path
        assert anchor is not None
        out_path = anchor.with_suffix(".html")

    payload = generate_viz_html(
        report_path=report_path,
        trace_path=trace_path,
        out_path=out_path,
        title=args.title,
        replay_cmd=args.replay_cmd,
    )
    summary = payload["summary"]
    print(
        f"[causim viz] wrote {out_path} "
        f"(seed={summary['seed']}, status={summary['status']}, "
        f"events={summary['total_events']}, lanes={len(payload['lanes'])})"
    )
    if args.open:
        webbrowser.open(out_path.as_uri())
    return 0


if __name__ == "__main__":
    sys.exit(main())
