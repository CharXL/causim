# Causim

[![CI](https://github.com/CharXL/causim/actions/workflows/ci.yml/badge.svg)](https://github.com/CharXL/causim/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

**Causim** (`libcausim`, C API prefix: `causim_`) is a zero-dependency, pure **C11** Deterministic Simulation Testing (DST) framework for embedded firmware, drivers, and system software — combining a discrete-event virtual clock, weighted scenario fuzzer, deterministic fault gates, reusable verification oracles, weak-memory/DMA virtual bus, Delta-Debugging shrinker, and Perfetto causal traces.

Rather than re-implementing fake RTOS headers, **Causim** delegates real OS and ISA execution to **Zephyr `native_sim`** and **QEMU** while providing the adversarial simulation & verification layer they lack: **declarative chaos scenarios, fault injection gates, cross-service liveness & memory oracles, weak-memory store buffers, non-coherent DMA cache modeling, deterministic IRQ drops/storms, parallel seed fuzzing, automatic minimal-repro shrinking, and Perfetto causal timelines**.

- **New to `causim` or writing tests (Human / AI)?** Read the single-file [**User & AI Test Authoring Guide (`docs/USER_GUIDE.md`)**](docs/USER_GUIDE.md) — copy-paste templates for `native_sim`, QEMU Co-Sim, all 5 bricks, fault gates, and `seed_runner.py`.
- See [`docs/PLAN.md`](docs/PLAN.md) for the full architecture and roadmap.

## Architecture (v0.4): One OS-Agnostic Core, Scenario & Bricks Layer, Three Backends

| Component | Path | Purpose |
|---|---|---|
| **`libcausim` Core** | `include/causim/`, `src/` | Pure ISO C11 PRNG, `vbus` (weak memory & 64B non-coherent cache), `virq` (delay/drop/storm + external sink), `checker` (invariants/FSM/liveness), `trace` (Perfetto JSON), and External-Clock Driven API (`causim_sim_step_to_ns`) |
| **Scenario & Bricks Layer** | `include/causim/{scenario,bricks}.h`, `src/{scenario,bricks}/` | Declarative weighted action scheduler (`causim_scenario`), replayable scripts, deterministic `causim_fault_gate`, 5 reusable oracles (`pair_tracker`, `ring_oracle`, `pool_oracle`, `poison/canary`, `liveness_oracle`), and structured `causim.report.v1` JSON failure reports |
| **Backend 1: Standalone Fibers** | `src/kernel/ctx_x86_64.S` | Fast in-process x86_64 fiber scheduler for pure-C protocol fuzzing & built-in bug zoos (disable with `-DCAUSIM_ENABLE_FIBERS=OFF` on non-x86_64 hosts) |
| **Backend 2: Zephyr `native_sim`** | `backends/zephyr_nsi/` | Standard Zephyr module (`module.yml`, `Kconfig`, `CMakeLists.txt`) bridging `libcausim` directly into `nsi_hw_scheduler` (`NSI_HW_EVENT`) and `hw_irq_ctrl_set_irq` — **100% real upstream Zephyr, zero fake OS headers** |
| **Backend 3: QEMU / External Co-Sim** | `backends/qemu_cosim/` | Fixed 72-byte binary lockstep RPC over `AF_UNIX` (`STEP`, `MMIO`, `SHM`, `BARRIER`, `DMA_FLUSH/INV`, synchronous `IRQ` delivery) + **zero-copy `mmap`/`SCM_RIGHTS` shared-memory arena** for QEMU (`-icount`), Renode, or custom C-models |
| **Tools** | `tools/` | **`causim_cli.py`** (unified CLI: `init`/`build`/`run`/`sweep`/`shrink`/`replay`/`status`), `seed_runner.py` (parallel fuzzing), `shrink_runner.py` (process-isolated Delta-Debugging shrinker), `qemu_qmp.py` (QMP snapshot/fast-reset controller), and `ras_viz.py` (interactive offline HTML/SVG SoC topology replayer) |

## Quick Start (1 Minute)

### 0. Unified CLI Workflow (`causim init` → `build` → `sweep` → `shrink` → `replay`)

```bash
# Optional: install `causim` console script in editable mode (or run `python3 tools/causim_cli.py ...`)
pip install -e . --no-build-isolation

# Scaffold, build, fuzz, auto-shrink, and archive a regression in 4 commands
causim init /tmp/my_fw_dst --backend zephyr-nsi   # or --backend standalone | qemu
cd /tmp/my_fw_dst
causim build
causim sweep --seeds 200 --auto-shrink --save-regression my_bug
causim replay
```

### Build `libcausim` & Built-in Examples/Tests

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

*(Enable `-DCAUSIM_ENABLE_SANITIZERS=ON` for ASan/UBSan, or `-DCAUSIM_ENABLE_FIBERS=OFF` for architecture-independent external-clock-only builds.)*

### 1. Driver ↔ Firmware Ring Bug Zoo (5 Classic Concurrency Bugs)

```bash
# Clean reference driver + firmware (handles 30% IRQ drops, 15% storms & hot reset)
./build/ring_bug_zoo --mode clean --fuzz 200

# Catch missing wmb() before Doorbell MMIO and export Perfetto trace
./build/ring_bug_zoo --mode bug1_missing_wmb --fuzz 50 --trace bug1_wmb.json

# Other modes: bug2_missing_dma_sync | bug3_ring_wrap_race | bug4_lost_irq_hang | bug5_reset_race
```

### 2. Multi-IP SoC RAS Fault Zoo & Interactive Topology Visualization

```bash
# Reference clean multi-IP RAS stack (CE coalescing, Poison containment, isolated recovery)
./build/ras_fault_zoo --mode clean --fuzz 100

# Catch HBM0 UE Poison escaping to Host as Silent Data Corruption (SDC)
./build/ras_fault_zoo --mode bug1_poison_sdc --seed 1 --trace ras_sdc.json

# Generate standalone interactive HTML/SVG SoC IP Topology Replayer
python3 tools/ras_viz.py \
  --topology examples/ras_fault_zoo/soc_topology.json \
  --trace ras_sdc.json \
  --out ras_sdc.html
# Open ras_sdc.html in any browser (or drag ras_sdc.json into https://ui.perfetto.dev)

# Other RAS bug modes: bug2_ce_storm_drop_ue | bug3_cascade_reset_fsm | bug4_containment_breach
```

### 3. QEMU / External Emulator Lockstep Co-Sim Demo

```bash
# Clean two-process AF_UNIX lockstep Co-Sim (handles 25% IRQ drops & 15% storms)
./build/cosim_qemu_demo --mode clean --fuzz 50

# Catch missing wmb() across separate Guest/Host processes with deterministic seed replay
./build/cosim_qemu_demo --mode bug_missing_wmb --seed 1 --trace cosim_wmb.json

# Catch dropped-IRQ hang via deterministic livelock detection
./build/cosim_qemu_demo --mode bug_irq_drop --seed 1 --trace cosim_irq.json
```

### 4. Integrating with Real Zephyr `native_sim`

Pass `backends/zephyr_nsi` as a Zephyr extra module and enable `CONFIG_CAUSIM_NSI=y`:

```bash
west build -b native_sim/native/64 path/to/your_app -- \
  -DZEPHYR_EXTRA_MODULES=/path/to/causim/backends/zephyr_nsi \
  -DCONFIG_CAUSIM_NSI=y

# Fuzz the real Zephyr native_sim binary in parallel (1 seed per isolated process)
python3 tools/seed_runner.py --bin ./build/zephyr/zephyr.exe --native-sim \
  --seeds 1000 --trace-on-fail fail.json --report-on-fail report.json
```

### 5. Multi-Core Parallel Seed Fuzzing

```bash
python3 tools/seed_runner.py --bin ./build/ring_bug_zoo --mode clean --seeds 2000
python3 tools/seed_runner.py --bin ./build/ras_fault_zoo --mode clean --seeds 1000
python3 tools/seed_runner.py --bin ./build/cosim_qemu_demo --mode clean --seeds 200
```

## License

Apache-2.0
