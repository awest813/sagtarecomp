#pragma once

#include "cpu.hpp"
#include "fpu.hpp"
#include "vu_exact.hpp"

#include <cstdint>
#include <cstring>

namespace ps2::vu {

inline bool lane(unsigned dest, int i) { return dest & (8u >> i); }

template <typename F>
inline void apply(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    if (fd) v.vf[fd] = r;
}

inline fp4::v4u load(const Reg128 &r) {
    fp4::v4u x;
    std::memcpy(&x, &r, 16);
    return x;
}
inline fp4::v4u splat(std::uint32_t x) { return fp4::v4u{x, x, x, x}; }

inline void macro_flags(Vu0Regs &v, fp4::v4u r, unsigned dest) {
    const std::uint32_t mac = fp4::mac_flags(r, dest);
    v.mac = mac;
    v.status = fp4::status_flags(v.status, mac);
}

// Writes the lanes of dest and sets the flags for them
inline void arith(Vu0Regs &v, unsigned dest, Reg128 &to, bool keep, fp4::v4u value) {
    const fp4::v4u mask = {lane(dest, 0) ? ~0u : 0u, lane(dest, 1) ? ~0u : 0u, lane(dest, 2) ? ~0u : 0u, lane(dest, 3) ? ~0u : 0u};
    const fp4::v4u r = (value & mask) | (load(to) & ~mask);
    macro_flags(v, r, dest);
    if (keep) std::memcpy(&to, &r, 16);
}
inline void arith(Vu0Regs &v, unsigned dest, unsigned fd, fp4::v4u value) { arith(v, dest, v.vf[fd], fd != 0, value); }
inline void arith_acc(Vu0Regs &v, unsigned dest, fp4::v4u value) { arith(v, dest, v.acc, true, value); }

inline void add(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, fp4::add(load(v.vf[fs]), load(v.vf[ft])));
}
inline void addbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, fp4::add(load(v.vf[fs]), splat(t)));
}
inline void sub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, fp4::sub(load(v.vf[fs]), load(v.vf[ft])));
}
inline void subbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, fp4::sub(load(v.vf[fs]), splat(t)));
}
inline void mul(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, fp4::mul(load(v.vf[fs]), load(v.vf[ft])));
}
inline void mulbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, fp4::mul(load(v.vf[fs]), splat(t)));
}
inline void madd(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, fp4::add(load(v.acc), fp4::mul(load(v.vf[fs]), load(v.vf[ft]))));
}
inline void maddbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, fp4::add(load(v.acc), fp4::mul(load(v.vf[fs]), splat(t))));
}
inline void msub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, fp4::sub(load(v.acc), fp4::mul(load(v.vf[fs]), load(v.vf[ft]))));
}
inline void msubbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, fp4::sub(load(v.acc), fp4::mul(load(v.vf[fs]), splat(t))));
}
inline void max(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void maxbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], t); });
}
inline void mini(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void minibc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], t); });
}

inline void adda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, fp4::add(load(v.vf[fs]), load(v.vf[ft])));
}
inline void addabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, fp4::add(load(v.vf[fs]), splat(t)));
}
inline void suba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, fp4::sub(load(v.vf[fs]), load(v.vf[ft])));
}
inline void subabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, fp4::sub(load(v.vf[fs]), splat(t)));
}
inline void mula(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, fp4::mul(load(v.vf[fs]), load(v.vf[ft])));
}
inline void mulabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, fp4::mul(load(v.vf[fs]), splat(t)));
}
inline void madda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, fp4::add(load(v.acc), fp4::mul(load(v.vf[fs]), load(v.vf[ft]))));
}
inline void maddabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, fp4::add(load(v.acc), fp4::mul(load(v.vf[fs]), splat(t))));
}
inline void msuba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, fp4::sub(load(v.acc), fp4::mul(load(v.vf[fs]), load(v.vf[ft]))));
}
inline void msubabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, fp4::sub(load(v.acc), fp4::mul(load(v.vf[fs]), splat(t))));
}

// y z x of the first times z x y of the second
inline fp4::v4u cross(Vu0Regs &v, unsigned fs, unsigned ft) {
    const fp4::v4u s = load(v.vf[fs]), t = load(v.vf[ft]);
    return fp4::mul(__builtin_shufflevector(s, s, 1, 2, 0, 3), __builtin_shufflevector(t, t, 2, 0, 1, 3));
}
inline void opmula(Vu0Regs &v, unsigned fs, unsigned ft) { arith_acc(v, 14u, cross(v, fs, ft)); }
inline void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) { arith(v, 14u, fd, fp4::sub(load(v.acc), cross(v, fs, ft))); }

inline void abs(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i] & fp::kAbs; });
}
inline void move(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i]; });
}
inline void mr32(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    const Reg128 s = v.vf[fs];
    apply(v, dest, ft, [&](int i) { return s.w[(i + 1) & 3]; });
}
inline void ftoi(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::to_fixed(v.vf[fs].w[i], fraction); });
}
inline void itof(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::from_fixed(v.vf[fs].sw[i], fraction); });
}

inline void clip(Vu0Regs &v, unsigned fs, unsigned ft) {
    const std::int32_t w = fp::key(v.vf[ft].w[3] & fp::kAbs);
    std::uint32_t flags = 0;
    for (int i = 0; i < 3; ++i) {
        const std::int32_t x = fp::key(v.vf[fs].w[i]);
        if (x > w) flags |= 1u << (i * 2);
        if (x < -w) flags |= 2u << (i * 2);
    }
    v.clip = ((v.clip << 6) | flags) & 0xFFFFFFu;
}

inline void div(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::div(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}
inline void sqrt(Vu0Regs &v, std::uint32_t t) { v.q = fp::sqrt(t); }
inline void rsqrt(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::rsqrt(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}

inline void mfir(Vu0Regs &v, unsigned dest, unsigned ft, unsigned is) {
    const std::uint32_t value = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(v.vi[is])));
    apply(v, dest, ft, [&](int) { return value; });
}

inline void set_vi(Vu0Regs &v, unsigned index, std::uint32_t value) {
    if (index) v.vi[index] = static_cast<std::uint16_t>(value);
}

inline std::uint32_t rand_next(std::uint32_t r) {
    const std::uint32_t bit = ((r >> 4) ^ (r >> 22)) & 1u;
    return ((r << 1) | bit) & 0x7FFFFFu;
}

}
