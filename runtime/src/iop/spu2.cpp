#include "spu2.hpp"

#include "hw.hpp"
#include "iop.hpp"
#include "kernel.hpp"

#include "ps2/state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

namespace ps2::iop::spu2 {

namespace {

constexpr std::uint32_t kRamWords = 1u << 20;
constexpr std::uint32_t kRamMask = kRamWords - 1;
constexpr std::uint64_t kCyclesPerSample = 768;
constexpr unsigned kBatch = 32;
constexpr unsigned kInputFrames = 512;
constexpr std::uint32_t kInputBase[2] = {0x2000u, 0x2400u};
constexpr unsigned kSpuLine = 9;
constexpr std::uint32_t kRingWords = 0x200;
static_assert(kRingWords % kBatch == 0, "a batch must not straddle the ring end");

enum Phase { kOff, kAttack, kDecay, kSustain, kRelease };

struct Envelope {
    int counter = 0;
    std::int32_t level = 0;

    void step(int rate, bool decrease, bool exponential) {
        if (rate == 0x7F) return; // stands still
        const int shift = rate >> 2;
        int cycles = 1 << std::max(0, shift - 11);
        if (exponential && !decrease && level > 0x6000) cycles *= 4;
        if (++counter < cycles) return;
        counter = 0;
        int delta = (decrease ? -8 + (rate & 3) : 7 - (rate & 3)) << std::max(0, 11 - shift);
        // Rounded down, so that the fade gets all the way to silence
        if (exponential && decrease) delta = delta * level >> 15;
        level = std::clamp(level + delta, 0, 0x7FFF);
    }
};

struct Voice {
    std::uint16_t voll = 0, volr = 0, pitch = 0, adsr1 = 0, adsr2 = 0;
    Envelope vol[2];
    std::uint32_t ssa = 0, lsax = 0, next = 0, block[2] = {};
    bool lsax_written = false, key_on = false, end = false;
    Phase phase = kOff;
    Envelope env;
    std::int16_t buffer[56] = {};
    std::int32_t s1 = 0, s2 = 0;
    std::uint32_t position = 0;
};

struct Transfer {
    std::uint32_t madr = 0, bytes = 0;
    int channel = -1;
};

struct Core {
    Voice voices[24];
    std::uint16_t attr = 0, admas = 0;
    std::uint32_t irqa = 0x800u, tsa = 0;
    std::uint16_t mvol[2] = {0x3FFF, 0x3FFF}, bvol[2] = {0x7FFF, 0x7FFF}, avol[2] = {0x7FFF, 0x7FFF}, evol[2] = {};
    bool irq = false;
    std::int16_t input[kInputFrames][2] = {};
    unsigned input_read = 0, input_count = 0;
    std::deque<Transfer> transfers;
    std::uint16_t regs[0x200] = {};
    std::uint16_t coef[10] = {};
};

std::vector<std::uint16_t> g_ram(kRamWords);
Core g_cores[2];
std::uint32_t g_statx_settling[2] = {};
bool g_block_end[2][24][2];
std::int16_t g_prev[2][24][3] = {};
// The console's analog output passes no direct current
struct DcBlocker {
    float x1[2] = {}, y1[2] = {};
    void clear() { x1[0] = x1[1] = y1[0] = y1[1] = 0.0f; }
    std::int32_t step(int ch, std::int32_t in) {
        const float x = static_cast<float>(in);
        const float y = x - x1[ch] + 0.9985f * y1[ch];
        x1[ch] = x;
        y1[ch] = y;
        return static_cast<std::int32_t>(std::lrintf(y));
    }
} g_dc;

bool *block_end(const Voice &v) {
    const int c = &v >= g_cores[1].voices ? 1 : 0;
    return g_block_end[c][&v - g_cores[c].voices];
}

std::int16_t *prev_samples(const Voice &v) {
    const int c = &v >= g_cores[1].voices ? 1 : 0;
    return g_prev[c][&v - g_cores[c].voices];
}

// The interpolation table of the SPU ROM: 512 steps of one bell curve, read at
// four places 256 steps apart. This formula gives the ROM's own numbers (-1 in
// the outermost 16 steps, 0x59B3 at the peak).
struct GaussTable {
    std::int32_t w[256][4];
    GaussTable() {
        constexpr double pi = 3.14159265358979323846;
        double t[512], sum = 0.0;
        for (int n = 0; n < 512; ++n) {
            const double k = 0.5 + n;
            const double window = (std::cos(pi * k * 2.0 / 1023.0) - 1.0) * 0.50 + (std::cos(pi * k * 4.0 / 1023.0) - 1.0) * 0.08 + 1.0;
            sum += t[511 - n] = std::sin(pi * k * 2.048 / 1024.0) * window / k;
        }
        for (double &v : t) v *= 0x7F80 * 128 / sum;
        std::int32_t rom[512];
        for (int p = 0; p < 128; ++p) {
            const double off = (t[p] + t[p + 256] + t[511 - p] + t[255 - p] - 0x7F80) / 4.0;
            for (const int i : {p, p + 256, 511 - p, 255 - p}) rom[i] = static_cast<std::int32_t>(std::lround(t[i] - off));
        }
        for (int i = 0; i < 256; ++i) {
            w[i][0] = rom[255 - i];
            w[i][1] = rom[511 - i];
            w[i][2] = rom[256 + i];
            w[i][3] = rom[i];
        }
    }
};

const GaussTable &gauss() {
    static const GaussTable table;
    return table;
}

// The order of the reverb coefficients in the registers (0x774 for core 0)
enum Coef { kIir, kComb1, kComb2, kComb3, kComb4, kWall, kApf1, kApf2, kInL, kInR };

// The low pass between the 48 kHz of the mix and the 24 kHz of the reverb: the
// taps not listed are 0, besides the middle one.
constexpr int kFirTaps = 39;
constexpr std::int32_t kFirMiddle = 0x4000;
constexpr std::int32_t kFir[kFirTaps / 2 + 1] = {-0x1, 0x2, -0xA, 0x23, -0x67, 0x10A, -0x268, 0x534, -0xB90, 0x2806,
                                                 0x2806, -0xB90, 0x534, -0x268, 0x10A, -0x67, 0x23, -0xA, 0x2, -0x1};

// The reverb unit: a work area in SPU RAM (ESA to EEA) moves along one sample
// for each pair it makes, left on even and right on odd samples. The registers
// name places in it: where the reflections of the same and the other side are
// kept and read back, four comb taps and two all-pass filters.
struct Reverb {
    static constexpr unsigned kHistory = 64;
    // Every sample is kept twice, so that the filters read one run of them
    std::int16_t in[2][kHistory * 2] = {}, out[2][kHistory * 2] = {};
    unsigned at = 0;
    std::uint32_t area = 0, position = 0, quiet = 0;

    static void put(std::int16_t *history, unsigned at, std::int32_t v) {
        history[at] = history[at + kHistory] = static_cast<std::int16_t>(std::clamp(v, -32768, 32767));
    }

    static std::int32_t filter(const std::int16_t *newest) {
        const std::int16_t *oldest = newest - (kFirTaps - 1);
        std::int32_t sum = oldest[kFirTaps / 2] * kFirMiddle;
        for (int i = 0; i <= kFirTaps / 2; ++i) sum += oldest[2 * i] * kFir[i];
        return sum;
    }

    void step(const Core &k, std::int32_t (&wet)[2]) {
        const auto reg = [&k](std::uint32_t off) { return ((k.regs[off >> 1] & 0xFu) << 16) | k.regs[(off >> 1) + 1]; };
        const std::uint32_t begin = reg(0x2E0), end = ((k.regs[0x33C >> 1] & 0xFu) << 16) | 0xFFFFu;
        if (begin != area) {
            area = begin;
            position = 0;
        }
        const std::uint32_t size = end > begin ? end - begin + 1 : 1;
        // Many games set the unit up and send it nothing: once all of the area
        // has died away to rounding errors there is nothing to work out
        const bool fed = wet[0] || wet[1];
        if (!fed && quiet > 2 * (size + kHistory)) return;
        const auto cell = [&](std::uint32_t offset) -> std::uint16_t & { return g_ram[begin + (position + offset) % size]; };
        const auto load = [&](std::uint32_t offset) { return static_cast<std::int32_t>(static_cast<std::int16_t>(cell(offset))); };
        const auto mul = [&k](Coef c, std::int32_t v) {
            return static_cast<std::int32_t>(static_cast<std::int64_t>(v) * static_cast<std::int16_t>(k.coef[c]) >> 15);
        };

        const unsigned side = at & 1u, now = at + kHistory;
        for (int s = 0; s < 2; ++s) put(in[s], at, wet[s]);
        // The registers come in pairs, left first
        const auto place = [&](std::uint32_t off) { return reg(off + 4 * side); };
        const std::uint32_t same = place(0x2EC), other = place(0x30C);
        const std::uint32_t other_from = reg(side ? 0x324u : 0x328u);
        const std::uint32_t apf1 = place(0x32C), apf2 = place(0x334);
        const std::uint32_t before1 = apf1 + size - reg(0x2E4) % size, before2 = apf2 + size - reg(0x2E8) % size;

        const std::int32_t input = mul(side ? kInR : kInL, filter(&in[side][now]) >> 15);
        const std::int32_t same_last = load(same + size - 1), other_last = load(other + size - 1);
        const std::int32_t same_new = same_last + mul(kIir, input + mul(kWall, load(place(0x304))) - same_last);
        const std::int32_t other_new = other_last + mul(kIir, input + mul(kWall, load(other_from)) - other_last);
        std::int32_t sum = mul(kComb1, load(place(0x2F4))) + mul(kComb2, load(place(0x2FC))) + mul(kComb3, load(place(0x314))) + mul(kComb4, load(place(0x31C)));
        const std::int32_t held1 = load(before1), held2 = load(before2);
        const std::int32_t pass1 = sum - mul(kApf1, held1);
        sum = held1 + mul(kApf1, pass1);
        const std::int32_t pass2 = sum - mul(kApf2, held2);
        sum = held2 + mul(kApf2, pass2);
        if (k.attr & 0x80u) {
            const auto store = [&](std::uint32_t offset, std::int32_t v) { cell(offset) = static_cast<std::uint16_t>(std::clamp(v, -32768, 32767)); };
            store(same, same_new);
            store(other, other_new);
            store(apf1, pass1);
            store(apf2, pass2);
        }
        const auto faint = [](std::int32_t v) { return v >= -4 && v <= 4; };
        quiet = !fed && faint(same_new) && faint(other_new) && faint(pass1) && faint(pass2) ? quiet + 1 : 0;
        // Each side has every other sample; the filter fills in the rest, at half the level
        put(out[side], at, sum);
        put(out[side ^ 1u], at, 0);
        for (int s = 0; s < 2; ++s) wet[s] = std::clamp(filter(&out[s][now]) >> 14, -32768, 32767);
        if (side) position = (position + 1) % size;
        at = (at + 1) % kHistory;
    }
};

// The noise a voice can play instead of its samples: one generator per core,
// its clock in ATTR.
struct Noise {
    std::int32_t timer = 0;
    std::uint16_t level = 1;

    std::int16_t step(std::uint32_t clock) {
        const std::int32_t period = 0x20000 >> (clock >> 2);
        timer -= static_cast<std::int32_t>(4 + (clock & 3u));
        while (timer < 0) {
            const unsigned parity = (level >> 15 ^ level >> 12 ^ level >> 11 ^ level >> 10 ^ 1u) & 1u;
            level = static_cast<std::uint16_t>(level << 1 | parity);
            timer += period;
        }
        return static_cast<std::int16_t>(level);
    }
};

Noise g_noise[2];
Reverb g_reverb[2];
std::uint16_t g_spdif_out = 0, g_spdif_mode = 0, g_spdif_media = 0;
std::vector<std::int16_t> g_audio;
bool g_record = false;
std::function<void(const std::int16_t *, std::size_t)> g_sink;
std::uint64_t g_next_tick = 0;
bool g_tick_pending = false;

void check_irq(std::uint32_t address, std::uint32_t words) {
    for (Core &k : g_cores) {
        if (!(k.attr & 0x40u) || k.irq) continue;
        if (((k.irqa - address) & kRamMask) >= words) continue;
        k.irq = true;
        static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
        if (trace) std::fprintf(stderr, "[spu2] core %d irq at 0x%05X (access 0x%05X+%u) time %llu\n", static_cast<int>(&k - g_cores), k.irqa, address, words,
                                static_cast<unsigned long long>(kernel::now()));
        hw::raise_interrupt(kSpuLine);
    }
}

void decode_block(Voice &v, std::int16_t *out) {
    static const int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    const std::uint32_t at = v.next & kRamMask;
    const std::uint16_t header = g_ram[at];
    const int shift = header & 0xF, filter = std::min((header >> 4) & 0xF, 4);
    const unsigned flags = header >> 8;
    for (int i = 0; i < 28; ++i) {
        const std::uint16_t word = g_ram[(at + 1 + i / 4) & kRamMask];
        std::int32_t sample = static_cast<std::int16_t>(((word >> ((i & 3) * 4)) & 0xF) << 12) >> shift;
        sample += (v.s1 * kFilter[filter][0] + v.s2 * kFilter[filter][1] + 32) >> 6;
        sample = std::clamp(sample, -32768, 32767);
        v.s2 = v.s1;
        v.s1 = sample;
        out[i] = static_cast<std::int16_t>(sample);
    }
    v.block[out == v.buffer ? 0 : 1] = at;
    block_end(v)[out == v.buffer ? 0 : 1] = (flags & 1u) != 0;
    if ((flags & 4u) && !v.lsax_written) v.lsax = at;
    v.next = (at + 8) & kRamMask;
    if (flags & 1u) {
        v.next = v.lsax;
        if (!(flags & 2u)) {
            v.phase = kRelease;
            v.env.level = 0;
        }
    }
}

void key_on(Voice &v) {
    v.key_on = false;
    v.lsax_written = false;
    v.end = false;
    v.next = v.ssa;
    v.s1 = v.s2 = 0;
    v.position = 0;
    v.phase = kAttack;
    v.env = Envelope{};
    std::int16_t *prev = prev_samples(v);
    prev[0] = prev[1] = prev[2] = 0;
    decode_block(v, v.buffer);
    decode_block(v, v.buffer + 28);
    check_irq(v.block[0], 8);
}

void update_envelope(Voice &v) {
    Envelope &e = v.env;
    switch (v.phase) {
    case kAttack:
        e.step((v.adsr1 >> 8) & 0x7F, false, v.adsr1 & 0x8000u);
        if (e.level >= 0x7FFF) v.phase = kDecay;
        break;
    case kDecay:
        e.step(((v.adsr1 >> 4) & 0xF) << 2, true, true);
        if (e.level <= ((v.adsr1 & 0xF) + 1) * 0x800) v.phase = kSustain;
        break;
    case kSustain:
        e.step((v.adsr2 >> 6) & 0x7F, v.adsr2 & 0x4000u, v.adsr2 & 0x8000u);
        break;
    case kRelease:
        e.step((v.adsr2 & 0x1F) << 2, true, v.adsr2 & 0x20u);
        if (e.level <= 0) v.phase = kOff;
        break;
    default:
        break;
    }
}

std::int32_t volume(std::uint16_t reg, Envelope &e) {
    if (!(reg & 0x8000u)) return static_cast<std::int16_t>(reg << 1);
    e.step(reg & 0x7F, reg & 0x2000u, reg & 0x4000u);
    return e.level;
}

std::int16_t clamp16(std::int32_t v) { return static_cast<std::int16_t>(std::clamp(v, -32768, 32767)); }

void render_voice(Voice &v, std::int32_t (*dry)[2], std::int32_t (*wet)[2], bool dry_l, bool dry_r, bool wet_l, bool wet_r, const std::int16_t *pitch_from, const std::int16_t *noise,
                  std::int16_t *raw) {
    if (v.key_on) key_on(v);
    const std::uint32_t step = std::min<std::uint32_t>(v.pitch, 0x3FFFu);
    const bool sweep_l = v.voll & 0x8000u, sweep_r = v.volr & 0x8000u;
    const std::int32_t fixed_l = static_cast<std::int16_t>(v.voll << 1), fixed_r = static_cast<std::int16_t>(v.volr << 1);
    std::int16_t *prev = prev_samples(v);
    const auto &g = gauss().w;
    std::uint32_t position = v.position;
    for (unsigned n = 0; n < kBatch; ++n) {
        if (v.phase == kOff) break;
        const std::uint32_t index = position >> 12, phase = (position >> 4) & 0xFFu;
        const std::int32_t s0 = index == 0 ? prev[2] : v.buffer[index - 1];
        const std::int32_t s1 = v.buffer[index];
        const std::int32_t s2 = v.buffer[index + 1];
        const std::int32_t s3 = v.buffer[index + 2];
        const std::int32_t sample = noise ? noise[n] : (s0 * g[phase][0] + s1 * g[phase][1] + s2 * g[phase][2] + s3 * g[phase][3]) >> 15;
        // Pitch modulation: the voice before bends this one's pitch by up to an octave
        position += pitch_from ? std::min<std::uint32_t>(static_cast<std::uint32_t>(v.pitch * (pitch_from[n] + 0x8000)) >> 15, 0x3FFFu) : step;
        while ((position >> 12) >= 28) {
            position -= 28u << 12;
            prev[0] = v.buffer[25];
            prev[1] = v.buffer[26];
            prev[2] = v.buffer[27];
            std::memmove(v.buffer, v.buffer + 28, 28 * sizeof(std::int16_t));
            v.end |= block_end(v)[0];
            v.block[0] = v.block[1];
            block_end(v)[0] = block_end(v)[1];
            v.position = position;
            check_irq(v.block[0], 8);
            decode_block(v, v.buffer + 28);
        }
        update_envelope(v);
        const std::int32_t out = sample * v.env.level >> 15;
        if (raw) raw[n] = clamp16(out);
        const std::int32_t vl = out * (sweep_l ? volume(v.voll, v.vol[0]) : fixed_l) >> 15;
        const std::int32_t vr = out * (sweep_r ? volume(v.volr, v.vol[1]) : fixed_r) >> 15;
        if (dry_l) dry[n][0] += vl;
        if (dry_r) dry[n][1] += vr;
        if (wet_l) wet[n][0] += vl;
        if (wet_r) wet[n][1] += vr;
    }
    v.position = position;
}

void feed_input(int core) {
    Core &k = g_cores[core];
    while (!k.transfers.empty() && k.input_count + 256 <= kInputFrames) {
        Transfer &t = k.transfers.front();
        const std::uint32_t chunk = std::min<std::uint32_t>(t.bytes, 1024);
        const std::uint32_t frames = std::max<std::uint32_t>(chunk / 4, 1);
        const std::uint8_t *src = ram_ptr(t.madr);
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::int16_t l, r;
            std::memcpy(&l, src + i * 2, 2);
            std::memcpy(&r, src + chunk / 2 + i * 2, 2);
            const unsigned slot = (k.input_read + k.input_count + i) % kInputFrames;
            k.input[slot][0] = l;
            k.input[slot][1] = r;
            g_ram[kInputBase[core] + slot] = static_cast<std::uint16_t>(l);
            g_ram[kInputBase[core] + 0x200 + slot] = static_cast<std::uint16_t>(r);
        }
        k.input_count += frames;
        t.madr += chunk;
        t.bytes -= chunk;
        if (!t.bytes) {
            const int channel = t.channel;
            k.transfers.pop_front();
            if (channel >= 0) kernel::schedule(kernel::now() + 32, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
        }
    }
}

void render_input(int core, std::int32_t &left, std::int32_t &right, std::int16_t &raw_l, std::int16_t &raw_r) {
    Core &k = g_cores[core];
    left = right = 0;
    if (!k.input_count) return;
    const unsigned slot = k.input_read;
    check_irq(kInputBase[core] + slot, 1);
    raw_l = k.input[slot][0];
    raw_r = k.input[slot][1];
    left = k.input[slot][0] * static_cast<std::int16_t>(k.bvol[0]) >> 15;
    right = k.input[slot][1] * static_cast<std::int16_t>(k.bvol[1]) >> 15;
    k.input_read = (k.input_read + 1) % kInputFrames;
    --k.input_count;
}

// MMIX: what a core mixes, each source with a dry and a reverb gate per side.
// Core 1's external source is the output of core 0; core 0 has none.
enum MixGate : std::uint32_t {
    kExtWetR = 1u << 0, kExtWetL = 1u << 1, kExtDryR = 1u << 2, kExtDryL = 1u << 3,
    kInWetR = 1u << 4, kInWetL = 1u << 5, kInDryR = 1u << 6, kInDryL = 1u << 7,
    kVoiceWetR = 1u << 8, kVoiceWetL = 1u << 9, kVoiceDryR = 1u << 10, kVoiceDryL = 1u << 11,
};

std::int32_t master(std::uint16_t reg) { return reg & 0x8000u ? 0x7FFF : static_cast<std::int16_t>(reg << 1); }

// Each core streams every sample into fixed rings in SPU RAM, per core c at c*0x800: input L/R (core 1's input is core 0's
// output), voice 1, voice 3; at 0x1000+c*0x800: dry L/R, wet L/R. Those writes trip IRQA, and some games (Burnout 3:
// IRQA 0x400) use that as their audio clock. One range check per ring per batch keeps it cheap.
void write_rings(int core, const std::int16_t (*rings)[kBatch]) {
    const auto pos = static_cast<std::uint32_t>(g_next_tick / (kBatch * kCyclesPerSample) % (kRingWords / kBatch) * kBatch);
    for (std::uint32_t r = 0; r < 8; ++r) {
        const std::uint32_t at = (r < 4 ? 0u : 0x1000u) + core * 0x800u + (r & 3u) * kRingWords + pos;
        for (unsigned n = 0; n < kBatch; ++n) g_ram[at + n] = static_cast<std::uint16_t>(rings[r][n]);
        check_irq(at, kBatch);
    }
}

void tick() {
    std::int16_t out[kBatch * 2];
    std::int32_t sum[2][kBatch][2] = {};
    std::int16_t rings[2][8][kBatch] = {};
    static const bool count = std::getenv("PS2_SPU2_COUNT") != nullptr;
    static std::uint64_t ticks = 0, active = 0, phases[5] = {};
    static const char *const mute = std::getenv("PS2_SPU2_MUTE");
    static const bool mute_music = mute && std::strcmp(mute, "music") == 0, mute_voices = mute && std::strcmp(mute, "voices") == 0,
                      mute_reverb = mute && std::strcmp(mute, "reverb") == 0;
    static const bool levels = std::getenv("PS2_SPU2_LEVELS") != nullptr;
    static double voice_energy = 0, music_energy = 0;
    static std::uint64_t level_samples = 0;
    for (int c = 0; c < 2; ++c) {
        Core &k = g_cores[c];
        const std::uint32_t vmixl = k.regs[0x188 >> 1] | (static_cast<std::uint32_t>(k.regs[0x18A >> 1]) << 16);
        const std::uint32_t vmixel = k.regs[0x18C >> 1] | (static_cast<std::uint32_t>(k.regs[0x18E >> 1]) << 16);
        const std::uint32_t vmixr = k.regs[0x190 >> 1] | (static_cast<std::uint32_t>(k.regs[0x192 >> 1]) << 16);
        const std::uint32_t vmixer = k.regs[0x194 >> 1] | (static_cast<std::uint32_t>(k.regs[0x196 >> 1]) << 16);
        const bool masks_active = (vmixl | vmixr | vmixel | vmixer) != 0;
        // A core nobody has set up mixes everything, dry
        const std::uint32_t mmix = masks_active || k.regs[0x198 >> 1] ? k.regs[0x198 >> 1] : (c ? 0xFFCu : 0xFF0u);
        const bool reverb_on = (k.attr & 0x80u) != 0 || k.evol[0] != 0 || k.evol[1] != 0;
        const std::uint32_t modulated = (k.regs[0x180 >> 1] | static_cast<std::uint32_t>(k.regs[0x182 >> 1]) << 16) & 0xFFFFFEu;
        const std::uint32_t noisy = (k.regs[0x184 >> 1] | static_cast<std::uint32_t>(k.regs[0x186 >> 1]) << 16) & 0xFFFFFFu;
        std::int16_t noise[kBatch], outs[2][kBatch];
        for (std::int16_t &v : noise) v = g_noise[c].step(k.attr >> 8 & 0x3Fu);
        std::int32_t wet_in[kBatch][2] = {};
        for (int i = 0; i < 24; ++i) {
            Voice &v = k.voices[i];
            const bool modulates = modulated >> i & 2u;
            if (modulates) std::fill(outs[i & 1], outs[i & 1] + kBatch, std::int16_t{0});
            if (!v.key_on && v.phase == kOff) continue;
            if (count) {
                ++active;
                ++phases[v.phase];
            }
            const std::uint32_t bit = 1u << i;
            const bool dl = !masks_active || (vmixl & bit) != 0;
            const bool dr = !masks_active || (vmixr & bit) != 0;
            const bool wl = reverb_on && (vmixel & bit) != 0;
            const bool wr = reverb_on && (vmixer & bit) != 0;
            std::int16_t *const ring = i == 1 ? rings[c][2] : i == 3 ? rings[c][3] : nullptr;
            render_voice(v, sum[c], wet_in, dl, dr, wl, wr, modulated & bit ? outs[(i & 1) ^ 1] : nullptr, noisy & bit ? noise : nullptr,
                         modulates ? outs[i & 1] : ring);
            if (modulates && ring) std::copy(outs[i & 1], outs[i & 1] + kBatch, ring);
        }
        std::int32_t input[kBatch][2] = {}, ext[kBatch][2] = {};
        std::int16_t unused[2];
        const std::int32_t avol[2] = {static_cast<std::int16_t>(k.avol[0]), static_cast<std::int16_t>(k.avol[1])};
        for (unsigned n = 0; n < kBatch; ++n) {
            // The voices together have 16 bits, before any volume of the core
            for (int s = 0; s < 2; ++s) {
                sum[c][n][s] = rings[c][4 + s][n] = clamp16(sum[c][n][s]);
                wet_in[n][s] = clamp16(wet_in[n][s]);
            }
            render_input(c, input[n][0], input[n][1], c ? unused[0] : rings[0][0][n], c ? unused[1] : rings[0][1][n]);
            // The mute settings are for listening to one source: a muted one is silent in the reverb too
            for (int s = 0; s < 2; ++s) {
                if (mute_music) input[n][s] = 0;
                if (mute_voices) sum[c][n][s] = wet_in[n][s] = 0;
                if (c) ext[n][s] = rings[1][s][n] * avol[s] >> 15;
                if (!(mmix & (s ? kVoiceDryR : kVoiceDryL))) sum[c][n][s] = 0;
                if (!(mmix & (s ? kVoiceWetR : kVoiceWetL))) wet_in[n][s] = 0;
                if (mmix & (s ? kInWetR : kInWetL)) wet_in[n][s] += input[n][s];
                if (mmix & (s ? kExtWetR : kExtWetL)) wet_in[n][s] += ext[n][s];
            }
        }
        if (reverb_on) {
            for (unsigned n = 0; n < kBatch; ++n) {
                g_reverb[c].step(k, wet_in[n]);
                for (int s = 0; s < 2; ++s) {
                    const std::int32_t wet = wet_in[n][s] * static_cast<std::int16_t>(k.evol[s]) >> 15;
                    rings[c][6 + s][n] = clamp16(wet);
                    if (!mute_reverb) sum[c][n][s] += wet;
                }
            }
        }
        for (unsigned n = 0; n < kBatch; ++n)
            for (int s = 0; s < 2; ++s) {
                const std::int32_t scale = master(k.mvol[s]), music = mmix & (s ? kInDryR : kInDryL) ? input[n][s] : 0;
                if (levels) {
                    const double v = static_cast<double>(sum[c][n][s]) * scale / 32768.0, m = static_cast<double>(music) * scale / 32768.0;
                    voice_energy += v * v;
                    music_energy += m * m;
                }
                std::int32_t &mix = sum[c][n][s];
                mix += music;
                if (mmix & (s ? kExtDryR : kExtDryL)) mix += ext[n][s];
                mix = static_cast<std::int32_t>(static_cast<std::int64_t>(mix) * scale >> 15);
                if (!c) rings[1][s][n] = clamp16(mix);
            }
    }
    if (levels && (level_samples += kBatch) >= 48000u * 2u) {
        std::fprintf(stderr, "[spu2] levels: voices %.0f, music %.0f, mvol core0 %04X/%04X core1 %04X/%04X, avol %04X/%04X, mmix %03X %03X\n", std::sqrt(voice_energy / static_cast<double>(level_samples * 2)),
                     std::sqrt(music_energy / static_cast<double>(level_samples * 2)), g_cores[0].mvol[0], g_cores[0].mvol[1], g_cores[1].mvol[0], g_cores[1].mvol[1],
                     g_cores[1].avol[0], g_cores[1].avol[1], g_cores[0].regs[0x198 >> 1], g_cores[1].regs[0x198 >> 1]);
        voice_energy = music_energy = 0;
        level_samples = 0;
    }
    // Core 1 mixes core 0 in, so what it puts out is all there is to hear
    for (unsigned n = 0; n < kBatch; ++n)
        for (int s = 0; s < 2; ++s) out[n * 2 + s] = clamp16(g_dc.step(s, clamp16(sum[1][n][s])));
    write_rings(0, rings[0]);
    write_rings(1, rings[1]);
    if (count && ++ticks % 15000 == 0)
        std::fprintf(stderr, "[spu2] %.1f voices per batch (attack %.1f decay %.1f sustain %.1f release %.1f)\n", static_cast<double>(active) / ticks,
                     static_cast<double>(phases[1]) / ticks, static_cast<double>(phases[2]) / ticks, static_cast<double>(phases[3]) / ticks, static_cast<double>(phases[4]) / ticks);
    if (g_record) g_audio.insert(g_audio.end(), out, out + kBatch * 2);
    if (g_sink) g_sink(out, kBatch);
    feed_input(0);
    feed_input(1);
    g_next_tick += kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

void keep_ticking() {
    if (g_tick_pending) return;
    g_tick_pending = true;
    g_next_tick = kernel::now() + kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

std::uint32_t set_hi(std::uint32_t address, std::uint32_t v) { return ((v & 0xFu) << 16) | (address & 0xFFFFu); }
std::uint32_t set_lo(std::uint32_t address, std::uint32_t v) { return (address & 0xF0000u) | (v & 0xFFFFu); }

std::uint32_t read_voice(Core &k, std::uint32_t off) {
    if (off < 0x180u) {
        const Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0: return v.voll;
        case 0x2: return v.volr;
        case 0x4: return v.pitch;
        case 0x6: return v.adsr1;
        case 0x8: return v.adsr2;
        case 0xA: return static_cast<std::uint32_t>(v.env.level);
        case 0xC: return static_cast<std::uint32_t>(v.vol[0].level);
        default: return static_cast<std::uint32_t>(v.vol[1].level);
        }
    }
    const Voice &v = k.voices[(off - 0x1C0u) / 12];
    const std::uint32_t nax = (v.block[0] + 1 + (v.position >> 14)) & kRamMask;
    switch ((off - 0x1C0u) % 12) {
    case 0: return v.ssa >> 16;
    case 2: return v.ssa & 0xFFFFu;
    case 4: return v.lsax >> 16;
    case 6: return v.lsax & 0xFFFFu;
    case 8: return nax >> 16;
    default: return nax & 0xFFFFu;
    }
}

void write_voice(Core &k, std::uint32_t off, std::uint32_t value) {
    if (off < 0x180u) {
        Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0:
            v.voll = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[0].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x2:
            v.volr = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[1].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x4: v.pitch = static_cast<std::uint16_t>(value); break;
        case 0x6: v.adsr1 = static_cast<std::uint16_t>(value); break;
        case 0x8: v.adsr2 = static_cast<std::uint16_t>(value); break;
        case 0xA: v.env.level = static_cast<std::int16_t>(value); break;
        default: break;
        }
        return;
    }
    Voice &v = k.voices[(off - 0x1C0u) / 12];
    switch ((off - 0x1C0u) % 12) {
    case 0: v.ssa = set_hi(v.ssa, value); break;
    case 2: v.ssa = set_lo(v.ssa, value); break;
    case 4: v.lsax = set_hi(v.lsax, value); v.lsax_written = true; break;
    case 6: v.lsax = set_lo(v.lsax, value); v.lsax_written = true; break;
    case 8: v.next = set_hi(v.next, value); break;
    default: v.next = set_lo(v.next, value); break;
    }
}

void key(Core &k, std::uint32_t mask, bool on) {
    for (int i = 0; i < 24; ++i) {
        if (!(mask & (1u << i))) continue;
        Voice &v = k.voices[i];
        if (on) v.key_on = true;
        else if (v.key_on) v.key_on = false;
        else if (v.phase != kOff) v.phase = kRelease;
    }
}

std::uint32_t read_core(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) return read_voice(k, off);
    switch (off) {
    case 0x19A: return k.attr;
    case 0x19C: return k.irqa >> 16;
    case 0x19E: return k.irqa & 0xFFFFu;
    case 0x1A8: return k.tsa >> 16;
    case 0x1AA: return k.tsa & 0xFFFFu;
    case 0x1B0: return k.admas;
    case 0x340:
    case 0x342: {
        std::uint32_t endx = 0;
        for (int i = 0; i < 24; ++i)
            if (k.voices[i].end) endx |= 1u << i;
        return off == 0x340 ? endx & 0xFFFFu : endx >> 16;
    }
    case 0x344:
        if (g_statx_settling[core]) {
            --g_statx_settling[core];
            return 0;
        }
        return 0x80u;
    default: return k.regs[off >> 1];
    }
}

void write_core(int core, std::uint32_t off, std::uint32_t value) {
    Core &k = g_cores[core];
    static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
    if (trace && off >= 0x180u && !(off >= 0x1C0u && off < 0x2E0u) && off != 0x1AC)
        std::fprintf(stderr, "[spu2] core %d reg 0x%03X = 0x%04X\n", core, off, value);
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) {
        write_voice(k, off, value);
        return;
    }
    k.regs[off >> 1] = static_cast<std::uint16_t>(value);
    switch (off) {
    case 0x19A:
        if ((value & 0x8000u) && !(k.attr & 0x8000u)) g_statx_settling[core] = 16;
        k.attr = static_cast<std::uint16_t>(value);
        if (!(value & 0x40u)) k.irq = false;
        break;
    case 0x19C: k.irqa = set_hi(k.irqa, value); break;
    case 0x19E: k.irqa = set_lo(k.irqa, value); break;
    case 0x1A0: key(k, value, true); break;
    case 0x1A2: key(k, value << 16, true); break;
    case 0x1A4: key(k, value, false); break;
    case 0x1A6: key(k, value << 16, false); break;
    case 0x1A8: k.tsa = set_hi(k.tsa, value); break;
    case 0x1AA: k.tsa = set_lo(k.tsa, value); break;
    case 0x1AC:
        check_irq(k.tsa, 1);
        g_ram[k.tsa] = static_cast<std::uint16_t>(value);
        k.tsa = (k.tsa + 1) & kRamMask;
        break;
    case 0x1B0:
        k.admas = static_cast<std::uint16_t>(value);
        if (!value) k.input_count = k.input_read = 0;
        break;
    case 0x340:
        for (int i = 0; i < 16; ++i) k.voices[i].end = false;
        break;
    case 0x342:
        for (int i = 16; i < 24; ++i) k.voices[i].end = false;
        break;
    default: break;
    }
}

std::uint16_t *master_reg(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    switch (off) {
    case 0x0: return &k.mvol[0];
    case 0x2: return &k.mvol[1];
    case 0x4: return &k.evol[0];
    case 0x6: return &k.evol[1];
    case 0x8: return &k.avol[0];
    case 0xA: return &k.avol[1];
    case 0xC: return &k.bvol[0];
    case 0xE: return &k.bvol[1];
    default: return off >= 0x14u ? &k.coef[(off - 0x14u) / 2] : nullptr;
    }
}

std::uint32_t read_global(std::uint32_t off) {
    switch (off) {
    case 0x7C0: return g_spdif_out;
    case 0x7C2: return (g_cores[0].irq ? 4u : 0u) | (g_cores[1].irq ? 8u : 0u);
    case 0x7C6: return g_spdif_mode;
    case 0x7C8: return g_spdif_media;
    default: return 0;
    }
}

void write_global(std::uint32_t off, std::uint32_t value) {
    switch (off) {
    case 0x7C0: g_spdif_out = static_cast<std::uint16_t>(value); break;
    case 0x7C6: g_spdif_mode = static_cast<std::uint16_t>(value); break;
    case 0x7C8: g_spdif_media = static_cast<std::uint16_t>(value); break;
    default: break;
    }
}

}

void reset() {
    kernel::register_job(kernel::kJobSpuTick, [](const kernel::Job &) { tick(); });
    std::fill(g_ram.begin(), g_ram.end(), 0);
    for (Core &k : g_cores) k = Core{};
    std::memset(g_block_end, 0, sizeof g_block_end);
    std::memset(g_prev, 0, sizeof g_prev);
    for (Reverb &r : g_reverb) r = Reverb{};
    for (Noise &n : g_noise) n = Noise{};
    g_spdif_out = g_spdif_mode = g_spdif_media = 0;
    g_audio.clear();
    g_record = std::getenv("PS2_DUMP_AUDIO") != nullptr;
    g_next_tick = 0;
    g_tick_pending = false;
}

std::uint16_t *ram() { return g_ram.data(); }

std::uint32_t read(std::uint32_t a, unsigned size) {
    keep_ticking();
    const std::uint32_t off = a & 0x7FEu;
    std::uint32_t value = 0;
    if (off < 0x760u) value = read_core((off & 0x400u) ? 1 : 0, off & 0x3FEu);
    else if (off < 0x7B0u) {
        if (const std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) value = *reg;
    } else value = read_global(off);
    if (size == 4) value |= read(a + 2, 2) << 16;
    return value;
}

void write(std::uint32_t a, std::uint32_t v, unsigned size) {
    keep_ticking();
    if (size == 4) {
        write(a, v & 0xFFFFu, 2);
        write(a + 2, v >> 16, 2);
        return;
    }
    const std::uint32_t off = a & 0x7FEu;
    v &= 0xFFFFu;
    if (off < 0x760u) write_core((off & 0x400u) ? 1 : 0, off & 0x3FEu, v);
    else if (off < 0x7B0u) {
        static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
        if (trace) std::fprintf(stderr, "[spu2] core %d master 0x%02X = 0x%04X\n", (off - 0x760u) / 0x28, (off - 0x760u) % 0x28, v);
        if (std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) *reg = static_cast<std::uint16_t>(v);
    } else write_global(off, v);
}

void dma(int core, std::uint32_t madr, std::uint32_t words, bool to_spu, int channel) {
    keep_ticking();
    Core &k = g_cores[core];
    if (to_spu && (k.admas & (1u << core))) {
        k.transfers.push_back(Transfer{madr, words * 4, channel});
        feed_input(core);
        return;
    }
    const std::uint32_t halfwords = words * 2;
    if (to_spu) check_irq(k.tsa, halfwords);
    for (std::uint32_t i = 0; i < halfwords; ++i) {
        std::uint16_t *spu = &g_ram[(k.tsa + i) & kRamMask];
        std::uint8_t *iop = ram_ptr(madr + i * 2);
        if (to_spu) std::memcpy(spu, iop, 2);
        else std::memcpy(iop, spu, 2);
    }
    k.tsa = (k.tsa + halfwords) & kRamMask;
    if (channel >= 0) kernel::schedule(kernel::now() + 64 + words / 4, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
}

void stop_dma(int core) { g_cores[core].transfers.clear(); }

void set_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { g_sink = std::move(sink); }

void dump_voices() {
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 24; ++i) {
            const Voice &v = g_cores[c].voices[i];
            if (v.phase == kOff && !v.end) continue;
            const std::uint16_t header = g_ram[v.block[0] & kRamMask];
            std::fprintf(stderr, "[spu2] core %d voice %d phase %d ssa 0x%05X lsax 0x%05X block 0x%05X flags %X next 0x%05X pitch 0x%04X env %d end %d\n", c, i,
                         static_cast<int>(v.phase), v.ssa, v.lsax, v.block[0], header >> 8, v.next, v.pitch, v.env.level, v.end ? 1 : 0);
        }
}

void dump_audio(const char *path) {
    std::FILE *f = std::fopen(path, "wb");
    if (!f) return;
    const std::uint32_t bytes = static_cast<std::uint32_t>(g_audio.size() * 2);
    const std::uint32_t header[] = {0x46464952u, 36 + bytes, 0x45564157u, 0x20746D66u, 16,         0x00020001u,
                                    48000,       48000 * 4,  0x00100004u, 0x61746164u, bytes};
    std::fwrite(header, 4, sizeof header / 4, f);
    std::fwrite(g_audio.data(), 2, g_audio.size(), f);
    std::fclose(f);
}

}

namespace ps2::iop::spu2 {

void state(ps2::state::Stream &s) {
    s.tag("spu2");
    s.vec(g_ram);
    for (Core &k : g_cores) {
        s.pod(k.voices);
        if (s.loading()) {
            for (const Voice &v : k.voices)
                for (int i = 0; i < 2; ++i) block_end(v)[i] = (g_ram[v.block[i] & kRamMask] >> 8) & 1u;
            std::memset(g_prev, 0, sizeof g_prev);
            for (Reverb &r : g_reverb) r = Reverb{};
            for (Noise &n : g_noise) n = Noise{};
            g_dc.clear();
        }
        s.pod(k.attr);
        s.pod(k.admas);
        s.pod(k.irqa);
        s.pod(k.tsa);
        s.pod(k.mvol);
        s.pod(k.bvol);
        s.pod(k.avol);
        s.pod(k.evol);
        s.pod(k.irq);
        s.pod(k.input);
        s.pod(k.input_read);
        s.pod(k.input_count);
        s.deque(k.transfers, [&s](Transfer &t) {
            s.pod(t.madr);
            s.pod(t.bytes);
            s.pod(t.channel);
        });
        s.pod(k.regs);
        Reverb &r = g_reverb[&k - g_cores];
        if (s.version() >= 8) {
            s.pod(k.coef);
            s.pod(r.area);
            s.pod(r.position);
        } else if (k.regs[0x2E6 >> 1] || k.regs[0x2E4 >> 1]) {
            // States before did not hold the coefficients: take those of the Room effect
            constexpr std::uint16_t kRoom[10] = {0x6D80, 0x54B8, 0xBED0, 0, 0, 0xBA80, 0x5800, 0x5300, 0x8000, 0x8000};
            std::copy(kRoom, kRoom + 10, k.coef);
        }
    }
    s.pod(g_spdif_out);
    s.pod(g_spdif_mode);
    s.pod(g_spdif_media);
    s.pod(g_next_tick);
    s.pod(g_tick_pending);
}

}
