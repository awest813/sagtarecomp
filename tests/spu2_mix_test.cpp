// Core 0's output enters core 1 as an external source: core 1's gates (MMIX),
// external volume (AVOL) and master volume (MVOL) all apply to it.
#include "iop/iop.hpp"
#include "iop/spu2.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

namespace spu2 = ps2::iop::spu2;
int failures = 0;
double energy = 0.0;
std::uint64_t frames = 0;

void check(bool ok, const char *message, double level) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s (level %.1f)\n", message, level);
    ++failures;
}

std::uint32_t core_reg(int core, std::uint32_t off) { return 0x1F900000u + core * 0x400u + off; }
std::uint32_t volume_reg(int core, std::uint32_t off) { return 0x1F900760u + core * 0x28u + off; }

void start_voice(int core, std::uint32_t voices = 1) {
    constexpr std::uint32_t kBlock = 0x5000;
    std::uint16_t *block = spu2::ram() + kBlock;
    // One looping block: 14 samples up, 14 samples down
    block[0] = 0x0702;
    for (int i = 1; i < 8; ++i) block[i] = i < 4 ? 0x3333 : i > 4 ? 0xDDDD : 0xDD33;
    for (std::uint32_t i = 0; i < voices; ++i) {
        spu2::write(core_reg(core, i * 0x10 + 0x0), 0x3FFF, 2);
        spu2::write(core_reg(core, i * 0x10 + 0x2), 0x3FFF, 2);
        spu2::write(core_reg(core, i * 0x10 + 0x4), 0x1000, 2);
        spu2::write(core_reg(core, i * 0x10 + 0x6), 0x00FF, 2);
        spu2::write(core_reg(core, i * 0x10 + 0x8), 0x1FC0, 2);
        spu2::write(core_reg(core, i * 12 + 0x1C0), kBlock >> 16, 2);
        spu2::write(core_reg(core, i * 12 + 0x1C2), kBlock & 0xFFFF, 2);
    }
    const std::uint32_t all = (1u << voices) - 1;
    for (const std::uint32_t mask : {0x188u, 0x190u}) spu2::write(core_reg(core, mask), all, 2);
    spu2::write(core_reg(core, 0x1A0), all, 2);
}

void setup(int voice_core, std::uint32_t voices = 1) {
    ps2::iop::reset();
    spu2::reset();
    spu2::write(core_reg(0, 0x198), 0xFF0, 2);
    spu2::write(core_reg(1, 0x198), 0xFFC, 2);
    start_voice(voice_core, voices);
}

void play(std::uint64_t count) {
    energy = 0.0;
    frames = 0;
    for (int i = 0; frames < count && i < 1'000'000; ++i) ps2::iop::run(4096);
}

double level() {
    play(24000); // let the DC filter of the output settle
    play(4800);
    return frames ? std::sqrt(energy / static_cast<double>(frames)) : -1.0;
}

}

int main() {
    spu2::set_sink([](const std::int16_t *samples, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) energy += static_cast<double>(samples[i * 2]) * samples[i * 2];
        frames += n;
    });

    setup(0);
    const double full = level();
    check(full > 1000.0, "a voice of core 0 is heard through core 1", full);

    spu2::write(volume_reg(1, 0x8), 0x3FFF, 2);
    const double half = level();
    check(std::fabs(half / full - 0.5) < 0.02, "core 1's external volume scales core 0", half);

    spu2::write(volume_reg(1, 0x8), 0x7FFF, 2);
    spu2::write(volume_reg(1, 0x0), 0, 2);
    double v = level();
    check(v >= 0.0 && v < 2.0, "core 1's master volume silences core 0", v);

    spu2::write(volume_reg(1, 0x0), 0x3FFF, 2);
    spu2::write(core_reg(1, 0x198), 0xFF0, 2);
    v = level();
    check(v >= 0.0 && v < 2.0, "closing core 1's external gate silences core 0", v);

    setup(1);
    v = level();
    check(v > 1000.0, "a voice of core 1 is heard", v);
    spu2::write(core_reg(1, 0x198), 0x0FC, 2);
    v = level();
    check(v >= 0.0 && v < 2.0, "closing core 1's voice gate silences its voices", v);

    // Sixteen voices of 3072 add up to more than 16 bits. What does not fit is lost before the master volume.
    setup(1, 16);
    spu2::write(volume_reg(1, 0x0), 0x1FFF, 2);
    v = level();
    check(v > 14000.0 && v < 16500.0, "voices clip at 16 bits before the master volume", v);

    if (failures) return 1;
    std::puts("SPU2 mix regression PASS");
    return 0;
}
