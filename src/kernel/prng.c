#include "causim/kernel.h"

static uint64_t splitmix64_next(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static inline uint64_t rotl64(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

void causim_prng_seed(causim_prng_t *rng, uint64_t seed) {
    uint64_t sm = seed;
    rng->s[0] = splitmix64_next(&sm);
    rng->s[1] = splitmix64_next(&sm);
    rng->s[2] = splitmix64_next(&sm);
    rng->s[3] = splitmix64_next(&sm);
}

uint64_t causim_prng_next_u64(causim_prng_t *rng) {
    const uint64_t result = rotl64(rng->s[1] * 5ULL, 7) * 9ULL;
    const uint64_t t = rng->s[1] << 17;

    rng->s[2] ^= rng->s[0];
    rng->s[3] ^= rng->s[1];
    rng->s[1] ^= rng->s[2];
    rng->s[0] ^= rng->s[3];

    rng->s[2] ^= t;
    rng->s[3] = rotl64(rng->s[3], 45);

    return result;
}

uint64_t causim_prng_range(causim_prng_t *rng, uint64_t bound) {
    if (bound <= 1U) {
        return 0U;
    }
    /* Rejection sampling to avoid modulo bias while remaining 100% deterministic. */
    uint64_t threshold = (uint64_t)(0ULL - bound) % bound;
    for (;;) {
        uint64_t r = causim_prng_next_u64(rng);
        if (r >= threshold) {
            return r % bound;
        }
    }
}

bool causim_prng_chance_ppm(causim_prng_t *rng, uint32_t ppm) {
    if (ppm == 0U) {
        return false;
    }
    if (ppm >= 1000000U) {
        return true;
    }
    return causim_prng_range(rng, 1000000U) < (uint64_t)ppm;
}
