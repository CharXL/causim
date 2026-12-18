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


if __name__ == "__main__":
    unittest.main(verbosity=2)
