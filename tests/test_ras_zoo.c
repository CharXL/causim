#include "ras_proto.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

static void verify_ras_bug(ras_bug_mode_t mode, causim_status_t exp_status) {
    uint64_t fail_seed = 0U;
    causim_run_result_t first;
    memset(&first, 0, sizeof(first));

    for (uint64_t seed = 1U; seed <= 100U; ++seed) {
        causim_run_result_t res = ras_zoo_run(seed, mode, NULL);
        if (res.status != CAUSIM_OK) {
            fail_seed = seed;
            first = res;
            break;
        }
    }

    TEST_CHECK(fail_seed != 0U);
    TEST_CHECK(first.status == exp_status);

    /* Confirm 100% deterministic seed replay */
    causim_run_result_t repro = ras_zoo_run(fail_seed, mode, NULL);
    TEST_CHECK(repro.status == first.status);
    TEST_CHECK(repro.steps == first.steps);
    TEST_CHECK(repro.now_ns == first.now_ns);
    TEST_CHECK(strcmp(repro.reason, first.reason) == 0);

    printf("[test_ras_zoo] caught %-24s at seed=%-3llu status=%-19s steps=%llu (100%% repro)\n",
           ras_bug_mode_name(mode),
           (unsigned long long)fail_seed,
           causim_status_str(repro.status),
           (unsigned long long)repro.steps);
}

int main(void) {
    /* 1. Clean multi-IP RAS stack passes 100 consecutive random seeds */
    for (uint64_t seed = 1U; seed <= 100U; ++seed) {
        causim_run_result_t res = ras_zoo_run(seed, RAS_MODE_CLEAN, NULL);
        if (res.status != CAUSIM_OK) {
            fprintf(stderr, "RAS CLEAN failed at seed=%llu: %s (%s)\n",
                    (unsigned long long)seed, causim_status_str(res.status), res.reason);
            return 1;
        }
    }
    printf("[test_ras_zoo] clean mode passed 100/100 seeds\n");

    /* 2. All 4 classic multi-IP RAS concurrency bugs caught & 100% reproducible */
    verify_ras_bug(RAS_MODE_BUG1_POISON_SDC,         CAUSIM_ERR_INVARIANT);
    verify_ras_bug(RAS_MODE_BUG2_CE_STORM_DROP_UE,   CAUSIM_ERR_INVARIANT);
    verify_ras_bug(RAS_MODE_BUG3_CASCADE_RESET_FSM,  CAUSIM_ERR_FSM);
    verify_ras_bug(RAS_MODE_BUG4_CONTAINMENT_BREACH, CAUSIM_ERR_INVARIANT);

    /* 3. Verify Perfetto + causimMeta JSON export contains flows, counters, health & meta */
    (void)ras_zoo_run(1U, RAS_MODE_BUG1_POISON_SDC, "test_ras_trace.json");
    FILE *fp = fopen("test_ras_trace.json", "r");
    TEST_CHECK(fp != NULL);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    TEST_CHECK(sz > 1000L);
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1U);
    TEST_CHECK(buf != NULL);
    size_t n = fread(buf, 1, (size_t)sz, fp);
    buf[n] = '\0';
    fclose(fp);
    TEST_CHECK(strstr(buf, "\"causimMeta\"") != NULL);
    TEST_CHECK(strstr(buf, "\"HBM0\"") != NULL);
    TEST_CHECK(strstr(buf, "\"ph\":\"s\"") != NULL);
    TEST_CHECK(strstr(buf, "\"ph\":\"C\"") != NULL);
    TEST_CHECK(strstr(buf, "\"IP_HEALTH\"") != NULL);
    free(buf);
    remove("test_ras_trace.json");

    printf("[test_ras_zoo] ALL PASSED\n");
    return 0;
}
