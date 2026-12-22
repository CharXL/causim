#!/usr/bin/env python3
"""Unified Causim CLI (tools/causim_cli.py).

Single ergonomic entrypoint across all Causim backends (standalone, zephyr-nsi,
and qemu/custom) using only the Python standard library:

  causim init    - Scaffold a ready-to-build DST harness project + causim.json
  causim build   - Configure and compile the project declared in causim.json
  causim run     - Run one deterministic seed or replay a .script regression
  causim sweep   - Parallel multi-seed fuzzing with automatic failure capture
  causim fuzz    - Coverage & state-space guided corpus exploration
  causim shrink  - Delta-Debugging minimization of the latest/given failure report
  causim replay  - Replay one or all archived .script regressions
  causim viz     - Generate an offline interactive HTML causal timeline
  causim status  - Inspect resolved project manifest, artifacts, and regressions
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import shlex
import shutil
import subprocess
import sys
import webbrowser
from pathlib import Path
from typing import Any

try:
    from tools.causim_viz import generate_viz_html
    from tools.sanitizer_parse import detect_crash, enrich_crash_report, sanitizer_env
except ImportError:
    from causim_viz import generate_viz_html
    from sanitizer_parse import detect_crash, enrich_crash_report, sanitizer_env

TOOLS_DIR = Path(__file__).resolve().parent
CAUSIM_ROOT = TOOLS_DIR.parent
MANIFEST_NAME = "causim.json"


# =============================================================================
# 1. Project Manifest (causim.json) Discovery & Resolution
# =============================================================================


def find_manifest(start_dir: Path | None = None) -> Path | None:
    cur = (start_dir or Path.cwd()).resolve()
    for candidate in (cur, *cur.parents):
        p = candidate / MANIFEST_NAME
        if p.is_file():
            return p
    return None


def load_manifest(config_arg: str | None) -> tuple[dict[str, Any], Path]:
    if config_arg:
        p = Path(config_arg).resolve()
        if not p.is_file():
            raise FileNotFoundError(f"Manifest not found: {p}")
        with p.open("r", encoding="utf-8") as fp:
            return json.load(fp), p.parent

    found = find_manifest()
    if found:
        with found.open("r", encoding="utf-8") as fp:
            return json.load(fp), found.parent

    return {}, Path.cwd().resolve()


def resolve_path(base_dir: Path, raw: str | None) -> Path | None:
    if not raw:
        return None
    p = Path(os.path.expandvars(raw)).expanduser()
    if not p.is_absolute():
        p = (base_dir / p).resolve()
    return p


def parse_env_pairs(pairs: list[str] | None) -> dict[str, str]:
    out: dict[str, str] = {}
    for item in pairs or []:
        if "=" not in item:
            raise ValueError(f"Invalid --env value '{item}'; expected KEY=VALUE")
        k, v = item.split("=", 1)
        out[k] = v
    return out


def detect_backend(base_dir: Path) -> str:
    if (base_dir / "prj.conf").is_file():
        return "zephyr-nsi"
    cmake_file = base_dir / "CMakeLists.txt"
    if cmake_file.is_file():
        try:
            text = cmake_file.read_text(encoding="utf-8", errors="ignore")
            if "find_package(Zephyr" in text:
                return "zephyr-nsi"
        except OSError:
            pass
    return "standalone"


def build_runtime_cfg(
    args: argparse.Namespace,
    manifest: dict[str, Any],
    base_dir: Path,
) -> dict[str, Any]:
    backend = getattr(args, "backend", None) or manifest.get("backend") or detect_backend(base_dir)
    if backend not in ("standalone", "zephyr-nsi", "qemu", "custom"):
        raise ValueError(
            f"Unsupported backend '{backend}'; expected standalone, zephyr-nsi, qemu, or custom"
        )

    raw_bin = getattr(args, "bin", None) or manifest.get("binary") or ""
    if not raw_bin and backend == "zephyr-nsi":
        raw_bin = "build/zephyr/zephyr.exe"
    binary = str(resolve_path(base_dir, raw_bin)) if raw_bin else ""

    mode = getattr(args, "mode", None)
    if mode is None:
        mode = str(manifest.get("mode", ""))

    cmd_template = getattr(args, "cmd_template", None)
    if cmd_template is None:
        cmd_template = str(manifest.get("cmd_template", ""))

    raw_profile = getattr(args, "profile", None)
    if raw_profile:
        profile_p = resolve_path(Path.cwd(), raw_profile)
        profile = str(profile_p) if profile_p else ""
    elif manifest.get("profile"):
        profile_p = resolve_path(base_dir, str(manifest["profile"]))
        profile = str(profile_p) if profile_p else ""
    else:
        profile = ""
    if profile and not Path(profile).is_file():
        raise FileNotFoundError(f"Profile config not found: {profile}")

    state_dir = resolve_path(base_dir, manifest.get("state_dir", ".causim"))
    regressions_dir = resolve_path(base_dir, manifest.get("regressions_dir", "regressions"))

    env = os.environ.copy()
    for k, v in (manifest.get("env") or {}).items():
        env[str(k)] = os.path.expandvars(str(v))
    for k, v in parse_env_pairs(getattr(args, "env", None)).items():
        env[k] = v

    return {
        "name": str(manifest.get("name", base_dir.name)),
        "backend": backend,
        "native_sim": backend == "zephyr-nsi",
        "binary": binary,
        "mode": mode,
        "profile": profile,
        "cmd_template": cmd_template,
        "default_seeds": int(manifest.get("default_seeds", 200)),
        "default_jobs": int(manifest.get("default_jobs", 0) or (os.cpu_count() or 4)),
        "isolate": bool(manifest.get("isolate", False)),
        "state_dir": state_dir,
        "regressions_dir": regressions_dir,
        "base_dir": base_dir,
        "env": env,
        "env_overrides": parse_env_pairs(getattr(args, "env", None)),
        "build": manifest.get("build") or {},
    }


def load_regression_script(path: Path) -> dict[str, Any]:
    text = path.read_text(encoding="utf-8").strip()
    if not text:
        raise ValueError(f"Empty script file: {path}")
    if text.startswith("{"):
        doc = json.loads(text)
        script = doc.get("script")
        if script is None and "script_csv" in doc:
            script = [int(x) for x in str(doc["script_csv"]).split(",") if x.strip()]
        return {
            "seed": int(doc.get("seed", 1)),
            "script": [int(x) for x in (script or [])],
            "mode": str(doc.get("mode", "")),
            "profile": str(doc.get("profile", "")),
            "reason": str(doc.get("reason", "")),
            "env": doc.get("env") or {},
            "name": path.stem,
        }
    # Plain CSV fallback (e.g. "0,0,2,1")
    script = [int(x) for x in text.split(",") if x.strip()]
    return {
        "seed": 1,
        "script": script,
        "mode": "",
        "profile": "",
        "reason": "",
        "env": {},
        "name": path.stem,
    }


def build_single_cmd(
    cfg: dict[str, Any],
    seed: int,
    script_csv: str | None = None,
    mode_override: str | None = None,
    report_path: str | None = None,
    trace_path: str | None = None,
    profile_override: str | None = None,
) -> list[str]:
    binary = cfg["binary"]
    mode = cfg["mode"] if mode_override is None else mode_override
    profile = cfg["profile"] if profile_override is None else profile_override
    cmd_template = cfg["cmd_template"]

    if cmd_template:
        rendered = cmd_template.format(
            bin=binary,
            mode=mode or "",
            seed=seed,
            count=1,
            script=script_csv or "",
            report=report_path or "",
            trace=trace_path or "",
            profile=profile or "",
        )
        return shlex.split(rendered)

    if not binary:
        raise ValueError("No target binary configured. Pass --bin <path> or set 'binary' in causim.json.")

    if cfg["native_sim"]:
        cmd = [binary, f"--causim-seed={seed}"]
        if profile:
            cmd.append(f"--causim-config={profile}")
        if script_csv is not None:
            cmd.append(f"--causim-script={script_csv}")
        if report_path:
            cmd.append(f"--causim-report={report_path}")
        if trace_path:
            cmd.append(f"--causim-trace={trace_path}")
        return cmd

    cmd = [binary]
    if mode:
        cmd.extend(["--mode", mode])
    cmd.extend(["--seed", str(seed)])
    if profile:
        cmd.extend(["--causim-config", profile])
    if script_csv is not None:
        cmd.extend(["--script", script_csv])
    if report_path:
        cmd.extend(["--report", report_path])
    if trace_path:
        cmd.extend(["--trace", trace_path])
    return cmd


# =============================================================================
# 2. Scaffolding Templates (`causim init`)
# =============================================================================


STANDALONE_CMAKE = """\
cmake_minimum_required(VERSION 3.16)
project(__CAUSIM_NAME__ C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CAUSIM_ROOT "__CAUSIM_ROOT__" CACHE PATH "Path to causim repository")
set(CAUSIM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CAUSIM_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CAUSIM_ENABLE_FIBERS OFF CACHE BOOL "" FORCE)

add_subdirectory("${CAUSIM_ROOT}" "${CMAKE_BINARY_DIR}/causim_subbuild")

add_executable(__CAUSIM_NAME__ src/main.c)
target_link_libraries(__CAUSIM_NAME__ PRIVATE causim)
target_compile_options(__CAUSIM_NAME__ PRIVATE -Wall -Wextra -Werror -Wpedantic)
"""

STANDALONE_MAIN_C = """\
/*
 * Causim standalone DST harness skeleton generated by `causim init`.
 *
 * Modes:
 *   --mode clean     : Properly reserves critical capacity (100% PASS)
 *   --mode bug_demo  : Intentionally starves critical class (demonstrates
 *                      `causim sweep --auto-shrink` + `causim replay`)
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "causim/causim.h"

#define POOL_CAP     4U
#define CRIT_RESERVE 1U

typedef struct harness_ctx {
    causim_pool_oracle_t pool;
    causim_fault_gate_t  stall_gate;
    bool                 bug_demo;
    bool                 consumer_stalled;
    uint32_t             low_in_use;
    uint64_t             q[POOL_CAP];
    causim_pool_class_t  q_cls[POOL_CAP];
    uint32_t             q_head;
    uint32_t             q_count;
    uint64_t             next_id;
} harness_ctx_t;

static void push_evt(causim_sim_t *sim, harness_ctx_t *h, causim_pool_class_t cls) {
    uint64_t id = ++h->next_id;
    bool quota_block = (!h->bug_demo && cls == CAUSIM_POOL_LOW &&
                        h->low_in_use >= (POOL_CAP - CRIT_RESERVE));
    bool ok = false;
    if (!quota_block && h->q_count < POOL_CAP) {
        uint32_t idx = (h->q_head + h->q_count) % POOL_CAP;
        h->q[idx] = id;
        h->q_cls[idx] = cls;
        h->q_count++;
        if (cls == CAUSIM_POOL_LOW) {
            h->low_in_use++;
        }
        ok = true;
    }
    (void)causim_pool_oracle_on_alloc(&h->pool, sim, id, cls, ok);
}

static void pop_evt(causim_sim_t *sim, harness_ctx_t *h) {
    if (h->consumer_stalled || h->q_count == 0U) {
        return;
    }
    uint64_t id = h->q[h->q_head];
    if (h->q_cls[h->q_head] == CAUSIM_POOL_LOW && h->low_in_use > 0U) {
        h->low_in_use--;
    }
    h->q_head = (h->q_head + 1U) % POOL_CAP;
    h->q_count--;
    (void)causim_pool_oracle_on_free(&h->pool, sim, id);
}

static void act_low(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    push_evt(sim, (harness_ctx_t *)arg, CAUSIM_POOL_LOW);
}

static void act_crit(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    push_evt(sim, (harness_ctx_t *)arg, CAUSIM_POOL_CRITICAL);
}

static void act_drain(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    pop_evt(sim, (harness_ctx_t *)arg);
}

static void act_toggle_stall(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    harness_ctx_t *h = (harness_ctx_t *)arg;
    if (!h->consumer_stalled) {
        if (causim_fault_gate_should_fire(&h->stall_gate, sim)) {
            h->consumer_stalled = true;
        }
    } else {
        h->consumer_stalled = false;
    }
}

static void on_step(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)arg;
    (void)causim_sim_step_to_ns(sim, (step + 1ULL) * 1000000ULL);
}

static int run_one(uint64_t seed, bool bug_demo, const char *script_csv,
                   const char *config_path, const char *report_path,
                   const char *trace_path) {
    causim_config_t cfg = causim_config_default();
    cfg.enable_trace = (trace_path != NULL && trace_path[0] != '\\0');
    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    if (!sim) {
        return 2;
    }

    harness_ctx_t h;
    memset(&h, 0, sizeof(h));
    h.bug_demo = bug_demo;
    causim_pool_oracle_init(&h.pool, "shared_pool", POOL_CAP, CRIT_RESERVE);
    causim_fault_gate_init_prob(&h.stall_gate, "consumer_stall", 350000U, 0ULL, 0ULL);

    causim_scenario_t sc;
    causim_scenario_init(&sc, sim, "__CAUSIM_NAME__");
    causim_scenario_attach_gate(&sc, &h.stall_gate);
    causim_scenario_set_step_hook(&sc, on_step, &h);
    if (report_path && report_path[0] != '\\0') {
        causim_scenario_set_checkpoint_report(&sc, report_path);
    }

    const causim_scenario_action_cfg_t actions[] = {
        { .name = "emit_low",     .weight = 45U, .run = act_low,          .ctx = &h },
        { .name = "emit_crit",    .weight = 20U, .run = act_crit,         .ctx = &h },
        { .name = "drain",        .weight = 25U, .run = act_drain,        .ctx = &h },
        { .name = "toggle_stall", .weight = 10U, .is_fault = true,
          .run = act_toggle_stall, .ctx = &h },
    };
    for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
        causim_scenario_add_action(&sc, &actions[i]);
    }
    if (config_path && config_path[0] != '\\0') {
        if (causim_scenario_apply_config_file(&sc, config_path) != CAUSIM_OK) {
            causim_sim_fail(sim, CAUSIM_ERR_INVALID_ARG,
                            "Failed to apply --causim-config=%s", config_path);
        }
    }

    if (script_csv && script_csv[0] != '\\0') {
        uint32_t ids[512];
        size_t n = 0;
        if (causim_script_parse_csv(script_csv, ids, 512U, &n) == CAUSIM_OK) {
            (void)causim_scenario_run_script(&sc, ids, n);
        } else {
            causim_sim_fail(sim, CAUSIM_ERR_INVALID_ARG, "Invalid --script CSV");
        }
    } else {
        (void)causim_scenario_run(&sc, 40ULL);
    }

    if (!causim_sim_is_failed(sim)) {
        h.consumer_stalled = false;
        while (h.q_count > 0U) {
            pop_evt(sim, &h);
        }
        (void)causim_pool_oracle_assert_drained(&h.pool, sim);
    }

    if (report_path && report_path[0] != '\\0') {
        (void)causim_report_export_json(sim, &sc, report_path);
    }
    if (trace_path && trace_path[0] != '\\0') {
        (void)causim_trace_export_perfetto(causim_sim_trace(sim), trace_path);
    }

    causim_run_result_t r = causim_sim_result(sim);
    causim_sim_destroy(sim);
    if (r.status != CAUSIM_OK) {
        fprintf(stderr, "[FAIL] seed=%llu reason=%s\\n",
                (unsigned long long)seed, r.reason);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    uint64_t seed = 1ULL;
    uint64_t fuzz = 1ULL;
    bool bug_demo = false;
    const char *script_csv = NULL;
    const char *config_path = NULL;
    const char *report_path = NULL;
    const char *trace_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) {
            fuzz = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            bug_demo = (strcmp(m, "bug_demo") == 0);
        } else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
            script_csv = argv[++i];
        } else if ((strcmp(argv[i], "--causim-config") == 0 ||
                    strcmp(argv[i], "--profile") == 0) && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report_path = argv[++i];
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        }
    }

    for (uint64_t k = 0; k < fuzz; k++) {
        int rc = run_one(seed + k, bug_demo, script_csv, config_path, report_path, trace_path);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}
"""

ZEPHYR_NSI_CMAKE = """\
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(__CAUSIM_NAME__)

target_sources(app PRIVATE src/main.c)
"""

ZEPHYR_NSI_PRJ_CONF = """\
# SPDX-License-Identifier: Apache-2.0
CONFIG_CAUSIM_NSI=y
CONFIG_CAUSIM_NSI_DEFAULT_SEED=1
CONFIG_NATIVE_SIM_SLOWDOWN_TO_REAL_TIME=n
CONFIG_PRINTK=y
CONFIG_LOG=y
CONFIG_LOG_MODE_IMMEDIATE=y
CONFIG_ASSERT=y
"""

ZEPHYR_NSI_MAIN_C = """\
/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Causim Zephyr native_sim DST harness skeleton generated by `causim init`.
 *
 * Set CAUSIM_MODE=bug_demo to intentionally trigger critical-slot starvation
 * and verify `causim sweep --auto-shrink` + `causim replay`.
 */

#include <zephyr/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "causim_nsi.h"

#define POOL_CAP     4U
#define CRIT_RESERVE 1U

struct fw_evt {
    void               *fifo_reserved;
    uint64_t            id;
    causim_pool_class_t cls;
};

K_MEM_SLAB_DEFINE_STATIC(fw_evt_slab, sizeof(struct fw_evt), POOL_CAP, 8);
K_FIFO_DEFINE(fw_evt_fifo);

typedef struct {
    causim_pool_oracle_t pool;
    causim_fault_gate_t  stall_gate;
    bool                 bug_demo;
    bool                 stalled;
    uint32_t             low_in_use;
    uint64_t             next_id;
} fw_ctx_t;

static fw_ctx_t g_ctx;

static void drain_one(causim_sim_t *sim) {
    if (g_ctx.stalled) {
        return;
    }
    struct fw_evt *ev = (struct fw_evt *)k_fifo_get(&fw_evt_fifo, K_NO_WAIT);
    if (!ev) {
        return;
    }
    uint64_t id = ev->id;
    if (ev->cls == CAUSIM_POOL_LOW && g_ctx.low_in_use > 0U) {
        g_ctx.low_in_use--;
    }
    k_mem_slab_free(&fw_evt_slab, ev);
    (void)causim_pool_oracle_on_free(&g_ctx.pool, sim, id);
}

static void submit_one(causim_sim_t *sim, causim_pool_class_t cls) {
    uint64_t id = ++g_ctx.next_id;
    struct fw_evt *ev = NULL;
    bool blocked = (!g_ctx.bug_demo && cls == CAUSIM_POOL_LOW &&
                    g_ctx.low_in_use >= (POOL_CAP - CRIT_RESERVE));
    bool ok = false;
    if (!blocked && k_mem_slab_alloc(&fw_evt_slab, (void **)&ev, K_NO_WAIT) == 0) {
        ev->id = id;
        ev->cls = cls;
        if (cls == CAUSIM_POOL_LOW) {
            g_ctx.low_in_use++;
        }
        k_fifo_put(&fw_evt_fifo, ev);
        ok = true;
    }
    (void)causim_pool_oracle_on_alloc(&g_ctx.pool, sim, id, cls, ok);
}

static void act_low(causim_sim_t *sim, uint64_t step, void *arg) {
    ARG_UNUSED(step);
    ARG_UNUSED(arg);
    submit_one(sim, CAUSIM_POOL_LOW);
}

static void act_crit(causim_sim_t *sim, uint64_t step, void *arg) {
    ARG_UNUSED(step);
    ARG_UNUSED(arg);
    submit_one(sim, CAUSIM_POOL_CRITICAL);
}

static void act_drain(causim_sim_t *sim, uint64_t step, void *arg) {
    ARG_UNUSED(step);
    ARG_UNUSED(arg);
    drain_one(sim);
}

static void act_stall(causim_sim_t *sim, uint64_t step, void *arg) {
    ARG_UNUSED(step);
    ARG_UNUSED(arg);
    if (!g_ctx.stalled && causim_fault_gate_should_fire(&g_ctx.stall_gate, sim)) {
        g_ctx.stalled = true;
    } else {
        g_ctx.stalled = false;
    }
}

static void on_step(causim_sim_t *sim, uint64_t step, void *arg) {
    ARG_UNUSED(sim);
    ARG_UNUSED(step);
    ARG_UNUSED(arg);
    k_sleep(K_MSEC(1));
    (void)causim_nsi_sync_now();
}

int main(void) {
    memset(&g_ctx, 0, sizeof(g_ctx));
    const char *mode = getenv("CAUSIM_MODE");
    g_ctx.bug_demo = (mode != NULL && strcmp(mode, "bug_demo") == 0);

    causim_sim_t *sim = causim_nsi_init(0ULL, NULL);
    causim_pool_oracle_init(&g_ctx.pool, "fw_evt_slab", POOL_CAP, CRIT_RESERVE);
    causim_fault_gate_init_prob(&g_ctx.stall_gate, "stall_gate", 350000U, 0ULL, 0ULL);

    causim_scenario_t sc;
    causim_scenario_init(&sc, sim, "__CAUSIM_NAME__");
    causim_scenario_attach_gate(&sc, &g_ctx.stall_gate);
    causim_scenario_set_step_hook(&sc, on_step, &g_ctx);

    static const causim_scenario_action_cfg_t actions[] = {
        { .name = "emit_low",     .weight = 45U, .run = act_low,   .ctx = &g_ctx },
        { .name = "emit_crit",    .weight = 20U, .run = act_crit,  .ctx = &g_ctx },
        { .name = "drain",        .weight = 25U, .run = act_drain, .ctx = &g_ctx },
        { .name = "toggle_stall", .weight = 10U, .is_fault = true, .run = act_stall, .ctx = &g_ctx },
    };
    for (size_t i = 0; i < ARRAY_SIZE(actions); i++) {
        causim_scenario_add_action(&sc, &actions[i]);
    }

    (void)causim_nsi_run_scenario(&sc, 40ULL);

    if (!causim_sim_is_failed(sim)) {
        g_ctx.stalled = false;
        while (k_fifo_peek_head(&fw_evt_fifo) != NULL) {
            drain_one(sim);
        }
        (void)causim_pool_oracle_assert_drained(&g_ctx.pool, sim);
    }

    causim_run_result_t r = causim_nsi_finish(NULL);
    if (r.status != CAUSIM_OK) {
        printk("[FAIL] seed=%llu reason=%s\\n", (unsigned long long)r.seed, r.reason);
        exit(1);
    }
    printk("[PASS] seed=%llu\\n", (unsigned long long)r.seed);
    exit(0);
    return 0;
}
"""

QEMU_WRAPPER_SH = """\
#!/usr/bin/env bash
# Starter QEMU Co-Sim wrapper for Causim CLI.
# Replace this script body with your causim_cosim host + QEMU guest launch command.
# Expected arguments from causim.json cmd_template:
#   --seed <N> [--script <csv>] [--report <path>] [--trace <path>]
set -euo pipefail
echo "[causim qemu wrapper] args: $*"
echo "Edit run_cosim.sh to launch your QEMU guest + causim_cosim host binary." >&2
exit 2
"""

GITIGNORE_TMPL = """\
build/
.causim/
*.json
!causim.json
"""


# =============================================================================
# 3. Subcommand Implementations
# =============================================================================


def cmd_init(args: argparse.Namespace) -> int:
    target = Path(args.dir).resolve()
    name = args.name or target.name.replace("-", "_")
    causim_root = Path(args.causim_root).resolve() if args.causim_root else CAUSIM_ROOT

    if target.exists() and any(target.iterdir()) and not args.force:
        print(
            f"[causim init] Error: target directory '{target}' is not empty (pass --force to overwrite).",
            file=sys.stderr,
        )
        return 2

    target.mkdir(parents=True, exist_ok=True)
    (target / "regressions").mkdir(exist_ok=True)
    (target / "regressions" / ".gitkeep").write_text("", encoding="utf-8")
    (target / ".gitignore").write_text(GITIGNORE_TMPL, encoding="utf-8")

    if args.backend == "standalone":
        (target / "src").mkdir(exist_ok=True)
        (target / "CMakeLists.txt").write_text(
            STANDALONE_CMAKE.replace("__CAUSIM_NAME__", name).replace(
                "__CAUSIM_ROOT__", str(causim_root)
            ),
            encoding="utf-8",
        )
        (target / "src" / "main.c").write_text(
            STANDALONE_MAIN_C.replace("__CAUSIM_NAME__", name),
            encoding="utf-8",
        )
        manifest = {
            "schema": "causim.project.v1",
            "name": name,
            "backend": "standalone",
            "binary": f"build/{name}",
            "mode": "clean",
            "cmd_template": "",
            "default_seeds": 200,
            "default_jobs": 0,
            "isolate": False,
            "env": {},
            "state_dir": ".causim",
            "regressions_dir": "regressions",
            "build": {
                "source_dir": ".",
                "build_dir": "build",
                "causim_root": str(causim_root),
            },
        }
    elif args.backend == "zephyr-nsi":
        (target / "src").mkdir(exist_ok=True)
        (target / "CMakeLists.txt").write_text(
            ZEPHYR_NSI_CMAKE.replace("__CAUSIM_NAME__", name),
            encoding="utf-8",
        )
        (target / "prj.conf").write_text(ZEPHYR_NSI_PRJ_CONF, encoding="utf-8")
        (target / "src" / "main.c").write_text(
            ZEPHYR_NSI_MAIN_C.replace("__CAUSIM_NAME__", name),
            encoding="utf-8",
        )
        manifest = {
            "schema": "causim.project.v1",
            "name": name,
            "backend": "zephyr-nsi",
            "binary": "build/zephyr/zephyr.exe",
            "mode": "",
            "cmd_template": "",
            "default_seeds": 200,
            "default_jobs": 0,
            "isolate": True,
            "env": {"CAUSIM_MODE": "clean"},
            "state_dir": ".causim",
            "regressions_dir": "regressions",
            "build": {
                "source_dir": ".",
                "build_dir": "build",
                "board": "native_sim/native/64",
                "zephyr_base": os.environ.get("ZEPHYR_BASE", ""),
                "causim_root": str(causim_root),
            },
        }
    else:  # qemu
        wrapper = target / "run_cosim.sh"
        wrapper.write_text(QEMU_WRAPPER_SH, encoding="utf-8")
        wrapper.chmod(0o755)
        manifest = {
            "schema": "causim.project.v1",
            "name": name,
            "backend": "qemu",
            "binary": "./run_cosim.sh",
            "mode": "",
            "cmd_template": "{bin} --seed {seed} --script {script} --report {report} --trace {trace}",
            "default_seeds": 50,
            "default_jobs": 2,
            "isolate": True,
            "env": {},
            "state_dir": ".causim",
            "regressions_dir": "regressions",
            "build": {
                "causim_root": str(causim_root),
            },
        }

    (target / MANIFEST_NAME).write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )

    print(f"[causim init] Created {args.backend} harness '{name}' at {target}")
    print(f"  Next steps:")
    print(f"    cd {target}")
    if args.backend in ("standalone", "zephyr-nsi"):
        print(f"    causim build")
        print(f"    causim sweep --seeds 200")
    else:
        print(f"    # Edit run_cosim.sh, then run: causim sweep --seeds 20")
    return 0


def cmd_build(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    bcfg = cfg["build"]

    src_dir = resolve_path(base_dir, bcfg.get("source_dir", "."))
    build_dir = resolve_path(base_dir, args.build_dir or bcfg.get("build_dir", "build"))
    causim_root = resolve_path(base_dir, bcfg.get("causim_root", str(CAUSIM_ROOT)))

    assert src_dir is not None and build_dir is not None and causim_root is not None

    if args.clean and build_dir.exists():
        shutil.rmtree(build_dir)

    gen = ["-G", "Ninja"] if shutil.which("ninja") else []
    env = cfg["env"].copy()

    if cfg["backend"] == "standalone":
        configure_cmd = [
            "cmake",
            "-S", str(src_dir),
            "-B", str(build_dir),
            *gen,
            f"-DCAUSIM_ROOT={causim_root}",
            f"-DCMAKE_BUILD_TYPE={args.build_type}",
            f"-DCAUSIM_ENABLE_SANITIZERS={'ON' if args.sanitizers else 'OFF'}",
            f"-DCAUSIM_ENABLE_COVERAGE={'ON' if args.coverage else 'OFF'}",
        ]
    elif cfg["backend"] == "zephyr-nsi":
        zephyr_base = args.zephyr_base or bcfg.get("zephyr_base") or env.get("ZEPHYR_BASE", "")
        if not zephyr_base:
            print(
                "[causim build] Error: ZEPHYR_BASE not set. Pass --zephyr-base or set ZEPHYR_BASE env / causim.json.",
                file=sys.stderr,
            )
            return 2
        env["ZEPHYR_BASE"] = str(zephyr_base)
        env.setdefault("ZEPHYR_TOOLCHAIN_VARIANT", "host")
        board = bcfg.get("board", "native_sim/native/64")
        cmake_file = src_dir / "CMakeLists.txt"
        cmake_has_nsi_mod = False
        if cmake_file.is_file():
            try:
                cmake_text = cmake_file.read_text(encoding="utf-8", errors="ignore")
                cmake_has_nsi_mod = "backends/zephyr_nsi" in cmake_text
            except OSError:
                cmake_has_nsi_mod = False

        configure_cmd = [
            "cmake",
            "-S", str(src_dir),
            "-B", str(build_dir),
            *gen,
            f"-DBOARD={board}",
            "-DUSER_CACHE_DIR=/tmp/zephyr_cache",
        ]
        if not cmake_has_nsi_mod:
            configure_cmd.append(
                f"-DZEPHYR_EXTRA_MODULES={causim_root / 'backends' / 'zephyr_nsi'}"
            )
        if args.sanitizers:
            configure_cmd.append("-DCONFIG_ASAN=y")
            configure_cmd.append("-DCONFIG_UBSAN=y")
        if args.coverage:
            configure_cmd.append("-DCONFIG_CAUSIM_NSI_COVERAGE=y")
    else:
        print(
            f"[causim build] Backend '{cfg['backend']}' has no default CMake build step.",
            file=sys.stderr,
        )
        return 2

    print(f"[causim build] Configuring ({cfg['backend']}) -> {build_dir}")
    rc = subprocess.run(configure_cmd, env=env).returncode
    if rc != 0:
        return rc

    jobs = str(args.jobs or (os.cpu_count() or 4))
    build_cmd = ["cmake", "--build", str(build_dir), "-j", jobs]
    print(f"[causim build] Building with -j{jobs}")
    proc = subprocess.run(build_cmd, env=env)
    if proc.returncode != 0 and args.sanitizers:
        print(
            "[causim build] Hint: if linking failed on missing libasan/libubsan, install the "
            "sanitizer runtime packages (e.g. 'sudo dnf install libasan libubsan' on RHEL/Fedora "
            "or 'sudo apt install libasan8 libubsan1' on Debian/Ubuntu).",
            file=sys.stderr,
        )
    return proc.returncode


def cmd_run(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    state_dir: Path = cfg["state_dir"]
    state_dir.mkdir(parents=True, exist_ok=True)

    seed = args.seed
    script_csv = args.script
    mode_override = None
    profile_override = None
    env = cfg["env"].copy()

    if args.replay:
        reg = load_regression_script(Path(args.replay))
        if args.seed is None:
            seed = reg["seed"]
        if script_csv is None and reg["script"]:
            script_csv = ",".join(str(x) for x in reg["script"])
        if reg["mode"] and args.mode is None:
            mode_override = reg["mode"]
        if reg.get("profile") and args.profile is None and Path(reg["profile"]).is_file():
            profile_override = reg["profile"]
        for k, v in reg["env"].items():
            if str(k) not in cfg["env_overrides"]:
                env[str(k)] = str(v)

    if seed is None:
        seed = 1

    report_path = None
    if args.report is not None:
        report_path = args.report or str(state_dir / "last_report.json")
    trace_path = None
    if args.trace is not None:
        trace_path = args.trace or str(state_dir / "last_trace.json")

    cmd = build_single_cmd(
        cfg,
        seed=seed,
        script_csv=script_csv,
        mode_override=mode_override,
        report_path=report_path,
        trace_path=trace_path,
        profile_override=profile_override,
    )
    if args.verbose:
        print(f"[causim run] exec: {' '.join(shlex.quote(c) for c in cmd)}")
    run_env = sanitizer_env(env)
    if report_path:
        proc = subprocess.run(cmd, env=run_env, capture_output=True, text=True)
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        if proc.returncode != 0:
            enrich_crash_report(report_path, seed, proc.returncode, proc.stdout + proc.stderr)
        return proc.returncode
    proc = subprocess.run(cmd, env=run_env)
    return proc.returncode


def _invoke_shrink(
    cfg: dict[str, Any],
    report_path: Path,
    match_reason: str,
    max_trials: int,
    out_script: Path | None,
    out_report: Path | None,
    out_trace: Path | None,
    match_sanitizer: bool = True,
    match_bucket: str = "",
) -> int:
    cmd = [
        sys.executable,
        str(TOOLS_DIR / "shrink_runner.py"),
        "--bin", cfg["binary"],
        "--report", str(report_path),
    ]
    if cfg["native_sim"]:
        cmd.append("--native-sim")
    if cfg["mode"]:
        cmd.extend(["--mode", cfg["mode"]])
    if cfg.get("profile"):
        cmd.extend(["--profile", cfg["profile"]])
    if cfg["cmd_template"]:
        cmd.extend(["--cmd-template", cfg["cmd_template"]])
    if match_bucket:
        cmd.extend(["--match-bucket", match_bucket])
    elif match_reason:
        cmd.extend(["--match-reason", match_reason])
    elif match_sanitizer:
        cmd.append("--match-sanitizer")
    if max_trials > 0:
        cmd.extend(["--max-trials", str(max_trials)])
    if out_script:
        cmd.extend(["--out-script", str(out_script)])
    if out_report:
        cmd.extend(["--out-report", str(out_report)])
    if out_trace:
        cmd.extend(["--out-trace", str(out_trace)])

    rc = subprocess.run(cmd, env=sanitizer_env(cfg["env"])).returncode
    if rc == 0 and out_script and out_script.is_file():
        env_overrides = cfg.get("env_overrides") or {}
        if env_overrides:
            try:
                doc = json.loads(out_script.read_text(encoding="utf-8"))
                doc["env"] = env_overrides
                out_script.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
            except (OSError, json.JSONDecodeError):
                pass
    return rc


def cmd_sweep(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    if not cfg["binary"] and not cfg["cmd_template"]:
        print(
            "[causim sweep] Error: no binary configured. Pass --bin or configure causim.json.",
            file=sys.stderr,
        )
        return 2

    state_dir: Path = cfg["state_dir"]
    state_dir.mkdir(parents=True, exist_ok=True)
    fail_report = state_dir / "last_failure.json"
    fail_trace = state_dir / "last_trace.json"
    triage_dir = state_dir / "triage"
    triage_json = triage_dir / "triage.json"
    for stale in (fail_report, fail_trace, triage_json):
        if stale.exists():
            stale.unlink()

    seeds = args.seeds if args.seeds is not None else cfg["default_seeds"]
    jobs = args.jobs if args.jobs is not None else cfg["default_jobs"]
    continue_on_fail = bool(args.continue_on_fail or (args.max_failures and args.max_failures > 0))

    cmd = [
        sys.executable,
        str(TOOLS_DIR / "seed_runner.py"),
        "--bin", cfg["binary"],
        "--seeds", str(seeds),
        "--start-seed", str(args.start_seed),
        "--jobs", str(jobs),
        "--batch", str(args.batch),
        "--report-on-fail", str(fail_report),
    ]
    if args.trace_on_fail:
        cmd.extend(["--trace-on-fail", str(fail_trace)])
    if cfg.get("profile"):
        cmd.extend(["--profile", cfg["profile"]])
    if cfg["native_sim"]:
        cmd.append("--native-sim")
    elif args.isolate or cfg["isolate"]:
        cmd.append("--isolate")
    if cfg["mode"]:
        cmd.extend(["--mode", cfg["mode"]])
    if cfg["cmd_template"]:
        cmd.extend(["--cmd-template", cfg["cmd_template"]])
    if continue_on_fail:
        cmd.append("--continue-on-fail")
        cmd.extend(["--triage-dir", str(triage_dir)])
        if args.max_failures and args.max_failures > 0:
            cmd.extend(["--max-failures", str(args.max_failures)])

    rc = subprocess.run(cmd, env=cfg["env"]).returncode

    meta = {
        "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "name": cfg["name"],
        "backend": cfg["backend"],
        "binary": cfg["binary"],
        "mode": cfg["mode"],
        "profile": cfg.get("profile", ""),
        "env_overrides": parse_env_pairs(args.env),
        "seeds": seeds,
        "start_seed": args.start_seed,
        "passed": rc == 0,
        "failure_report": str(fail_report) if fail_report.exists() else "",
        "failure_trace": str(fail_trace) if fail_trace.exists() else "",
        "triage": str(triage_json) if triage_json.is_file() else "",
    }
    (state_dir / "last_run.json").write_text(
        json.dumps(meta, indent=2) + "\n", encoding="utf-8"
    )

    if rc != 0 and (args.auto_shrink or args.save_regression is not None):
        if continue_on_fail and triage_json.is_file():
            triage_doc = json.loads(triage_json.read_text(encoding="utf-8"))
            buckets = triage_doc.get("buckets") or []
            if not buckets:
                return rc
            reg_dir: Path = cfg["regressions_dir"]
            if args.save_regression is not None:
                reg_dir.mkdir(parents=True, exist_ok=True)
            prefix = (args.save_regression or "bug").removesuffix(".script")
            print(f"[causim sweep] Auto-shrinking {len(buckets)} unique bug bucket(s)...")
            for b in buckets:
                b_idx = int(b.get("index", 1))
                b_rep = Path(b.get("report") or "")
                if not b_rep.is_file() or b_rep.stat().st_size == 0:
                    continue
                if args.save_regression is not None:
                    b_out_script = reg_dir / f"{prefix}_b{b_idx:02d}.script"
                else:
                    b_out_script = triage_dir / f"bucket_{b_idx:02d}.script"
                b_out_rep = triage_dir / f"bucket_{b_idx:02d}_shrunk.json"
                b_out_tr = (triage_dir / f"bucket_{b_idx:02d}_shrunk_trace.json") if args.trace_on_fail else None
                b_rc = _invoke_shrink(
                    cfg,
                    report_path=b_rep,
                    match_reason=args.match_reason or "",
                    match_bucket="" if args.match_reason else str(b.get("bucket_id") or ""),
                    max_trials=args.max_trials,
                    out_script=b_out_script,
                    out_report=b_out_rep,
                    out_trace=b_out_tr,
                )
                if b_rc == 0:
                    b["shrunk_script"] = str(b_out_script)
                    b["shrunk_report"] = str(b_out_rep) if b_out_rep.is_file() else ""
                    if b_out_tr and b_out_tr.is_file():
                        b["shrunk_trace"] = str(b_out_tr)
                    try:
                        sdoc = json.loads(b_out_script.read_text(encoding="utf-8"))
                        b["shrunk_steps"] = int(sdoc.get("shrunk_steps", len(sdoc.get("script") or [])))
                    except (OSError, json.JSONDecodeError, ValueError):
                        pass
                    if b_idx == 1:
                        shutil.copyfile(b_out_script, state_dir / "last_min.script")
                        if b_out_rep.is_file():
                            shutil.copyfile(b_out_rep, state_dir / "last_shrunk.json")
                        if b_out_tr and b_out_tr.is_file():
                            shutil.copyfile(b_out_tr, state_dir / "last_shrunk_trace.json")
            triage_json.write_text(json.dumps(triage_doc, indent=2) + "\n", encoding="utf-8")
            return rc

        if not fail_report.exists() or fail_report.stat().st_size == 0:
            print(
                "[causim sweep] Target failed but did not emit a JSON report; skipping auto-shrink.",
                file=sys.stderr,
            )
            return rc

        out_script = state_dir / "last_min.script"
        out_report = state_dir / "last_shrunk.json"
        if args.save_regression is not None:
            reg_dir = cfg["regressions_dir"]
            reg_dir.mkdir(parents=True, exist_ok=True)
            reg_name = args.save_regression
            if not reg_name:
                try:
                    rep_seed = json.loads(fail_report.read_text(encoding="utf-8")).get("seed", "fail")
                except (OSError, json.JSONDecodeError):
                    rep_seed = "fail"
                reg_name = f"seed_{rep_seed}"
            if not reg_name.endswith(".script"):
                reg_name += ".script"
            out_script = reg_dir / reg_name

        print("[causim sweep] Auto-shrinking first failing seed...")
        shrink_rc = _invoke_shrink(
            cfg,
            report_path=fail_report,
            match_reason=args.match_reason or "",
            max_trials=args.max_trials,
            out_script=out_script,
            out_report=out_report,
            out_trace=(state_dir / "last_shrunk_trace.json") if args.trace_on_fail else None,
        )
        if shrink_rc == 0:
            print(f"[causim sweep] Replay minimal repro with: causim run --replay {out_script}")

    return rc


def cmd_fuzz(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    if not cfg["binary"] and not cfg["cmd_template"]:
        print(
            "[causim fuzz] Error: no binary configured. Pass --bin or configure causim.json.",
            file=sys.stderr,
        )
        return 2

    state_dir: Path = cfg["state_dir"]
    state_dir.mkdir(parents=True, exist_ok=True)
    guided_dir = state_dir / "guided"
    guided_dir.mkdir(parents=True, exist_ok=True)
    fail_report = state_dir / "last_failure.json"
    fail_trace = state_dir / "last_trace.json"
    triage_json = guided_dir / "triage.json"
    for stale in (fail_report, fail_trace, triage_json):
        if stale.exists():
            stale.unlink()

    jobs = args.jobs if args.jobs is not None else cfg["default_jobs"]
    continue_on_fail = bool(args.continue_on_fail or (args.max_failures and args.max_failures > 0))

    cmd = [
        sys.executable,
        str(TOOLS_DIR / "guided_runner.py"),
        "--bin", cfg["binary"],
        "--runs", str(args.runs),
        "--init-seeds", str(args.init_seeds),
        "--start-seed", str(args.start_seed),
        "--fuzzer-seed", str(args.fuzzer_seed),
        "--max-script-len", str(args.max_steps),
        "--jobs", str(jobs),
        "--out-dir", str(guided_dir),
        "--report-on-fail", str(fail_report),
    ]
    if args.trace_on_fail:
        cmd.extend(["--trace-on-fail", str(fail_trace)])
    if cfg.get("profile"):
        cmd.extend(["--profile", cfg["profile"]])
    if cfg["native_sim"]:
        cmd.append("--native-sim")
    if cfg["mode"]:
        cmd.extend(["--mode", cfg["mode"]])
    if cfg["cmd_template"]:
        cmd.extend(["--cmd-template", cfg["cmd_template"]])
    if args.corpus_in:
        cmd.extend(["--corpus-in", str(resolve_path(Path.cwd(), args.corpus_in))])
    if continue_on_fail:
        cmd.append("--continue-on-fail")
        if args.max_failures and args.max_failures > 0:
            cmd.extend(["--max-failures", str(args.max_failures)])

    rc = subprocess.run(cmd, env=cfg["env"]).returncode

    stats_path = guided_dir / "stats.json"
    meta = {
        "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "name": cfg["name"],
        "backend": cfg["backend"],
        "binary": cfg["binary"],
        "mode": cfg["mode"],
        "profile": cfg.get("profile", ""),
        "env_overrides": parse_env_pairs(args.env),
        "seeds": args.runs,
        "start_seed": args.start_seed,
        "passed": rc == 0,
        "failure_report": str(fail_report) if fail_report.exists() else "",
        "failure_trace": str(fail_trace) if fail_trace.exists() else "",
        "triage": str(triage_json) if triage_json.is_file() else "",
        "guided_stats": str(stats_path) if stats_path.is_file() else "",
    }
    (state_dir / "last_run.json").write_text(
        json.dumps(meta, indent=2) + "\n", encoding="utf-8"
    )

    if rc != 0 and (args.auto_shrink or args.save_regression is not None):
        if continue_on_fail and triage_json.is_file():
            triage_doc = json.loads(triage_json.read_text(encoding="utf-8"))
            buckets = triage_doc.get("buckets") or []
            reg_dir: Path = cfg["regressions_dir"]
            if args.save_regression is not None:
                reg_dir.mkdir(parents=True, exist_ok=True)
            prefix = (args.save_regression or "guided").removesuffix(".script")
            print(f"[causim fuzz] Auto-shrinking {len(buckets)} unique bug bucket(s)...")
            for b in buckets:
                b_idx = int(b.get("index", 1))
                b_rep = Path(b.get("report") or "")
                if not b_rep.is_file() or b_rep.stat().st_size == 0:
                    continue
                if args.save_regression is not None:
                    b_out_script = reg_dir / f"{prefix}_b{b_idx:02d}.script"
                else:
                    b_out_script = guided_dir / f"bucket_{b_idx:02d}.script"
                b_out_rep = guided_dir / f"bucket_{b_idx:02d}_shrunk.json"
                b_out_tr = (guided_dir / f"bucket_{b_idx:02d}_shrunk_trace.json") if args.trace_on_fail else None
                b_rc = _invoke_shrink(
                    cfg,
                    report_path=b_rep,
                    match_reason=args.match_reason or "",
                    match_bucket="" if args.match_reason else str(b.get("bucket_id") or ""),
                    max_trials=args.max_trials,
                    out_script=b_out_script,
                    out_report=b_out_rep,
                    out_trace=b_out_tr,
                )
                if b_rc == 0:
                    b["shrunk_script"] = str(b_out_script)
                    b["shrunk_report"] = str(b_out_rep) if b_out_rep.is_file() else ""
                    if b_out_tr and b_out_tr.is_file():
                        b["shrunk_trace"] = str(b_out_tr)
                    if b_idx == 1:
                        shutil.copyfile(b_out_script, state_dir / "last_min.script")
                        if b_out_rep.is_file():
                            shutil.copyfile(b_out_rep, state_dir / "last_shrunk.json")
                        if b_out_tr and b_out_tr.is_file():
                            shutil.copyfile(b_out_tr, state_dir / "last_shrunk_trace.json")
            triage_json.write_text(json.dumps(triage_doc, indent=2) + "\n", encoding="utf-8")
            return rc

        if not fail_report.exists() or fail_report.stat().st_size == 0:
            print(
                "[causim fuzz] Target failed without emitting a JSON report; skipping auto-shrink.",
                file=sys.stderr,
            )
            return rc

        out_script = state_dir / "last_min.script"
        out_report = state_dir / "last_shrunk.json"
        if args.save_regression is not None:
            reg_dir = cfg["regressions_dir"]
            reg_dir.mkdir(parents=True, exist_ok=True)
            reg_name = args.save_regression or "guided_bug"
            if not reg_name.endswith(".script"):
                reg_name += ".script"
            out_script = reg_dir / reg_name

        print("[causim fuzz] Auto-shrinking discovered failure...")
        shrink_rc = _invoke_shrink(
            cfg,
            report_path=fail_report,
            match_reason=args.match_reason or "",
            max_trials=args.max_trials,
            out_script=out_script,
            out_report=out_report,
            out_trace=(state_dir / "last_shrunk_trace.json") if args.trace_on_fail else None,
        )
        if shrink_rc == 0:
            print(f"[causim fuzz] Replay minimal repro with: causim run --replay {out_script}")

    return rc


def cmd_shrink(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    state_dir: Path = cfg["state_dir"]
    state_dir.mkdir(parents=True, exist_ok=True)

    report_path = Path(args.report) if args.report else (state_dir / "last_failure.json")
    if not report_path.is_file():
        print(
            f"[causim shrink] Error: failure report not found at '{report_path}'. "
            "Run `causim sweep` first or pass --report <path>.",
            file=sys.stderr,
        )
        return 2

    # Inherit mode / profile / env overrides from the last failing sweep when shrinking default report
    if not args.report:
        last_run = state_dir / "last_run.json"
        if last_run.is_file():
            try:
                meta = json.loads(last_run.read_text(encoding="utf-8"))
                if args.mode is None and meta.get("mode"):
                    cfg["mode"] = str(meta["mode"])
                if not args.profile and meta.get("profile") and Path(meta["profile"]).is_file():
                    cfg["profile"] = str(meta["profile"])
                for k, v in (meta.get("env_overrides") or {}).items():
                    if k not in cfg["env_overrides"]:
                        cfg["env"][str(k)] = str(v)
                        cfg["env_overrides"][str(k)] = str(v)
            except (OSError, json.JSONDecodeError):
                pass

    out_script: Path | None = None
    if args.save_regression:
        reg_dir: Path = cfg["regressions_dir"]
        reg_dir.mkdir(parents=True, exist_ok=True)
        fname = args.save_regression if args.save_regression.endswith(".script") else f"{args.save_regression}.script"
        out_script = reg_dir / fname
    elif args.out_script:
        out_script = Path(args.out_script)
    else:
        out_script = state_dir / "last_min.script"

    out_report = Path(args.out_report) if args.out_report else (state_dir / "last_shrunk.json")
    out_trace = Path(args.out_trace) if args.out_trace else None

    return _invoke_shrink(
        cfg,
        report_path=report_path,
        match_reason=args.match_reason or "",
        max_trials=args.max_trials,
        out_script=out_script,
        out_report=out_report,
        out_trace=out_trace,
    )


def cmd_replay(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)

    script_files: list[Path] = []
    if args.scripts:
        for s in args.scripts:
            p = Path(s)
            if p.is_dir():
                script_files.extend(sorted(p.glob("*.script")))
            else:
                script_files.append(p)
    else:
        reg_dir: Path = cfg["regressions_dir"]
        if reg_dir.is_dir():
            script_files = sorted(reg_dir.glob("*.script"))

    if not script_files:
        print("[causim replay] No .script regression files found.")
        return 0

    passed = 0
    failed = 0
    for sf in script_files:
        reg = load_regression_script(sf)
        script_csv = ",".join(str(x) for x in reg["script"])
        mode_override = args.mode if args.mode is not None else (reg["mode"] or cfg["mode"])
        profile_override = cfg["profile"]
        if args.profile is None and reg.get("profile") and Path(reg["profile"]).is_file():
            profile_override = reg["profile"]
        env = cfg["env"].copy()
        for k, v in reg["env"].items():
            if str(k) not in cfg["env_overrides"]:
                env[str(k)] = str(v)

        cmd = build_single_cmd(
            cfg,
            seed=reg["seed"],
            script_csv=script_csv,
            mode_override=mode_override,
            profile_override=profile_override,
        )
        proc = subprocess.run(cmd, capture_output=True, text=True, env=sanitizer_env(env))
        ok = (proc.returncode != 0) if args.expect_fail else (proc.returncode == 0)
        tag = "PASS" if ok else "FAIL"
        if ok:
            passed += 1
        else:
            failed += 1
        crash = detect_crash(proc.returncode, proc.stdout + proc.stderr) if proc.returncode != 0 else None
        crash_tag = f" [{crash.match_token}]" if crash else ""
        print(
            f"  [{tag}] {sf.name} (seed={reg['seed']} steps={len(reg['script'])} rc={proc.returncode}){crash_tag}"
        )
        if not ok and (proc.stderr.strip() or proc.stdout.strip()):
            first_line = (proc.stderr.strip() or proc.stdout.strip()).splitlines()[0]
            print(f"         -> {first_line}")

    print(f"[causim replay] total={len(script_files)} passed={passed} failed={failed}")
    return 0 if failed == 0 else 1


def cmd_status(args: argparse.Namespace) -> int:
    manifest_path = Path(args.config).resolve() if args.config else find_manifest()
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    state_dir: Path = cfg["state_dir"]
    reg_dir: Path = cfg["regressions_dir"]

    print(f"Causim Project : {cfg['name']}")
    print(f"  manifest     : {manifest_path if manifest_path else '(none; CLI-only mode)'}")
    print(f"  backend      : {cfg['backend']}")
    bin_exists = bool(cfg["binary"]) and Path(cfg["binary"]).exists()
    print(f"  binary       : {cfg['binary'] or '(unset)'} ({'found' if bin_exists else 'missing'})")
    if cfg["mode"]:
        print(f"  mode         : {cfg['mode']}")
    if cfg.get("profile"):
        print(f"  profile      : {cfg['profile']}")

    reg_count = len(list(reg_dir.glob("*.script"))) if reg_dir.is_dir() else 0
    print(f"  regressions  : {reg_count} script(s) in {reg_dir}")

    last_run = state_dir / "last_run.json"
    if last_run.is_file():
        meta = json.loads(last_run.read_text(encoding="utf-8"))
        status_str = "PASS" if meta.get("passed") else "FAIL"
        print(
            f"  last_sweep   : {status_str} (seeds={meta.get('seeds')}, at {meta.get('timestamp')})"
        )
        if meta.get("failure_report"):
            print(f"  last_failure : {meta['failure_report']}")
            fp_fail = Path(meta["failure_report"])
            if fp_fail.is_file():
                try:
                    fdoc = json.loads(fp_fail.read_text(encoding="utf-8"))
                    if isinstance(fdoc.get("crash"), dict) and fdoc["crash"].get("summary"):
                        print(f"  last_crash   : {fdoc['crash']['summary']}")
                except (OSError, json.JSONDecodeError):
                    pass
        if meta.get("triage") and Path(meta["triage"]).is_file():
            try:
                tdoc = json.loads(Path(meta["triage"]).read_text(encoding="utf-8"))
                print(
                    f"  last_triage  : {tdoc.get('unique_buckets', 0)} unique bucket(s) "
                    f"from {tdoc.get('total_failures', 0)} failure(s) ({meta['triage']})"
                )
            except (OSError, json.JSONDecodeError):
                pass
        if meta.get("guided_stats") and Path(meta["guided_stats"]).is_file():
            try:
                gdoc = json.loads(Path(meta["guided_stats"]).read_text(encoding="utf-8"))
                print(
                    f"  last_fuzz    : runs={gdoc.get('runs', 0)} corpus={gdoc.get('corpus_size', 0)} "
                    f"edges={gdoc.get('edges_discovered', 0)} states={gdoc.get('states_discovered', 0)} "
                    f"bugs={gdoc.get('unique_bugs', 0)}"
                )
            except (OSError, json.JSONDecodeError):
                pass
    else:
        print("  last_sweep   : (none)")
    return 0


def cmd_viz(args: argparse.Namespace) -> int:
    manifest, base_dir = load_manifest(args.config)
    cfg = build_runtime_cfg(args, manifest, base_dir)
    state_dir: Path = cfg["state_dir"]

    report_path = resolve_path(Path.cwd(), args.report) if args.report else None
    trace_path = resolve_path(Path.cwd(), args.trace) if args.trace else None

    if report_path and not report_path.is_file():
        print(f"[causim viz] Error: report file not found: {report_path}", file=sys.stderr)
        return 2
    if trace_path and not trace_path.is_file():
        print(f"[causim viz] Error: trace file not found: {trace_path}", file=sys.stderr)
        return 2

    # Auto-discover latest artifacts in .causim/ when neither --report nor --trace is provided
    used_shrunk = False
    if report_path is None and trace_path is None:
        shrunk_rep = state_dir / "last_shrunk.json"
        shrunk_tr = state_dir / "last_shrunk_trace.json"
        fail_rep = state_dir / "last_failure.json"
        last_rep = state_dir / "last_report.json"
        last_tr = state_dir / "last_trace.json"

        if not args.raw and shrunk_rep.is_file():
            report_path = shrunk_rep
            used_shrunk = True
            if shrunk_tr.is_file():
                trace_path = shrunk_tr
        elif fail_rep.is_file():
            report_path = fail_rep
            if last_tr.is_file():
                trace_path = last_tr
        elif last_rep.is_file():
            report_path = last_rep
            if last_tr.is_file():
                trace_path = last_tr
        elif last_tr.is_file():
            trace_path = last_tr
        else:
            print(
                "[causim viz] Error: no report or trace found in .causim/.\n"
                "  Run `causim run --report --trace` or `causim sweep --trace-on-fail`, "
                "or pass --report / --trace explicitly.",
                file=sys.stderr,
            )
            return 2

    if args.out:
        out_path = resolve_path(Path.cwd(), args.out)
        assert out_path is not None
    else:
        state_dir.mkdir(parents=True, exist_ok=True)
        out_path = state_dir / "timeline.html"

    # Build a project-aware replay command when not explicitly provided
    replay_cmd = ""
    if used_shrunk and (state_dir / "last_min.script").is_file():
        replay_cmd = f"causim run --replay {state_dir / 'last_min.script'}"
    elif report_path is not None:
        try:
            rep_doc = json.loads(report_path.read_text(encoding="utf-8"))
            parts = ["causim", "run", "--seed", str(rep_doc.get("seed", 1))]
            if cfg["mode"]:
                parts.extend(["--mode", cfg["mode"]])
            script = (rep_doc.get("scenario") or {}).get("action_script") or []
            if script:
                parts.extend(["--script", ",".join(str(int(x)) for x in script)])
            replay_cmd = " ".join(parts)
        except (OSError, json.JSONDecodeError, ValueError):
            replay_cmd = ""

    payload = generate_viz_html(
        report_path=report_path,
        trace_path=trace_path,
        out_path=out_path,
        title=args.title or "",
        replay_cmd=replay_cmd,
    )
    summary = payload["summary"]
    src_desc = ", ".join(
        f"{k}={v}"
        for k, v in (("report", report_path), ("trace", trace_path))
        if v is not None
    )
    print(
        f"[causim viz] Wrote {out_path} ({src_desc})\n"
        f"             seed={summary['seed']} status={summary['status']} "
        f"events={summary['total_events']} lanes={len(payload['lanes'])}"
    )
    if args.open:
        webbrowser.open(out_path.as_uri())
    return 0


# =============================================================================
# 4. Argument Parser
# =============================================================================


def add_common_target_args(p: argparse.ArgumentParser) -> None:
    p.add_argument("-c", "--config", default=None, help="Path to causim.json manifest")
    p.add_argument(
        "--backend",
        choices=["standalone", "zephyr-nsi", "qemu", "custom"],
        default=None,
        help="Override target execution backend",
    )
    p.add_argument("--bin", default=None, help="Override target binary path")
    p.add_argument("--mode", default=None, help="Override --mode argument")
    p.add_argument(
        "--profile",
        default=None,
        help="Declarative JSON scenario/fault profile (--causim-config)",
    )
    p.add_argument("--cmd-template", default=None, help="Override custom command template")
    p.add_argument(
        "--env",
        action="append",
        default=[],
        metavar="KEY=VAL",
        help="Extra environment variable (repeatable)",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="causim",
        description="Unified CLI for Causim Deterministic Simulation Testing",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    # init
    p_init = sub.add_parser("init", help="Scaffold a new Causim DST harness project")
    p_init.add_argument("dir", help="Target directory to create")
    p_init.add_argument(
        "--backend",
        choices=["standalone", "zephyr-nsi", "qemu"],
        default="zephyr-nsi",
        help="Execution backend template (default: zephyr-nsi)",
    )
    p_init.add_argument("--name", default="", help="Project/target name (defaults to dir name)")
    p_init.add_argument("--causim-root", default="", help="Override path to causim repository")
    p_init.add_argument("--force", action="store_true", help="Allow initializing into non-empty dir")
    p_init.set_defaults(func=cmd_init)

    # build
    p_build = sub.add_parser("build", help="Configure and build the harness declared in causim.json")
    add_common_target_args(p_build)
    p_build.add_argument("--build-dir", default="", help="Override build directory")
    p_build.add_argument("--build-type", default="Release", help="CMake build type (standalone)")
    p_build.add_argument("--zephyr-base", default="", help="Override ZEPHYR_BASE (zephyr-nsi)")
    p_build.add_argument("--sanitizers", action="store_true", help="Enable ASan + UBSan")
    p_build.add_argument(
        "--coverage",
        action="store_true",
        help="Enable compiler edge-coverage instrumentation for `causim fuzz`",
    )
    p_build.add_argument("--clean", action="store_true", help="Remove build directory before configuring")
    p_build.add_argument("-j", "--jobs", type=int, default=0, help="Parallel build jobs")
    p_build.set_defaults(func=cmd_build)

    # run
    p_run = sub.add_parser("run", help="Run a single deterministic seed or replay a .script file")
    add_common_target_args(p_run)
    p_run.add_argument("--seed", type=int, default=None, help="Deterministic seed (default: 1)")
    p_run.add_argument("--script", default=None, help="Comma-separated action IDs to replay")
    p_run.add_argument("--replay", default="", help="Replay a causim.regression.v1 .script file")
    p_run.add_argument(
        "--report",
        nargs="?",
        const="",
        default=None,
        help="Export JSON report (optional path, defaults to .causim/last_report.json)",
    )
    p_run.add_argument(
        "--trace",
        nargs="?",
        const="",
        default=None,
        help="Export Perfetto trace (optional path, defaults to .causim/last_trace.json)",
    )
    p_run.add_argument("-v", "--verbose", action="store_true", help="Print resolved command")
    p_run.set_defaults(func=cmd_run)

    # sweep
    p_sweep = sub.add_parser("sweep", help="Parallel multi-seed fuzzing with failure capture")
    add_common_target_args(p_sweep)
    p_sweep.add_argument("--seeds", type=int, default=None, help="Total seeds to execute")
    p_sweep.add_argument("--start-seed", type=int, default=1, help="First seed (default: 1)")
    p_sweep.add_argument("-j", "--jobs", type=int, default=None, help="Parallel worker processes")
    p_sweep.add_argument("--batch", type=int, default=50, help="Seeds per worker batch (standalone)")
    p_sweep.add_argument("--isolate", action="store_true", help="Force 1 seed per process")
    p_sweep.add_argument(
        "--trace-on-fail",
        action="store_true",
        help="Also capture Perfetto trace on first failure into .causim/last_trace.json",
    )
    p_sweep.add_argument(
        "--auto-shrink",
        action="store_true",
        help="Automatically run Delta-Debugging shrinker on first failing seed",
    )
    p_sweep.add_argument("--match-reason", default="", help="Pin auto-shrink to this reason substring")
    p_sweep.add_argument("--max-trials", type=int, default=0, help="Max shrink trials (0=unlimited)")
    p_sweep.add_argument(
        "--continue-on-fail",
        action="store_true",
        help="Classify and deduplicate all failing seeds into unique bug buckets (with per-bucket auto-shrinking)",
    )
    p_sweep.add_argument(
        "--max-failures",
        type=int,
        default=0,
        help="Max failing seeds to classify in --continue-on-fail mode (0=unlimited)",
    )
    p_sweep.add_argument(
        "--save-regression",
        nargs="?",
        const="",
        default=None,
        metavar="NAME",
        help="Auto-shrink failure and save minimal .script into regressions/<NAME>.script",
    )
    p_sweep.set_defaults(func=cmd_sweep)

    # fuzz (coverage & state-space guided exploration)
    p_fuzz = sub.add_parser(
        "fuzz",
        help="Coverage & state-space guided corpus exploration for deep multi-step bugs",
    )
    add_common_target_args(p_fuzz)
    p_fuzz.add_argument("--runs", type=int, default=400, help="Total guided runs budget (default: 400)")
    p_fuzz.add_argument("--init-seeds", type=int, default=16, help="Initial random exploration seeds")
    p_fuzz.add_argument("--start-seed", type=int, default=1, help="First initial seed (default: 1)")
    p_fuzz.add_argument("--fuzzer-seed", type=int, default=1337, help="Deterministic PRNG seed for fuzzer")
    p_fuzz.add_argument("--max-steps", type=int, default=64, help="Maximum mutated script length (default: 64)")
    p_fuzz.add_argument("-j", "--jobs", type=int, default=None, help="Parallel worker processes")
    p_fuzz.add_argument("--corpus-in", default="", help="Warm-start from an existing corpus.json")
    p_fuzz.add_argument("--trace-on-fail", action="store_true", help="Capture Perfetto trace on failure")
    p_fuzz.add_argument("--continue-on-fail", action="store_true", help="Collect and bucket multiple unique bugs")
    p_fuzz.add_argument("--max-failures", type=int, default=0, help="Max failing runs in --continue-on-fail mode")
    p_fuzz.add_argument("--auto-shrink", action="store_true", help="Automatically shrink discovered failure(s)")
    p_fuzz.add_argument("--match-reason", default="", help="Pin auto-shrink to this reason substring")
    p_fuzz.add_argument("--max-trials", type=int, default=0, help="Max shrink trials (0=unlimited)")
    p_fuzz.add_argument(
        "--save-regression",
        nargs="?",
        const="",
        default=None,
        metavar="NAME",
        help="Auto-shrink failure(s) and save minimal .script into regressions/<NAME>.script",
    )
    p_fuzz.set_defaults(func=cmd_fuzz)

    # shrink
    p_shrink = sub.add_parser("shrink", help="Minimize a failing report into a minimal .script")
    add_common_target_args(p_shrink)
    p_shrink.add_argument(
        "--report",
        default="",
        help="Failing JSON report path (defaults to .causim/last_failure.json)",
    )
    p_shrink.add_argument("--match-reason", default="", help="Pin shrinking to this reason substring")
    p_shrink.add_argument("--max-trials", type=int, default=0, help="Max ddmin trials (0=unlimited)")
    p_shrink.add_argument("--out-script", default="", help="Output .script file path")
    p_shrink.add_argument("--out-report", default="", help="Output shrunk JSON report path")
    p_shrink.add_argument("--out-trace", default="", help="Output shrunk Perfetto trace path")
    p_shrink.add_argument(
        "--save-regression",
        default="",
        metavar="NAME",
        help="Save minimal .script into regressions/<NAME>.script",
    )
    p_shrink.set_defaults(func=cmd_shrink)

    # replay
    p_replay = sub.add_parser("replay", help="Replay archived .script regression suite")
    add_common_target_args(p_replay)
    p_replay.add_argument(
        "scripts",
        nargs="*",
        help="Specific .script files or directories (defaults to regressions/*.script)",
    )
    p_replay.add_argument(
        "--expect-fail",
        action="store_true",
        help="Expect scripts to reproduce a failure (useful for bug-hunter verification)",
    )
    p_replay.set_defaults(func=cmd_replay)

    # viz
    p_viz = sub.add_parser(
        "viz",
        help="Generate a standalone offline HTML causal timeline from report/trace JSON",
    )
    add_common_target_args(p_viz)
    p_viz.add_argument("--report", default="", help="Path to causim.report.v1 JSON report")
    p_viz.add_argument("--trace", default="", help="Path to Perfetto JSON trace")
    p_viz.add_argument(
        "-o",
        "--out",
        default="",
        help="Output HTML file path (defaults to .causim/timeline.html)",
    )
    p_viz.add_argument("--title", default="", help="Custom timeline page title")
    p_viz.add_argument(
        "--raw",
        action="store_true",
        help="Prefer un-shrunk .causim/last_failure.json over .causim/last_shrunk.json",
    )
    p_viz.add_argument("--open", action="store_true", help="Open generated HTML in default browser")
    p_viz.set_defaults(func=cmd_viz)

    # status
    p_status = sub.add_parser("status", help="Show resolved causim.json, binary, and artifacts")
    add_common_target_args(p_status)
    p_status.set_defaults(func=cmd_status)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (FileNotFoundError, ValueError) as exc:
        print(f"[causim] Error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
