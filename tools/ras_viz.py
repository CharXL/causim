#!/usr/bin/env python3
"""Generate a standalone interactive HTML/SVG SoC IP Topology Fault Propagation Replayer
from a detbus Perfetto JSON trace and a declarative topology JSON file."""

import argparse
import json
import sys
from pathlib import Path


HTML_TEMPLATE = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>__TITLE__ — deterministic-bus RAS Visualizer</title>
<style>
  :root {
    --bg: #0d1117;
    --panel: #161b22;
    --border: #30363d;
    --text: #e6edf3;
    --muted: #8b949e;
    --healthy: #2ea043;
    --ce: #d29922;
    --ue: #f85149;
    --isolated: #6e7681;
    --resetting: #58a6ff;
    --accent: #a371f7;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    background: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, monospace;
    display: flex;
    flex-direction: column;
    height: 100vh;
    overflow: hidden;
  }
  header {
    padding: 12px 20px;
    background: var(--panel);
    border-bottom: 1px solid var(--border);
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 16px;
  }
  header h1 {
    margin: 0;
    font-size: 16px;
    font-weight: 600;
  }
  .meta-badges {
    display: flex;
    gap: 10px;
    flex-wrap: wrap;
    font-size: 12px;
  }
  .badge {
    padding: 4px 10px;
    border-radius: 999px;
    border: 1px solid var(--border);
    background: #0d1117;
  }
  .badge.ok { border-color: var(--healthy); color: #3fb950; }
  .badge.fail { border-color: var(--ue); color: #ff7b72; }
  .reason-bar {
    padding: 8px 20px;
    font-size: 13px;
    background: rgba(248, 81, 73, 0.12);
    border-bottom: 1px solid rgba(248, 81, 73, 0.35);
    color: #ffa198;
    display: none;
  }
  .reason-bar.show { display: block; }
  main {
    flex: 1;
    display: grid;
    grid-template-columns: 1fr 380px;
    min-height: 0;
  }
  .canvas-wrap {
    position: relative;
    display: flex;
    flex-direction: column;
    padding: 16px;
    overflow: hidden;
  }
  .legend {
    display: flex;
    gap: 14px;
    flex-wrap: wrap;
    font-size: 12px;
    color: var(--muted);
    margin-bottom: 10px;
  }
  .legend span { display: inline-flex; align-items: center; gap: 6px; }
  .dot { width: 10px; height: 10px; border-radius: 50%; display: inline-block; }
  svg#topo {
    flex: 1;
    width: 100%;
    height: 100%;
    background: radial-gradient(circle at 50% 45%, #131924 0%, #0d1117 100%);
    border: 1px solid var(--border);
    border-radius: 10px;
  }
  .sidebar {
    border-left: 1px solid var(--border);
    background: var(--panel);
    display: flex;
    flex-direction: column;
    min-height: 0;
  }
  .sidebar-header {
    padding: 10px 14px;
    border-bottom: 1px solid var(--border);
    font-size: 13px;
    font-weight: 600;
    display: flex;
    justify-content: space-between;
  }
  .event-list {
    flex: 1;
    overflow-y: auto;
    padding: 6px;
    font-size: 12px;
  }
  .ev-item {
    padding: 6px 8px;
    border-radius: 6px;
    cursor: pointer;
    border: 1px solid transparent;
    margin-bottom: 4px;
    display: grid;
    grid-template-columns: 62px 84px 1fr;
    gap: 6px;
    align-items: center;
  }
  .ev-item:hover { background: #1f2630; }
  .ev-item.active {
    background: #1f2937;
    border-color: var(--resetting);
  }
  .ev-item.fail {
    background: rgba(248, 81, 73, 0.16);
    border-color: var(--ue);
  }
  .ev-ts { color: var(--muted); font-variant-numeric: tabular-nums; }
  .ev-agent { color: #79c0ff; font-weight: 600; overflow: hidden; text-overflow: ellipsis; }
  .ev-desc { color: var(--text); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  footer {
    padding: 10px 20px;
    background: var(--panel);
    border-top: 1px solid var(--border);
    display: flex;
    align-items: center;
    gap: 10px;
  }
  button {
    background: #21262d;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 6px 12px;
    cursor: pointer;
    font-size: 12px;
  }
  button:hover { background: #30363d; }
  input[type=range] { flex: 1; accent-color: var(--resetting); }
  .node-box { transition: stroke 0.18s ease, fill 0.18s ease; }
  .edge-line { transition: stroke 0.18s ease, stroke-width 0.18s ease; }
</style>
</head>
<body>
<header>
  <h1>__TITLE__ <span style="color:#8b949e;font-weight:400;">(deterministic-bus RAS Visualizer)</span></h1>
  <div class="meta-badges" id="metaBadges"></div>
</header>
<div class="reason-bar" id="reasonBar"></div>
<main>
  <div class="canvas-wrap">
    <div class="legend">
      <span><i class="dot" style="background:var(--healthy)"></i>HEALTHY</span>
      <span><i class="dot" style="background:var(--ce)"></i>DEGRADED_CE</span>
      <span><i class="dot" style="background:var(--ue)"></i>FAULT_UE / POISON</span>
      <span><i class="dot" style="background:var(--isolated)"></i>ISOLATED</span>
      <span><i class="dot" style="background:var(--resetting)"></i>RESETTING</span>
      <span><i class="dot" style="background:var(--accent)"></i>Active Causal Flow</span>
    </div>
    <svg id="topo" viewBox="0 0 __WIDTH__ __HEIGHT__"></svg>
  </div>
  <aside class="sidebar">
    <div class="sidebar-header">
      <span>Deterministic Event Timeline</span>
      <span id="evCounter" style="color:var(--muted)">0 / 0</span>
    </div>
    <div class="event-list" id="eventList"></div>
  </aside>
</main>
<footer>
  <button id="btnPlay">▶ Play</button>
  <button id="btnPrev">◀ Step</button>
  <button id="btnNext">Step ▶</button>
  <button id="btnFail">⚡ Jump to End/Fail</button>
  <input type="range" id="scrubber" min="0" max="0" value="0" />
  <span id="timeLabel" style="font-size:12px;color:var(--muted);min-width:120px;text-align:right;">t = 0 ns</span>
</footer>

<script>
const TOPO = __TOPO_JSON__;
const DATA = __DATA_JSON__;

const HEALTH_COLOR = {
  HEALTHY:     { stroke: '#2ea043', fill: '#0f2417', text: '#3fb950' },
  DEGRADED_CE: { stroke: '#d29922', fill: '#2b220c', text: '#e3b341' },
  FAULT_UE:    { stroke: '#f85149', fill: '#331114', text: '#ff7b72' },
  ISOLATED:    { stroke: '#6e7681', fill: '#1c2128', text: '#8b949e' },
  RESETTING:   { stroke: '#58a6ff', fill: '#10233a', text: '#79c0ff' }
};

const meta = DATA.meta || {};
const events = DATA.events || [];
const nodesById = Object.fromEntries(TOPO.nodes.map(n => [n.id, n]));

const badges = document.getElementById('metaBadges');
const isOk = meta.status === 'OK';
badges.innerHTML = `
  <span class="badge ${isOk ? 'ok' : 'fail'}">STATUS: ${meta.status || 'UNKNOWN'}</span>
  <span class="badge">SEED: ${meta.seed ?? '-'}</span>
  <span class="badge">STEPS: ${meta.steps ?? 0}</span>
  <span class="badge">TIME: ${meta.now_ns ?? 0} ns</span>
`;
if (!isOk && meta.reason) {
  const rb = document.getElementById('reasonBar');
  rb.textContent = `FAILURE: ${meta.reason}`;
  rb.classList.add('show');
}

const svg = document.getElementById('topo');
const NS = 'http://www.w3.org/2000/svg';

function el(tag, attrs = {}, parent = svg) {
  const e = document.createElementNS(NS, tag);
  for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, String(v));
  parent.appendChild(e);
  return e;
}

const defs = el('defs');
const mkArrow = (id, color) => {
  const m = el('marker', {
    id, viewBox: '0 0 10 10', refX: '8', refY: '5',
    markerWidth: '6', markerHeight: '6', orient: 'auto-start-reverse'
  }, defs);
  el('path', { d: 'M 0 1 L 10 5 L 0 9 z', fill: color }, m);
};
mkArrow('arrow-idle', '#484f58');
mkArrow('arrow-flow', '#a371f7');
mkArrow('arrow-fault', '#f85149');

const edgeLayer = el('g');
const flowLayer = el('g');
const nodeLayer = el('g');

const NODE_W = 156, NODE_H = 74;
function nodeCenter(id) {
  const n = nodesById[id];
  return n ? { x: n.x + NODE_W / 2, y: n.y + NODE_H / 2 } : null;
}

const linkEls = TOPO.links.map(lk => {
  const a = nodeCenter(lk.from), b = nodeCenter(lk.to);
  if (!a || !b) return null;
  const line = el('line', {
    x1: a.x, y1: a.y, x2: b.x, y2: b.y,
    stroke: '#30363d', 'stroke-width': 2,
    'marker-end': 'url(#arrow-idle)', class: 'edge-line'
  }, edgeLayer);
  const mx = (a.x + b.x) / 2, my = (a.y + b.y) / 2;
  el('text', {
    x: mx, y: my - 5, fill: '#6e7681', 'font-size': 10,
    'text-anchor': 'middle'
  }, edgeLayer).textContent = lk.label || '';
  return { lk, line };
}).filter(Boolean);

const nodeEls = {};
for (const n of TOPO.nodes) {
  const g = el('g', {}, nodeLayer);
  const rect = el('rect', {
    x: n.x, y: n.y, width: NODE_W, height: NODE_H, rx: 10,
    fill: HEALTH_COLOR.HEALTHY.fill, stroke: HEALTH_COLOR.HEALTHY.stroke,
    'stroke-width': 2.5, class: 'node-box'
  }, g);
  el('text', {
    x: n.x + 12, y: n.y + 22, fill: '#e6edf3', 'font-size': 13, 'font-weight': 700
  }, g).textContent = n.label;
  el('text', {
    x: n.x + 12, y: n.y + 38, fill: '#8b949e', 'font-size': 10
  }, g).textContent = `${n.role} [${n.domain}]`;
  const stateTxt = el('text', {
    x: n.x + 12, y: n.y + 58, fill: HEALTH_COLOR.HEALTHY.text,
    'font-size': 11, 'font-weight': 600
  }, g);
  stateTxt.textContent = 'HEALTHY';
  const metricTxt = el('text', {
    x: n.x + NODE_W - 10, y: n.y + 58, fill: '#8b949e',
    'font-size': 10, 'text-anchor': 'end'
  }, g);
  nodeEls[n.id] = { rect, stateTxt, metricTxt };
}

const evList = document.getElementById('eventList');
const rowEls = events.map((ev, idx) => {
  const div = document.createElement('div');
  div.className = 'ev-item' + (ev.cat === 'FAIL' ? ' fail' : '');
  div.innerHTML = `
    <span class="ev-ts">${ev.ts_ns}ns</span>
    <span class="ev-agent">${ev.agent}</span>
    <span class="ev-desc" title="${ev.summary}">${ev.summary}</span>
  `;
  div.onclick = () => { pause(); renderAt(idx); };
  evList.appendChild(div);
  return div;
});

const scrubber = document.getElementById('scrubber');
scrubber.max = Math.max(0, events.length - 1);

let curIdx = Math.max(0, events.length - 1);
let timer = null;

function renderAt(idx) {
  if (events.length === 0) return;
  curIdx = Math.max(0, Math.min(events.length - 1, idx));
  scrubber.value = curIdx;

  const health = {};
  const counters = {};
  const flowPath = {}; // flow_id -> list of agents

  for (const n of TOPO.nodes) {
    health[n.id] = 'HEALTHY';
    counters[n.id] = {};
  }

  for (let i = 0; i <= curIdx; i++) {
    const ev = events[i];
    if (ev.cat === 'IP_HEALTH' && ev.to_health) {
      health[ev.agent] = ev.to_health;
    }
    if (ev.cat === 'counter' && ev.counter_name) {
      if (!counters[ev.agent]) counters[ev.agent] = {};
      counters[ev.agent][ev.counter_name] = ev.counter_val;
    }
    if (ev.flow_id && ev.flow_id > 0) {
      if (!flowPath[ev.flow_id]) flowPath[ev.flow_id] = [];
      const arr = flowPath[ev.flow_id];
      if (arr.length === 0 || arr[arr.length - 1] !== ev.agent) {
        arr.push(ev.agent);
      }
    }
  }

  for (const n of TOPO.nodes) {
    const st = health[n.id] || 'HEALTHY';
    const c = HEALTH_COLOR[st] || HEALTH_COLOR.HEALTHY;
    const ne = nodeEls[n.id];
    ne.rect.setAttribute('fill', c.fill);
    ne.rect.setAttribute('stroke', c.stroke);
    ne.stateTxt.textContent = st;
    ne.stateTxt.setAttribute('fill', c.text);

    const cEntries = Object.entries(counters[n.id] || {});
    ne.metricTxt.textContent = cEntries.length
      ? cEntries.map(([k, v]) => `${k.replace(/.*_/, '')}:${v}`).join(' ')
      : '';
  }

  /* Render active causal flow hops on topology */
  while (flowLayer.firstChild) flowLayer.removeChild(flowLayer.firstChild);
  const curEv = events[curIdx];
  const activeFlowId = curEv.flow_id || 0;

  for (const [fidStr, path] of Object.entries(flowPath)) {
    const fid = Number(fidStr);
    const isCurrent = (fid === activeFlowId);
    for (let k = 0; k + 1 < path.length; k++) {
      const a = nodeCenter(path[k]), b = nodeCenter(path[k + 1]);
      if (!a || !b) continue;
      const isFault = (health[path[k]] === 'FAULT_UE' || health[path[k + 1]] === 'FAULT_UE');
      el('line', {
        x1: a.x, y1: a.y, x2: b.x, y2: b.y,
        stroke: isFault ? '#f85149' : '#a371f7',
        'stroke-width': isCurrent ? 4.5 : 2.5,
        'stroke-dasharray': isCurrent ? '8 4' : 'none',
        'marker-end': isFault ? 'url(#arrow-fault)' : 'url(#arrow-flow)',
        opacity: isCurrent ? 1.0 : 0.55
      }, flowLayer);
    }
  }

  /* Highlight active node */
  if (curEv && nodeEls[curEv.agent]) {
    nodeEls[curEv.agent].rect.setAttribute('stroke-width', '4.5');
  }
  for (const n of TOPO.nodes) {
    if (!curEv || n.id !== curEv.agent) {
      nodeEls[n.id].rect.setAttribute('stroke-width', '2.5');
    }
  }

  document.getElementById('evCounter').textContent = `${curIdx + 1} / ${events.length}`;
  document.getElementById('timeLabel').textContent = `t = ${curEv.ts_ns} ns`;

  rowEls.forEach((r, i) => r.classList.toggle('active', i === curIdx));
  if (rowEls[curIdx]) {
    rowEls[curIdx].scrollIntoView({ block: 'nearest' });
  }
}

function pause() {
  if (timer) {
    clearInterval(timer);
    timer = null;
    document.getElementById('btnPlay').textContent = '▶ Play';
  }
}

document.getElementById('btnPlay').onclick = () => {
  if (timer) {
    pause();
  } else {
    if (curIdx >= events.length - 1) curIdx = 0;
    document.getElementById('btnPlay').textContent = '⏸ Pause';
    timer = setInterval(() => {
      if (curIdx + 1 >= events.length) { pause(); return; }
      renderAt(curIdx + 1);
    }, 350);
  }
};
document.getElementById('btnPrev').onclick = () => { pause(); renderAt(curIdx - 1); };
document.getElementById('btnNext').onclick = () => { pause(); renderAt(curIdx + 1); };
document.getElementById('btnFail').onclick = () => { pause(); renderAt(events.length - 1); };
scrubber.oninput = (e) => { pause(); renderAt(Number(e.target.value)); };

renderAt(curIdx);
</script>
</body>
</html>
"""


def extract_timeline(trace_data: dict) -> dict:
    raw_events = trace_data.get("traceEvents", [])
    meta = trace_data.get("detbusMeta", {})
    pid_to_agent = {}
    for ev in raw_events:
        if ev.get("ph") == "M" and ev.get("name") == "process_name":
            pid_to_agent[ev.get("pid")] = ev.get("args", {}).get("name", "AGENT")

    timeline = []
    for ev in raw_events:
        ph = ev.get("ph")
        cat = ev.get("cat", "")
        if ph == "M" or cat == "sched":
            continue
        args = ev.get("args", {})
        agent = args.get("agent") or pid_to_agent.get(ev.get("pid"), "AGENT")
        ts_ns = int(round(float(ev.get("ts", 0.0)) * 1000.0))
        flow_id = int(ev.get("id", args.get("flow_id", 0)) or 0)
        item = {
            "ts_ns": ts_ns,
            "step": int(args.get("step", 0)),
            "agent": agent,
            "cat": cat,
            "ph": ph,
            "name": ev.get("name", ""),
            "flow_id": flow_id,
            "summary": ev.get("name", ""),
        }
        if cat == "IP_HEALTH":
            item["to_health"] = args.get("to", "HEALTHY")
            item["summary"] = f"{args.get('from')} -> {args.get('to')} ({args.get('reason', '')})"
        elif cat == "counter":
            item["counter_name"] = ev.get("name", "val")
            item["counter_val"] = int(args.get("value", 0))
            item["summary"] = f"{ev.get('name')} = {args.get('value')}"
        elif cat == "flow":
            item["summary"] = f"[flow #{flow_id}] {ev.get('name')}"
        timeline.append(item)

    return {"meta": meta, "events": timeline}


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate interactive HTML/SVG RAS IP topology visualizer from detbus trace"
    )
    parser.add_argument("--topology", required=True, help="Path to soc_topology.json")
    parser.add_argument("--trace", required=True, help="Path to Perfetto JSON trace from detbus")
    parser.add_argument("--out", required=True, help="Output standalone HTML path")
    args = parser.parse_args()

    topo = json.loads(Path(args.topology).read_text(encoding="utf-8"))
    trace_data = json.loads(Path(args.trace).read_text(encoding="utf-8"))
    compact = extract_timeline(trace_data)

    html = (
        HTML_TEMPLATE.replace("__TITLE__", topo.get("title", "SoC RAS Topology"))
        .replace("__WIDTH__", str(topo.get("width", 960)))
        .replace("__HEIGHT__", str(topo.get("height", 520)))
        .replace("__TOPO_JSON__", json.dumps(topo))
        .replace("__DATA_JSON__", json.dumps(compact))
    )

    out_path = Path(args.out)
    out_path.write_text(html, encoding="utf-8")
    print(
        f"[detbus ras_viz] wrote {out_path} "
        f"(nodes={len(topo.get('nodes', []))}, events={len(compact['events'])})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
