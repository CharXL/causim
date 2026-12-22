# Causim (`causim`) User & AI Test Authoring Guide

> **Single-file quick reference.** You do **not** need to scan the repository to write tests with **Causim**. Pick your backend below, copy a template, plug in the bricks you need, and run `seed_runner.py`.

---

## 1. Choose Your Execution Backend (5-Second Rule)

| Backend | When to Use | Throughput | Header to Include |
|---|---|---|---|
| **Zephyr `native_sim`** (`backends/zephyr_nsi/`) | **Primary choice for Zephyr firmware** (real kernel, `k_work`, `k_mem_slab`, `IRQ_CONNECT`, `logging`, Kconfig/DTS) | ~300–1,500 sims/sec | `#include "causim_nsi.h"` |
| **QEMU / External Co-Sim** (`backends/qemu_cosim/`) | **Target-ISA ELF verification** (ARM64/RISC-V, GICv3, MMU, SMP, real startup & driver paths) | ~20–100 sims/sec | `#include "causim_cosim.h"` |
| **Standalone Pure C11** (`libcausim.a`) | Pure-C protocol, ring buffer, or state-machine logic without an RTOS or emulator | ~1,500–3,000 sims/sec | `#include "causim/causim.h"` |

All three backends share the **exact same** `causim_vbus`, `causim_virq`, `causim_checker`, `causim_trace`, `causim_scenario`, `causim_fault_gate`, 5 verification **bricks**, and `causim.report.v1` JSON reports.

---

## 2. Build & Integration Recipes

### A. Build `causim` Standalone
```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```
*(Pass `-DCAUSIM_ENABLE_FIBERS=OFF` on non-x86_64 hosts or when only using external-clock / Co-Sim / Scenario APIs.)*

### B. Add to a Zephyr `native_sim` Test App
In your Zephyr test app's `prj.conf`:
```ini
CONFIG_CAUSIM_NSI=y
CONFIG_CAUSIM_NSI_DEFAULT_SEED=1
CONFIG_NATIVE_SIM_SLOWDOWN_TO_REAL_TIME=n
```
*(Disabling `NATIVE_SIM_SLOWDOWN_TO_REAL_TIME` lets virtual `k_sleep()` advance instantaneously in discrete-event time, boosting fuzz throughput by ~500x.)*
Build with `backends/zephyr_nsi` as an extra Zephyr module:
```bash
west build -b native_sim/native/64 path/to/your_test_app -- \
  -DZEPHYR_EXTRA_MODULES=/abs/path/to/causim/backends/zephyr_nsi \
  -DCONFIG_CAUSIM_NSI=y
```
The compiled `zephyr.exe` automatically gains 4 CLI flags:
- `--causim-seed=<uint64>`
- `--causim-trace=<path.json>` (Perfetto JSON timeline)
- `--causim-report=<path.json>` (`causim.report.v1` structured JSON report)
- `--causim-script=<csv>` (replay explicit action IDs, e.g. `0,0,0,0,1`, used by `shrink_runner.py`)

### C. Link into a QEMU / External Co-Sim Host Harness
Link against `libcausim_cosim.a` and `libcausim.a` (built by the root `CMakeLists.txt`), and include `backends/qemu_cosim/include/causim_cosim.h`.

---

## 3. Copy-Paste Test Templates

### Template A: Zephyr `native_sim` Test with `causim_scenario` + Bricks (Recommended)

```c
#include <zephyr/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include "causim_nsi.h"

typedef struct test_ctx {
    causim_pool_oracle_t     pool;
    causim_liveness_oracle_t live;
    causim_fault_gate_t      eagain_gate;
    int                      ch_fast;
    int                      ch_slow;
    bool                     slow_stalled;
    uint64_t                 next_id;
} test_ctx_t;

static void act_send_low(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    uint64_t id = ++c->next_id;
    bool ok = (/* call real firmware API; inject fault via gate if needed */
               !causim_fault_gate_should_fire(&c->eagain_gate, sim));
    causim_pool_oracle_on_alloc(&c->pool, sim, id, CAUSIM_POOL_LOW, ok);
}

static void act_send_critical(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    uint64_t id = ++c->next_id;
    bool ok = true; /* replace with real firmware critical-event submit result */
    causim_pool_oracle_on_alloc(&c->pool, sim, id, CAUSIM_POOL_CRITICAL, ok);
}

static void on_step_advance_zephyr(causim_sim_t *sim, uint64_t step, void *arg) {
    (void)sim;
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    k_sleep(K_USEC(100));         /* Let real Zephyr threads/workqueues run */
    (void)causim_nsi_sync_now();  /* Sync causim virtual clock & run invariants */
    causim_liveness_beat(&c->live, causim_nsi_sim(), c->ch_fast, 1ULL);
}

int main(void) {
    /* seed=0 automatically uses --causim-seed=<N> from CLI */
    causim_sim_t *sim = causim_nsi_init(0ULL, NULL);

    static test_ctx_t ctx;
    causim_pool_oracle_init(&ctx.pool, "shared_pool", 8U, 1U /* critical reserve */);
    causim_pool_oracle_attach(&ctx.pool, sim);

    causim_liveness_init(&ctx.live, "svc_isolation");
    ctx.ch_fast = causim_liveness_register(&ctx.live, sim, "fast_svc", 5000000ULL);
    ctx.ch_slow = causim_liveness_register(&ctx.live, sim, "slow_svc", 5000000ULL);
    causim_liveness_attach(&ctx.live, sim);

    /* Inject transient -EAGAIN with 20% probability, up to 5 times, cooldown 2 calls */
    causim_fault_gate_init_prob(&ctx.eagain_gate, "bus_eagain", 200000U, 5ULL, 2ULL);

    static causim_scenario_t sc;
    causim_scenario_init(&sc, sim, "mixed_stress");
    causim_scenario_attach_gate(&sc, &ctx.eagain_gate);
    causim_scenario_set_step_hook(&sc, on_step_advance_zephyr, &ctx);

    causim_scenario_action_cfg_t a_low  = {"send_low",  60U, 0U, false, NULL, act_send_low,      &ctx};
    causim_scenario_action_cfg_t a_crit = {"send_crit", 20U, 0U, false, NULL, act_send_critical, &ctx};
    causim_scenario_add_action(&sc, &a_low);
    causim_scenario_add_action(&sc, &a_crit);

    /* Automatically attaches scenario for --causim-report and replays --causim-script if given */
    (void)causim_nsi_run_scenario(&sc, 200ULL);

    /* Finalize: exports --causim-trace and --causim-report if passed on CLI */
    causim_run_result_t res = causim_nsi_finish(NULL);
    if (res.status != CAUSIM_OK) {
        fprintf(stderr, "FAIL seed=%llu reason=%s\n",
                (unsigned long long)res.seed, res.reason);
        exit(1);
    }
    printf("PASS seed=%llu\n", (unsigned long long)res.seed);
    exit(0);
}
```

### Template B: Pure-C11 External-Clock Scenario Test (No RTOS Required)

```c
#include <stdio.h>
#include "causim/causim.h"

static void step_clock(causim_sim_t *sim, uint64_t step, void *ctx) {
    uint64_t *now_ns = (uint64_t *)ctx;
    (void)step;
    *now_ns += 1000ULL;
    (void)causim_sim_step_to_ns(sim, *now_ns);
}

int run_one_seed(uint64_t seed, const char *report_path) {
    causim_config_t cfg = causim_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;

    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    causim_scenario_t sc;
    uint64_t now_ns = 0ULL;

    causim_scenario_init(&sc, sim, "my_protocol_fuzz");
    causim_scenario_set_step_hook(&sc, step_clock, &now_ns);
    /* Register actions via causim_scenario_add_action(...) and attach bricks */

    (void)causim_scenario_run(&sc, 500ULL);

    if (report_path) {
        causim_report_export_json(sim, &sc, report_path);
    }
    causim_run_result_t res = causim_sim_result(sim);
    causim_sim_destroy(sim);
    return (res.status == CAUSIM_OK) ? 0 : 1;
}
```

### Template C: QEMU / External Co-Sim Host Server (with Zero-Copy `mmap` SHM & QMP Fast Reset)

```c
#include "causim_cosim.h"

int run_cosim_server(uint64_t seed, const char *sock_path,
                     const char *trace_path, const char *report_path) {
    causim_config_t cfg = causim_config_default();
    cfg.max_steps = 0U;
    causim_sim_t *sim = causim_sim_create(seed, &cfg);

    /* Register virtual MMIO BARs, SHM regions, IRQ fault policies, invariants */
    causim_vbus_register_shm(causim_sim_vbus(sim), "dma_ring", 0x10000000ULL, 4096U, false);

    /* Optional: attach a zero-copy POSIX mmap arena (e.g. 4 MiB Bulk buffer shared via SCM_RIGHTS) */
    causim_cosim_shm_t bulk_shm;
    causim_cosim_shm_create(&bulk_shm, 0xC0000000ULL, 4U * 1024U * 1024U);

    causim_irq_fault_cfg_t irq_cfg = causim_irq_fault_default();
    irq_cfg.drop_prob_ppm  = 250000U; /* 25% IRQ drop */
    irq_cfg.storm_prob_ppm = 150000U; /* 15% IRQ storm */
    causim_virq_set_fault_cfg(causim_sim_virq(sim), &irq_cfg);

    causim_cosim_server_t srv;
    if (causim_cosim_server_listen_unix(&srv, sim, sock_path) != CAUSIM_OK) {
        causim_cosim_shm_close(&bulk_shm);
        causim_sim_destroy(sim);
        return 1;
    }
    causim_cosim_server_attach_shm(&srv, &bulk_shm);

    /* Blocks in lockstep until guest sends SHUTDOWN, closes socket, or invariant fails */
    causim_run_result_t res = causim_cosim_server_run(&srv);

    if (trace_path)  causim_trace_export_perfetto(causim_sim_trace(sim), trace_path);
    if (report_path) causim_report_export_json(sim, NULL, report_path);

    causim_cosim_server_close(&srv);
    causim_cosim_shm_close(&bulk_shm);
    causim_sim_destroy(sim);
    return (res.status == CAUSIM_OK) ? 0 : 1;
}
```
*(For fast multi-seed resets without cold-booting QEMU every time, drive QEMU via `tools/qemu_qmp.py` `QemuSnapshotSession` with `snapshot_save` / `snapshot_restore` / `fast_reset`.)*

---

## 4. Verification Bricks Cookbook (`include/causim/bricks.h`)

All 5 bricks are **allocation-free**, work across all 3 backends, and immediately call `causim_sim_fail(...)` with a precise diagnostic string on violation.

### Brick 1: `causim_pair_tracker_t` — Request/Response & Cross-Talk Reconciliation
**Use for**: IPC command/reply matching, concurrent queries, timeout & late-reply handling.
```c
causim_pair_tracker_t tr;
causim_pair_tracker_init(&tr, "ipc_cmd", 64U /* max inflight */, true /* allow_late_reply */);
causim_pair_tracker_attach(&tr, sim); /* Auto-checks timeouts every step */

uint64_t h = causim_fnv1a64(req_buf, req_len);
causim_pair_send(&tr, sim, req_id, channel, opcode, h, 5000000ULL /* 5ms timeout */);

/* On reply arrival: catches unknown/duplicate ID, channel/opcode cross-talk, payload hash mismatch */
causim_pair_recv(&tr, sim, rep_id, channel, opcode, causim_fnv1a64(rep_buf, rep_len));

/* Optional: simulate client timeout/cancel so a subsequent arrival is tracked as late_reply */
causim_pair_cancel(&tr, sim, req_id);

/* End-of-test drain check */
causim_pair_assert_drained(&tr, sim);
```

### Brick 2: `causim_ring_oracle_t` — Ring Buffer Wrap-Around & Ordering
**Use for**: Submission/completion queues (strict FIFO) and DDR log rings (`allow_overwrite = true`).
```c
causim_ring_oracle_t ro;
causim_ring_oracle_init(&ro, "sq_ring", 256U, false /* strict FIFO; true = overwrite log ring */);

causim_ring_oracle_push(&ro, sim, seq, causim_fnv1a64(item, item_len));
causim_ring_oracle_pop(&ro, sim, out_seq, causim_fnv1a64(out_item, out_len));

uint64_t wraps = causim_ring_oracle_wraps(&ro); /* Verify >= 2 wraps */
causim_ring_oracle_assert_drained(&ro, sim);
```

### Brick 3: `causim_pool_oracle_t` — Shared Pool Starvation, Watermark & Leak
**Use for**: Shared `k_mem_slab` / `net_buf` / event pools where noisy low-priority traffic must not starve fatal/critical events.
```c
causim_pool_oracle_t po;
causim_pool_oracle_init(&po, "event_pool", 8U /* capacity */, 1U /* critical reserve */);
causim_pool_oracle_attach(&po, sim);

/* Fails immediately if CAUSIM_POOL_CRITICAL fails while active_critical < critical_reserve */
causim_pool_oracle_on_alloc(&po, sim, item_id, CAUSIM_POOL_LOW,      low_ok);
causim_pool_oracle_on_alloc(&po, sim, crit_id, CAUSIM_POOL_CRITICAL, crit_ok);
causim_pool_oracle_on_free(&po, sim, item_id);   /* Catches double-free & unknown ID */
causim_pool_oracle_assert_drained(&po, sim);     /* Catches leaks; read po.peak_total */
```

### Brick 4: Poison & Canary Guards — Stale-Data Leak & OOB Detection
**Use for**: Detecting uninitialized slab/padding leaks (e.g. `NULL`/short payload leaking stale `0xDEADBEEF`) and out-of-bounds DMA/Bulk writes.
```c
/* Stale memory leak check */
causim_poison_fill_u32(slab_buf, sizeof(slab_buf), 0xDEADBEEFU);
/* ... run firmware populate/serialize into wire_buf ... */
causim_poison_check_no_u32(sim, "wire_payload", wire_buf, wire_len, 0xDEADBEEFU);

/* Leading & trailing OOB guard bands */
uint8_t arena[32 + 4096 + 32];
causim_canary_guard_t cg;
causim_canary_init(&cg, "bulk_buf", arena, 32U, 4096U, 0xA5U);
void *payload = causim_canary_payload(&cg);
/* ... run firmware Bulk/DMA transfer on payload[0..4095] ... */
causim_canary_verify(&cg, sim);
```

### Brick 5: `causim_liveness_oracle_t` — Multi-Service / Multi-VF Isolation
**Use for**: Verifying that stalling one faulty consumer/VF does **not** freeze independent healthy services/VFs.
```c
causim_liveness_oracle_t lo;
causim_liveness_init(&lo, "vf_isolation");
int vf0 = causim_liveness_register(&lo, sim, "vf0", 2000000ULL /* 2ms max gap */);
int vf1 = causim_liveness_register(&lo, sim, "vf1", 2000000ULL);
causim_liveness_attach(&lo, sim);

/* Intentionally stall VF0; invariant ensures VF1 keeps beating within 2ms */
causim_liveness_set_stalled(&lo, sim, vf0, true);
causim_liveness_beat(&lo, sim, vf1, 1ULL);
```

---

## 5. Fault Injection Quick Reference

### A. `causim_fault_gate_t` (Driver / Bus / Hook Return Faults)
| Mode | Init Function | Behavior |
|---|---|---|
| Disabled | `causim_fault_gate_init_off(&g, name)` | Never fires |
| Probabilistic | `causim_fault_gate_init_prob(&g, name, prob_ppm, max_hits, cooldown)` | Fires via deterministic sim PRNG |
| One-shot / Burst | `causim_fault_gate_init_oneshot(&g, name, target_call, burst_len)` | Fires on calls `[target .. target + burst - 1]` |
| Periodic | `causim_fault_gate_init_periodic(&g, name, period_n, max_hits)` | Fires every `N`-th call (`N, 2N, ...`) |
| Exact Bitmask | `causim_fault_gate_init_mask64(&g, name, mask64)` | Fires on call `i` iff `(mask64 >> i) & 1` |

Query at any hook site: `if (causim_fault_gate_should_fire(&g, sim)) return -EAGAIN;`

### B. Virtual IRQ Faults (`include/causim/virq.h`)
```c
causim_irq_fault_cfg_t ic = causim_irq_fault_default();
ic.delay_min_ns    = 50ULL;
ic.delay_max_ns    = 5000ULL;
ic.drop_prob_ppm   = 200000U; /* 20% lost IRQ */
ic.storm_prob_ppm  = 150000U; /* 15% duplicate IRQ burst */
ic.storm_max_burst = 4U;
causim_virq_set_fault_cfg(causim_sim_virq(sim), &ic);
/* In Zephyr native_sim, map causim vector -> NSI IRQ line once: */
causim_nsi_bind_irq(0U, 20U);
/* Raise from any thread/model, then sync NSI event queue: */
causim_virq_raise(causim_sim_virq(sim), 0U);
causim_nsi_sync_event();
```

### C. Weak-Memory & Non-Coherent DMA Bus (`include/causim/vbus.h`)
- Register shared memory with `coherent = false` to catch missing `causim_vbus_dma_flush()` / `causim_vbus_dma_inv()` and 64-byte false sharing.
- Route descriptor writes through `causim_vbus_shm_write*()` and doorbell rings through `causim_vbus_mmio_write32()` to catch missing `causim_vbus_wmb()`.
- For zero-modification firmware operating directly on `MT_NORMAL_NC` C structs, obtain the backing pointer via `causim_vbus_shm_host_ptr(bus, addr, len)`.

---

## 6. Running, Parallel Fuzzing, Reproducing & Debugging

### Coverage & State-Space Guided DST (`causim fuzz` / `tools/guided_runner.py`)

Blind random sweeps are great for shallow concurrency races, but struggle on deep multi-step firmware state machines (e.g., `BOOT -> AUTH -> SYNC -> FAILOVER -> CORRUPT`). Enable coverage & state-space feedback to explore frontiers automatically:

1. **Compiler edge coverage** (GCC `-fsanitize-coverage=trace-pc` & Clang `-fsanitize-coverage=trace-pc-guard`, zero external runtime libraries):
   ```bash
   causim build --coverage
   causim fuzz --runs 500 --auto-shrink --save-regression deep_bug
   ```
   For Zephyr `native_sim`, pass `CONFIG_CAUSIM_NSI_COVERAGE=y` (automatically enabled by `causim build --coverage`).
2. **Semantic firmware state hashing** (works even without compiler instrumentation, ideal for data-driven FSMs):
   ```c
   uint64_t h = causim_cov_mix_u64((uint64_t)fsm_state, (uint64_t)inflight_cnt);
   causim_cov_record_state_tag("fw_fsm", h);
   ```
3. **Standalone invocation & corpus warm-start**:
   ```bash
   python3 tools/guided_runner.py \
     --bin ./build/my_harness --runs 1000 --jobs 8 --fuzzer-seed 1 \
     --continue-on-fail --out-dir .causim/guided
   # Reuse saved corpus in nightly CI runs:
   causim fuzz --corpus-in .causim/guided/corpus.json --runs 1000
   ```

### Parallel Fuzzing with `tools/seed_runner.py`

```bash
# 1. Zephyr native_sim binary (1 seed per isolated process, auto-saves trace + JSON report on failure)
python3 tools/seed_runner.py \
  --bin ./build/zephyr/zephyr.exe --native-sim \
  --seeds 1000 --jobs 8 \
  --trace-on-fail /tmp/fail_trace.json \
  --report-on-fail /tmp/fail_report.json

# 2. Standalone causim binary
python3 tools/seed_runner.py \
  --bin ./build/ring_bug_zoo --mode clean \
  --seeds 2000 --jobs 8

# 3. QEMU Co-Sim wrapper script (or any custom CLI)
python3 tools/seed_runner.py \
  --bin ./run_qemu_cosim.sh \
  --cmd-template "{bin} --seed {seed} --trace {trace} --report {report}" \
  --seeds 100 --jobs 4 \
  --trace-on-fail /tmp/qemu_fail.json \
  --report-on-fail /tmp/qemu_report.json
```

### Inspecting a Failure

1. **Read the structured JSON report** (`--report-on-fail /tmp/fail_report.json`):
   - `seed`: exact failing 64-bit seed.
   - `reason`: brick/invariant error message (e.g. `pool[shared_pool]: CRITICAL item_id=9 STARVED ...`).
   - `scenario.fault_gates`: which fault gates fired and how many times.
   - `scenario.action_script`: exact integer sequence of action IDs (e.g. `[0, 0, 2, 0, 0, 1]`).
2. **Automatically shrink a long failing run to a minimal repro (`tools/shrink_runner.py`)**:
   ```bash
   # Works on Zephyr native_sim (--native-sim), standalone binaries, or QEMU (--cmd-template)
   python3 tools/shrink_runner.py \
     --bin ./build/zephyr/zephyr.exe --native-sim \
     --report /tmp/fail_report.json \
     --match-reason "STARVED" \
     --out-report /tmp/shrunk_report.json \
     --out-trace /tmp/shrunk_trace.json
   ```
   Or shrink in-process in C11 using `causim_shrink_action_script()` / `causim_shrink_mask64()` (using `fault_gate.fired_mask64`).
3. **Replay a minimal script deterministically** (even with a different seed):
   ```c
   const uint32_t repro[] = {0U, 0U, 0U, 0U, 1U};
   causim_scenario_run_script(&sc, repro, 5U);
   ```
4. **Inspect the causal timeline**:
   - Generate a standalone offline interactive HTML timeline fusing both your `causim.report.v1` JSON (action script, `fired_mask64` fault gates, Sanitizer crash details) and Perfetto trace:
     ```bash
     causim viz                                              # auto-discovers latest .causim/ report + trace
     python3 tools/causim_viz.py --report /tmp/shrunk_report.json --trace /tmp/shrunk_trace.json --out timeline.html
     ```
   - Or drag `/tmp/fail_trace.json` directly into [https://ui.perfetto.dev](https://ui.perfetto.dev) to view thread scheduling, MMIO/SHM ops, IRQ drops/storms, fault-gate hits, pool watermark counters, and causal flow arrows.

---

## 7. Six Golden Rules for Test Authors (Human & AI)

1. **Never use `rand()`, `time()`, or wall-clock `usleep()`** — always draw randomness from `causim_sim_prng(sim)` (or `causim_fault_gate` / `causim_scenario`) and advance time via virtual clocks (`k_sleep` in `native_sim`, `-icount` in QEMU, `causim_sim_step_to_ns` in external-clock mode).
2. **Isolate static firmware state per seed** — always use `--native-sim` or `--isolate` in `seed_runner.py` when testing real firmware binaries that contain global static state.
3. **Prefer `causim_scenario` + `can_run` preconditions over hard-coded loops** — let the PRNG explore unexpected interleavings (e.g. fault injection mid-recovery, Host early arrival before ready).
4. **Always attach bricks before running** (`causim_*_attach`) and assert clean drain at the end (`causim_*_assert_drained`) so transient corruption, timeouts, and leaks cannot slip past.
5. **Keep tests self-verifying with clear exit codes** — exit `0` on `CAUSIM_OK`, non-zero on failure, and always call `causim_nsi_finish(NULL)` / `causim_report_export_json(...)` before exiting.
6. **Never modify firmware source just to test it** — inject faults at hardware/bus/driver boundaries (`causim_vbus`, `causim_virq`, `causim_fault_gate`, mock HAL/device nodes) while compiling unmodified upstream firmware.
