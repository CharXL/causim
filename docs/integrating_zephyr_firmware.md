# Integrating Real Zephyr RTOS Firmware (0-Modification Guide)

`deterministic-bus` ships with a lightweight, zero-modification Zephyr adapter under `adapters/zephyr/` designed specifically for ARM64 / RISC-V Zephyr firmware that uses:

1. **MMIO (`MT_DEVICE_nGnRnE`)**: `sys_read{8,16,32,64}()` / `sys_write{8,16,32,64}()`
   - Preserves authentic ARM64 `zephyr/arch/arm64/sys_io.h` ordering:
     - `sys_write*` issues `detbus_vbus_wmb()` (`dmb sy`) **before** the MMIO write.
     - `sys_read*` issues `detbus_vbus_rmb()` (`dmb sy`) **after** the MMIO read.
2. **Shared Memory (`MT_NORMAL_NC`)**: ordinary C struct pointers / `memcpy` + `barrier_dmem_fence_full()`
   - Backed by `detbus_vbus_shm_host_ptr(bus, addr, len)` so unmodified firmware reads/writes shared rings directly while `barrier_dmem_fence_full()` maps to `detbus_vbus_mb()` + a deterministic chaos preemption point.
3. **Zephyr Kernel & Logging**: `k_sem_*`, `k_mutex_*`, `k_msleep`/`k_usleep`/`k_busy_wait`, `k_thread_create`, `IRQ_CONNECT`, and `LOG_ERR/WRN/INF/DBG` (routed directly onto the Perfetto timeline!).

## 5-Step Quick Integration on Your Own Firmware

1. **Pick one small self-contained control-plane path** (e.g., IPC mailbox handler, HDMA submission/IRQ path, or RAS error reporter).
2. **Compile your firmware `.c` file untouched** with `-I<detbus>/adapters/zephyr/include` before any system/Zephyr headers and link against `detbus_zephyr` + `detbus`.
3. **Write a minimal test harness** (see `examples/zephyr_mbox_demo/main.c`):
   - Call `detbus_zephyr_bind(sim, fw_agent)`.
   - Register only the MMIO BAR windows and `MT_NORMAL_NC` SHM regions touched by your target path.
   - Pass `detbus_vbus_shm_host_ptr(...)` as the shared-memory base address to your firmware init function.
   - Spawn a chaotic Host stimulus fiber + register protocol invariants (`detbus_checker_add_invariant`).
4. **Fuzz with `--isolate` to isolate `static` globals automatically**:
   ```bash
   python3 tools/seed_runner.py --bin ./build/my_fw_test --seeds 1000 --isolate
   ```
   Each seed executes in a fresh process so firmware `static` globals never leak between seeds—**zero reset hooks needed in firmware source**.
5. **Reproduce & inspect**:
   ```bash
   ./build/my_fw_test --seed <FAILING_SEED> --trace fail.json
   ```
   Open `fail.json` in [ui.perfetto.dev](https://ui.perfetto.dev) to see MMIO accesses, `dmb sy` barriers, IRQ causal arrows, and `LOG_INF/ERR` messages on one nanosecond timeline, or attach `gdb` to step through your real firmware deterministically.
