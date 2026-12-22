<div align="center">

# Causim

**OS-Agnostic Deterministic Simulation Testing (DST) for Embedded Firmware, Drivers, and System Software**

[![CI](https://github.com/CharXL/causim/actions/workflows/ci.yml/badge.svg)](https://github.com/CharXL/causim/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![Standard](https://img.shields.io/badge/C-ISO%20C11-informational.svg)](#build-libcausim-from-source)
[![Dependencies](https://img.shields.io/badge/Core%20Dependencies-Zero-brightgreen.svg)](#architecture)

**English** | [简体中文](README.zh-CN.md)

</div>

---

**Causim** (`libcausim`, C API prefix: `causim_`) is a zero-dependency, pure **ISO C11** Deterministic Simulation Testing (DST) framework with a Python stdlib CLI. It brings FoundationDB / Antithesis-style adversarial simulation to embedded firmware, kernel drivers, and low-level systems: **100% single-seed determinism, hostile hardware/bus/IRQ fault injection, reusable verification oracles, ASan/UBSan crash-safe Delta-Debugging shrinking, and Perfetto causal traces**.

## Why Causim?

| Approach | What works | Where it falls short |
|---|---|---|
| **Traditional Unit / Integration Tests** | Fast, easy to write | Miss rare timing windows, DMA/barrier races, IRQ storms/drops, pool starvation, and multi-step state bugs |
| **Hand-Written Fake RTOS Shims** | Runs on host | Drifts from real RTOS scheduling, Kconfig, and Devicetree; endless maintenance per subsystem |
| **Hardware-in-the-Loop (HIL)** | Real silicon | Slow, non-deterministic, hard to inject exact faults, painful to reproduce or shrink failures |
| **Causim (DST on Real Simulators)** | **Runs 100% unmodified firmware** on Zephyr `native_sim`, QEMU, or pure-C fibers | Adds virtual-clock adversarial fuzzing (300–3,000 sims/s), invariant oracles, and automatic minimal-repro shrinking |

Causim **does not** re-implement fake RTOS headers. Instead, it attaches cleanly to real execution targets (`native_sim`, QEMU, POSIX RTOS ports) via thin external-clock and external-IRQ bridges, supplying the adversarial world and verification engine they lack.

## Key Features

- **100% Single-Seed Determinism** — Virtual discrete-event clock + deterministic `xoshiro256**` PRNG. Any failure found in a 10,000-seed sweep replays byte-for-byte with `--seed` or `--script`.
- **Real Unmodified Firmware** — Native Zephyr module (`backends/zephyr_nsi/`) running real upstream Zephyr at 300–1,500 sims/sec, plus a 72-byte `AF_UNIX` lockstep RPC + zero-copy `mmap`/`SCM_RIGHTS` SHM backend (`backends/qemu_cosim/`) for QEMU / Renode / external emulators.
- **Hostile Hardware & Concurrency Modeling** — Weak-memory store buffer (`vbus`, catches missing `wmb()`), 64-byte non-coherent DMA cache model (catches missing flush/invalidate & false sharing), and virtual IRQ fault injector (`virq`, deterministic delay/drop/storm).
- **Scenario Engine & 5 Reusable Verification Bricks** — Weighted action scheduler with preconditions & cooldowns, deterministic fault gates (`OFF` / `PROB_PPM` / `ONESHOT_AT` / `EVERY_N` / `MASK64`), and plug-and-play oracles:
  1. `causim_pair_tracker_t` — Request/response reconciliation, cross-talk, payload hash, timeout & late-reply detection
  2. `causim_ring_oracle_t` — Strict FIFO wraparound & accounted overwrite ring ordering
  3. `causim_pool_oracle_t` — Pool exhaustion, critical-class reserve starvation, double-free & leak detection
  4. `causim_poison` & `causim_canary_guard_t` — Stale memory poison leak & leading/trailing OOB canary checks
  5. `causim_liveness_oracle_t` — Per-service progress watchdog & head-of-line starvation detection
- **ASan / UBSan & Crash-Safe Auto-Shrinking** — Incremental action-script checkpointing (zero overhead during normal sweeps) ensures even mid-action `ASan`, `UBSan`, `SIGSEGV`, `SIGABRT`, or assertion crashes retain the exact `action_script` and automatically Delta-Debug (`ddmin`) down to a minimal 2–5 step `.script` regression fixture.
- **Coverage & State-Space Guided DST (`causim fuzz`)** — Deterministic corpus-guided exploration combining compiler edge coverage (`causim build --coverage`, GCC `trace-pc` & Clang `trace-pc-guard`) with explicit firmware FSM state hashing (`causim_cov_record_state()`) to crack deep multi-step state bugs that blind random sweeps cannot reach.
- **Unified Zero-Dependency CLI (`causim`)** — One workflow (`init` → `build` → `run` → `sweep` / `fuzz` → `shrink` → `replay` → `viz` → `status`) backed by `causim.json` manifests, runtime JSON chaos profiles (`--profile`), multi-bug failure deduplication (`--continue-on-fail`), and an offline interactive HTML causal timeline visualizer.

## Architecture

```text
                    +-------------------------------------------+
                    |       libcausim Core (ISO C11, 0 deps)    |
                    |  prng | vbus | virq | scenario | bricks   |
                    |  checker | trace (Perfetto JSON)          |
                    |  + External-Clock API: step_to_ns()       |
                    |  + External IRQ Sink: set_external_sink() |
                    +------+----------------+-------------------+
                           |                |                |
        +------------------+        +-------+--------+       +-------------------+
        |                           |                |                           |
+-------v--------+        +---------v---------+      +-----------v---------------+
| Backend 1:     |        | Backend 2:        |      | Backend 3:                |
| Standalone     |        | Native Simulators |      | QEMU / External Co-Sim    |
| x86_64 Fibers  |        | (Zephyr NSI, etc) |      | (AF_UNIX Lockstep RPC)    |
+----------------+        +-------------------+      +---------------------------+
| Pure-C algos,  |        | High-throughput   |      | Full ISA / ELF / SMP /    |
| protocol zoos  |        | RTOS fuzzing      |      | GIC / MMU / HW registers  |
| 1.5k-3k sim/s  |        | 300-1.5k sim/s    |      | + zero-copy SHM & QMP     |
|                |        | 100% real RTOS    |      | OS-agnostic               |
+----------------+        +-------------------+      +---------------------------+
                                    |
          +-------------------------v-------------------------+
          |  Unified CLI & Tools (Python 3 stdlib only)       |
          |  causim_cli | guided_runner | causim_viz          |
          |  seed_runner | shrink_runner | sanitizer_parse    |
          +---------------------------------------------------+
```

| Component | Path | Responsibility |
|---|---|---|
| **`libcausim` Core** | `include/causim/`, `src/` | PRNG, `vbus` (weak memory & 64B cache), `virq` (delay/drop/storm), `checker`, Perfetto `trace`, and external-clock API |
| **Scenario & Bricks** | `include/causim/{scenario,bricks}.h`, `src/{scenario,bricks}/` | Weighted action scheduler, fault gates, crash-safe checkpointing, 5 verification bricks, `causim.report.v1` JSON export, and in-library `ddmin` shrinker |
| **Backend 1: Standalone Fibers** | `src/kernel/ctx_x86_64.S` | Fast in-process x86_64 fiber scheduler (disable with `-DCAUSIM_ENABLE_FIBERS=OFF` on non-x86_64 hosts) |
| **Backend 2: Zephyr `native_sim`** | `backends/zephyr_nsi/` | Standard Zephyr module (`module.yml`, `Kconfig`, `CMakeLists.txt`) bridging `nsi_hw_scheduler` (`NSI_HW_EVENT`) & `hw_irq_ctrl_set_irq` |
| **Backend 3: QEMU Co-Sim** | `backends/qemu_cosim/` | 72-byte deterministic binary RPC over `AF_UNIX` (`STEP`, `MMIO`, `SHM`, `BARRIER`, `DMA_FLUSH/INV`, synchronous `IRQ`) + zero-copy `mmap`/`SCM_RIGHTS` SHM |
| **CLI & Tools** | `tools/` | `causim_cli.py`, `guided_runner.py`, `causim_viz.py`, `seed_runner.py`, `shrink_runner.py`, `sanitizer_parse.py`, and `qemu_qmp.py` |

## Quick Start

### 1. Unified CLI Workflow (Recommended)

Install the `causim` CLI in editable mode (Python 3.8+, zero third-party packages):

```bash
pip install -e . --no-build-isolation
```

Scaffold a new project, build, fuzz, auto-shrink the first failure, archive it as a regression, and replay it:

```bash
# Scaffold a project (--backend standalone | zephyr-nsi | qemu)
causim init /tmp/my_fw_dst --backend standalone
cd /tmp/my_fw_dst

# Build (add --sanitizers to enable ASan + UBSan)
causim build

# Parallel seed sweep with automatic shrinking, trace capture & regression archiving
causim sweep --seeds 200 --trace-on-fail --auto-shrink --save-regression my_bug

# Multi-bug nightly sweep: deduplicate all failures into unique buckets & shrink each one
causim sweep --seeds 2000 --continue-on-fail --auto-shrink --save-regression nightly

# Coverage & state-space guided exploration for deep multi-step FSM bugs
causim build --coverage
causim fuzz --runs 500 --auto-shrink --save-regression deep_bug

# Tune weights, step counts & fault gates at runtime without recompiling C
causim sweep --profile profiles/irq_storm.json --seeds 500

# Generate an offline interactive HTML causal timeline (.causim/timeline.html)
causim viz

# Replay all archived regressions deterministically
causim replay

# Inspect project & last-failure summary
causim status
```

To build and fuzz with **AddressSanitizer + UndefinedBehaviorSanitizer** (supports both standalone CMake and Zephyr `native_sim` `CONFIG_ASAN=y` + `CONFIG_UBSAN=y`):

```bash
causim build --sanitizers
causim sweep --seeds 500 --auto-shrink --save-regression crash_repro
```

### 2. Build `libcausim` from Source

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Useful CMake flags:
- `-DCAUSIM_ENABLE_SANITIZERS=ON` — Enable ASan and UBSan
- `-DCAUSIM_ENABLE_FIBERS=OFF` — Build portable external-clock-only `libcausim` without x86_64 assembly (e.g. ARM64 hosts)

## Built-in Examples

### 1. Driver ↔ Firmware Ring Concurrency Bug Zoo

Demonstrates weak-memory reordering, non-coherent DMA caches, IRQ drops/storms, and hot-reset races between a host driver and device firmware:

```bash
# Clean reference implementation (handles 30% IRQ drops, 15% storms & hot resets)
./build/ring_bug_zoo --mode clean --fuzz 200

# Catch missing wmb() before Doorbell MMIO and export a Perfetto trace
./build/ring_bug_zoo --mode bug1_missing_wmb --fuzz 50 --trace bug1_wmb.json

# Other bug modes:
#   bug2_missing_dma_sync | bug3_ring_wrap_race | bug4_lost_irq_hang | bug5_reset_race
```

### 2. Real Zephyr `native_sim` Firmware Demo (`examples/zephyr_nsi_demo/`)

A self-contained Zephyr `native_sim/native/64` application exercising real `k_mem_slab`, `k_fifo`, `k_work`, `IRQ_CONNECT`, `causim_virq` faults, `causim_scenario`, and `causim_pool_oracle`:

```bash
west build -b native_sim/native/64 examples/zephyr_nsi_demo -- \
  -DZEPHYR_EXTRA_MODULES=/path/to/causim/backends/zephyr_nsi \
  -DCONFIG_CAUSIM_NSI=y

# Fuzz in parallel (1 seed per isolated process) and capture report/trace on failure
python3 tools/seed_runner.py --bin ./build/zephyr/zephyr.exe --native-sim \
  --seeds 1000 --trace-on-fail fail.json --report-on-fail report.json

# Auto-shrink a failing report to its minimal action script
python3 tools/shrink_runner.py --bin ./build/zephyr/zephyr.exe --native-sim \
  --report report.json --out-report shrunk.json --out-script minimal.script
```

*(You can also run `causim build` and `causim sweep --seeds 1000 --auto-shrink` directly inside any Zephyr `native_sim` project.)*

### 3. Two-Process QEMU / External Emulator Lockstep Co-Sim (`examples/cosim_qemu_demo/`)

Demonstrates two OS processes communicating over `AF_UNIX` lockstep RPC + zero-copy shared memory with deterministic IRQ delivery and livelock detection:

```bash
# Clean two-process lockstep run (25% IRQ drops, 15% storms)
./build/cosim_qemu_demo --mode clean --fuzz 50

# Catch missing wmb() across separate Host/Guest processes
./build/cosim_qemu_demo --mode bug_missing_wmb --seed 1 --trace cosim_wmb.json

# Catch dropped-IRQ hang via deterministic livelock detection
./build/cosim_qemu_demo --mode bug_irq_drop --seed 1 --trace cosim_irq.json
```

### 4. Multi-Core Parallel Fuzzing & Perfetto Causal Traces

```bash
python3 tools/seed_runner.py --bin ./build/ring_bug_zoo --mode clean --seeds 2000
python3 tools/seed_runner.py --bin ./build/cosim_qemu_demo --mode clean --seeds 200
```

Any trace exported via `--trace` / `--causim-trace` is standard **Perfetto / Chrome Trace JSON** — open it in **[ui.perfetto.dev](https://ui.perfetto.dev)**, or fuse your JSON report + trace into a self-contained offline HTML causal timeline with `causim viz`:

```bash
# Auto-discovers latest shrunk/failure report + trace in .causim/
causim viz --open

# Or pass any report and/or trace explicitly
python3 tools/causim_viz.py --report report.json --trace fail.json --out timeline.html
```

## Documentation & Roadmap

- **[User & AI Test Authoring Guide (`docs/USER_GUIDE.md`)](docs/USER_GUIDE.md)** — End-to-end patterns and copy-paste templates for `native_sim`, QEMU Co-Sim, all 5 bricks, fault gates, shrinking, and visualization.
- **[Architecture & Roadmap (`docs/PLAN.md`)](docs/PLAN.md)** — Design principles, delivered milestones (`v0.3`–`v0.4c`, unified CLI, ASan/UBSan crash-safe shrinking, offline `causim viz`, `--profile` runtime JSON configs, multi-bug triage), and upcoming work (Coverage/State-Guided DST, PCT concurrency perturbation).

## License

Licensed under the [Apache License 2.0](LICENSE).
