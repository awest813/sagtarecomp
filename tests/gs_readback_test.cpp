// Pictures the game reads back from the GS, and the GS's part of a saved state,
// through the queue the drawing thread works off. With PS2_NO_SUSPEND=1 that
// thread may never wait for the GPU, as in a browser without JSPI, and must
// come back to a command whose data has not arrived.
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

namespace gs = ps2::gs;
constexpr std::uint32_t kSide = 64, kQwords = kSide * kSide / 4;
std::atomic<int> failures{0};

void check(bool ok, const char *message) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

struct Memory : ps2::state::Stream {
    using Stream::Stream;
    std::vector<std::uint8_t> data;
    std::size_t at = 0;
    void bytes(void *p, std::size_t n) override {
        if (saving()) {
            data.insert(data.end(), static_cast<std::uint8_t *>(p), static_cast<std::uint8_t *>(p) + n);
            return;
        }
        if (at + n > data.size()) throw std::runtime_error("short state");
        std::memcpy(p, data.data() + at, n);
        at += n;
    }
};

struct Packet {
    std::vector<std::uint64_t> words;
    void tag(std::uint64_t loops, std::uint64_t format, std::uint64_t regs, std::uint64_t which, bool last) {
        words.push_back(loops | (last ? 1ull << 15 : 0) | format << 58 | regs << 60);
        words.push_back(which);
    }
    void transfer(std::uint64_t buf, std::uint64_t direction, bool last) {
        tag(4, 0, 1, 0xE, last);
        for (const auto &[value, reg] : {std::pair<std::uint64_t, std::uint64_t>{buf, 0x50}, {0, 0x51}, {kSide | static_cast<std::uint64_t>(kSide) << 32, 0x52}, {direction, 0x53}}) {
            words.push_back(value);
            words.push_back(reg);
        }
    }
    void send() { ps2::gif::transfer(3, reinterpret_cast<const std::uint8_t *>(words.data()), static_cast<std::uint32_t>(words.size() / 2)); }
};

std::vector<std::uint32_t> pattern(std::uint32_t seed) {
    std::vector<std::uint32_t> p(kSide * kSide);
    for (std::uint32_t &v : p) v = seed = seed * 1664525u + 1013904223u;
    return p;
}

void upload(std::uint64_t page, const std::vector<std::uint32_t> &image) {
    Packet p;
    p.transfer((page * 32) << 32 | 1ull << 48, 0, false);
    p.tag(kQwords, 2, 0, 0, true);
    const std::size_t at = p.words.size();
    p.words.resize(at + kQwords * 2);
    std::memcpy(p.words.data() + at, image.data(), image.size() * 4);
    p.send();
}

std::vector<std::uint32_t> read(std::uint64_t page, std::uint32_t parts) {
    Packet p;
    p.transfer(page * 32 | 1ull << 16, 1, true);
    p.send();
    std::vector<std::uint32_t> image(kSide * kSide);
    for (std::uint32_t i = 0; i < parts; ++i)
        gs::read_image(reinterpret_cast<std::uint8_t *>(image.data() + image.size() / parts * i), kQwords / parts);
    return image;
}

void game() {
    gs::queue::role() = gs::queue::Role::Emulation;
    for (std::uint32_t i = 0; i < 24; ++i) upload(16 + i * 2, pattern(i));
    bool same = true;
    for (std::uint32_t i = 0; i < 8; ++i) same = same && read(16 + i * 2, 1) == pattern(i);
    check(same, "pictures read back whole are the ones sent");
    same = true;
    for (std::uint32_t i = 8; i < 16; ++i) same = same && read(16 + i * 2, 4) == pattern(i);
    check(same, "pictures read back in parts are the ones sent");

    Memory saved(true);
    gs::state(saved);
    check(saved.data.size() > gs::kMemorySize, "a state holds the GS memory");
    for (std::uint32_t i = 16; i < 24; ++i) upload(16 + i * 2, pattern(100 + i));
    Memory again(false);
    again.data = saved.data;
    gs::state(again);
    check(again.at == again.data.size(), "a state is read to its end");
    same = true;
    for (std::uint32_t i = 16; i < 24; ++i) same = same && read(16 + i * 2, 1) == pattern(i);
    check(same, "a loaded state brings the pictures back");
    Memory second(true);
    gs::state(second);
    check(second.data.size() == saved.data.size(), "a second save is as long as the first");
}

}

int main() {
    ps2::init_graphics();
    ps2::gif::reset();
    ps2::start_render_thread();
    std::atomic<bool> done{false};
    std::thread emulation([&] {
        game();
        done.store(true);
        ps2::wake_render_thread();
    });
    int waited = 0;
    const auto start = std::chrono::steady_clock::now();
    while (!done.load()) {
        const ps2::Rendered r = ps2::render_pending(false, nullptr, nullptr, 8.0);
        if (r == ps2::Rendered::waiting) ++waited;
        if (r == ps2::Rendered::idle) ps2::wait_render_work(4);
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(60)) {
            std::fprintf(stderr, "FAIL: the drawing thread never got its data\n");
            std::_Exit(1);
        }
    }
    emulation.join();
    std::printf("%s, came back %d times\n", ps2::can_suspend() ? "waiting allowed" : "waiting not allowed", waited);
    if (!failures) std::printf("GS read-back tests passed\n");
    std::fflush(nullptr);
    std::_Exit(failures ? 1 : 0);
}
