#include <backend/isel/division.h>
#include <iostream>
#include <random>

namespace
{
    bool check(int64_t d, std::mt19937& rng)
    {
        if ((d & (d - 1)) == 0) return true;  // Handled by the bias/shift path.
        auto [m, k] = BE::reciprocal(d);
        if (m <= 0 || m > UINT32_MAX || k < 32 || k > 62) return false;

        auto matches = [d, m = m, k = k](int64_t x) {
            if (x < INT32_MIN || x > INT32_MAX) return true;
            int64_t q = ((m * x) >> k) + (x < 0);
            if (q == x / d && x - q * d == x % d) return true;
            std::cerr << "x=" << x << " d=" << d << " m=" << m << " shift=" << k << " quotient=" << q << '\n';
            return false;
        };

        // Rounding is tightest adjacent to exact multiples near the ends
        // of the domain. Include both ends themselves and the origin.
        for (int64_t x : {INT32_MIN / d * d, -d, int64_t{0}, d, INT32_MAX / d * d})
            if (!matches(x - 1) || !matches(x) || !matches(x + 1)) return false;
        return matches(INT32_MIN) && matches(INT32_MAX) && matches(static_cast<int64_t>(rng()) + INT32_MIN);
    }
}  // namespace

int main()
{
    std::mt19937 rng(20251214);
    for (int d = 3; d <= UINT16_MAX; ++d)
        if (!check(d, rng)) return 1;
    for (int k = 16; k <= 31; ++k)
    {
        int64_t power = int64_t{1} << k;
        if (!check(power - 1, rng) || (k < 31 && !check(power + 1, rng))) return 1;
    }
    for (int i = 0; i < 65536; ++i)
        if (!check(3 + rng() % (INT32_MAX - 2), rng)) return 1;
    return 0;
}
