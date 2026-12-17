# deterministic-bus (`detbus`)

[![CI](https://github.com/CharXL/deterministic-bus/actions/workflows/ci.yml/badge.svg)](https://github.com/CharXL/deterministic-bus/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

**`deterministic-bus`** (library & C API prefix: **`detbus`**) is a zero-dependency, pure **C11** Deterministic Simulation Testing (DST) and protocol fuzzing framework for **Host Driver ↔ Device Firmware** control planes and **multi-IP SoC RAS** fault propagation (MMIO, DMA, Ring Buffers, MSI-X IRQs, Hot Reset / TDR, and ECC Poison containment).

Inspired by FoundationDB and TigerBeetle's DST philosophy, `deterministic-bus` compresses multi-day board/emulator heisenbugs into **sub-second, 100% seed-reproducible** single-process runs with **Perfetto** causal timeline waveforms and an **interactive SoC IP topology replayer**.

## Key Capabilities (v0.2)

- **Hand-written x86_64 Assembly Fiber Scheduler**: Single-process, zero-wall-clock, `xoshiro256**`-driven cooperative scheduling with automatic GCC/Clang ASan fiber annotations and Hard Deadlock / Livelock detection.
- **Explicit Weak-Memory & Non-Coherent DMA Model (`detbus_vbus`)**:
  - **Per-Agent Store Buffer**: Models out-of-order memory visibility and MMIO bypass to catch missing `wmb()` barriers even on an x86 host.
  - **Per-Agent 64B Non-Coherent Cache**: Catches missing `dma_flush()` / `dma_inv()` and unaligned cache-line **False Sharing** conflicts.
- **Virtual IRQ Fault Injector (`detbus_virq`)**: Deterministic IRQ delay, vector reordering, packet drop, and interrupt storms, with automatic Perfetto causal flow arrows (`irq_raise → irq_deliver`).
- **Dynamic Multi-IP Registry & RAS Health Tracking**: Register arbitrary SoC IP blocks (`HBM0`, `DMA_ENG0`, `NPU_CORE0`, `PCIE_EP`, `RAS_FW`, `HOST_KMD`) with fault domains and live health transitions (`HEALTHY → DEGRADED_CE → FAULT_UE → ISOLATED → RESETTING`).
- **Dual-View Visualization (`detbus_trace` + `tools/ras_viz.py`)**:
  - **Perfetto UI (`ui.perfetto.dev`)**: Multi-IP swimlanes, cross-IP causal arrows (`ph: "s"/"t"/"f"`), and counter curves (`ph: "C"`).
  - **Standalone Interactive HTML/SVG Topology Replayer**: Scrub time nanosecond-by-nanosecond to watch IP health colors and Poison/fault propagation across the SoC block diagram offline.

## Quick Start (1 Minute)

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

*(Enable `-DDETBUS_ENABLE_SANITIZERS=ON` on hosts with `libasan`/`libubsan` installed.)*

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

### 3. Multi-Core Parallel Seed Fuzzing

```bash
python3 tools/seed_runner.py --bin ./build/ring_bug_zoo --mode clean --seeds 2000
python3 tools/seed_runner.py --bin ./build/ras_fault_zoo --mode clean --seeds 1000
```

## License

Apache-2.0
