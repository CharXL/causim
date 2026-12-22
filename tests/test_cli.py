#!/usr/bin/env python3
"""End-to-end test suite for tools/causim_cli.py (Causim Unified CLI)."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT))
from tools.sanitizer_parse import detect_crash, sanitizer_env

CLI = [sys.executable, str(REPO_ROOT / "tools" / "causim_cli.py")]


def run_cli(
    args: list[str],
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    merged_env = os.environ.copy()
    if env:
        merged_env.update(env)
    return subprocess.run(
        [*CLI, *args],
        cwd=str(cwd) if cwd else None,
        env=merged_env,
        capture_output=True,
        text=True,
    )


class TestCausimCli(unittest.TestCase):
    def test_standalone_full_lifecycle(self) -> None:
        """init -> build -> run -> sweep(clean) -> sweep(bug+auto-shrink) -> shrink -> replay -> status."""
        with tempfile.TemporaryDirectory(prefix="causim_cli_standalone_") as tmp:
            proj = Path(tmp) / "demo_fw"

            # 1. init
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((proj / "causim.json").is_file())
            self.assertTrue((proj / "CMakeLists.txt").is_file())
            self.assertTrue((proj / "src" / "main.c").is_file())

            # Re-init without --force must fail
            r_dup = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r_dup.returncode, 2)

            # 2. build (real CMake + C compiler with -Wall -Wextra -Werror)
            r = run_cli(["build"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((proj / "build" / "demo_fw").is_file())

            # 3. single run with default --report & --trace
            r = run_cli(["run", "--seed", "7", "--report", "--trace"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((proj / ".causim" / "last_report.json").is_file())
            self.assertTrue((proj / ".causim" / "last_trace.json").is_file())

            # 4. sweep clean mode (100 seeds -> PASS)
            r = run_cli(["sweep", "--seeds", "100", "--jobs", "4"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("failed_batches=0", r.stdout)

            # 5. sweep bug_demo mode with --auto-shrink + --save-regression
            r = run_cli(
                [
                    "sweep",
                    "--mode", "bug_demo",
                    "--seeds", "40",
                    "--jobs", "4",
                    "--auto-shrink",
                    "--match-reason", "STARVED",
                    "--save-regression", "critical_starve",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0, "bug_demo sweep should fail")
            self.assertTrue((proj / ".causim" / "last_failure.json").is_file())
            reg_file = proj / "regressions" / "critical_starve.script"
            self.assertTrue(reg_file.is_file(), r.stdout + r.stderr)

            reg = json.loads(reg_file.read_text(encoding="utf-8"))
            self.assertEqual(reg["schema"], "causim.regression.v1")
            self.assertLessEqual(reg["shrunk_steps"], 6, f"Expected tiny shrunk script, got {reg}")
            self.assertGreaterEqual(reg["shrunk_steps"], 2)

            # 6. standalone `causim shrink` picking up .causim/last_failure.json automatically
            r = run_cli(
                ["shrink", "--match-reason", "STARVED", "--out-script", str(proj / ".causim" / "m.script")],
                cwd=proj,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((proj / ".causim" / "m.script").is_file())

            # 7. `causim run --replay` on bug_demo reproduces failure
            r = run_cli(["run", "--mode", "bug_demo", "--replay", str(reg_file)], cwd=proj)
            self.assertNotEqual(r.returncode, 0)

            # 8. `causim replay` suite: fails in bug_demo (--expect-fail -> rc 0), passes in clean (rc 0)
            r = run_cli(["replay", "--mode", "bug_demo", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=1 failed=0", r.stdout)

            r = run_cli(["replay", "--mode", "clean"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=1 failed=0", r.stdout)

            # 9. `causim status`
            r = run_cli(["status"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("demo_fw", r.stdout)
            self.assertIn("1 script(s)", r.stdout)

    def test_zephyr_nsi_and_qemu_scaffold(self) -> None:
        with tempfile.TemporaryDirectory(prefix="causim_cli_scaffolds_") as tmp:
            zdir = Path(tmp) / "z_harness"
            r = run_cli(["init", str(zdir), "--backend", "zephyr-nsi"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            for rel in ("causim.json", "CMakeLists.txt", "prj.conf", "src/main.c", ".gitignore"):
                self.assertTrue((zdir / rel).is_file(), f"Missing {rel}")
            manifest = json.loads((zdir / "causim.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["backend"], "zephyr-nsi")

            # Deleting causim.json should still auto-detect zephyr-nsi via prj.conf / CMakeLists.txt
            (zdir / "causim.json").unlink()
            r_st = run_cli(["status"], cwd=zdir)
            self.assertEqual(r_st.returncode, 0, r_st.stdout + r_st.stderr)
            self.assertIn("backend      : zephyr-nsi", r_st.stdout)
            self.assertIn("build/zephyr/zephyr.exe", r_st.stdout)

            qdir = Path(tmp) / "q_harness"
            r = run_cli(["init", str(qdir), "--backend", "qemu"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((qdir / "run_cosim.sh").is_file())
            self.assertTrue((qdir / "causim.json").is_file())

    def test_cli_without_manifest_on_existing_binary(self) -> None:
        """Verify CLI works cleanly without causim.json by passing --bin directly."""
        test_bin = REPO_ROOT / "build" / "test_bricks_scenario"
        if not test_bin.is_file():
            self.skipTest("build/test_bricks_scenario not built")
        with tempfile.TemporaryDirectory(prefix="causim_cli_nomanifest_") as tmp:
            tdir = Path(tmp)
            r = run_cli(
                ["run", "--bin", str(test_bin), "--seed", "13", "--report"],
                cwd=tdir,
            )
            self.assertNotEqual(r.returncode, 0)
            self.assertTrue((tdir / ".causim" / "last_report.json").is_file())
            r = run_cli(
                [
                    "shrink",
                    "--bin", str(test_bin),
                    "--report", str(tdir / ".causim" / "last_report.json"),
                    "--match-reason", "STARVED",
                ],
                cwd=tdir,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((tdir / ".causim" / "last_min.script").is_file())

    def test_sanitizer_parser_signatures(self) -> None:
        c = detect_crash(
            1,
            "==123==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x6020\n"
            "    #0 0x401234 in act_trigger src/main.c:42\n",
        )
        self.assertIsNotNone(c)
        assert c is not None
        self.assertEqual(c.tool, "ASan")
        self.assertEqual(c.kind, "heap-buffer-overflow")
        self.assertEqual(c.match_token, "ASan: heap-buffer-overflow")
        self.assertIn("act_trigger", c.location)

        c2 = detect_crash(
            1,
            "src/main.c:55:19: runtime error: signed integer overflow: 2147483647 + 2 cannot be represented in type 'int'\n",
        )
        self.assertIsNotNone(c2)
        assert c2 is not None
        self.assertEqual(c2.tool, "UBSan")
        self.assertEqual(c2.kind, "signed-integer-overflow")
        self.assertEqual(c2.match_token, "UBSan: signed-integer-overflow")

        c3 = detect_crash(
            1,
            "ASSERTION FAIL [len <= cap] @ WEST_TOPDIR/app/src/main.c:88\n",
        )
        self.assertIsNotNone(c3)
        assert c3 is not None
        self.assertEqual(c3.tool, "ASSERT")
        self.assertEqual(c3.match_token, "ASSERT: len <= cap")

        c4 = detect_crash(-11, "")
        self.assertIsNotNone(c4)
        assert c4 is not None
        self.assertEqual(c4.tool, "SIGNAL")
        self.assertEqual(c4.kind, "SIGSEGV")

        env = sanitizer_env({"UBSAN_OPTIONS": "silence_unsigned_overflow=1"})
        self.assertIn("silence_unsigned_overflow=1", env["UBSAN_OPTIONS"])
        self.assertIn("halt_on_error=1", env["UBSAN_OPTIONS"])
        self.assertIn("detect_leaks=0", env["ASAN_OPTIONS"])

    def test_crash_checkpoint_and_sanitizer_shrink_e2e(self) -> None:
        """Verify crash-safe checkpoint reporting + auto-shrinking on abrupt mid-action aborts/signals."""
        crash_main_c = """\
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "causim/causim.h"

typedef struct {
    int armed;
    int bug_kind; /* 0=clean, 1=asan-style abort, 2=ubsan-style abort, 3=SIGSEGV */
} crash_ctx_t;

static void act_noise(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step; (void)arg;
}

static void act_arm(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    ((crash_ctx_t *)arg)->armed++;
}

static void act_trigger(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    crash_ctx_t *c = (crash_ctx_t *)arg;
    if (c->armed < 2) {
        return;
    }
    if (c->bug_kind == 1) {
        fprintf(stderr,
                "==999==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x6020\\n"
                "    #0 0x401111 in act_trigger src/main.c:30\\n");
        fflush(stderr);
        _Exit(77); /* Aborts immediately BEFORE main() can call causim_report_export_json! */
    } else if (c->bug_kind == 2) {
        fprintf(stderr,
                "src/main.c:36:15: runtime error: index 12 out of bounds for type 'uint8_t [8]'\\n");
        fflush(stderr);
        _Exit(1);
    } else if (c->bug_kind == 3) {
        raise(SIGSEGV);
    }
}

int main(int argc, char **argv) {
    uint64_t seed = 1ULL, fuzz = 1ULL;
    int bug_kind = 0;
    const char *script_csv = NULL, *report_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) fuzz = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "asan_abort") == 0) bug_kind = 1;
            else if (strcmp(m, "ubsan_abort") == 0) bug_kind = 2;
            else if (strcmp(m, "sigsegv") == 0) bug_kind = 3;
        }
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) script_csv = argv[++i];
        else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) report_path = argv[++i];
    }
    for (uint64_t k = 0; k < fuzz; k++) {
        causim_config_t cfg = causim_config_default();
        cfg.enable_trace = false;
        causim_sim_t *sim = causim_sim_create(seed + k, &cfg);
        crash_ctx_t ctx = { .armed = 0, .bug_kind = bug_kind };
        causim_scenario_t sc;
        causim_scenario_init(&sc, sim, "crash_demo");
        if (report_path && report_path[0]) {
            causim_scenario_set_checkpoint_report(&sc, report_path);
        }
        const causim_scenario_action_cfg_t acts[] = {
            { .name = "noise",   .weight = 60U, .run = act_noise,   .ctx = &ctx },
            { .name = "arm",     .weight = 25U, .run = act_arm,     .ctx = &ctx },
            { .name = "trigger", .weight = 15U, .run = act_trigger, .ctx = &ctx },
        };
        for (size_t j = 0; j < 3U; j++) causim_scenario_add_action(&sc, &acts[j]);
        if (script_csv && script_csv[0]) {
            uint32_t ids[256]; size_t n = 0;
            if (causim_script_parse_csv(script_csv, ids, 256U, &n) == CAUSIM_OK) {
                (void)causim_scenario_run_script(&sc, ids, n);
            }
        } else {
            (void)causim_scenario_run(&sc, 35ULL);
        }
        if (report_path && report_path[0]) {
            (void)causim_report_export_json(sim, &sc, report_path);
        }
        causim_sim_destroy(sim);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="causim_cli_crash_") as tmp:
            proj = Path(tmp) / "crash_fw"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (proj / "src" / "main.c").write_text(crash_main_c, encoding="utf-8")

            r = run_cli(["build"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            for mode, reg_name, expected_token in (
                ("asan_abort", "asan_oob", "ASan: heap-buffer-overflow"),
                ("ubsan_abort", "ubsan_oob", "UBSan: index-out-of-bounds"),
                ("sigsegv", "raw_segv", "SIGNAL: SIGSEGV"),
            ):
                r = run_cli(
                    [
                        "sweep",
                        "--mode", mode,
                        "--seeds", "30",
                        "--jobs", "4",
                        "--auto-shrink",
                        "--save-regression", reg_name,
                    ],
                    cwd=proj,
                )
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(expected_token, r.stdout)

                rep = json.loads((proj / ".causim" / "last_failure.json").read_text(encoding="utf-8"))
                self.assertEqual(rep["status"], "CRASH")
                self.assertEqual(rep["crash"]["match_token"], expected_token)

                reg = json.loads((proj / "regressions" / f"{reg_name}.script").read_text(encoding="utf-8"))
                self.assertEqual(reg["script"], [1, 1, 2])
                self.assertEqual(reg["crash_kind"], expected_token)

            r = run_cli(["replay", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=3 failed=0", r.stdout)
            self.assertIn("[ASan: heap-buffer-overflow]", r.stdout)
            self.assertIn("[UBSan: index-out-of-bounds]", r.stdout)
            self.assertIn("[SIGNAL: SIGSEGV]", r.stdout)

            r = run_cli(["status"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_crash", r.stdout)

    def test_asan_and_ubsan_crash_detect_and_shrink(self) -> None:
        """Build with real --sanitizers, catch real ASan heap-OOB & UBSan overflow, and auto-shrink both to 3 steps."""
        # Probe whether host C compiler has libasan + libubsan installed
        with tempfile.TemporaryDirectory(prefix="causim_san_probe_") as ptmp:
            probe_c = Path(ptmp) / "probe.c"
            probe_bin = Path(ptmp) / "probe"
            probe_c.write_text("int main(void) { return 0; }\n", encoding="utf-8")
            cc = os.environ.get("CC", "cc")
            probe = subprocess.run(
                [cc, "-fsanitize=address,undefined", str(probe_c), "-o", str(probe_bin)],
                capture_output=True,
                text=True,
            )
            if probe.returncode != 0:
                self.skipTest(
                    "Host compiler lacks libasan/libubsan runtime "
                    "(install libasan + libubsan to run live compiler sanitizer test)"
                )
        san_main_c = """\
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "causim/causim.h"

typedef struct {
    int  armed;
    int  bug_kind; /* 0=clean, 1=asan heap-oob, 2=ubsan signed overflow */
    volatile int sink;
} san_ctx_t;

static void act_noise(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step; (void)arg;
}

static void act_arm(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    ((san_ctx_t *)arg)->armed++;
}

static void act_trigger(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    san_ctx_t *c = (san_ctx_t *)arg;
    if (c->armed < 2) {
        return;
    }
    if (c->bug_kind == 1) {
        uint8_t *buf = (uint8_t *)malloc(8U);
        if (buf) {
            buf[12] = 0xABU; /* Real ASan heap-buffer-overflow! */
            c->sink = buf[12];
            free(buf);
        }
    } else if (c->bug_kind == 2) {
        volatile int x = INT_MAX;
        int y = x + c->armed; /* Real UBSan signed-integer-overflow! */
        c->sink = y;
    }
}

int main(int argc, char **argv) {
    uint64_t seed = 1ULL, fuzz = 1ULL;
    int bug_kind = 0;
    const char *script_csv = NULL, *report_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) fuzz = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "bug_asan") == 0) bug_kind = 1;
            else if (strcmp(m, "bug_ubsan") == 0) bug_kind = 2;
        }
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) script_csv = argv[++i];
        else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) report_path = argv[++i];
    }
    for (uint64_t k = 0; k < fuzz; k++) {
        causim_config_t cfg = causim_config_default();
        cfg.enable_trace = false;
        causim_sim_t *sim = causim_sim_create(seed + k, &cfg);
        san_ctx_t ctx = { .armed = 0, .bug_kind = bug_kind, .sink = 0 };
        causim_scenario_t sc;
        causim_scenario_init(&sc, sim, "san_demo");
        if (report_path && report_path[0]) {
            causim_scenario_set_checkpoint_report(&sc, report_path);
        }
        const causim_scenario_action_cfg_t acts[] = {
            { .name = "noise",   .weight = 60U, .run = act_noise,   .ctx = &ctx },
            { .name = "arm",     .weight = 25U, .run = act_arm,     .ctx = &ctx },
            { .name = "trigger", .weight = 15U, .run = act_trigger, .ctx = &ctx },
        };
        for (size_t j = 0; j < 3U; j++) causim_scenario_add_action(&sc, &acts[j]);
        if (script_csv && script_csv[0]) {
            uint32_t ids[256]; size_t n = 0;
            if (causim_script_parse_csv(script_csv, ids, 256U, &n) == CAUSIM_OK) {
                (void)causim_scenario_run_script(&sc, ids, n);
            }
        } else {
            (void)causim_scenario_run(&sc, 35ULL);
        }
        if (report_path && report_path[0]) {
            (void)causim_report_export_json(sim, &sc, report_path);
        }
        causim_sim_destroy(sim);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="causim_cli_san_") as tmp:
            proj = Path(tmp) / "san_fw"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (proj / "src" / "main.c").write_text(san_main_c, encoding="utf-8")

            # Build with ASan + UBSan enabled
            r = run_cli(["build", "--sanitizers", "--build-type", "Debug"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # 1) Clean mode passes under ASan + UBSan
            r = run_cli(["sweep", "--mode", "clean", "--seeds", "40", "--jobs", "4"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # 2) ASan heap-buffer-overflow caught & auto-shrunk to exact 3 steps [1, 1, 2]
            r = run_cli(
                [
                    "sweep",
                    "--mode", "bug_asan",
                    "--seeds", "30",
                    "--jobs", "4",
                    "--auto-shrink",
                    "--save-regression", "asan_oob",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("ASan: heap-buffer-overflow", r.stdout)

            fail_rep = json.loads((proj / ".causim" / "last_failure.json").read_text(encoding="utf-8"))
            self.assertEqual(fail_rep["status"], "CRASH")
            self.assertEqual(fail_rep["crash"]["tool"], "ASan")
            self.assertEqual(fail_rep["crash"]["kind"], "heap-buffer-overflow")

            asan_reg = json.loads((proj / "regressions" / "asan_oob.script").read_text(encoding="utf-8"))
            self.assertEqual(asan_reg["script"], [1, 1, 2])
            self.assertEqual(asan_reg["crash_kind"], "ASan: heap-buffer-overflow")

            # 3) UBSan signed-integer-overflow caught (via halt_on_error=1) & auto-shrunk to [1, 1, 2]
            r = run_cli(
                [
                    "sweep",
                    "--mode", "bug_ubsan",
                    "--seeds", "30",
                    "--jobs", "4",
                    "--auto-shrink",
                    "--save-regression", "ubsan_ovf",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("UBSan: signed-integer-overflow", r.stdout)

            ub_reg = json.loads((proj / "regressions" / "ubsan_ovf.script").read_text(encoding="utf-8"))
            self.assertEqual(ub_reg["script"], [1, 1, 2])
            self.assertEqual(ub_reg["crash_kind"], "UBSan: signed-integer-overflow")

            # 4) Replay both archived sanitizer regressions
            r = run_cli(["replay", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=2 failed=0", r.stdout)
            self.assertIn("[ASan: heap-buffer-overflow]", r.stdout)
            self.assertIn("[UBSan: signed-integer-overflow]", r.stdout)

            # 5) Status shows last_crash
            r = run_cli(["status"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_crash", r.stdout)

    def test_causim_viz_report_trace_and_cli(self) -> None:
        """Verify tools/causim_viz.py and `causim viz` in report-only, trace-only, and fused modes."""
        from tools.causim_viz import build_viz_payload, render_html

        # 1) Unit test payload normalization, fired_mask64 bit decoding, crash metadata & </script> escaping
        fake_report = {
            "schema": "causim.report.v1",
            "seed": 77,
            "passed": False,
            "status": "CRASH",
            "reason": "ASan: heap-buffer-overflow </script><img src=x>",
            "sim_steps": 42,
            "now_ns": 150000,
            "crash": {
                "tool": "ASan",
                "kind": "heap-buffer-overflow",
                "summary": "ASan: heap-buffer-overflow",
                "location": "src/main.c:42",
                "match_token": "heap-buffer-overflow",
                "returncode": 1,
            },
            "agents": [{"id": 0, "name": "HOST", "domain": "host", "health": "HEALTHY"}],
            "scenario": {
                "name": "viz_unit",
                "executed_steps": 3,
                "history_truncated": False,
                "actions": [
                    {"id": 0, "name": "send", "weight": 5, "is_fault": False, "count": 2},
                    {"id": 1, "name": "inject_drop", "weight": 2, "is_fault": True, "count": 1},
                ],
                "fault_gates": [
                    {"name": "irq_drop", "calls": 6, "hits": 2, "fired_mask64": "0x24"}
                ],
                "action_script": [0, 1, 0],
                "history": [
                    {"step": 0, "ts_ns": 1000, "action_id": 0, "action": "send"},
                    {"step": 1, "ts_ns": 5000, "action_id": 1, "action": "inject_drop"},
                    {"step": 2, "ts_ns": 9000, "action_id": 0, "action": "send"},
                ],
            },
        }
        payload = build_viz_payload(report=fake_report)
        self.assertEqual(payload["schema"], "causim.viz.v1")
        self.assertEqual(payload["lanes"][0], "Scenario")
        self.assertEqual(payload["scenario"]["fault_gates"][0]["fired_bits"], [2, 5])
        self.assertTrue(any(e["cat"] == "FAIL" for e in payload["events"]))
        html = render_html(payload)
        self.assertIn("<!DOCTYPE html>", html)
        self.assertNotIn("</script><img", html)
        self.assertIn("<\\/script>", html)

        with tempfile.TemporaryDirectory(prefix="causim_viz_") as tmp:
            tmp_dir = Path(tmp)

            # 2) Trace-only mode against real ring_bug_zoo trace (if built)
            ring_bin = REPO_ROOT / "build" / "ring_bug_zoo"
            if ring_bin.is_file():
                tr_path = tmp_dir / "ring_wmb.json"
                html_path = tmp_dir / "ring_wmb.html"
                subprocess.run(
                    [str(ring_bin), "--mode", "bug1_missing_wmb", "--seed", "1", "--trace", str(tr_path)],
                    capture_output=True,
                    text=True,
                )
                self.assertTrue(tr_path.is_file())
                r = run_cli(["viz", "--trace", str(tr_path), "--out", str(html_path)])
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertTrue(html_path.is_file())
                text = html_path.read_text(encoding="utf-8")
                self.assertIn("const DATA =", text)
                self.assertIn("MMIO_WR", text)

            # 3) Fused report + trace + zero-arg auto-discovery inside a causim init project
            proj = tmp_dir / "viz_proj"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = run_cli(["build"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            r = run_cli(
                ["sweep", "--mode", "bug_demo", "--seeds", "40", "--jobs", "2", "--trace-on-fail", "--auto-shrink"],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0)

            # Zero-arg `causim viz` auto-discovers shrunk report + shrunk trace
            r = run_cli(["viz"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_shrunk.json", r.stdout)
            self.assertIn("last_shrunk_trace.json", r.stdout)
            out_html = proj / ".causim" / "timeline.html"
            self.assertTrue(out_html.is_file())
            html_text = out_html.read_text(encoding="utf-8")
            self.assertIn("causim.viz.v1", html_text)
            self.assertIn("last_min.script", html_text)

            # `--raw` selects un-shrunk last_failure.json + last_trace.json
            raw_html = tmp_dir / "raw_timeline.html"
            r = run_cli(["viz", "--raw", "--out", str(raw_html)], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_failure.json", r.stdout)
            self.assertTrue(raw_html.is_file())

    def test_declarative_profile_runtime_overrides(self) -> None:
        """Verify --profile / --causim-config overrides weights, steps & gates without recompiling."""
        with tempfile.TemporaryDirectory(prefix="causim_prof_") as tmp:
            proj = Path(tmp) / "prof_fw"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = run_cli(["build"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # Profile 1: disable emit_low (weight=0) and override steps=15 -> bug_demo passes without recompile!
            safe_prof = proj / "safe_profile.json"
            safe_prof.write_text(
                json.dumps(
                    {
                        "schema": "causim.profile.v1",
                        "steps": 15,
                        "actions": {"emit_low": {"weight": 0}, "emit_crit": 5, "drain": 5},
                        "fault_gates": {"consumer_stall": {"mode": "OFF"}},
                    }
                ),
                encoding="utf-8",
            )
            r = run_cli(
                ["run", "--mode", "bug_demo", "--seed", "4", "--profile", str(safe_prof), "--report"],
                cwd=proj,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            rep = json.loads((proj / ".causim" / "last_report.json").read_text(encoding="utf-8"))
            self.assertTrue(rep["passed"])
            self.assertEqual(rep["scenario"]["executed_steps"], 15)
            self.assertEqual(rep["scenario"]["actions"][0]["count"], 0)

            r = run_cli(
                ["sweep", "--mode", "bug_demo", "--profile", str(safe_prof), "--seeds", "30", "--jobs", "2"],
                cwd=proj,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # Profile 2: disable drain and force consumer_stall MASK64 -> triggers bug_demo & saves profile in .script
            chaos_prof = proj / "chaos_profile.json"
            chaos_prof.write_text(
                json.dumps(
                    {
                        "schema": "causim.profile.v1",
                        "steps": 25,
                        "actions": {"emit_low": 10, "emit_crit": 5, "drain": 0},
                        "fault_gates": {"consumer_stall": {"mode": "MASK64", "mask64": "0x3"}},
                    }
                ),
                encoding="utf-8",
            )
            r = run_cli(
                [
                    "sweep",
                    "--mode", "bug_demo",
                    "--profile", str(chaos_prof),
                    "--seeds", "15",
                    "--jobs", "2",
                    "--auto-shrink",
                    "--save-regression", "prof_starve",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0)
            reg_path = proj / "regressions" / "prof_starve.script"
            self.assertTrue(reg_path.is_file(), r.stdout + r.stderr)
            reg = json.loads(reg_path.read_text(encoding="utf-8"))
            self.assertEqual(reg["script"], [0, 0, 0, 0, 1])
            self.assertEqual(Path(reg["profile"]).resolve(), chaos_prof.resolve())

            # Replay archived regression automatically applies saved profile
            r = run_cli(["replay", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=1 failed=0", r.stdout)

    def test_multi_bug_continue_on_fail_dedup_and_per_bucket_shrink(self) -> None:
        """Verify --continue-on-fail buckets 3 distinct bugs and shrinks each bucket without drift."""
        multi_bug_c = r"""
#include "causim/causim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int alpha_streak;
    int beta_streak;
    int crash_streak;
    int seq;
} mb_ctx_t;

static void act_noop(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    mb_ctx_t *c = (mb_ctx_t *)arg;
    c->seq++;
}

static void act_alpha(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    mb_ctx_t *c = (mb_ctx_t *)arg;
    c->seq++;
    c->alpha_streak++;
    if (c->alpha_streak >= 2) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "bug_alpha: item_id=%d QUEUE_OVERFLOW (depth=%d)", c->seq, c->alpha_streak);
    }
}

static void act_beta(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    mb_ctx_t *c = (mb_ctx_t *)arg;
    c->seq++;
    c->beta_streak++;
    if (c->beta_streak >= 2) {
        causim_sim_fail(sim, CAUSIM_ERR_FSM,
                        "bug_beta: seq=%d STATE_CORRUPT (addr=0x%x)", c->seq, (unsigned)(0x1000 + c->seq));
    }
}

static void act_crash(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim; (void)step;
    mb_ctx_t *c = (mb_ctx_t *)arg;
    c->seq++;
    c->crash_streak++;
    if (c->crash_streak >= 2) {
        fprintf(stderr,
                "==99==ERROR: AddressSanitizer: heap-use-after-free on address 0x602000000010\n"
                "    #0 0x401234 in act_crash src/main.c:48\n");
        fflush(stderr);
        _Exit(77);
    }
}

static void on_step(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)arg;
    (void)causim_sim_step_to_ns(sim, (step + 1ULL) * 1000ULL);
}

int main(int argc, char **argv) {
    uint64_t seed = 1ULL, fuzz = 1ULL;
    const char *script_csv = NULL, *report_path = NULL, *trace_path = NULL, *cfg_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) fuzz = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) script_csv = argv[++i];
        else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) report_path = argv[++i];
        else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) trace_path = argv[++i];
        else if (strcmp(argv[i], "--causim-config") == 0 && i + 1 < argc) cfg_path = argv[++i];
    }

    for (uint64_t k = 0; k < fuzz; k++) {
        uint64_t s = seed + k;
        causim_config_t cfg = causim_config_default();
        cfg.enable_trace = (trace_path && trace_path[0]);
        causim_sim_t *sim = causim_sim_create(s, &cfg);
        mb_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        causim_scenario_t sc;
        causim_scenario_init(&sc, sim, "multi_bug");
        causim_scenario_set_step_hook(&sc, on_step, &ctx);
        if (report_path && report_path[0]) {
            causim_scenario_set_checkpoint_report(&sc, report_path);
        }
        const causim_scenario_action_cfg_t acts[] = {
            { .name = "noop",  .weight = 40U, .run = act_noop,  .ctx = &ctx },
            { .name = "alpha", .weight = 20U, .run = act_alpha, .ctx = &ctx },
            { .name = "beta",  .weight = 20U, .run = act_beta,  .ctx = &ctx },
            { .name = "crash", .weight = 20U, .run = act_crash, .ctx = &ctx },
        };
        for (size_t i = 0; i < 4; i++) causim_scenario_add_action(&sc, &acts[i]);
        if (cfg_path && cfg_path[0]) {
            (void)causim_scenario_apply_config_file(&sc, cfg_path);
        }
        if (script_csv && script_csv[0]) {
            uint32_t ids[256];
            size_t n = 0;
            causim_script_parse_csv(script_csv, ids, 256U, &n);
            (void)causim_scenario_run_script(&sc, ids, n);
        } else {
            (void)causim_scenario_run(&sc, 25ULL);
        }
        if (report_path && report_path[0]) (void)causim_report_export_json(sim, &sc, report_path);
        if (trace_path && trace_path[0]) (void)causim_trace_export_perfetto(causim_sim_trace(sim), trace_path);
        causim_run_result_t r = causim_sim_result(sim);
        causim_sim_destroy(sim);
        if (r.status != CAUSIM_OK) {
            fprintf(stderr, "[FAIL] seed=%llu status=%s reason=%s\n",
                    (unsigned long long)s, causim_status_str(r.status), r.reason);
            return 1;
        }
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="causim_triage_") as tmp:
            proj = Path(tmp) / "multi_fw"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (proj / "src" / "main.c").write_text(multi_bug_c, encoding="utf-8")

            r = run_cli(["build"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # Single sweep discovers, deduplicates, and shrinks all 3 unique bugs
            r = run_cli(
                [
                    "sweep",
                    "--seeds", "60",
                    "--jobs", "4",
                    "--batch", "10",
                    "--continue-on-fail",
                    "--trace-on-fail",
                    "--auto-shrink",
                    "--save-regression", "multi",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("3 unique bug bucket(s)", r.stdout)

            triage_path = proj / ".causim" / "triage" / "triage.json"
            self.assertTrue(triage_path.is_file())
            triage = json.loads(triage_path.read_text(encoding="utf-8"))
            self.assertEqual(triage["schema"], "causim.triage.v1")
            self.assertEqual(triage["unique_buckets"], 3)
            self.assertGreaterEqual(triage["total_failures"], 30)

            shrunk_scripts = []
            for b in triage["buckets"]:
                sp = Path(b["shrunk_script"])
                self.assertTrue(sp.is_file())
                sdoc = json.loads(sp.read_text(encoding="utf-8"))
                shrunk_scripts.append(sdoc["script"])

            # Every unique bug shrunk cleanly to its exact 2-step trigger with zero cross-bucket drift
            self.assertEqual(sorted(shrunk_scripts), [[1, 1], [2, 2], [3, 3]])

            # Replay all 3 archived regressions
            r = run_cli(["replay", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=3 failed=0", r.stdout)

            # Status reports triage summary
            r = run_cli(["status"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_triage", r.stdout)
            self.assertIn("3 unique bucket(s)", r.stdout)

            # Zero-arg `causim viz` works seamlessly on bucket #1 shrunk artifacts
            r = run_cli(["viz"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((proj / ".causim" / "timeline.html").is_file())

    def test_guided_dst_cracks_deep_6step_fsm_via_edge_coverage_and_state_hash(self) -> None:
        """Verify `causim fuzz` cracks a 6-step lock (P~1/17000 blind) via BOTH compiler edges & state hashes."""
        deep_fsm_c = r"""
#include "causim/causim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int stage;
    bool use_state_hash;
} lock_ctx_t;

/* Explicit separate branches per stage so compiler edge coverage sees each unlocked stage. */
static void step_lock_edge(causim_sim_t *sim, lock_ctx_t *c, int key) {
    if (c->stage == 0 && key == 1) {
        c->stage = 1;
    } else if (c->stage == 1 && key == 2) {
        c->stage = 2;
    } else if (c->stage == 2 && key == 3) {
        c->stage = 3;
    } else if (c->stage == 3 && key == 4) {
        c->stage = 4;
    } else if (c->stage == 4 && key == 5) {
        c->stage = 5;
    } else if (c->stage == 5 && key == 6) {
        c->stage = 6;
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT, "DEEP_FSM_LOCK_CRACKED stage=6");
    } else {
        c->stage = 0;
    }
}

/* Pure data-driven FSM (no per-stage branches) guided purely by causim_cov_record_state(). */
static void step_lock_state(causim_sim_t *sim, lock_ctx_t *c, int key) {
    static const int expected[6] = {1, 2, 3, 4, 5, 6};
    c->stage = (c->stage < 6 && key == expected[c->stage]) ? (c->stage + 1) : 0;
    causim_cov_record_state_tag("lock_stage", (uint64_t)c->stage);
    if (c->stage == 6) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT, "DEEP_STATE_LOCK_CRACKED stage=6");
    }
}

static void run_key(causim_sim_t *sim, uint64_t step, void *arg, int key) {
    (void)step;
    lock_ctx_t *c = (lock_ctx_t *)arg;
    if (c->use_state_hash) {
        step_lock_state(sim, c, key);
    } else {
        step_lock_edge(sim, c, key);
    }
}

#define DEF_KEY_ACT(N) \
    static void act_k##N(causim_sim_t *sim, uint64_t step, void *arg) { run_key(sim, step, arg, N); }
DEF_KEY_ACT(0) DEF_KEY_ACT(1) DEF_KEY_ACT(2) DEF_KEY_ACT(3)
DEF_KEY_ACT(4) DEF_KEY_ACT(5) DEF_KEY_ACT(6) DEF_KEY_ACT(7)

static void on_step(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)arg;
    (void)causim_sim_step_to_ns(sim, (step + 1ULL) * 1000ULL);
}

int main(int argc, char **argv) {
    uint64_t seed = 1ULL, fuzz = 1ULL;
    const char *mode = "edge_lock";
    const char *script_csv = NULL, *report_path = NULL, *trace_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) fuzz = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) script_csv = argv[++i];
        else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) report_path = argv[++i];
        else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) trace_path = argv[++i];
    }

    bool use_state = (strcmp(mode, "state_lock") == 0);
    for (uint64_t k = 0; k < fuzz; k++) {
        uint64_t s = seed + k;
        causim_config_t cfg = causim_config_default();
        cfg.enable_trace = (trace_path && trace_path[0]);
        causim_sim_t *sim = causim_sim_create(s, &cfg);
        lock_ctx_t ctx = { 0, use_state };
        causim_scenario_t sc;
        causim_scenario_init(&sc, sim, "deep_fsm_lock");
        causim_scenario_set_step_hook(&sc, on_step, &ctx);
        if (report_path && report_path[0]) {
            causim_scenario_set_checkpoint_report(&sc, report_path);
        }
        const causim_scenario_action_cfg_t acts[] = {
            { .name = "k0", .weight = 10U, .run = act_k0, .ctx = &ctx },
            { .name = "k1", .weight = 10U, .run = act_k1, .ctx = &ctx },
            { .name = "k2", .weight = 10U, .run = act_k2, .ctx = &ctx },
            { .name = "k3", .weight = 10U, .run = act_k3, .ctx = &ctx },
            { .name = "k4", .weight = 10U, .run = act_k4, .ctx = &ctx },
            { .name = "k5", .weight = 10U, .run = act_k5, .ctx = &ctx },
            { .name = "k6", .weight = 10U, .run = act_k6, .ctx = &ctx },
            { .name = "k7", .weight = 10U, .run = act_k7, .ctx = &ctx },
        };
        for (size_t i = 0; i < 8; i++) causim_scenario_add_action(&sc, &acts[i]);

        if (script_csv && script_csv[0]) {
            uint32_t ids[256];
            size_t n = 0;
            causim_script_parse_csv(script_csv, ids, 256U, &n);
            (void)causim_scenario_run_script(&sc, ids, n);
        } else {
            (void)causim_scenario_run(&sc, 20ULL);
        }
        if (report_path && report_path[0]) (void)causim_report_export_json(sim, &sc, report_path);
        if (trace_path && trace_path[0]) (void)causim_trace_export_perfetto(causim_sim_trace(sim), trace_path);
        causim_run_result_t r = causim_sim_result(sim);
        causim_sim_destroy(sim);
        if (r.status != CAUSIM_OK) {
            fprintf(stderr, "[FAIL] seed=%llu reason=%s\n", (unsigned long long)s, r.reason);
            return 1;
        }
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="causim_guided_") as tmp:
            proj = Path(tmp) / "lock_fw"
            r = run_cli(["init", str(proj), "--backend", "standalone"])
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (proj / "src" / "main.c").write_text(deep_fsm_c, encoding="utf-8")

            # A) Compiler edge-coverage guided DST (`causim build --coverage`)
            r = run_cli(["build", "--coverage"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # Blind random 100 seeds cannot crack a 6-step 1-in-262144 sequence
            r = run_cli(["sweep", "--mode", "edge_lock", "--seeds", "100", "--jobs", "4"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            # Guided DST cracks it quickly via compiler edge coverage and auto-shrinks to exact [1,2,3,4,5,6]
            r = run_cli(
                [
                    "fuzz",
                    "--mode", "edge_lock",
                    "--runs", "600",
                    "--init-seeds", "8",
                    "--fuzzer-seed", "42",
                    "--jobs", "4",
                    "--auto-shrink",
                    "--save-regression", "edge_lock",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0, f"Guided edge fuzz should crack lock:\n{r.stdout}\n{r.stderr}")
            stats = json.loads((proj / ".causim" / "guided" / "stats.json").read_text(encoding="utf-8"))
            self.assertTrue(stats["compiler_coverage"])
            self.assertGreater(stats["edges_discovered"], 5)
            self.assertEqual(stats["unique_bugs"], 1)

            edge_reg = json.loads((proj / "regressions" / "edge_lock.script").read_text(encoding="utf-8"))
            self.assertEqual(edge_reg["script"], [1, 2, 3, 4, 5, 6])

            # B) Pure state-hash guided DST (rebuild WITHOUT --coverage)
            r = run_cli(["build", "--clean"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

            r = run_cli(
                [
                    "fuzz",
                    "--mode", "state_lock",
                    "--runs", "600",
                    "--init-seeds", "8",
                    "--fuzzer-seed", "42",
                    "--jobs", "4",
                    "--auto-shrink",
                    "--save-regression", "state_lock",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0, f"Guided state fuzz should crack lock:\n{r.stdout}\n{r.stderr}")
            stats2 = json.loads((proj / ".causim" / "guided" / "stats.json").read_text(encoding="utf-8"))
            self.assertFalse(stats2["compiler_coverage"])
            self.assertGreaterEqual(stats2["states_discovered"], 6)

            state_reg = json.loads((proj / "regressions" / "state_lock.script").read_text(encoding="utf-8"))
            self.assertEqual(state_reg["script"], [1, 2, 3, 4, 5, 6])

            # C) Replay both regressions, verify `--corpus-in` warm-start & deterministic repeatability
            r = run_cli(["replay", "--expect-fail"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("passed=2 failed=0", r.stdout)

            # Determinism check: re-running with the exact same --fuzzer-seed reproduces identical stats
            r = run_cli(
                [
                    "fuzz",
                    "--mode", "state_lock",
                    "--runs", "600",
                    "--init-seeds", "8",
                    "--fuzzer-seed", "42",
                    "--jobs", "4",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
            stats3 = json.loads((proj / ".causim" / "guided" / "stats.json").read_text(encoding="utf-8"))
            self.assertEqual(stats3["runs"], stats2["runs"])
            self.assertEqual(stats3["first_bug_run"], stats2["first_bug_run"])
            self.assertEqual(stats3["states_discovered"], stats2["states_discovered"])

            # Warm-start check with --corpus-in
            saved_corpus = proj / ".causim" / "saved_corpus.json"
            saved_corpus.write_text((proj / ".causim" / "guided" / "corpus.json").read_text(encoding="utf-8"), encoding="utf-8")
            r = run_cli(
                [
                    "fuzz",
                    "--mode", "state_lock",
                    "--runs", "200",
                    "--init-seeds", "2",
                    "--fuzzer-seed", "99",
                    "--corpus-in", str(saved_corpus),
                    "--jobs", "4",
                ],
                cwd=proj,
            )
            self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)

            r = run_cli(["status"], cwd=proj)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("last_fuzz", r.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
