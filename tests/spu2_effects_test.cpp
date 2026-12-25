// The reverb unit, the noise generator, pitch modulation and fades of the SPU2.
#include "iop/iop.hpp"
#include "iop/spu2.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

namespace spu2 = ps2::iop::spu2;
int failures = 0;
std::vector<std::int16_t> heard[2];

void check(bool ok, const char *message, double got) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s (got %.3f)\n", message, got);
    ++failures;
}

constexpr std::uint32_t kClick = 0x5000, kTone = 0x5100, kArea = 0xFE000;
std::uint32_t core_reg(std::uint32_t off) { return 0x1F900400u + off; }
std::uint32_t volume_reg(std::uint32_t off) { return 0x1F900788u + off; }
void set(std::uint32_t off, std::uint32_t v) { spu2::write(core_reg(off), v, 2); }
void set20(std::uint32_t off, std::uint32_t v) {
    set(off, v >> 16);
    set(off + 2, v & 0xFFFF);
}

void voice(int i, std::uint32_t block, std::uint32_t pitch) {
    set(i * 16 + 0x0, 0x3FFF);
    set(i * 16 + 0x2, 0x3FFF);
    set(i * 16 + 0x4, pitch);
    set(i * 16 + 0x6, 0x00FF); // the slowest decay
    set(i * 16 + 0x8, 0x1FC0);
    set20(0x1C0 + i * 12, block);
}

void setup() {
    ps2::iop::reset();
    spu2::reset();
    std::uint16_t *ram = spu2::ram();
    // A block holding one loud sample, followed by one of silence that repeats
    ram[kClick] = 0x0000;
    ram[kClick + 3] = 0x0007;
    ram[kClick + 8] = 0x0700;
    // A square wave of 28 samples
    ram[kTone] = 0x0702;
    for (int i = 1; i < 8; ++i) ram[kTone + i] = i < 4 ? 0x3333 : i > 4 ? 0xDDDD : 0xDD33;
    set(0x198, 0xF00);
    set20(0x180, 0);
    for (auto &side : heard) side.clear();
}

void play(std::size_t frames) {
    for (int i = 0; heard[0].size() < frames && i < 1'000'000; ++i) ps2::iop::run(4096);
}

std::size_t peak(const std::vector<std::int16_t> &side, std::size_t from = 0) {
    std::size_t best = from;
    for (std::size_t i = from; i < side.size(); ++i)
        if (std::abs(side[i]) > std::abs(side[best])) best = i;
    return best;
}

double area(const std::vector<std::int16_t> &side, std::size_t middle) {
    double sum = 0;
    for (std::size_t i = middle - std::min<std::size_t>(middle, 40); i < std::min(side.size(), middle + 41); ++i) sum += side[i];
    return sum;
}

double level(const std::vector<std::int16_t> &side) {
    double sum = 0;
    for (const std::int16_t v : side) sum += static_cast<double>(v) * v;
    return side.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(side.size()));
}

double crossings(const std::vector<std::int16_t> &side) {
    int n = 0;
    for (std::size_t i = 1; i < side.size(); ++i) n += (side[i] < 0) != (side[i - 1] < 0);
    return n;
}

// One echo of the click: written at 0x1000 of the area, read back 'delay' pairs of samples later
void echo(std::uint32_t delay, bool crossed) {
    setup();
    set20(0x2E0, kArea);
    set(0x33C, 0xF);
    // Every place far enough from the others that nothing is read which was not meant to be
    for (std::uint32_t off = 0x2EC; off < 0x33C; off += 4) set20(off, 0x1500 + (off - 0x2EC) * 0x20);
    const std::uint32_t kept = crossed ? 0x30C : 0x2EC, other = crossed ? 0x2EC : 0x30C;
    set20(kept, 0x1000);
    set20(kept + 4, 0x1400);
    set20(other, 0x400);
    set20(other + 4, 0x500);
    set20(0x2F4, 0x1000 - delay);
    set20(0x2F8, 0x1400 - 2 * delay);
    set20(0x2E4, 0x10);
    set20(0x2E8, 0x10);
    spu2::write(volume_reg(0x14), 0x7FFF, 2);
    spu2::write(volume_reg(0x16), 0x4000, 2);
    spu2::write(volume_reg(0x24), 0x7FFF, 2);
    spu2::write(volume_reg(0x26), 0x7FFF, 2);
    spu2::write(volume_reg(0x4), 0x7FFF, 2);
    spu2::write(volume_reg(0x6), 0x7FFF, 2);
    set(0x19A, 0xC080);
    voice(0, kClick, 0x1000);
    for (const std::uint32_t mask : {0x188u, 0x18Cu, 0x190u, 0x194u}) set(mask, 1);
    set(0x1A0, 1);
}

}

int main() {
    spu2::set_sink([](const std::int16_t *samples, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            for (int s = 0; s < 2; ++s) heard[s].push_back(samples[i * 2 + s]);
    });

    // The two low passes take 19 samples each, and the all-pass filters 2 * 16 pairs with their coefficients at 0
    constexpr double kFilters = 38, kAllPass = 64;
    echo(500, false);
    play(6000);
    for (int s = 0; s < 2; ++s) {
        const std::size_t click = peak(heard[s]), back = peak(heard[s], click + 200);
        const double delay = static_cast<double>(back - click), expected = 2.0 * 500 * (s + 1) + kFilters + kAllPass;
        check(std::abs(heard[s][click]) > 1000, "the click is heard", heard[s][click]);
        check(std::fabs(delay - expected) <= 1.0, s ? "the right echo comes after its own delay" : "the left echo comes after its own delay", delay);
        // The filters spread the click, but keep its area
        const double ratio = area(heard[s], back) / area(heard[s], click);
        check(std::fabs(ratio - 0.5) < 0.03, "the echo has the level of its comb", ratio);
    }

    echo(500, true);
    set(0x190, 0);
    spu2::write(volume_reg(0x1E), 0x7FFF, 2);
    play(6000);
    check(level(heard[0]) > 1.0, "the click is heard on the left", level(heard[0]));

    echo(500, false);
    set(0x19A, 0xC000);
    play(6000);
    check(std::abs(heard[0][peak(heard[0], peak(heard[0]) + 200)]) < 64, "a reverb switched off keeps nothing", heard[0][peak(heard[0], peak(heard[0]) + 200)]);

    // Noise
    double rate[2];
    for (int fast = 0; fast < 2; ++fast) {
        setup();
        set(0x19A, 0xC000 | (fast ? 0x3F00 : 0x2800));
        voice(0, kTone, 0x1000);
        for (const std::uint32_t mask : {0x184u, 0x188u, 0x190u}) set(mask, 1);
        set(0x1A0, 1);
        play(48000);
        check(level(heard[0]) > 3000, "a noise voice is loud", level(heard[0]));
        rate[fast] = crossings(heard[0]);
    }
    check(rate[1] > 4 * rate[0], "the clock sets how fast the noise changes", rate[1] / std::max(rate[0], 1.0));

    // Pitch modulation: a carrier voice 0 of full level that never changes sign would shift voice 1's pitch
    double tone[2];
    for (int bent = 0; bent < 2; ++bent) {
        setup();
        std::uint16_t *ram = spu2::ram();
        ram[kClick] = 0x0700;
        for (int i = 1; i < 8; ++i) ram[kClick + i] = 0x4444;
        voice(0, kClick, 0x1000);
        voice(1, kTone, 0x1000);
        set(0x180, bent ? 2 : 0);
        set(0x188, 2);
        set(0x190, 2);
        set(0x1A0, 3);
        play(48000);
        tone[bent] = crossings(heard[0]);
    }
    // 0x4000 of 0x8000 above the middle: one and a half times the pitch
    check(std::fabs(tone[1] / tone[0] - 1.5) < 0.02, "the voice before bends the pitch", tone[1] / tone[0]);

    // An exponential fade slows down as it goes, but it ends, and so does a decay to a low level
    const auto envelope = [] { return static_cast<double>(spu2::read(core_reg(0xA), 2)); };
    setup();
    voice(0, kTone, 0x1000);
    set(0x8, 0x1FC0 | 0x20 | 12); // about half a second
    for (const std::uint32_t mask : {0x188u, 0x190u}) set(mask, 1);
    set(0x1A0, 1);
    play(4800);
    check(envelope() > 0x7000, "a held voice stays loud", envelope());
    set(0x1A4, 1);
    play(4800 + 9600);
    check(envelope() > 0x800 && envelope() < 0x4000, "a released voice fades", envelope());
    play(4800 + 28800);
    check(envelope() == 0, "a released voice falls silent", envelope());

    setup();
    voice(0, kTone, 0x1000);
    set(0x6, 0x00C0);
    set(0x1A0, 1);
    play(48000);
    check(envelope() > 0x700 && envelope() <= 0x800, "a decay reaches its sustain level", envelope());

    if (failures) return 1;
    std::puts("SPU2 effects regression PASS");
    return 0;
}
