#ifndef CAUSIM_TEST_COMMON_H
#define CAUSIM_TEST_COMMON_H

#include <stdio.h>
#include <stdlib.h>

#define TEST_CHECK(cond)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n",              \
                    __FILE__, __LINE__, #cond);                              \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#endif /* CAUSIM_TEST_COMMON_H */
