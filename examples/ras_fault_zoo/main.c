#include "ras_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s --mode <mode> [--seed <N>] [--fuzz <count>] [--trace <out.json>]\n"
            "Modes:\n"
            "  clean                    Reference multi-IP RAS stack (CE coalescing, Poison containment, isolated recovery)\n"
            "  bug1_poison_sdc          HBM0 UE Poison escapes DMA/NPU0 to Host as Silent Data Corruption\n"
            "  bug2_ce_storm_drop_ue    CE storm floods Error Record Ring and drops fatal UE record\n"
            "  bug3_cascade_reset_fsm   Uncoordinated host reset during RAS containment violates FSM\n"
            "  bug4_containment_breach  Fault in compute0 erroneously isolates healthy NPU_CORE1 (compute1)\n",
            prog);
}

static bool parse_mode(const char *s, ras_bug_mode_t *out) {
    if (strcmp(s, "clean") == 0)                   { *out = RAS_MODE_CLEAN; return true; }
    if (strcmp(s, "bug1_poison_sdc") == 0)         { *out = RAS_MODE_BUG1_POISON_SDC; return true; }
    if (strcmp(s, "bug2_ce_storm_drop_ue") == 0)   { *out = RAS_MODE_BUG2_CE_STORM_DROP_UE; return true; }
    if (strcmp(s, "bug3_cascade_reset_fsm") == 0)  { *out = RAS_MODE_BUG3_CASCADE_RESET_FSM; return true; }
    if (strcmp(s, "bug4_containment_breach") == 0) { *out = RAS_MODE_BUG4_CONTAINMENT_BREACH; return true; }
    return false;
}

int main(int argc, char **argv) {
    ras_bug_mode_t mode = RAS_MODE_CLEAN;
    uint64_t seed = 1U;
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
    for (uint64_t i = 0; i < fuzz_count; ++i) {
        uint64_t cur_seed = seed + i;
        const char *out_trace = (fuzz_count == 1U) ? trace_path : NULL;
        causim_run_result_t res = ras_zoo_run(cur_seed, mode, out_trace);

        if (res.status == CAUSIM_OK) {
            passed++;
            if (fuzz_count == 1U) {
                printf("[PASS] mode=%s seed=%llu steps=%llu time=%llu ns\n",
                       ras_bug_mode_name(mode),
                       (unsigned long long)res.seed,
                       (unsigned long long)res.steps,
                       (unsigned long long)res.now_ns);
                if (trace_path) {
                    printf("       trace: %s (Perfetto UI or tools/ras_viz.py)\n", trace_path);
                }
            }
        } else {
            if (fuzz_count > 1U && trace_path != NULL) {
                (void)ras_zoo_run(cur_seed, mode, trace_path);
            }
            printf("[FAIL] mode=%s seed=%llu status=%s steps=%llu time=%llu ns\n"
                   "       reason: %s\n"
                   "       repro:  %s --mode %s --seed %llu --trace ras_repro.json\n",
                   ras_bug_mode_name(mode),
                   (unsigned long long)res.seed,
                   causim_status_str(res.status),
                   (unsigned long long)res.steps,
                   (unsigned long long)res.now_ns,
                   res.reason,
                   argv[0], ras_bug_mode_name(mode),
                   (unsigned long long)res.seed);
            if (trace_path) {
                printf("       trace:  %s (Perfetto UI or tools/ras_viz.py)\n", trace_path);
            }
            return 1;
        }
    }

    if (fuzz_count > 1U) {
        printf("[SUMMARY] mode=%s seeds=%llu..%llu passed=%llu failed=0\n",
               ras_bug_mode_name(mode),
               (unsigned long long)seed,
               (unsigned long long)(seed + fuzz_count - 1U),
               (unsigned long long)passed);
    }
    return 0;
}
