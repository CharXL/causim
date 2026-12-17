#ifndef ZEPHYR_INCLUDE_SYS_ATOMIC_H_
#define ZEPHYR_INCLUDE_SYS_ATOMIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef long atomic_val_t;
typedef atomic_val_t atomic_t;

#define ATOMIC_INIT(i) (i)

static inline atomic_val_t atomic_get(const atomic_t *target) {
    return *target;
}

static inline atomic_val_t atomic_set(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = value;
    return old;
}

static inline atomic_val_t atomic_clear(atomic_t *target) {
    return atomic_set(target, 0);
}

static inline atomic_val_t atomic_inc(atomic_t *target) {
    atomic_val_t old = *target;
    *target = old + 1;
    return old;
}

static inline atomic_val_t atomic_dec(atomic_t *target) {
    atomic_val_t old = *target;
    *target = old - 1;
    return old;
}

static inline atomic_val_t atomic_add(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = old + value;
    return old;
}

static inline atomic_val_t atomic_sub(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = old - value;
    return old;
}

static inline atomic_val_t atomic_or(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = old | value;
    return old;
}

static inline atomic_val_t atomic_and(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = old & value;
    return old;
}

static inline atomic_val_t atomic_xor(atomic_t *target, atomic_val_t value) {
    atomic_val_t old = *target;
    *target = old ^ value;
    return old;
}

static inline bool atomic_cas(atomic_t *target, atomic_val_t old_value, atomic_val_t new_value) {
    if (*target == old_value) {
        *target = new_value;
        return true;
    }
    return false;
}

#endif /* ZEPHYR_INCLUDE_SYS_ATOMIC_H_ */
