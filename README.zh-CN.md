<div align="center">

# Causim

**面向嵌入式固件、驱动与系统软件的跨平台确定性仿真测试（DST）框架**

[![CI](https://github.com/CharXL/causim/actions/workflows/ci.yml/badge.svg)](https://github.com/CharXL/causim/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![Standard](https://img.shields.io/badge/C-ISO%20C11-informational.svg)](#2-从源码构建-libcausim)
[![Dependencies](https://img.shields.io/badge/Core%20Dependencies-Zero-brightgreen.svg)](#架构概览)

[English](README.md) | **简体中文**

</div>

---

**Causim**（`libcausim`，C API 前缀：`causim_`）是一个零外部依赖、纯 **ISO C11** 实现的确定性仿真测试（Deterministic Simulation Testing, DST）框架，配套纯 Python 标准库 CLI 工具链。它将 FoundationDB / Antithesis 风格的对抗式验证引入嵌入式固件、内核驱动与底层系统软件：**100% 单 Seed 确定性复现、恶劣硬件/总线/中断故障注入、可复用验证预言机、ASan/UBSan 崩溃安全自动缩减，以及 Perfetto 因果时间线追踪**。

## 为什么选择 Causim？

| 测试方式 | 优势 | 痛点与短板 |
|---|---|---|
| **传统单元 / 集成测试** | 编写简单、跑得快 | 难以覆盖罕见时序窗口、DMA/内存屏障竞态、中断风暴/丢包、内存池饥饿与多步状态机 Bug |
| **手写假 RTOS Shim** | 可在主机运行 | 与真实 RTOS 调度、Kconfig、设备树语义持续漂移，每测一个子系统都要补写大量桩代码 |
| **硬件在环（HIL）** | 真实芯片环境 | 速度慢、不可确定性复现、难以精准注入底层故障、失败用例极难缩减定位 |
| **Causim（真实仿真器上的 DST）** | **直接运行 100% 未修改的真实固件**（Zephyr `native_sim`、QEMU 或纯 C 纤程） | 在真实执行底座上补齐高速随机探索（300–3,000 sims/s）、对抗式故障注入与自动最小化复现闭环 |

Causim **不会**重写一套假 RTOS 头文件，而是通过极薄的外部时钟（External Clock）与外部中断汇（External IRQ Sink）桥接层挂载到真实仿真器（`native_sim`、QEMU、POSIX RTOS 端口）之上，补齐它们缺失的对抗式验证与缩减能力。

## 核心能力

- **100% 单 Seed 确定性复现** — 离散事件虚拟时钟 + 确定性 `xoshiro256**` PRNG；上万次并行扫测中发现的任何失败，都能在任意机器上通过 `--seed` 或 `--script` 字节级精确复现。
- **零侵入运行真实固件** — 提供标准 Zephyr 模块（`backends/zephyr_nsi/`），以 300–1,500 sims/s 直接压测真实上游 Zephyr 内核与驱动；同时提供 72 字节 `AF_UNIX` 锁步 RPC + 零拷贝 `mmap`/`SCM_RIGHTS` 共享内存后端（`backends/qemu_cosim/`），支持 QEMU / Renode 等外部仿真器。
- **恶劣硬件与并发故障建模** — 弱内存写缓冲模型（`vbus`，捕获缺失 `wmb()`）、64 字节非一致性 DMA 缓存模型（捕获缺失 flush/invalidate 与伪共享）、虚拟中断故障注入器（`virq`，确定性延迟/丢包/风暴）。
- **场景引擎与 5 个通用验证预言机（Bricks）** — 支持带前置条件与冷却期的加权随机动作调度器、确定性故障门控（`OFF` / `PROB_PPM` / `ONESHOT_AT` / `EVERY_N` / `MASK64`）以及开箱即用的验证砖块：
  1. `causim_pair_tracker_t` — 请求/响应配对核对、串扰检测、Payload 哈希校验、超时与迟到回包检测
  2. `causim_ring_oracle_t` — 严格 FIFO 环形缓冲区回绕与可审计覆盖顺序校验
  3. `causim_pool_oracle_t` — 共享内存池耗尽、关键预留配额饥饿、Double-Free 与排空泄漏检测
  4. `causim_poison` 与 `causim_canary_guard_t` — 脏内存投毒泄漏检测与前后越界金丝雀保护带
  5. `causim_liveness_oracle_t` — 按服务/通道隔离的活性看门狗与队头阻塞（HOL）饥饿检测
- **ASan / UBSan 与崩溃安全自动缩减** — 增量 Action 脚本 Checkpoint 机制（正常扫测零开销）确保即便 Action 中途触发 `ASan`、`UBSan`、`SIGSEGV`、`SIGABRT` 或断言崩溃，磁盘仍保留完整 `action_script`，并自动通过 Delta-Debugging（`ddmin`）将上百步失败缩减为 2–5 步最小 `.script` 回归用例。
- **覆盖率与状态空间引导 DST（`causim fuzz`）** — 结合编译器边覆盖插桩（`causim build --coverage`，同时支持 GCC `trace-pc` 与 Clang `trace-pc-guard`）与固件 FSM 状态哈希（`causim_cov_record_state()`）的确定性语料引导探索，自动攻破纯随机盲扫难以触达的深层多步状态机 Bug。
- **统一零依赖 CLI（`causim`）** — 基于 `causim.json` 清单打通 `init` → `build` → `run` → `sweep` / `fuzz` → `shrink` → `replay` → `viz` → `status` 全流程，支持免重编译 JSON 故障配置（`--profile`）、多 Bug 自动分桶去重（`--continue-on-fail`）以及单文件离线交互式 HTML 因果时间线可视化器。

## 架构概览

```text
                    +-------------------------------------------+
                    |       libcausim Core (ISO C11, 0 deps)    |
                    |  prng | vbus | virq | scenario | bricks   |
                    |  checker | trace (Perfetto JSON)          |
                    |  + External-Clock API: step_to_ns()       |
                    |  + External IRQ Sink: set_external_sink() |
                    +------+----------------+-------------------+
                           |                |                |
        +------------------+        +-------+                +---+
        |                           |                            |
+-------v--------+        +---------v---------+      +-----------v---------------+
| Backend 1:     |        | Backend 2:        |      | Backend 3:                |
| Standalone     |        | Native Simulators |      | QEMU / External Co-Sim    |
| x86_64 Fibers  |        | (Zephyr NSI, etc) |      | (AF_UNIX Lockstep RPC)    |
+----------------+        +-------------------+      +---------------------------+
| 纯 C 算法与    |        | 高吞吐真实 RTOS     |      | 全指令集 / ELF / SMP /    |
| 协议验证       |        | 并行模糊测试        |      | GIC / MMU / 硬件寄存器    |
| 1.5k-3k sim/s  |        | 300-1.5k sim/s    |      | + 零拷贝 SHM & QMP 快照   |
|                |        | 100% 真实内核      |      | 完全与 OS 无关            |
+----------------+        +-------------------+      +---------------------------+
                                    |
          +-------------------------v-------------------------+
          |  统一 CLI 与分析工具（仅依赖 Python 3 标准库）       |
          |  causim_cli | guided_runner | causim_viz          |
          |  seed_runner | shrink_runner | sanitizer_parse    |
          +---------------------------------------------------+
```

| 模块 | 路径 | 职责 |
|---|---|---|
| **`libcausim` 核心库** | `include/causim/`, `src/` | PRNG、`vbus`（弱内存与 64B 缓存）、`virq`（延迟/丢包/风暴）、`checker`、Perfetto `trace` 及外部时钟 API |
| **场景引擎与验证砖块** | `include/causim/{scenario,bricks}.h`, `src/{scenario,bricks}/` | 加权动作调度、故障门控、崩溃安全 Checkpoint、5 个验证预言机、`causim.report.v1` JSON 报告与内置 `ddmin` 缩减器 |
| **后端 1：独立纤程** | `src/kernel/ctx_x86_64.S` | 进程内高速 x86_64 纤程调度器（非 x86_64 主机可传 `-DCAUSIM_ENABLE_FIBERS=OFF` 关闭） |
| **后端 2：Zephyr `native_sim`** | `backends/zephyr_nsi/` | 标准 Zephyr 模块（`module.yml`、`Kconfig`、`CMakeLists.txt`），直连 `nsi_hw_scheduler`（`NSI_HW_EVENT`）与 `hw_irq_ctrl_set_irq` |
| **后端 3：QEMU 联合仿真** | `backends/qemu_cosim/` | 基于 `AF_UNIX` 的 72 字节锁步二进制 RPC（`STEP`、`MMIO`、`SHM`、`BARRIER`、`DMA_FLUSH/INV`、同步 `IRQ`）+ 零拷贝 `mmap`/`SCM_RIGHTS` SHM |
| **CLI 与工具链** | `tools/` | `causim_cli.py`、`guided_runner.py`、`causim_viz.py`、`seed_runner.py`、`shrink_runner.py`、`sanitizer_parse.py`、`qemu_qmp.py` |

## 快速上手

### 1. 统一 CLI 工作流（推荐）

以可编辑模式安装 `causim` 命令（Python 3.8+，无第三方依赖）：

```bash
pip install -e . --no-build-isolation
```

4 条命令完成建工程、编译、并行扫测、自动缩减、沉淀回归与复现：

```bash
# 初始化工程脚手架（可选 --backend standalone | zephyr-nsi | qemu）
causim init /tmp/my_fw_dst --backend standalone
cd /tmp/my_fw_dst

# 编译目标（附加 --sanitizers 可一键开启 ASan + UBSan）
causim build

# 并行扫测，发现失败后自动抓 Trace、缩减并归档为回归用例
causim sweep --seeds 200 --trace-on-fail --auto-shrink --save-regression my_bug

# 大规模多 Bug 扫测：自动分桶去重，并为每个唯一 Bug 桶分别缩减最小回归用例
causim sweep --seeds 2000 --continue-on-fail --auto-shrink --save-regression nightly

# 覆盖率 + 状态空间引导探索，攻破深层多步状态机 Bug
causim build --coverage
causim fuzz --runs 500 --auto-shrink --save-regression deep_bug

# 无需改代码重编译，通过 JSON Profile 动态调整动作权重、步数与故障门控
causim sweep --profile profiles/irq_storm.json --seeds 500

# 一键生成单文件离线交互式 HTML 因果时间线（.causim/timeline.html）
causim viz

# 确定性回放所有已归档回归用例
causim replay

# 查看当前工程状态与最近一次失败摘要
causim status
```

开启 **AddressSanitizer + UndefinedBehaviorSanitizer** 编译并自动捕获/缩减内存越界与未定义行为（同时支持 Standalone CMake 与 Zephyr `native_sim` 的 `CONFIG_ASAN=y` + `CONFIG_UBSAN=y`）：

```bash
causim build --sanitizers
causim sweep --seeds 500 --auto-shrink --save-regression crash_repro
```

### 2. 从源码构建 `libcausim`

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

常用 CMake 选项：
- `-DCAUSIM_ENABLE_SANITIZERS=ON` — 开启 ASan 与 UBSan
- `-DCAUSIM_ENABLE_FIBERS=OFF` — 仅构建与架构无关的外部时钟模式 `libcausim`（如 ARM64 主机）

## 内置示例

### 1. 驱动 ↔ 固件环形队列并发 Bug 集（`examples/ring_bug_zoo/`）

演示主机驱动与设备固件之间的弱内存重排、非一致性 DMA 缓存、中断丢包/风暴及热复位竞态：

```bash
# 干净参考实现（在 30% 中断丢包、15% 中断风暴与热复位下稳定通过）
./build/ring_bug_zoo --mode clean --fuzz 200

# 捕获 Doorbell MMIO 前缺少 wmb() 的数据损坏，并导出 Perfetto 追踪文件
./build/ring_bug_zoo --mode bug1_missing_wmb --fuzz 50 --trace bug1_wmb.json

# 其他内置 Bug 模式：
#   bug2_missing_dma_sync | bug3_ring_wrap_race | bug4_lost_irq_hang | bug5_reset_race
```

### 2. 真实 Zephyr `native_sim` 固件示例（`examples/zephyr_nsi_demo/`）

完整的 Zephyr `native_sim/native/64` 示例，直接运行真实 `k_mem_slab`、`k_fifo`、`k_work`、`IRQ_CONNECT`，叠加 `causim_virq` 中断故障、`causim_scenario` 与 `causim_pool_oracle`：

```bash
west build -b native_sim/native/64 examples/zephyr_nsi_demo -- \
  -DZEPHYR_EXTRA_MODULES=/path/to/causim/backends/zephyr_nsi \
  -DCONFIG_CAUSIM_NSI=y

# 多进程并行扫测（每颗 Seed 独立进程隔离静态状态），失败时自动导出报告与 Trace
python3 tools/seed_runner.py --bin ./build/zephyr/zephyr.exe --native-sim \
  --seeds 1000 --trace-on-fail fail.json --report-on-fail report.json

# 将失败报告自动缩减为最小复现 Action 脚本
python3 tools/shrink_runner.py --bin ./build/zephyr/zephyr.exe --native-sim \
  --report report.json --out-report shrunk.json --out-script minimal.script
```

*（也可以直接在任意 Zephyr `native_sim` 工程目录下运行 `causim build` 和 `causim sweep --seeds 1000 --auto-shrink`。）*

### 3. 双进程 QEMU / 外部仿真器锁步联合仿真（`examples/cosim_qemu_demo/`）

演示两个独立操作系统进程通过 `AF_UNIX` 锁步 RPC + 零拷贝共享内存协同推进虚拟时钟、注入中断与检测活锁：

```bash
# 双进程锁步干净运行（25% 中断丢包 + 15% 中断风暴）
./build/cosim_qemu_demo --mode clean --fuzz 50

# 跨 Host/Guest 进程捕获缺失 wmb()
./build/cosim_qemu_demo --mode bug_missing_wmb --seed 1 --trace cosim_wmb.json

# 通过确定性活锁检测捕获丢中断卡死
./build/cosim_qemu_demo --mode bug_irq_drop --seed 1 --trace cosim_irq.json
```

### 4. 多核并行扫测与 Perfetto 因果时间线

```bash
python3 tools/seed_runner.py --bin ./build/ring_bug_zoo --mode clean --seeds 2000
python3 tools/seed_runner.py --bin ./build/cosim_qemu_demo --mode clean --seeds 200
```

所有通过 `--trace` / `--causim-trace` 导出的文件均为标准 **Perfetto / Chrome Trace JSON**，既可直接拖入 **[ui.perfetto.dev](https://ui.perfetto.dev)**，也可以用 `causim viz` 将 JSON 报告与 Trace 融合为单文件离线交互式 HTML 因果时间线：

```bash
# 自动发现 .causim/ 中最新的缩减/失败报告与 Trace 并打开浏览器
causim viz --open

# 或手动指定任意报告与 Trace 文件
python3 tools/causim_viz.py --report report.json --trace fail.json --out timeline.html
```

## 文档与路线图

- **[用户与 AI 测试编写指南（`docs/USER_GUIDE.md`）](docs/USER_GUIDE.md)** — `native_sim`、QEMU Co-Sim、5 个验证砖块、故障门控、缩减器与可视化的开箱即用模板。
- **[架构设计与演进路线图（`docs/PLAN.md`）](docs/PLAN.md)** — 设计原则、已交付里程碑（`v0.3`–`v0.4c`、统一 CLI、ASan/UBSan 崩溃安全缩减、离线 `causim viz`、`--profile` 免重编译配置、多 Bug 分桶去重）以及后续规划（覆盖率/状态引导 DST、PCT 并发扰动）。

## 许可证

本项目基于 [Apache License 2.0](LICENSE) 开源。
