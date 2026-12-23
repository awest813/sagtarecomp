#pragma once

#include "fpu.hpp"

#include <cstdint>
#include <cstring>

// fp::add, sub and mul on four lanes at once, bit for bit.
//
// A product of two 24-bit mantissas fits a double, so cutting that product off
// gives what the PS2's truncating multiplier gives. An addition first cuts the
// smaller operand off one bit below the larger one's last place, the guard bit
// fp::add keeps; what is left also fits a double. Exponent 255 is an ordinary
// number here, which is why the operands are widened as integers.
namespace ps2::fp4 {

typedef std::uint32_t v4u __attribute__((vector_size(16)));
typedef std::int32_t v4i __attribute__((vector_size(16)));
typedef std::uint64_t v2u __attribute__((vector_size(16)));
typedef std::int64_t v2i __attribute__((vector_size(16)));
typedef double v2d __attribute__((vector_size(16)));

#define PS2_FP4_INLINE inline __attribute__((always_inline))

// Two lanes as doubles; the operands are already flushed (exponent 0 means 0).
struct Wide {
    v2d lo, hi;
};

PS2_FP4_INLINE v4u flush(v4u x) { return x & ((v4u)((x & 0x7F800000u) != 0) | 0x80000000u); }

PS2_FP4_INLINE Wide widen_abs(v4u x) {
    // 896 is what the bias grows by; zero must stay zero
    const v4u a = x & 0x7FFFFFFFu;
    const v4u high = (a >> 3) + ((v4u)(a != 0) & 0x38000000u), low = a << 29;
    return {(v2d)__builtin_shufflevector(low, high, 0, 4, 1, 5), (v2d)__builtin_shufflevector(low, high, 2, 6, 3, 7)};
}

// The upper and lower halves of the doubles' bits
PS2_FP4_INLINE v4u high_of(Wide w) { return __builtin_shufflevector((v4u)w.lo, (v4u)w.hi, 1, 3, 5, 7); }
PS2_FP4_INLINE v4u low_of(Wide w) { return __builtin_shufflevector((v4u)w.lo, (v4u)w.hi, 0, 2, 4, 6); }

// Cuts non-negative doubles off to PS2 floats: too large becomes the largest
// number, too small zero.
PS2_FP4_INLINE v4u narrow_abs(Wide w) {
    const v4u high = high_of(w);
    const v4u x = ((high - 0x38000000u) << 3) | (low_of(w) >> 29);
    const v4u over = (v4u)((v4i)high >= 0x48000000), some = (v4u)((v4i)high >= 0x38100000);
    return ((x & ~over) | (over & 0x7FFFFFFFu)) & some;
}

PS2_FP4_INLINE v4u mul(v4u a, v4u b) {
    const Wide x = widen_abs(flush(a)), y = widen_abs(flush(b));
    return narrow_abs({x.lo * y.lo, x.hi * y.hi}) | ((a ^ b) & 0x80000000u);
}

// large - or + the part of small that counts; both non-negative, large >= small
PS2_FP4_INLINE v2d add_abs(v2d large, v2d small, v2u minus) {
    // 2^52 units of the guard bit's place: adding it rounds small to that place
    const v2d magic = (v2d)(((v2u)large & 0x7FF0000000000000ull) + (28ull << 52));
    const v2d unit = (v2d)((v2u)magic - (52ull << 52));
    v2d kept = (small + magic) - magic;
    kept -= (v2d)((v2u)(kept > small) & (v2u)unit);
    return large + (v2d)((v2u)kept ^ (minus & 0x8000000000000000ull));
}

PS2_FP4_INLINE v4u add(v4u a, v4u b) {
    a = flush(a);
    b = flush(b);
    const v4u aa = a & 0x7FFFFFFFu, ba = b & 0x7FFFFFFFu;
    const v4u swap = (v4u)((v4i)ba > (v4i)aa);
    const v4u large = (b & swap) | (a & ~swap), small = (a & swap) | (b & ~swap);
    const Wide x = widen_abs(large), y = widen_abs(small);
    const v4u differ = a ^ b;
    const v2u minus_lo = (v2u)__builtin_shufflevector(differ, differ, 0, 0, 1, 1), minus_hi = (v2u)__builtin_shufflevector(differ, differ, 2, 2, 3, 3);
    const v4u r = narrow_abs({add_abs(x.lo, y.lo, minus_lo), add_abs(x.hi, y.hi, minus_hi)});
    // Equal and opposite is +0; a result too small keeps the larger one's sign
    const v4u cancel = (v4u)(large == (small ^ 0x80000000u));
    return (r | (large & 0x80000000u)) & ~cancel;
}

PS2_FP4_INLINE v4u sub(v4u a, v4u b) { return add(a, b ^ 0x80000000u); }

// Bit 3 of the result is lane 0's sign bit, bit 0 lane 3's
PS2_FP4_INLINE std::uint32_t signs(v4u x) {
    const v4u back = __builtin_shufflevector(x, x, 3, 2, 1, 0);
#if defined(__wasm_simd128__)
    return static_cast<std::uint32_t>(__builtin_wasm_bitmask_i32x4((v4i)back));
#elif defined(__SSE2__)
    typedef float v4f __attribute__((vector_size(16)));
    return static_cast<std::uint32_t>(__builtin_ia32_movmskps((v4f)back));
#else
    return (back[0] >> 31) | (back[1] >> 31 << 1) | (back[2] >> 31 << 2) | (back[3] >> 31 << 3);
#endif
}

// The MAC register after a result: zero, sign and overflow of the lanes in dest
PS2_FP4_INLINE std::uint32_t mac_flags(v4u x, unsigned dest) {
    const std::uint32_t zero = signs((v4u)((x & 0x7F800000u) == 0u)), sign = signs(x), over = signs((v4u)((x & 0x7FFFFFFFu) == 0x7FFFFFFFu));
    return (zero & dest) | ((sign & dest) << 4) | ((over & dest) << 12);
}

// The status register after it: those flags for all lanes, and their sticky copies
PS2_FP4_INLINE std::uint32_t status_flags(std::uint32_t status, std::uint32_t mac) {
    const std::uint32_t now = ((mac & 0x000Fu) ? 1u : 0u) | ((mac & 0x00F0u) ? 2u : 0u) | ((mac & 0xF000u) ? 8u : 0u);
    return (status & 0xFF0u) | now | (now << 6);
}

}
