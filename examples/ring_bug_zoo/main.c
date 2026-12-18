#include "ring_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s --mode <mode> [--seed <N>] [--fuzz <count>] [--trace <out.json>]\n"
            "Modes:\n"
            "  clean                 Reference bug-free driver + firmware (with IRQ drop/storm & reset)\n"
            "  bug1_missing_wmb      Host skips wmb() before Doorbell MMIO\n"
            "  bug2_missing_dma_sync Missing dma_flush()/dma_inv() on Non-Coherent CQ\n"
            "  bug3_ring_wrap_race   Off-by-one SQ ring-full wrap overwrite\n"
            "  bug4_lost_irq_hang    Infinite IRQ wait hangs when IRQ drops\n"
            "  bug5_reset_race       Concurrent hot reset without quiescing submissions\n",
            prog);
}

static bool parse_mode(const char *s, ring_bug_mode_t *out) {
    if (strcmp(s, "clean") == 0)                 { *out = RING_MODE_CLEAN; return true; }
    if (strcmp(s, "bug1_missing_wmb") == 0)      { *out = RING_MODE_BUG1_MISSING_WMB; return true; }
    if (strcmp(s, "bug2_missing_dma_sync") == 0) { *out = RING_MODE_BUG2_MISSING_DMA_SYNC; return true; }
    if (strcmp(s, "bug3_ring_wrap_race") == 0)   { *out = RING_MODE_BUG3_RING_WRAP_RACE; return true; }
    if (strcmp(s, "bug4_lost_irq_hang") == 0)    { *out = RING_MODE_BUG4_LOST_IRQ_HANG; return true; }
    if (strcmp(s, "bug5_reset_race") == 0)       { *out = RING_MODE_BUG5_RESET_RACE; return true; }
    return false;
}

int main(int argc, char **argv) {
    ring_bug_mode_t mode = RING_MODE_CLEAN;
    uint64_t seed = 42U;
    uint64_t fuzz_count = 1U;
    const char *trace_path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            if (!parse_mode(argv[++i], &mode)) {
                fprintf(stderr, "Unknown mode: %s\n", argv[i]);
                print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) {
            fuzz_count = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Invalid argument: %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    uint64_t passed = 0U;
    uint64_t failed = 0U;

    for (uint64_t i = 0; i < fuzz_count; ++i) {
        uint64_t cur_seed = seed + i;
        const char *out_trace = (fuzz_count == 1U) ? trace_path : NULL;
        causim_run_result_t res = ring_zoo_run(cur_seed, mode, out_trace);

        if (res.status == CAUSIM_OK) {
            passed++;
            if (fuzz_count == 1U) {
                printf("[PASS] mode=%s seed=%llu steps=%llu time=%llu ns\n",
                       ring_bug_mode_name(mode),
                       (unsigned long long)res.seed,
                       (unsigned long long)res.steps,
                       (unsigned long long)res.now_ns);
            }
        } else {
            failed++;
            if (fuzz_count > 1U && trace_path != NULL) {
                /* Re-run the exact failing seed with trace enabled for Perfetto export! */
                (void)ring_zoo_run(cur_seed, mode, trace_path);
            }
            printf("[FAIL] mode=%s seed=%llu status=%s steps=%llu time=%llu ns\n"
                   "       reason: %s\n"
                   "       repro:  %s --mode %s --seed %llu --trace repro.json\n",
                   ring_bug_mode_name(mode),
                   (unsigned long long)res.seed,
                   causim_status_str(res.status),
                   (unsigned long long)res.steps,
                   (unsigned long long)res.now_ns,
                   res.reason,
                   argv[0], ring_bug_mode_name(mode),
                   (unsigned long long)res.seed);
            if (trace_path != NULL) {
                printf("       trace:  %s (open at https://ui.perfetto.dev)\n", trace_path);
            }
            return 1;
        }
    }

    if (fuzz_count > 1U) {
        printf("[SUMMARY] mode=%s seeds=%llu..%llu passed=%llu failed=%llu\n",
               ring_bug_mode_name(mode),
               (unsigned long long)seed,
               (unsigned long long)(seed + fuzz_count - 1U),
               (unsigned long long)passed,
               (unsigned long long)failed);
    }
    return failed > 0U ? 1 : 0;
}
