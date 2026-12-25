// The renderer has pipelines with the settings of a batch built in. This draws
// batches with random settings twice, once with such a pipeline for every kind
// (PS2_GPU_SPECIAL=1) and once with none (0), and compares the GS memory.
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {

namespace gs = ps2::gs;

struct Memory : ps2::state::Stream {
    using Stream::Stream;
    std::vector<std::uint8_t> data;
    void bytes(void *p, std::size_t n) override { data.insert(data.end(), static_cast<std::uint8_t *>(p), static_cast<std::uint8_t *>(p) + n); }
};

std::mt19937 g_random(1234);

std::uint64_t pick(std::uint32_t below) { return g_random() % below; }

template <std::size_t N> std::uint64_t one_of(const std::uint32_t (&list)[N]) { return list[g_random() % N]; }

std::uint64_t bits(float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}

struct Registers {
    std::vector<std::uint64_t> words;
    void write(std::uint64_t reg, std::uint64_t value) {
        words.push_back(value);
        words.push_back(reg);
    }
    void send() {
        const std::uint64_t loops = words.size() / 2;
        words.insert(words.begin(), {loops | 1ull << 15 | 1ull << 60, 0xE});
        ps2::gif::transfer(3, reinterpret_cast<const std::uint8_t *>(words.data()), static_cast<std::uint32_t>(words.size() / 2));
        words.clear();
    }
};

void fill_memory() {
    Registers r;
    r.write(0x50, 16ull << 48);
    r.write(0x51, 0);
    r.write(0x52, 1024 | 1024ull << 32);
    r.write(0x53, 0);
    r.send();
    std::vector<std::uint64_t> image(2 + 16384 * 2);
    for (int part = 0; part < 16; ++part) {
        image[0] = 16384 | 1ull << 15 | 2ull << 58;
        image[1] = 0;
        for (std::size_t i = 2; i < image.size(); ++i) image[i] = static_cast<std::uint64_t>(g_random()) << 32 | g_random();
        ps2::gif::transfer(3, reinterpret_cast<const std::uint8_t *>(image.data()), static_cast<std::uint32_t>(image.size() / 2));
    }
}

void draw_batch() {
    static const std::uint32_t frames[] = {0x00, 0x00, 0x01, 0x02, 0x0A, 0x0A}, depths[] = {0, 1, 1, 2, 10};
    static const std::uint32_t textures[] = {0x00, 0x01, 0x02, 0x0A, 0x13, 0x13, 0x14, 0x14, 0x1B, 0x24, 0x2C}, colours[] = {0x00, 0x02, 0x0A};
    Registers r;
    const std::uint64_t page = pick(4) * 40;
    r.write(0x4C, page | 4ull << 16 | one_of(frames) << 24 | (pick(4) ? 0 : static_cast<std::uint64_t>(g_random()) << 32));
    // Never the frame's own memory: which pixel then comes first is up to the graphics chip
    r.write(0x4E, (160 + pick(4) * 40) | one_of(depths) << 24 | pick(2) << 32);
    r.write(0x18, 0);
    r.write(0x40, 0 | 255ull << 16 | 0ull << 32 | 255ull << 48);
    r.write(0x3B, pick(256) | pick(2) << 15 | pick(256) << 32);
    r.write(0x3D, g_random() & 0xFFFFFF);
    r.write(0x44, static_cast<std::uint64_t>(g_random() & 0x77777777) << 32 | (g_random() & 0x77777777));
    r.write(0x45, pick(2));
    r.write(0x46, pick(2));
    r.write(0x49, pick(4) == 0);
    r.write(0x22, pick(8) ? 0 : 2 + pick(2));
    r.write(0x4A, pick(4) == 0);
    const std::uint32_t changes = pick(3) ? 1 : 3;
    for (std::uint32_t change = 0; change < changes; ++change) {
        r.write(0x06, (pick(4) ? 320 * 32 + pick(1024) : page * 32) | 4ull << 14 | one_of(textures) << 20 | (4 + pick(5)) << 26 | (4 + pick(5)) << 30 | pick(2) << 34 | pick(4) << 35 |
                          (500 * 32 + pick(8) * 4) << 37 | one_of(colours) << 51 | 1ull << 61);
        r.write(0x14, pick(2) << 5);
        r.write(0x08, pick(4) | pick(4) << 2 | pick(64) << 4 | (64 + pick(64)) << 14 | pick(64) << 24 | (64 + pick(64)) << 34);
        r.write(0x42, pick(3) | pick(3) << 2 | pick(3) << 4 | pick(3) << 6 | pick(256) << 32);
        r.write(0x47, pick(2) | pick(8) << 1 | pick(256) << 4 | pick(4) << 12 | (pick(4) == 0 ? 1ull << 14 : 0) | pick(2) << 15 | 1ull << 16 | (1 + pick(3)) << 17);
        static const std::uint32_t kinds[] = {0, 1, 3, 3, 3, 6, 6};
        const std::uint64_t kind = one_of(kinds);
        r.write(0x00, kind | (g_random() & 0x1F8));
        const std::uint32_t vertices = (pick(4) ? 1 + pick(12) : 80) * (kind == 0 ? 1 : kind == 3 ? 3 : 2);
        std::uint64_t x = 0, y = 0;
        for (std::uint32_t i = 0; i < vertices; ++i) {
            if (i % (kind == 3 ? 3 : 2) == 0) x = pick(200), y = pick(200);
            r.write(0x01, static_cast<std::uint64_t>(g_random()) | bits(0.5f + static_cast<float>(pick(1000)) / 500.0f) << 32);
            r.write(0x02, bits(static_cast<float>(pick(3000)) / 1000.0f) | bits(static_cast<float>(pick(3000)) / 1000.0f) << 32);
            r.write(0x03, pick(4096) | pick(4096) << 16);
            r.write(0x04, x * 16 + pick(1024) | (y * 16 + pick(1024)) << 16 | static_cast<std::uint64_t>(g_random()) << 32);
        }
    }
    r.send();
}

int draw(const char *out) {
    ps2::init_graphics();
    ps2::gif::reset();
    fill_memory();
    for (int i = 0; i < 200; ++i) draw_batch();
    Memory state(true);
    gs::state(state);
    std::FILE *f = std::fopen(out, "wb");
    const bool written = f && std::fwrite(state.data.data(), 1, state.data.size(), f) == state.data.size();
    if (f) std::fclose(f);
    std::fflush(nullptr);
    std::_Exit(written ? 0 : 1);
}

std::vector<char> drawn(const std::string &self, const char *setting) {
#ifdef _WIN32
    _putenv_s("PS2_GPU_SPECIAL", setting);
#else
    setenv("PS2_GPU_SPECIAL", setting, 1);
#endif
    const std::string file = self + "." + setting + ".bin";
    std::string command = "\"" + self + "\" \"" + file + "\"";
#ifdef _WIN32
    command = "\"" + command + "\"";
#endif
    std::vector<char> data;
    if (std::system(command.c_str()) == 0)
        if (std::FILE *f = std::fopen(file.c_str(), "rb")) {
            char part[65536];
            for (std::size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) data.insert(data.end(), part, part + n);
            std::fclose(f);
        }
    std::remove(file.c_str());
    return data;
}

}

int main(int argc, char **argv) {
    if (argc > 1) return draw(argv[1]);
    const std::vector<char> plain = drawn(argv[0], "0"), special = drawn(argv[0], "1");
    if (plain.size() < gs::kMemorySize || plain.size() != special.size()) {
        std::fprintf(stderr, "FAIL: nothing was drawn\n");
        return 1;
    }
    std::size_t different = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) different += plain[i] != special[i];
    if (different) {
        std::fprintf(stderr, "FAIL: %zu bytes differ\n", different);
        return 1;
    }
    std::printf("GS batch tests passed\n");
    return 0;
}
