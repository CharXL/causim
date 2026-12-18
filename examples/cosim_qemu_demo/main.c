/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lockstep Co-Sim Demo (QEMU / External Emulator Backend):
 * Demonstrates a separate Guest Emulator process speaking the binary
 * detbus_cosim wire protocol over AF_UNIX to a detbus Host/Bus Chaos Engine.
 *
 * Modes:
 *   --mode clean            Proper wmb() + DMA flush + timeout recovery on IRQ drop
 *   --mode bug_missing_wmb  Guest rings MMIO doorbell without wmb() -> stale descriptor caught
 *   --mode bug_irq_drop     Guest waits forever for dropped completion IRQ -> timeout/hang caught
 */

#define _POSIX_C_SOURCE 200809L

#include "detbus_cosim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEMO_MMIO_BASE   0x40000000ULL
#define DEMO_MMIO_SIZE   0x1000ULL
#define REG_DOORBELL     0x00ULL
#define REG_COMPLETED    0x04ULL

#define DEMO_SHM_BASE    0x80000000ULL
#define DEMO_SHM_SIZE    4096U
#define DEMO_IRQ_DONE    7U
#define DEMO_NUM_JOBS    16U

typedef enum demo_mode {
    MODE_CLEAN = 0,
    MODE_BUG_MISSING_WMB,
    MODE_BUG_IRQ_DROP
} demo_mode_t;

typedef struct demo_desc {
    uint32_t seq;
    uint32_t magic;
    uint32_t payload;
    uint32_t checksum;
} demo_desc_t;

typedef struct host_dev_state {
    uint32_t completed;
    uint32_t expected_seq;
} host_dev_state_t;

static uint32_t host_mmio_read(detbus_sim_t *sim, uint64_t offset, void *ctx) {
    (void)sim;
    host_dev_state_t *st = (host_dev_state_t *)ctx;
    if (offset == REG_COMPLETED) {
        return st->completed;
    }
    return 0U;
}

static void host_mmio_write(detbus_sim_t *sim, uint64_t offset, uint32_t val, void *ctx) {
    host_dev_state_t *st = (host_dev_state_t *)ctx;
    if (offset != REG_DOORBELL) {
        return;
    }

    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    uint64_t desc_addr = DEMO_SHM_BASE + (uint64_t)(val % 32U) * 64ULL;

    /* Host DMA engine invalidates its cache and reads the descriptor written by guest. */
    detbus_vbus_dma_inv(bus, DETBUS_AGENT_HOST, desc_addr, sizeof(demo_desc_t));
    demo_desc_t d;
    memset(&d, 0, sizeof(d));
    detbus_vbus_shm_read(bus, DETBUS_AGENT_HOST, desc_addr, &d, sizeof(d));

    uint32_t want_seq = st->expected_seq;
    uint32_t want_magic = 0xCAFE0000U | want_seq;
    uint32_t want_payload = 0x1000U + want_seq * 17U;
    uint32_t want_csum = want_seq ^ want_magic ^ want_payload;

    if (d.seq != want_seq || d.magic != want_magic ||
        d.payload != want_payload || d.checksum != want_csum) {
        detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                        "Host DMA saw stale/corrupt descriptor on doorbell %u "
                        "(got seq=%u magic=0x%x, expected seq=%u magic=0x%x)",
                        val, d.seq, d.magic, want_seq, want_magic);
        return;
    }

    st->expected_seq++;
    st->completed++;
    detbus_sim_mark_progress(sim);
    detbus_virq_raise(detbus_sim_virq(sim), DEMO_IRQ_DONE);
}

typedef struct guest_irq_state {
    uint32_t irqs_seen;
} guest_irq_state_t;

static void guest_on_irq(uint32_t vector, uint64_t sim_time_ns, void *ctx) {
    (void)sim_time_ns;
    guest_irq_state_t *gst = (guest_irq_state_t *)ctx;
    if (vector == DEMO_IRQ_DONE) {
        gst->irqs_seen++;
    }
}

static int run_guest_emulator(int fd, demo_mode_t mode) {
    detbus_cosim_client_t cli;
    if (detbus_cosim_client_init(&cli, fd, true) != DETBUS_OK) {
        return 1;
    }
    guest_irq_state_t gst = {0};
    detbus_cosim_client_set_irq_cb(&cli, guest_on_irq, &gst);

    uint64_t seed = 0U;
    if (detbus_cosim_client_hello(&cli, &seed) != DETBUS_OK) {
        detbus_cosim_client_close(&cli);
        return 1;
    }

    uint64_t guest_time_ns = 0U;
    for (uint32_t seq = 1U; seq <= DEMO_NUM_JOBS; ++seq) {
        demo_desc_t d;
        d.seq = seq;
        d.magic = 0xCAFE0000U | seq;
        d.payload = 0x1000U + seq * 17U;
        d.checksum = d.seq ^ d.magic ^ d.payload;

        uint64_t desc_addr = DEMO_SHM_BASE + (uint64_t)(seq % 32U) * 64ULL;
        int rc = detbus_cosim_client_shm_write(&cli, DETBUS_AGENT_DEVICE,
                                               desc_addr, &d, sizeof(d));
        if (rc != DETBUS_OK) {
            break;
        }

        if (mode != MODE_BUG_MISSING_WMB) {
            rc = detbus_cosim_client_barrier(&cli, DETBUS_AGENT_DEVICE, DETBUS_COSIM_BARRIER_WMB);
            if (rc != DETBUS_OK) {
                break;
            }
            rc = detbus_cosim_client_dma_flush(&cli, DETBUS_AGENT_DEVICE, desc_addr, sizeof(d));
            if (rc != DETBUS_OK) {
                break;
            }
        }

        uint32_t prev_irqs = gst.irqs_seen;
        rc = detbus_cosim_client_mmio_write(&cli, DETBUS_AGENT_DEVICE,
                                            DEMO_MMIO_BASE + REG_DOORBELL, 4U, seq);
        if (rc != DETBUS_OK) {
            break;
        }

        /* Advance guest virtual clock waiting for completion IRQ. */
        bool done = false;
        for (uint32_t poll = 0U; poll < 50U; ++poll) {
            guest_time_ns += 100U;
            rc = detbus_cosim_client_step(&cli, guest_time_ns, NULL);
            if (rc != DETBUS_OK) {
                done = true;
                break;
            }
            if (gst.irqs_seen > prev_irqs) {
                done = true;
                break;
            }
            /* Clean firmware falls back to polling REG_COMPLETED after timeout if IRQ dropped. */
            if (mode == MODE_CLEAN && poll >= 8U) {
                uint64_t comp = 0U;
                rc = detbus_cosim_client_mmio_read(&cli, DETBUS_AGENT_DEVICE,
                                                  DEMO_MMIO_BASE + REG_COMPLETED, 4U, &comp);
                if (rc != DETBUS_OK || comp >= seq) {
                    done = true;
                    break;
                }
            }
        }
        if (!done) {
            /* Mode bug_irq_drop stalls until livelock/timeout check triggers. */
            for (uint32_t stall = 0U; stall < 400U; ++stall) {
                guest_time_ns += 1000U;
                if (detbus_cosim_client_step(&cli, guest_time_ns, NULL) != DETBUS_OK) {
                    break;
                }
            }
            break;
        }
    }

    detbus_status_t final_st = DETBUS_OK;
    (void)detbus_cosim_client_shutdown(&cli, &final_st);
    detbus_cosim_client_close(&cli);
    return 0;
}

static detbus_run_result_t run_one_seed(uint64_t seed, demo_mode_t mode, const char *trace_path) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        detbus_run_result_t err;
        memset(&err, 0, sizeof(err));
        err.status = DETBUS_ERR_IO;
        snprintf(err.reason, sizeof(err.reason), "socketpair failed");
        return err;
    }

    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        _exit(run_guest_emulator(fds[1], mode));
    }
    close(fds[1]);

    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 5000U;
    cfg.livelock_step_limit = 300U;
    cfg.enable_store_buffer = true;
    cfg.enable_cache_model = true;
    cfg.store_drain_prob_ppm = 150000U;

    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
    host_dev_state_t dev = { .completed = 0U, .expected_seq = 1U };

    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    (void)detbus_vbus_register_mmio(bus, "PCIe_BAR0", DEMO_MMIO_BASE, DEMO_MMIO_SIZE,
                                    host_mmio_read, host_mmio_write, &dev);
    (void)detbus_vbus_register_shm(bus, "DMA_RING", DEMO_SHM_BASE, DEMO_SHM_SIZE, false);

    detbus_irq_fault_cfg_t irq_cfg = detbus_irq_fault_default();
    irq_cfg.delay_min_ns = 30U;
    irq_cfg.delay_max_ns = 250U;
    irq_cfg.drop_prob_ppm = (mode == MODE_BUG_IRQ_DROP) ? 400000U : 250000U;
    irq_cfg.storm_prob_ppm = 150000U;
    detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &irq_cfg);

    detbus_cosim_server_t srv;
    (void)detbus_cosim_server_init(&srv, sim, fds[0], true);
    detbus_run_result_t res = detbus_cosim_server_run(&srv);
    detbus_cosim_server_close(&srv);

    int wstatus = 0;
    (void)waitpid(pid, &wstatus, 0);

    if (res.status == DETBUS_OK && dev.completed != DEMO_NUM_JOBS) {
        detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                        "Incomplete jobs: %u / %u", dev.completed, DEMO_NUM_JOBS);
        res = detbus_sim_result(sim);
    }

    if (trace_path && trace_path[0]) {
        (void)detbus_trace_export_perfetto(detbus_sim_trace(sim), trace_path);
    }

    detbus_sim_destroy(sim);
    return res;
}

static demo_mode_t parse_mode(const char *s) {
    if (strcmp(s, "bug_missing_wmb") == 0) {
        return MODE_BUG_MISSING_WMB;
    }
    if (strcmp(s, "bug_irq_drop") == 0) {
        return MODE_BUG_IRQ_DROP;
    }
    return MODE_CLEAN;
}

int main(int argc, char **argv) {
    demo_mode_t mode = MODE_CLEAN;
    uint64_t seed = 1U;
    uint64_t fuzz = 1U;
    const char *trace_path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = parse_mode(argv[++i]);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) {
            fuzz = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        }
    }

    for (uint64_t i = 0; i < fuzz; ++i) {
        uint64_t s = seed + i;
        detbus_run_result_t res = run_one_seed(s, mode, (fuzz == 1U) ? trace_path : NULL);
        if (res.status != DETBUS_OK) {
            if (trace_path && fuzz > 1U) {
                (void)run_one_seed(s, mode, trace_path);
            }
            fprintf(stderr,
                    "[cosim_qemu_demo] FAIL seed=%llu status=%s now_ns=%llu reason=%s\n",
                    (unsigned long long)res.seed, detbus_status_str(res.status),
                    (unsigned long long)res.now_ns, res.reason);
            return 1;
        }
    }

    printf("[cosim_qemu_demo] PASS seeds=%llu (start=%llu)\n",
           (unsigned long long)fuzz, (unsigned long long)seed);
    return 0;
}
