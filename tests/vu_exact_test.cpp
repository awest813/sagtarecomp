// The four-lane arithmetic of vu_exact.hpp must give the bits of the scalar
// functions in fpu.hpp for every operand, the odd ones included.
#include "ps2/fpu.hpp"
#include "ps2/vu_exact.hpp"

#include <cstdint>
#include <cstdio>
#include <iterator>

using namespace ps2;

namespace {

std::uint64_t g_seed = 0x9E3779B97F4A7C15ull;

std::uint32_t next() {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return static_cast<std::uint32_t>(g_seed >> 16);
}

// Random bits, special values, and numbers close to or as large as near
std::uint32_t operand(std::uint32_t kind, std::uint32_t near) {
    static constexpr std::uint32_t kSpecial[] = {0x00000000u, 0x80000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x00800001u, 0x80800000u, 0x01000000u, 0x33800000u,
                                                 0x34000000u, 0x3F800000u, 0xBF800000u, 0x4B000000u, 0x7F7FFFFFu, 0x7F800000u, 0x7F800001u, 0x7FFFFFFFu, 0xFFFFFFFFu};
    switch (kind & 7u) {
    case 0: return kSpecial[next() % std::size(kSpecial)];
    case 1: return near ^ 0x80000000u;
    case 2: return near + next() % 5u - 2u;
    case 3: return (near ^ 0x80000000u) + next() % 9u - 4u;
    case 4: return (next() & 0x807FFFFFu) | ((((near >> 23) + next() % 60u - 30u) & 0xFFu) << 23);
    default: return next();
    }
}

int check(const char *name, std::uint32_t a, std::uint32_t b, std::uint32_t got, std::uint32_t want) {
    if (got == want) return 0;
    std::fprintf(stderr, "%s %08X %08X: %08X instead of %08X\n", name, a, b, got, want);
    return 1;
}

}

int main() {
    int bad = 0;
    for (int n = 0; n < 4'000'000 && bad < 10; ++n) {
        fp4::v4u a, b;
        const std::uint32_t kind = next();
        for (int i = 0; i < 4; ++i) {
            a[i] = operand(kind & 15u ? 7u : 0u, 0u);
            b[i] = operand(kind >> (4 + 3 * i), a[i]);
        }
        const fp4::v4u sum = fp4::add(a, b), difference = fp4::sub(a, b), product = fp4::mul(a, b);
        const std::uint32_t signs = fp4::signs(a);
        for (int i = 0; i < 4; ++i) {
            bad += check("add", a[i], b[i], sum[i], fp::add(a[i], b[i]));
            bad += check("sub", a[i], b[i], difference[i], fp::sub(a[i], b[i]));
            bad += check("mul", a[i], b[i], product[i], fp::mul(a[i], b[i]));
            bad += check("signs", a[i], 0u, (signs >> (3 - i)) & 1u, a[i] >> 31);
        }
    }
    if (bad) return 1;
    std::puts("vector unit arithmetic matches");
    return 0;
}
