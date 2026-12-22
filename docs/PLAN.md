# Causim (`causim`) Architecture & Roadmap Plan

## 1. Vision, Product Principles & Architectural Thesis

### North-Star Product Principles
1. **A General-Purpose Firmware Verification Tool**:
   - Causim targets *any* embedded firmware stack — OS-agnostic, chip-agnostic, and protocol-agnostic.
   - Core deterministic simulation primitives (`libcausim`) remain pure ISO C11 with zero dependencies; real execution targets (Zephyr `native_sim`, FreeRTOS/POSIX, QEMU/Renode, standalone C models) attach through thin, replaceable backends, while common hardware failure modes (DMA reordering, IRQ storms/drops, ring wraparound, pool starvation, flash power-loss tears, resets) ship as reusable generic bricks.
2. **Progressive Ergonomics & Low-Boilerplate Authoring (Long-Term Optimization Goal)**:
   - Today, writing an effective DST harness still requires noticeable C boilerplate (booting the target, wiring actions/gates, parsing env vars, composing runner/shrinker commands).
   - A continuous long-term goal of Causim is to **minimize user programming effort** through declarative scenario/fault configs, concise C registration macros, reusable firmware verification packs, project scaffolding, a unified `causim` CLI, and out-of-the-box causal visualization — without sacrificing 100% single-seed determinism or low-level control when needed.

### What Causim Is **Not**
- **Not a fake RTOS / OS re-implementation.** Maintaining hand-written RTOS shim headers (e.g. re-implementing Zephyr's `k_work_q`, `logging`, `shell`, `drivers`, `devicetree`) creates two severe problems:
  1. **Behavioral drift & endless maintenance**: every newly tested subsystem forces re-faking more OS internals while missing real priority preemption, deferred threads, Kconfig, and Devicetree semantics.
  2. **API-fingerprint coupling**: sparse fake headers inevitably mirror whatever subsystems a single downstream firmware uses.

### What Causim **Is**
- **An OS-agnostic Deterministic Simulation Testing (DST) framework** (virtual clock, scenario engine, fault gates, reusable verification oracles, weak-memory/DMA virtual bus, virtual IRQ fault injector, Delta-Debugging shrinker, and causal trace engine) designed to sit **on top of real firmware simulators (`native_sim`, QEMU, POSIX RTOS ports)** — filling the gap between basic functional unit tests and true Antithesis/FoundationDB-style adversarial verification for embedded firmware and systems.

| Layer | Responsibility | Examples |
|---|---|---|
| **Execution Base** (delegated) | Run 100% real unmodified OS, drivers, Kconfig/DTS, or ARM64/RISC-V ELF | Zephyr `native_sim`, QEMU (`-icount`), FreeRTOS POSIX, Renode, or standalone C11 fibers |
| **`libcausim` Core** (this repo) | Hostile external world, weak-memory/non-coherent DMA bus (`vbus`), IRQ fault injection (`virq`), scenario & fault gates (`scenario`), reusable oracles (`bricks`, `checker`), deterministic `xoshiro256**` PRNG, causal trace (`trace`) | `src/kernel/`, `src/vbus/`, `src/virq/`, `src/scenario/`, `src/bricks/`, `src/checker/`, `src/trace/` |
| **Execution Backends** (this repo) | Thin, zero-leak bridges connecting real simulators to `libcausim` in lockstep virtual time | `backends/zephyr_nsi/`, `backends/qemu_cosim/`, built-in x86_64 fibers |
| **CLI, Fuzzing & Analysis Tools** (this repo) | Unified CLI, parallel seed exploration, coverage/state-guided corpus fuzzing, ASan/UBSan crash parsing, failure shrinking, offline HTML causal timeline, CI regression export, QMP fast reset | `tools/causim_cli.py`, `tools/guided_runner.py`, `tools/causim_viz.py`, `tools/seed_runner.py`, `tools/shrink_runner.py`, `tools/sanitizer_parse.py`, `tools/qemu_qmp.py` |

---

## 2. Execution Backends Over One OS-Agnostic Core

```
                    +-------------------------------------------+
                    |       libcausim Core (ISO C11, 0 deps)    |
                    |  prng | vbus | virq | scenario | bricks   |
                    |  checker | trace                          |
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
| Pure-C algos,  |        | Primary Fuzzing   |      | Full ISA / ELF / SMP /    |
| protocol zoos  |        | Engine for RTOS   |      | GIC / MMU / SMC / HW regs |
| 1.5k-3k sim/s  |        | 300-1.5k sim/s    |      | 1-100 sim/s (+snapshots)  |
|                |        | 100% real RTOS    |      | OS-agnostic (Zephyr/Linux |
|                |        | 0 fake OS headers |      | /FreeRTOS/bare-metal)     |
+----------------+        +-------------------+      +---------------------------+
```

### Why Both Native Simulators (`native_sim`) and QEMU?
- **`native_sim` (`backends/zephyr_nsi/`) is the high-throughput fuzzing workhorse**:
  - Compiles **100% real upstream Zephyr** (real kernel, `logging`, `shell`, `flash_simulator`, Kconfig, DTS) into a native POSIX ELF.
  - `nsi_hw_scheduler` is inherently a single-threaded discrete-event virtual clock, giving **strict 100% seed determinism**.
  - Runs **300–1,500 sims/sec** across cores using per-seed process isolation (`--native-sim` in `tools/seed_runner.py`), and natively supports host ASan/UBSan.
- **QEMU Co-Sim (`backends/qemu_cosim/`) is the full-system binary verification layer**:
  - Runs the **exact target-ISA ELF** (e.g. ARM64, RISC-V, GIC/PLIC, MMU, multi-core SMP, real hardware drivers).
  - Completely OS-agnostic: communicates via a fixed 72-byte little-endian binary RPC over `AF_UNIX` + optional zero-copy shared memory (`SCM_RIGHTS`) with synchronous lockstep virtual clock (`STEP`) and inline IRQ vector delivery.

---

## 3. Milestone Roadmap

### v0.3 (Delivered — Core & Multi-Backend Foundation)
- [x] Retire hand-written fake-OS Zephyr shim (`adapters/zephyr/`) completely — zero OS-header drift, zero downstream fingerprinting.
- [x] Extend `libcausim` Core with **External-Clock Driven Mode** (`causim_sim_next_event_ns`, `causim_sim_step_to_ns`, `causim_sim_is_failed`, `causim_sim_result`, `causim_sim_set_external_agent`) and **External IRQ Sink** (`causim_virq_set_external_sink`).
- [x] Support `-DCAUSIM_ENABLE_FIBERS=OFF` (`CAUSIM_NO_FIBERS=1`) so `libcausim` compiles cleanly on any CPU architecture without x86_64 assembly.
- [x] Ship **Backend 2: Zephyr `native_sim` Module** (`backends/zephyr_nsi/`): `module.yml`, `Kconfig`, `CMakeLists.txt`, `NSI_HW_EVENT` + `hw_irq_ctrl_set_irq` + `--causim-seed` / `--causim-trace` CLI bridge.
- [x] Ship **Backend 3: QEMU / External Emulator Lockstep Co-Sim Engine** (`backends/qemu_cosim/`): 72-byte deterministic binary wire protocol, server + client C11 library, 2-process `cosim_qemu_demo`, and `test_cosim` CTest suite.
- [x] Upgrade `tools/seed_runner.py` with `--native-sim`, `--cmd-template`, and `--trace-on-fail` automatic trace capture.

### v0.4a (Delivered — Scenario & Bricks Authoring Layer)
- [x] **Deterministic Scenario Engine (`include/causim/scenario.h`, `src/scenario/scenario.c`)**:
  - Weighted random action scheduler (`causim_scenario_run`) with preconditions (`can_run`), cooldowns, external step hook, action history recording, and deterministic explicit script replay (`causim_scenario_run_script`) as the foundation for automated shrinking.
  - Reusable `causim_fault_gate_t` (`OFF`, `PROB_PPM`, `ONESHOT_AT`, `EVERY_N`, `MASK64`) with hit budgets, cooldowns, and automatic tracing.
- [x] **5 Reusable Verification Bricks (`include/causim/bricks.h`, `src/bricks/bricks.c`)**:
  - `causim_pair_tracker_t` (request/response reconciliation, cross-talk, payload hash, timeout, cancel/late-reply);
  - `causim_ring_oracle_t` (strict FIFO wrap-around & accounted overwrite log-ring ordering);
  - `causim_pool_oracle_t` (shared pool exhaustion, critical-class reserve starvation, double-free, drain leak);
  - `causim_poison` & `causim_canary_guard_t` (stale slab poison leak & leading/trailing OOB guard bands);
  - `causim_liveness_oracle_t` (multi-service / multi-tenant isolation & head-of-line starvation watchdog).
- [x] **Structured JSON Run / Failure Reports (`causim.report.v1`)**:
  - `causim_report_export_json()` + `--causim-report=<path>` in `backends/zephyr_nsi` + `--report-on-fail <path>` in `tools/seed_runner.py`.

### v0.4b (Delivered — Automated Delta-Debugging Shrinkers)
- [x] **In-Library C11 Shrinkers (`include/causim/scenario.h`, `src/scenario/scenario.c`)**:
  - `causim_shrink_action_script()` (Zeller `ddmin` + 1-minimal sweep) & `causim_shrink_mask64()` (binary-split set-bit reduction over `causim_fault_gate_t.fired_mask64`).
  - `causim_script_parse_csv()` + `causim_fault_gate_t.fired_mask64` exported in `causim.report.v1`.
- [x] **Out-of-Process Multi-Backend CLI Shrinker (`tools/shrink_runner.py`)**:
  - Process-isolated Delta Debugging over `causim.report.v1` JSON reports with `--match-reason` bug pinning, `--native-sim` (`--causim-script=<csv>` + `causim_nsi_run_scenario()`), standalone `--script`, and `--cmd-template` for QEMU Co-Sim.

### v0.4c (Delivered — Zero-Copy Co-Sim, QMP Fast Reset & Reference `native_sim` Demo)
- [x] **Shared-Memory `mmap` + `SCM_RIGHTS` Zero-Copy Fast Path (`backends/qemu_cosim/`)**:
  - `causim_cosim_shm_create` / `causim_cosim_shm_create_file`, `causim_cosim_server_attach_shm`, and `causim_cosim_client_map_shm` (`CAUSIM_COSIM_OP_SHM_MAP`). Verified with 1 MiB cross-process Bulk + `causim_canary_guard` test in `test_cosim`.
- [x] **QEMU QMP Snapshot & Fast-Reset Controller (`tools/qemu_qmp.py`)**:
  - Stdlib-only `QmpClient` & `QemuSnapshotSession` (`savevm`/`loadvm`/`system_reset`) with offline `--self-test` and live verification against `qemu-system-aarch64`.
- [x] **End-to-End Upstream `native_sim` Reference Demo (`examples/zephyr_nsi_demo/`)**:
  - Self-contained Zephyr `native_sim/native/64` demo exercising real `k_mem_slab`, `k_fifo`, `k_work`, `IRQ_CONNECT`, `causim_virq` faults, `causim_scenario`, `causim_pool_oracle`, `seed_runner.py`, and `shrink_runner.py`.

---

### v0.5 (Next — Deeper Firmware Bug-Finding Power)
Focus: catch subtle memory bugs, deep multi-step state bugs, and concurrency races automatically without requiring users to hand-predict every failure mode.

- [x] **First-Class ASan / UBSan Integration**:
  - Crash-safe incremental action-script checkpointing (`causim_scenario_set_checkpoint_report`, auto-enabled in `backends/zephyr_nsi` and CLI templates whenever `--report` is passed) so mid-action ASan/UBSan/SIGABRT/SIGSEGV aborts still preserve the exact `action_script` on disk with zero overhead during normal fuzzing.
  - Built-in sanitizer/signal classifier & report enricher (`tools/sanitizer_parse.py`) enforcing `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1` across `seed_runner.py`, `shrink_runner.py` (`--match-sanitizer`), and `causim_cli.py` (`causim build --sanitizers` for both standalone and Zephyr `native_sim` `CONFIG_ASAN=y` + `CONFIG_UBSAN=y`).
- [x] **Coverage & State-Space Guided DST (Corpus-Guided Exploration)**:
  - Zero-allocation ISO C11 coverage & state-space feedback runtime (`include/causim/coverage.h`, `src/coverage/coverage.c`): supports compiler edge coverage on both GCC (`-fsanitize-coverage=trace-pc` with PIE/ASLR-invariant relative PC edge hashing) and Clang (`-fsanitize-coverage=trace-pc-guard`) via `-DCAUSIM_ENABLE_COVERAGE=ON` / `CONFIG_CAUSIM_NSI_COVERAGE=y` / `causim build --coverage`, plus explicit semantic firmware state hashing (`causim_cov_record_state()` / `causim_cov_record_state_tag()`) automatically exported in `causim.report.v1`.
  - Deterministic corpus-guided explorer (`tools/guided_runner.py` + `causim fuzz`) with frontier-weighted energy scheduling, 7 deterministic `(seed, action_script)` mutators, warm-start `--corpus-in`, multi-bug deduplication, and automatic Delta-Debugging shrinking (`--auto-shrink` / `--save-regression`).
- [ ] **Deterministic Concurrency Interleaving (PCT-Style Perturbation)**:
  - Add an opt-in deterministic scheduler perturbation layer in `backends/zephyr_nsi` (and future RTOS backends) that injects PRNG-controlled preemption/priority shifts at synchronization points, workqueue submissions, and IRQ boundaries — surfacing lock-order, ISR-vs-thread, and TOCTOU races in seconds with 100% seed reproducibility.
- [ ] **Generic Firmware Hardware Fault Models**:
  - **Flash Power-Loss Tear & Bit-Flip Model**: torn-write simulation and crash-recovery invariant oracle for non-volatile storage, logs, and A/B firmware image tables.
  - **Watchdog / Cold-Reset / Re-Init Lifecycle Brick**: standardized fault & verification brick for abrupt reset mid-transaction and clean state re-establishment.

---

### v0.6 (Long-Term Track — Usability, Low-Boilerplate Authoring & Firmware Packs)
Focus: dramatically cut the amount of C code and command-line plumbing a firmware engineer must write to adopt Causim.

- [x] **Unified `causim` CLI (`tools/causim_cli.py` + `pyproject.toml`)**:
  - Single ergonomic stdlib-only entrypoint backed by `causim.json` project manifests (`init`, `build`, `run`, `sweep --auto-shrink --save-regression`, `shrink`, `replay`, `viz`, `status`) and `causim.regression.v1` `.script` files.
- [x] **Project Scaffolding & Templates (`causim init --backend zephyr-nsi|standalone|qemu`)**:
  - Generates ready-to-build `CMakeLists.txt`, `prj.conf`, minimal working harness skeleton (`src/main.c`), `causim.json`, and `regressions/` directory in one command (verified end-to-end in `tests/test_cli.py`).
- [x] **Declarative Scenario & Fault Profiles (`--causim-config=<file>` / `--profile`) + Multi-Bug Failure Deduplication (`sweep --continue-on-fail`)**:
  - Pure ISO C11 JSON profile loader (`causim_scenario_apply_config_json` / `causim_scenario_apply_config_file`) allowing `steps`, action `weight`/`cooldown_steps`/`is_fault`, and fault-gate `mode`/`prob_ppm`/`target_call`/`burst_len`/`period_n`/`mask64`/`max_hits`/`cooldown_calls` to be overridden at runtime (`--causim-config=<file>` on Zephyr `native_sim` & standalone, `--profile <file>` across `causim` CLI and `.script` regressions) **without editing or recompiling C code**.
  - Multi-bug triage & deduplication (`causim sweep --continue-on-fail [--max-failures N]`) powered by `classify_failure()` in `tools/sanitizer_parse.py` and `--match-bucket` in `tools/shrink_runner.py`: collapses failing seeds into unique canonical bug buckets (`triage.json`) and automatically shrinks one minimal `.script` per unique bug bucket without cross-bucket drift.
- [ ] **Low-Boilerplate C Harness DSL / Macros (`include/causim/dsl.h`)**:
  - Concise declarative registration macros (`CAUSIM_ACTION(...)`, `CAUSIM_FAULT_GATE(...)`, `CAUSIM_INVARIANT(...)`, `CAUSIM_NSI_HARNESS_MAIN(...)`) that wire CLI flags, report export, scenario registration, and exit codes automatically — reducing typical harness boilerplate by >50%.
- [ ] **Reusable Generic Firmware Verification Packs**:
  - Ship plug-and-play protocol/subsystem test packs built on `bricks.h` so users only supply thin transport/adapter callbacks instead of writing fuzzers from scratch:
    - *Mailbox / Shared-Memory Ring IPC Pack* (wraparound, fragmentation, CRC corruption, doorbell drop, backpressure, timeout/late-reply);
    - *Non-Volatile Storage / Flash Pack* (torn writes, power cut, wear/bad-block recovery);
    - *Service Isolation & Pool Pressure Pack* (multi-client starvation, HOL blocking, slab leak detection).

---

### v0.7 (CI Operationalization, Generic Visualization & Multi-Target Generality)
Focus: turn Causim from an individual engineer's power tool into an automated team-wide firmware quality gate across diverse targets.

- [ ] **Automated CI Regression Loop & Failure Archiving**:
  - Reference CI workflows supporting tiered testing: fast PR gate (hundreds of seeds in <2s) + Nightly deep chaos sweep (50k–100k+ seeds) + automatic `causim shrink` exporting minimal `.script` regression fixtures + JUnit/SARIF summary output.
- [x] **Generic Interactive Causal Timeline Visualizer (`tools/causim_viz.py` + `causim viz`)**:
  - Protocol-agnostic, zero-dependency single-file HTML timeline visualizer fusing any `causim.report.v1` JSON and/or Perfetto trace JSON: interactive multi-lane virtual-time swimlanes (Scenario Actions + Agents), causal flow arrows (`flow_id`), counter sparklines, `fired_mask64` 64-bit fault-gate heatstrips, ASan/UBSan crash callout, keyboard stepping, and one-click replay command copy.
- [ ] **Broader Firmware Target Backends & Multi-Node Topologies**:
  - **Additional Native RTOS / Bare-Metal Backends**: lightweight FreeRTOS POSIX and bare-metal POSIX backends implementing the same external-clock + external-IRQ-sink contract as `backends/zephyr_nsi/`.
  - **Deepened Full-System QEMU Co-Sim**: streamlined register/DMA/MMU fault-injection templates and QMP snapshot-backed fast sweeps for ARM64 & RISC-V firmware images.
  - **Multi-Node / Multi-Device Topology Simulation**: drive multiple firmware instances under one deterministic Causim virtual clock with injectable inter-node link drop, reorder, latency skew, partition, and single-node reset.

---

## 4. Architectural Guardrails (Keeping Future Iterations Clean)

- **Zero-Dependency C11 Core**: `libcausim` core stays portable ISO C11 with no external runtime dependencies; Python CLI/config/visualization layers sit cleanly on top using stdlib only wherever possible.
- **No Fake-OS Creep**: New firmware targets must attach to real simulators (`native_sim`, POSIX RTOS ports, QEMU, Renode) rather than re-implementing OS internals inside Causim.
- **Determinism First**: Every new capability — sanitizers, coverage guidance, concurrency perturbation, declarative configs, multi-node links — must preserve strict `--causim-seed` / `--causim-script` reproducibility and Delta-Debugging shrinkability.
- **Layering Discipline**: High-level ergonomic macros, configs, and verification packs compile down to the exact same `causim_scenario` / `causim_fault_gate` / `bricks` primitives, so advanced users can always drop down to raw C APIs without fighting the framework.
