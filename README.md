# deterministic-bus (`detbus`)

**`deterministic-bus`** (library & C API prefix: **`detbus`**) is a zero-dependency, pure **C11** Deterministic Simulation Testing (DST) and protocol fuzzing framework for **Host Driver ↔ Device Firmware** control planes (MMIO, DMA, Ring Buffers, MSI-X IRQs, and Hot Reset / TDR state machines).

Inspired by FoundationDB and TigerBeetle's DST philosophy, `deterministic-bus` compresses multi-day board/emulator heisenbugs into **sub-second, 100% seed-reproducible** single-process runs with **Perfetto** timeline waveform export.

## Key Capabilities (MVP v0.1)

- **Hand-written x86_64 Assembly Fiber Scheduler**: Single-process, zero-wall-clock, `xoshiro256**`-driven cooperative scheduling with automatic ASan fiber annotations and Hard Deadlock / Livelock detection.
- **Explicit Weak-Memory & Non-Coherent DMA Model (`detbus_vbus`)**:
  - **Per-Agent Store Buffer**: Models out-of-order memory visibility and MMIO bypass to catch missing `wmb()` barriers even on an x86 host.
  - **Per-Agent 64B Non-Coherent Cache**: Catches missing `dma_flush()` / `dma_inv()` and unaligned cache-line **False Sharing** conflicts.
- **Virtual IRQ Fault Injector (`detbus_virq`)**: Deterministic IRQ delay, vector reordering, packet drop, and interrupt storms.
- **Protocol FSM & Invariant Checker (`detbus_checker`)**: Whitelist-based state machine validation and continuous per-step invariant checking.
- **Perfetto Waveform Export (`detbus_trace`)**: Export any failing seed to Chrome Trace / Perfetto JSON (`https://ui.perfetto.dev`).

## Quick Start (1 Minute)

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

*(Enable `-DDETBUS_ENABLE_SANITIZERS=ON` on hosts with `libasan`/`libubsan` installed.)*

### Try the Built-in `ring_bug_zoo` (5 Classic Silicon-Level Concurrency Bugs)

```bash
# Clean reference driver + firmware (handles IRQ drops, storms & hot reset)
./build/ring_bug_zoo --mode clean --fuzz 200

# Catch missing wmb() before Doorbell MMIO and export Perfetto trace
./build/ring_bug_zoo --mode bug1_missing_wmb --fuzz 50 --trace bug1_wmb.json

# Catch missing dma_flush() / dma_inv() on Non-Coherent CQ
./build/ring_bug_zoo --mode bug2_missing_dma_sync --fuzz 50 --trace bug2_dma.json

# Catch off-by-one Ring wrap race
./build/ring_bug_zoo --mode bug3_ring_wrap_race --fuzz 50 --trace bug3_wrap.json

# Catch lost-IRQ infinite wait deadlock
./build/ring_bug_zoo --mode bug4_lost_irq_hang --fuzz 50 --trace bug4_irq.json

# Catch concurrent Hot Reset FSM violation
./build/ring_bug_zoo --mode bug5_reset_race --fuzz 50 --trace bug5_reset.json
```

### Multi-Core Parallel Seed Fuzzing

```bash
python3 tools/seed_runner.py --bin ./build/ring_bug_zoo --mode clean --seeds 2000
```

## License

Apache-2.0
