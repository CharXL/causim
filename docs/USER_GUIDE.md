# `deterministic-bus` (`detbus`) User & AI Test Authoring Guide

> **Single-file quick reference.** You do **not** need to scan the repository to write tests with `detbus`. Pick your backend below, copy a template, plug in the bricks you need, and run `seed_runner.py`.

---

## 1. Choose Your Execution Backend (5-Second Rule)

| Backend | When to Use | Throughput | Header to Include |
|---|---|---|---|
| **Zephyr `native_sim`** (`backends/zephyr_nsi/`) | **Primary choice for Zephyr firmware** (real kernel, `k_work`, `k_mem_slab`, `IRQ_CONNECT`, `logging`, Kconfig/DTS) | ~300–1,500 sims/sec | `#include "detbus_nsi.h"` |
| **QEMU / External Co-Sim** (`backends/qemu_cosim/`) | **Target-ISA ELF verification** (ARM64/RISC-V, GICv3, MMU, SMP, real startup & driver paths) | ~20–100 sims/sec | `#include "detbus_cosim.h"` |
| **Standalone Pure C11** (`libdetbus.a`) | Pure-C protocol/state-machine/ring/RAS logic without an RTOS or emulator | ~1,500–3,000 sims/sec | `#include "detbus/detbus.h"` |

All three backends share the **exact same** `detbus_vbus`, `detbus_virq`, `detbus_checker`, `detbus_trace`, `detbus_scenario`, `detbus_fault_gate`, 5 verification **bricks**, and `detbus.report.v1` JSON reports.

---

## 2. Build & Integration Recipes

### A. Build `deterministic-bus` Standalone
```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```
*(Pass `-DDETBUS_ENABLE_FIBERS=OFF` on non-x86_64 hosts or when only using external-clock / Co-Sim / Scenario APIs.)*

### B. Add to a Zephyr `native_sim` Test App
In your Zephyr test app's `prj.conf`:
```ini
CONFIG_DETBUS_NSI=y
CONFIG_DETBUS_NSI_DEFAULT_SEED=1
CONFIG_NATIVE_SIM_SLOWDOWN_TO_REAL_TIME=n
```
*(Disabling `NATIVE_SIM_SLOWDOWN_TO_REAL_TIME` lets virtual `k_sleep()` advance instantaneously in discrete-event time, boosting fuzz throughput by ~500x.)*
Build with `backends/zephyr_nsi` as an extra Zephyr module:
```bash
west build -b native_sim/native/64 path/to/your_test_app -- \
  -DZEPHYR_EXTRA_MODULES=/abs/path/to/deterministic-bus/backends/zephyr_nsi \
  -DCONFIG_DETBUS_NSI=y
```
The compiled `zephyr.exe` automatically gains 4 CLI flags:
- `--detbus-seed=<uint64>`
- `--detbus-trace=<path.json>` (Perfetto JSON timeline)
- `--detbus-report=<path.json>` (`detbus.report.v1` structured JSON report)
- `--detbus-script=<csv>` (replay explicit action IDs, e.g. `0,0,0,0,1`, used by `shrink_runner.py`)

### C. Link into a QEMU / External Co-Sim Host Harness
Link against `libdetbus_cosim.a` and `libdetbus.a` (built by the root `CMakeLists.txt`), and include `backends/qemu_cosim/include/detbus_cosim.h`.

---

## 3. Copy-Paste Test Templates

### Template A: Zephyr `native_sim` Test with `detbus_scenario` + Bricks (Recommended)

```c
#include <zephyr/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include "detbus_nsi.h"

typedef struct test_ctx {
    detbus_pool_oracle_t     pool;
    detbus_liveness_oracle_t live;
    detbus_fault_gate_t      eagain_gate;
    int                      ch_fast;
    int                      ch_slow;
    bool                     slow_stalled;
    uint64_t                 next_id;
} test_ctx_t;

static void act_send_low(detbus_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    uint64_t id = ++c->next_id;
    bool ok = (/* call real firmware API; inject fault via gate if needed */
               !detbus_fault_gate_should_fire(&c->eagain_gate, sim));
    detbus_pool_oracle_on_alloc(&c->pool, sim, id, DETBUS_POOL_LOW, ok);
}

static void act_send_critical(detbus_sim_t *sim, uint64_t step, void *arg) {
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    uint64_t id = ++c->next_id;
    bool ok = true; /* replace with real firmware critical-event submit result */
    detbus_pool_oracle_on_alloc(&c->pool, sim, id, DETBUS_POOL_CRITICAL, ok);
}

static void on_step_advance_zephyr(detbus_sim_t *sim, uint64_t step, void *arg) {
    (void)sim;
    (void)step;
    test_ctx_t *c = (test_ctx_t *)arg;
    k_sleep(K_USEC(100));         /* Let real Zephyr threads/workqueues run */
    (void)detbus_nsi_sync_now();  /* Sync detbus virtual clock & run invariants */
    detbus_liveness_beat(&c->live, detbus_nsi_sim(), c->ch_fast, 1ULL);
}

int main(void) {
    /* seed=0 automatically uses --detbus-seed=<N> from CLI */
    detbus_sim_t *sim = detbus_nsi_init(0ULL, NULL);

    static test_ctx_t ctx;
    detbus_pool_oracle_init(&ctx.pool, "shared_pool", 8U, 1U /* critical reserve */);
    detbus_pool_oracle_attach(&ctx.pool, sim);

    detbus_liveness_init(&ctx.live, "svc_isolation");
    ctx.ch_fast = detbus_liveness_register(&ctx.live, sim, "fast_svc", 5000000ULL);
    ctx.ch_slow = detbus_liveness_register(&ctx.live, sim, "slow_svc", 5000000ULL);
    detbus_liveness_attach(&ctx.live, sim);

    /* Inject transient -EAGAIN with 20% probability, up to 5 times, cooldown 2 calls */
    detbus_fault_gate_init_prob(&ctx.eagain_gate, "bus_eagain", 200000U, 5ULL, 2ULL);

    static detbus_scenario_t sc;
    detbus_scenario_init(&sc, sim, "mixed_stress");
    detbus_scenario_attach_gate(&sc, &ctx.eagain_gate);
    detbus_scenario_set_step_hook(&sc, on_step_advance_zephyr, &ctx);

    detbus_scenario_action_cfg_t a_low  = {"send_low",  60U, 0U, false, NULL, act_send_low,      &ctx};
    detbus_scenario_action_cfg_t a_crit = {"send_crit", 20U, 0U, false, NULL, act_send_critical, &ctx};
    detbus_scenario_add_action(&sc, &a_low);
    detbus_scenario_add_action(&sc, &a_crit);

    /* Automatically attaches scenario for --detbus-report and replays --detbus-script if given */
    (void)detbus_nsi_run_scenario(&sc, 200ULL);

    /* Finalize: exports --detbus-trace and --detbus-report if passed on CLI */
    detbus_run_result_t res = detbus_nsi_finish(NULL);
    if (res.status != DETBUS_OK) {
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
#include "detbus/detbus.h"

static void step_clock(detbus_sim_t *sim, uint64_t step, void *ctx) {
    uint64_t *now_ns = (uint64_t *)ctx;
    (void)step;
    *now_ns += 1000ULL;
    (void)detbus_sim_step_to_ns(sim, *now_ns);
}

int run_one_seed(uint64_t seed, const char *report_path) {
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;

    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
    detbus_scenario_t sc;
    uint64_t now_ns = 0ULL;

    detbus_scenario_init(&sc, sim, "my_protocol_fuzz");
    detbus_scenario_set_step_hook(&sc, step_clock, &now_ns);
    /* Register actions via detbus_scenario_add_action(...) and attach bricks */

    (void)detbus_scenario_run(&sc, 500ULL);

    if (report_path) {
        detbus_report_export_json(sim, &sc, report_path);
    }
    detbus_run_result_t res = detbus_sim_result(sim);
    detbus_sim_destroy(sim);
    return (res.status == DETBUS_OK) ? 0 : 1;
}
```

### Template C: QEMU / External Co-Sim Host Server (with Zero-Copy `mmap` SHM & QMP Fast Reset)

```c
#include "detbus_cosim.h"

int run_cosim_server(uint64_t seed, const char *sock_path,
                     const char *trace_path, const char *report_path) {
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);

    /* Register virtual MMIO BARs, SHM regions, IRQ fault policies, invariants */
    detbus_vbus_register_shm(detbus_sim_vbus(sim), "dma_ring", 0x10000000ULL, 4096U, false);

    /* Optional: attach a zero-copy POSIX mmap arena (e.g. 4 MiB Bulk buffer shared via SCM_RIGHTS) */
    detbus_cosim_shm_t bulk_shm;
    detbus_cosim_shm_create(&bulk_shm, 0xC0000000ULL, 4U * 1024U * 1024U);

    detbus_irq_fault_cfg_t irq_cfg = detbus_irq_fault_default();
    irq_cfg.drop_prob_ppm  = 250000U; /* 25% IRQ drop */
    irq_cfg.storm_prob_ppm = 150000U; /* 15% IRQ storm */
    detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &irq_cfg);

    detbus_cosim_server_t srv;
    if (detbus_cosim_server_listen_unix(&srv, sim, sock_path) != DETBUS_OK) {
        detbus_cosim_shm_close(&bulk_shm);
        detbus_sim_destroy(sim);
        return 1;
    }
    detbus_cosim_server_attach_shm(&srv, &bulk_shm);

    /* Blocks in lockstep until guest sends SHUTDOWN, closes socket, or invariant fails */
    detbus_run_result_t res = detbus_cosim_server_run(&srv);

    if (trace_path)  detbus_trace_export_perfetto(detbus_sim_trace(sim), trace_path);
    if (report_path) detbus_report_export_json(sim, NULL, report_path);

    detbus_cosim_server_close(&srv);
    detbus_cosim_shm_close(&bulk_shm);
    detbus_sim_destroy(sim);
    return (res.status == DETBUS_OK) ? 0 : 1;
}
```
*(For fast multi-seed resets without cold-booting QEMU every time, drive QEMU via `tools/qemu_qmp.py` `QemuSnapshotSession` with `snapshot_save` / `snapshot_restore` / `fast_reset`.)*

---

## 4. Verification Bricks Cookbook (`include/detbus/bricks.h`)

All 5 bricks are **allocation-free**, work across all 3 backends, and immediately call `detbus_sim_fail(...)` with a precise diagnostic string on violation.

### Brick 1: `detbus_pair_tracker_t` — Request/Response & Cross-Talk Reconciliation
**Use for**: IPC command/reply matching, concurrent queries, timeout & late-reply handling.
```c
detbus_pair_tracker_t tr;
detbus_pair_tracker_init(&tr, "ipc_cmd", 64U /* max inflight */, true /* allow_late_reply */);
detbus_pair_tracker_attach(&tr, sim); /* Auto-checks timeouts every step */

uint64_t h = detbus_fnv1a64(req_buf, req_len);
detbus_pair_send(&tr, sim, req_id, channel, opcode, h, 5000000ULL /* 5ms timeout */);

/* On reply arrival: catches unknown/duplicate ID, channel/opcode cross-talk, payload hash mismatch */
detbus_pair_recv(&tr, sim, rep_id, channel, opcode, detbus_fnv1a64(rep_buf, rep_len));

/* Optional: simulate client timeout/cancel so a subsequent arrival is tracked as late_reply */
detbus_pair_cancel(&tr, sim, req_id);

/* End-of-test drain check */
detbus_pair_assert_drained(&tr, sim);
```

### Brick 2: `detbus_ring_oracle_t` — Ring Buffer Wrap-Around & Ordering
**Use for**: Submission/completion queues (strict FIFO) and DDR log rings (`allow_overwrite = true`).
```c
detbus_ring_oracle_t ro;
detbus_ring_oracle_init(&ro, "sq_ring", 256U, false /* strict FIFO; true = overwrite log ring */);

detbus_ring_oracle_push(&ro, sim, seq, detbus_fnv1a64(item, item_len));
detbus_ring_oracle_pop(&ro, sim, out_seq, detbus_fnv1a64(out_item, out_len));

uint64_t wraps = detbus_ring_oracle_wraps(&ro); /* Verify >= 2 wraps */
detbus_ring_oracle_assert_drained(&ro, sim);
```

### Brick 3: `detbus_pool_oracle_t` — Shared Pool Starvation, Watermark & Leak
**Use for**: Shared `k_mem_slab` / `net_buf` / event pools where noisy low-priority traffic must not starve fatal/critical events.
```c
detbus_pool_oracle_t po;
detbus_pool_oracle_init(&po, "event_pool", 8U /* capacity */, 1U /* critical reserve */);
detbus_pool_oracle_attach(&po, sim);

/* Fails immediately if DETBUS_POOL_CRITICAL fails while active_critical < critical_reserve */
detbus_pool_oracle_on_alloc(&po, sim, item_id, DETBUS_POOL_LOW,      low_ok);
detbus_pool_oracle_on_alloc(&po, sim, crit_id, DETBUS_POOL_CRITICAL, crit_ok);
detbus_pool_oracle_on_free(&po, sim, item_id);   /* Catches double-free & unknown ID */
detbus_pool_oracle_assert_drained(&po, sim);     /* Catches leaks; read po.peak_total */
```

### Brick 4: Poison & Canary Guards — Stale-Data Leak & OOB Detection
**Use for**: Detecting uninitialized slab/padding leaks (e.g. `NULL`/short payload leaking stale `0xDEADBEEF`) and out-of-bounds DMA/Bulk writes.
```c
/* Stale memory leak check */
detbus_poison_fill_u32(slab_buf, sizeof(slab_buf), 0xDEADBEEFU);
/* ... run firmware populate/serialize into wire_buf ... */
detbus_poison_check_no_u32(sim, "wire_payload", wire_buf, wire_len, 0xDEADBEEFU);

/* Leading & trailing OOB guard bands */
uint8_t arena[32 + 4096 + 32];
detbus_canary_guard_t cg;
detbus_canary_init(&cg, "bulk_buf", arena, 32U, 4096U, 0xA5U);
void *payload = detbus_canary_payload(&cg);
/* ... run firmware Bulk/DMA transfer on payload[0..4095] ... */
detbus_canary_verify(&cg, sim);
```

### Brick 5: `detbus_liveness_oracle_t` — Multi-Service / Multi-VF Isolation
**Use for**: Verifying that stalling one faulty consumer/VF does **not** freeze independent healthy services/VFs.
```c
detbus_liveness_oracle_t lo;
detbus_liveness_init(&lo, "vf_isolation");
int vf0 = detbus_liveness_register(&lo, sim, "vf0", 2000000ULL /* 2ms max gap */);
int vf1 = detbus_liveness_register(&lo, sim, "vf1", 2000000ULL);
detbus_liveness_attach(&lo, sim);

/* Intentionally stall VF0; invariant ensures VF1 keeps beating within 2ms */
detbus_liveness_set_stalled(&lo, sim, vf0, true);
detbus_liveness_beat(&lo, sim, vf1, 1ULL);
```

---

## 5. Fault Injection Quick Reference

### A. `detbus_fault_gate_t` (Driver / Bus / Hook Return Faults)
| Mode | Init Function | Behavior |
|---|---|---|
| Disabled | `detbus_fault_gate_init_off(&g, name)` | Never fires |
| Probabilistic | `detbus_fault_gate_init_prob(&g, name, prob_ppm, max_hits, cooldown)` | Fires via deterministic sim PRNG |
| One-shot / Burst | `detbus_fault_gate_init_oneshot(&g, name, target_call, burst_len)` | Fires on calls `[target .. target + burst - 1]` |
| Periodic | `detbus_fault_gate_init_periodic(&g, name, period_n, max_hits)` | Fires every `N`-th call (`N, 2N, ...`) |
| Exact Bitmask | `detbus_fault_gate_init_mask64(&g, name, mask64)` | Fires on call `i` iff `(mask64 >> i) & 1` |

Query at any hook site: `if (detbus_fault_gate_should_fire(&g, sim)) return -EAGAIN;`

### B. Virtual IRQ Faults (`include/detbus/virq.h`)
```c
detbus_irq_fault_cfg_t ic = detbus_irq_fault_default();
ic.delay_min_ns    = 50ULL;
ic.delay_max_ns    = 5000ULL;
ic.drop_prob_ppm   = 200000U; /* 20% lost IRQ */
ic.storm_prob_ppm  = 150000U; /* 15% duplicate IRQ burst */
ic.storm_max_burst = 4U;
detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &ic);
/* In Zephyr native_sim, map detbus vector -> NSI IRQ line once: */
detbus_nsi_bind_irq(0U, 20U);
/* Raise from any thread/model, then sync NSI event queue: */
detbus_virq_raise(detbus_sim_virq(sim), 0U);
detbus_nsi_sync_event();
```

### C. Weak-Memory & Non-Coherent DMA Bus (`include/detbus/vbus.h`)
- Register shared memory with `coherent = false` to catch missing `detbus_vbus_dma_flush()` / `detbus_vbus_dma_inv()` and 64-byte false sharing.
- Route descriptor writes through `detbus_vbus_shm_write*()` and doorbell rings through `detbus_vbus_mmio_write32()` to catch missing `detbus_vbus_wmb()`.
- For zero-modification firmware operating directly on `MT_NORMAL_NC` C structs, obtain the backing pointer via `detbus_vbus_shm_host_ptr(bus, addr, len)`.

---

## 6. Running, Parallel Fuzzing, Reproducing & Debugging

### Parallel Fuzzing with `tools/seed_runner.py`

```bash
# 1. Zephyr native_sim binary (1 seed per isolated process, auto-saves trace + JSON report on failure)
python3 tools/seed_runner.py \
  --bin ./build/zephyr/zephyr.exe --native-sim \
  --seeds 1000 --jobs 8 \
  --trace-on-fail /tmp/fail_trace.json \
  --report-on-fail /tmp/fail_report.json

# 2. Standalone detbus binary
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
   Or shrink in-process in C11 using `detbus_shrink_action_script()` / `detbus_shrink_mask64()` (using `fault_gate.fired_mask64`).
3. **Replay a minimal script deterministically** (even with a different seed):
   ```c
   const uint32_t repro[] = {0U, 0U, 0U, 0U, 1U};
   detbus_scenario_run_script(&sc, repro, 5U);
   ```
4. **Inspect the causal timeline**:
   - Drag `/tmp/fail_trace.json` into [https://ui.perfetto.dev](https://ui.perfetto.dev) to view thread scheduling, MMIO/SHM ops, IRQ drops/storms, fault-gate hits, pool watermark counters, and causal flow arrows.
   - For multi-IP SoC RAS topologies, generate an offline interactive SVG replayer:
     ```bash
     python3 tools/ras_viz.py --topology soc_topology.json --trace /tmp/fail_trace.json --out fail.html
     ```

---

## 7. Six Golden Rules for Test Authors (Human & AI)

1. **Never use `rand()`, `time()`, or wall-clock `usleep()`** — always draw randomness from `detbus_sim_prng(sim)` (or `detbus_fault_gate` / `detbus_scenario`) and advance time via virtual clocks (`k_sleep` in `native_sim`, `-icount` in QEMU, `detbus_sim_step_to_ns` in external-clock mode).
2. **Isolate static firmware state per seed** — always use `--native-sim` or `--isolate` in `seed_runner.py` when testing real firmware binaries that contain global static state.
3. **Prefer `detbus_scenario` + `can_run` preconditions over hard-coded loops** — let the PRNG explore unexpected interleavings (e.g. fault injection mid-recovery, Host early arrival before ready).
4. **Always attach bricks before running** (`detbus_*_attach`) and assert clean drain at the end (`detbus_*_assert_drained`) so transient corruption, timeouts, and leaks cannot slip past.
5. **Keep tests self-verifying with clear exit codes** — exit `0` on `DETBUS_OK`, non-zero on failure, and always call `detbus_nsi_finish(NULL)` / `detbus_report_export_json(...)` before exiting.
6. **Never modify firmware source just to test it** — inject faults at hardware/bus/driver boundaries (`detbus_vbus`, `detbus_virq`, `detbus_fault_gate`, mock HAL/device nodes) while compiling unmodified upstream firmware.
