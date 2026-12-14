#ifndef SYSY_BACKEND_ISEL_DIVISION_H
#define SYSY_BACKEND_ISEL_DIVISION_H

#include <cstdint>

namespace BE
{
    struct Reciprocal
    {
        int64_t multiplier;
        int     shift;
    };

    // d is an absolute i32 divisor > 1, excluding powers of two.
    // For p = 2^k, m = ceil(p/d), require 0 < m*d-p <= p/2^31.
    // Then m*x/p overshoots x/d by less than 1/d for 0 <= x < 2^31
    // and undershoots it by at most 1/d for -2^31 <= x < 0. Hence
    // trunc(x/d) = floor(m*x/p) + (x < 0), even for exact multiples.
    // k <= 31 + ceil(log2 d) gives m < 2^32, so m*x fits signed i64.
    inline constexpr Reciprocal reciprocal(int64_t d)
    {
        for (int k = 32;; ++k)
        {
            int64_t p = int64_t{1} << k;
            int64_t m = p / d + 1;
            if (m * d - p <= (p >> 31)) return {m, k};
        }
    }
}  // namespace BE

#endif
