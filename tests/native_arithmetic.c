/* The harness prepends the exact integer and binary32 divisor tables.
 * The SysY side sees literals while the reference sees run-time divisors. */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum
{
    integers = sizeof(divisors) / sizeof(divisors[0]),
    floats   = sizeof(scales) / sizeof(scales[0])
};

extern void divide_int(int x, int out[]);
extern void divide_float(float x, float out[]);
extern void divisible(int x, int out[]);

static int check_int(int64_t x)
{
    if (x < INT32_MIN || x > INT32_MAX) return 0;
    int data[2 * integers], masks[32];
    divide_int((int)x, data);
    divisible((int)x, masks);
    for (int i = 0; i < integers; ++i)
    {
        int64_t d = divisors[i];
        if ((uint32_t)data[2 * i] == (uint32_t)(x / d) && data[2 * i + 1] == x % d) continue;
        fprintf(stderr, "x=%ld d=%ld: quotient=%d remainder=%d\n", (long)x, (long)d, data[2 * i], data[2 * i + 1]);
        return 1;
    }
    for (int i = 0; i < 32; ++i)
        if (masks[i] != (x % (INT64_C(1) << i) == 0))
        {
            fprintf(stderr, "x=%ld: divisibility by 2^%d failed\n", (long)x, i);
            return 1;
        }
    return 0;
}

static int check_float(uint32_t bits)
{
    float x, data[floats + 1];
    memcpy(&x, &bits, sizeof(x));
    divide_float(x, data);
    for (int i = 0; i <= floats; ++i)
    {
        float expected = i == floats ? -x : x / scales[i];
        if (isnan(expected) && isnan(data[i])) continue;
        if (memcmp(&expected, &data[i], sizeof(expected)) == 0) continue;
        fprintf(stderr, "bits=%08x index=%d: expected %a, received %a\n", bits, i, expected, data[i]);
        return 1;
    }
    return 0;
}

int bridge(int depth)
{
    (void)depth;
    for (int64_t k = -1; k <= 1; ++k)
        if (check_int(k) || check_int(INT32_MIN + k) || check_int(INT32_MAX + k)) return 1;
    for (int i = 0; i < integers; ++i)
    {
        int64_t d = divisors[i];
        for (int k = -1; k <= 1; ++k)
            if (check_int(d + k) || check_int(INT32_MAX / d * d + k) || check_int(INT32_MIN / d * d + k)) return 1;
    }

    /* Sample both ends of the significand for every exponent and sign. */
    for (uint32_t i = 0; i < 512; ++i)
    {
        uint32_t base = i << 23;
        if (check_float(base) || check_float(base + 1) || check_float(base + 0x400000) || check_float(base + 0x7fffff))
            return 1;
    }
    uint32_t seed = 6265281;
    for (int i = 0; i < 1024; ++i)
    {
        seed = 1664525u * seed + 1013904223u;
        if (check_int((int32_t)seed) || check_float(seed)) return 1;
    }
    return 0;
}
