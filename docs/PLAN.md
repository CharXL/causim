# Causim (`causim`) Architecture & Roadmap Plan

## 1. Core Thesis & Architectural Pivot

### What Causim Is **Not**
- **Not a fake RTOS / OS re-implementation.** Maintaining hand-written RTOS shim headers (e.g. re-implementing Zephyr's `k_work_q`, `logging`, `shell`, `drivers`, `devicetree`) creates two severe problems:
  1. **Behavioral drift & endless maintenance**: every newly tested subsystem forces re-faking more OS internals while missing real priority preemption, deferred threads, Kconfig, and Devicetree semantics.
  2. **API-fingerprint coupling**: sparse fake headers inevitably mirror whatever subsystems a single downstream firmware uses.

### What Causim **Is**
- **An OS-agnostic Deterministic Simulation Testing (DST) framework** (virtual clock, scenario engine, fault gates, reusable verification oracles, weak-memory/DMA virtual bus, virtual IRQ fault injector, Delta-Debugging shrinker, and Perfetto causal trace engine) designed to sit **on top of real firmware simulators (`native_sim` and QEMU)** — filling the gap between basic functional `ztest` suites and true Antithesis/FoundationDB-style adversarial verification for embedded firmware and systems.

| Layer | Responsibility | Examples |
|---|---|---|
| **Execution Base** (delegated) | Run 100% real unmodified OS, drivers, Kconfig/DTS, or ARM64/RISC-V ELF | Zephyr `native_sim`, QEMU (`-icount`), Renode, or standalone C11 fibers |
| **`libcausim` Core** (this repo) | Hostile external world, weak-memory/non-coherent DMA bus (`vbus`), IRQ fault injection (`virq`), cross-boundary invariants & liveness (`checker`), deterministic `xoshiro256**` PRNG, Perfetto causal timeline (`trace`) | `src/kernel/`, `src/vbus/`, `src/virq/`, `src/checker/`, `src/trace/` |
| **Execution Backends** (this repo) | Thin, zero-leak bridges connecting real simulators to `libcausim` in lockstep virtual time | `backends/zephyr_nsi/`, `backends/qemu_cosim/`, built-in x86_64 fibers |
| **Fuzzing & Analysis Tools** (this repo) | Parallel multi-process seed exploration, failure reproduction/shrinking, interactive SoC RAS topology replay | `tools/seed_runner.py`, `tools/ras_viz.py` |

---

## 2. Three Execution Backends Over One OS-Agnostic Core

```
                    +-------------------------------------------+
                    |       libcausim Core (ISO C11, 0 deps)    |
                    |  prng | vbus | virq | checker | trace     |
                    |  + External-Clock API: step_to_ns()       |
                    |  + External IRQ Sink: set_external_sink() |
                    +------+----------------+-------------------+
                           |                |                |
        +------------------+        +-------+--------+       +-------------------+
        |                           |                |                           |
+-------v--------+        +---------v---------+      +-----------v---------------+
| Backend 1:     |        | Backend 2:        |      | Backend 3:                |
| Standalone     |        | Zephyr native_sim |      | QEMU / External Co-Sim    |
| x86_64 Fibers  |        | (NSI Module)      |      | (AF_UNIX Lockstep RPC)    |
+----------------+        +-------------------+      +---------------------------+
| Pure-C algos,  |        | Primary Fuzzing   |      | Full ISA / ELF / SMP /    |
| protocol zoos  |        | Engine for Zephyr |      | GIC / MMU / BL31 / SMC    |
| 1.5k-3k sim/s  |        | 300-1.5k sim/s    |      | 1-100 sim/s (+snapshots)  |
|                |        | 100% real Zephyr  |      | OS-agnostic (Zephyr/Linux |
|                |        | 0 fake OS headers |      | /FreeRTOS/bare-metal)     |
+----------------+        +-------------------+      +---------------------------+
```

### Why Both `native_sim` and QEMU?
- **`native_sim` (`backends/zephyr_nsi/`) is the high-throughput fuzzing workhorse**:
  - Compiles **100% real upstream Zephyr** (real kernel, `logging`, `shell`, `flash_simulator`, Kconfig, DTS) into a native POSIX ELF.
  - `nsi_hw_scheduler` is inherently a single-threaded discrete-event virtual clock, giving **strict 100% seed determinism**.
  - Runs **300–1,500 sims/sec** across cores using per-seed process isolation (`--native-sim` in `tools/seed_runner.py`).
- **QEMU Co-Sim (`backends/qemu_cosim/`) is the full-system binary verification layer**:
  - Runs the **exact target-ISA ELF** (e.g. ARM64 Cortex-A55, GICv3, MMU, BL31/SMC, multi-core SMP, real hardware drivers).
  - Completely OS-agnostic: communicates via a fixed 72-byte little-endian binary RPC over `AF_UNIX` with synchronous lockstep virtual clock (`STEP`) and inline IRQ vector delivery (zero async socket races).

---

## 3. Milestone Roadmap

### v0.3 (Delivered Now)
- [x] Retire hand-written fake-OS Zephyr shim (`adapters/zephyr/`) completely — zero OS-header drift, zero downstream fingerprinting.
- [x] Extend `libcausim` Core with **External-Clock Driven Mode** (`causim_sim_next_event_ns`, `causim_sim_step_to_ns`, `causim_sim_is_failed`, `causim_sim_result`, `causim_sim_set_external_agent`) and **External IRQ Sink** (`causim_virq_set_external_sink`).
- [x] Support `-DCAUSIM_ENABLE_FIBERS=OFF` (`CAUSIM_NO_FIBERS=1`) so `libcausim` compiles cleanly on any CPU architecture without x86_64 assembly.
- [x] Ship **Backend 2: Zephyr `native_sim` Module** (`backends/zephyr_nsi/`): `module.yml`, `Kconfig`, `CMakeLists.txt`, `NSI_HW_EVENT` + `hw_irq_ctrl_set_irq` + `--causim-seed` / `--causim-trace` CLI bridge.
- [x] Ship **Backend 3: QEMU / External Emulator Lockstep Co-Sim Engine** (`backends/qemu_cosim/`): 72-byte deterministic binary wire protocol, server + client C11 library, 2-process `cosim_qemu_demo`, and `test_cosim` CTest suite.
- [x] Upgrade `tools/seed_runner.py` with `--native-sim`, `--cmd-template`, and `--trace-on-fail` automatic Perfetto trace capture.

### v0.4a (Delivered Now — Scenario & Bricks Authoring Layer)
- [x] **Deterministic Scenario Engine (`include/causim/scenario.h`, `src/scenario/scenario.c`)**:
  - Weighted random action scheduler (`causim_scenario_run`) with preconditions (`can_run`), cooldowns, external step hook, action history recording, and deterministic explicit script replay (`causim_scenario_run_script`) as the foundation for automated shrinking.
  - Reusable `causim_fault_gate_t` (`OFF`, `PROB_PPM`, `ONESHOT_AT`, `EVERY_N`, `MASK64`) with hit budgets, cooldowns, and automatic Perfetto tracing.
- [x] **5 Reusable Verification Bricks (`include/causim/bricks.h`, `src/bricks/bricks.c`)**:
  - `causim_pair_tracker_t` (request/response reconciliation, cross-talk, payload hash, timeout, cancel/late-reply);
  - `causim_ring_oracle_t` (strict FIFO wrap-around & accounted overwrite log-ring ordering);
  - `causim_pool_oracle_t` (shared pool exhaustion, critical-class reserve starvation, double-free, drain leak);
  - `causim_poison` & `causim_canary_guard_t` (stale slab poison leak & leading/trailing OOB guard bands);
  - `causim_liveness_oracle_t` (multi-service / multi-VF isolation & head-of-line starvation watchdog).
- [x] **Structured JSON Run / Failure Reports (`causim.report.v1`)**:
  - `causim_report_export_json()` + `--causim-report=<path>` in `backends/zephyr_nsi` + `--report-on-fail <path>` in `tools/seed_runner.py`.

### v0.4b (Delivered Now — Automated Delta-Debugging Shrinkers)
- [x] **In-Library C11 Shrinkers (`include/causim/scenario.h`, `src/scenario/scenario.c`)**:
  - `causim_shrink_action_script()` (Zeller `ddmin` + 1-minimal sweep) & `causim_shrink_mask64()` (binary-split set-bit reduction over `causim_fault_gate_t.fired_mask64`).
  - `causim_script_parse_csv()` + `causim_fault_gate_t.fired_mask64` exported in `causim.report.v1`.
- [x] **Out-of-Process Multi-Backend CLI Shrinker (`tools/shrink_runner.py`)**:
  - Process-isolated Delta Debugging over `causim.report.v1` JSON reports with `--match-reason` bug pinning, `--native-sim` (`--causim-script=<csv>` + `causim_nsi_run_scenario()`), standalone `--script`, and `--cmd-template` for QEMU Co-Sim.

### v0.4c (Delivered Now — Zero-Copy Co-Sim, QMP Fast Reset & Reference `native_sim` Demo)
- [x] **Shared-Memory `mmap` + `SCM_RIGHTS` Zero-Copy Fast Path (`backends/qemu_cosim/`)**:
  - `causim_cosim_shm_create` / `causim_cosim_shm_create_file` (also compatible with QEMU `-object memory-backend-file,share=on` and external C-models), `causim_cosim_server_attach_shm`, and `causim_cosim_client_map_shm` (`CAUSIM_COSIM_OP_SHM_MAP`). Verified with 1 MiB cross-process Bulk + `causim_canary_guard` test in `test_cosim`.
- [x] **QEMU QMP Snapshot & Fast-Reset Controller (`tools/qemu_qmp.py`)**:
  - Stdlib-only `QmpClient` & `QemuSnapshotSession` (`savevm`/`loadvm`/`system_reset`) with offline `--self-test` and live verification against `qemu-system-aarch64 10.0.2`.
- [x] **End-to-End Upstream `native_sim` Reference Demo (`examples/zephyr_nsi_demo/`)**:
  - Self-contained Zephyr `native_sim/native/64` demo exercising real `k_mem_slab`, `k_fifo`, `k_work`, `IRQ_CONNECT`, `causim_virq` faults, `causim_scenario`, `causim_pool_oracle`, `seed_runner.py`, and `shrink_runner.py`.

### v0.5 (Coverage-Guided Exploration & Hardware Fault Models)
- [ ] **Flash Power-Loss Tear & Bit-Flip Fault Model**:
  - Torn-write and crash-recovery invariant oracle for non-volatile storage & firmware A/B image tables.
- [ ] **Coverage / State-Space Guided Seed Scheduling**:
  - Feed branch/edge coverage or firmware FSM state transitions back into `seed_runner.py` to prioritize seeds exploring novel fault combinations.
