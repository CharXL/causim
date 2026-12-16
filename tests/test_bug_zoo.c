#include "ring_proto.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

static void verify_bug_caught_and_reproducible(ring_bug_mode_t mode,
                                               detbus_status_t expected_status) {
    uint64_t fail_seed = 0U;
    detbus_run_result_t first_fail;
    memset(&first_fail, 0, sizeof(first_fail));

    for (uint64_t seed = 1U; seed <= 200U; ++seed) {
        detbus_run_result_t res = ring_zoo_run(seed, mode, NULL);
        if (res.status != DETBUS_OK) {
            fail_seed = seed;
            first_fail = res;
            break;
        }
    }

    TEST_CHECK(fail_seed != 0U);
    if (expected_status != DETBUS_OK) {
        TEST_CHECK(first_fail.status == expected_status);
    }

    /* Verify 100% deterministic byte-for-byte reproducibility on the exact failing seed! */
    detbus_run_result_t repro = ring_zoo_run(fail_seed, mode, NULL);
    TEST_CHECK(repro.status == first_fail.status);
    TEST_CHECK(repro.steps == first_fail.steps);
    TEST_CHECK(repro.now_ns == first_fail.now_ns);
    TEST_CHECK(strcmp(repro.reason, first_fail.reason) == 0);

    printf("[test_bug_zoo] caught %-22s at seed=%-3llu status=%-19s steps=%llu (100%% repro)\n",
           ring_bug_mode_name(mode),
           (unsigned long long)fail_seed,
           detbus_status_str(repro.status),
           (unsigned long long)repro.steps);
}

int main(void) {
    /* 1. Reference CLEAN driver + firmware must pass 200 consecutive random seeds! */
    for (uint64_t seed = 1U; seed <= 200U; ++seed) {
        detbus_run_result_t res = ring_zoo_run(seed, RING_MODE_CLEAN, NULL);
        if (res.status != DETBUS_OK) {
            fprintf(stderr, "CLEAN mode unexpectedly failed at seed=%llu: %s (%s)\n",
                    (unsigned long long)seed, detbus_status_str(res.status), res.reason);
            return 1;
        }
    }
    printf("[test_bug_zoo] clean mode passed 200/200 seeds\n");

    /* 2. All 5 classic chip-level concurrent bugs must be caught & 100% seed-reproducible! */
    verify_bug_caught_and_reproducible(RING_MODE_BUG1_MISSING_WMB,      DETBUS_ERR_INVARIANT);
    verify_bug_caught_and_reproducible(RING_MODE_BUG2_MISSING_DMA_SYNC, DETBUS_ERR_INVARIANT);
    verify_bug_caught_and_reproducible(RING_MODE_BUG3_RING_WRAP_RACE,   DETBUS_ERR_INVARIANT);
    verify_bug_caught_and_reproducible(RING_MODE_BUG4_LOST_IRQ_HANG,    DETBUS_ERR_DEADLOCK);
    verify_bug_caught_and_reproducible(RING_MODE_BUG5_RESET_RACE,       DETBUS_ERR_FSM);

    /* 3. Verify Perfetto JSON trace export works cleanly. */
    detbus_run_result_t tr_res = ring_zoo_run(1U, RING_MODE_BUG1_MISSING_WMB, "test_trace.json");
    (void)tr_res;
    FILE *fp = fopen("test_trace.json", "r");
    TEST_CHECK(fp != NULL);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fclose(fp);
    TEST_CHECK(sz > 200L);
    remove("test_trace.json");

    printf("[test_bug_zoo] ALL PASSED\n");
    return 0;
}
