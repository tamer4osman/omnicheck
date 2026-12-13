/*
 * The shared sorted-array membership walk (binary search over
 * fixed-stride elements with a caller-provided three-way comparator).
 * The gate caught the same loop living twice (imports.c's file index
 * and baseline.c's fingerprint set both ship it) -- so it lives once,
 * and each caller keeps only its own comparator.
 */
#ifndef OC_SORTED_SET_H
#define OC_SORTED_SET_H

#include <stddef.h>

/* Returns 1 when `key` is present in the sorted array, 0 otherwise.
 * `cmp(elem, key)` follows the qsort convention (negative/zero/
 * positive). */
static inline int oc_sorted_contains(const void *base, size_t n, size_t stride,
                                     int (*cmp)(const void *elem, const void *key),
                                     const void *key) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const char *elem = (const char *)base + mid * stride;
        int c = cmp(elem, key);
        if (c == 0)
            return 1;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

#endif /* OC_SORTED_SET_H */
