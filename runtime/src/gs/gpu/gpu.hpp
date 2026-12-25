#pragma once

#include "../gs.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ps2::gs::gpu {

enum class Mode { off, mirror, primary };

struct DisplaySource {
    std::uint32_t fbp, fbw, psm, dbx, dby, width, height;
    bool halved;
    std::uint32_t w1 = 0, h1 = 0;
    std::uint32_t fbp2 = 0, fbw2 = 0, psm2 = 0, dbx2 = 0, dby2 = 0, w2 = 0, h2 = 0;
    std::uint32_t merge = 0; // bit 0: enabled, bit 1: mmod, bit 2: slbg, bits 8..15: alp
    std::uint32_t bgcolor = 0;
};

struct SurfaceTarget {
    enum Kind { X11, Wayland, Canvas, Metal, Win32 } kind;
    void *display;
    std::uint64_t window;
    void *surface;
    const char *selector;
    std::uint32_t width, height;
};

Mode mode();
enum class Init { waiting, ready, failed };
Init init_step(Mode m); // call pump(), or return to the browser, while it is waiting
void know_batches(const std::string &lines); // before init_step: the batches the game will draw, to have their pipelines early
void pump();
void draw(const State &s, const Vertex *v, int count);
void image_begin(const State &s);
void image_data(const std::uint8_t *data, std::size_t bytes);
void local_copy(const State &s);
void load_clut(std::uint64_t tex0, std::uint64_t texclut);
void flush();
void texflush();
void wait_idle();
void download(std::uint8_t *memory, std::uint32_t offset = 0, std::uint32_t bytes = kMemorySize);
bool download_async(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes, std::uint32_t serial);
bool finish_download(std::uint32_t serial);
// The two below never wait: they say whether the GPU's answer is there, and state_arrived asks for it the first time.
bool download_arrived(std::uint32_t serial);
bool state_arrived();
void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut);
// Whether any of the data read since the last call never arrived
bool read_failed();
void write_state(const std::vector<std::uint32_t> &vram, std::uint32_t scale, const std::vector<std::uint32_t> &clut);
bool display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_surface(const SurfaceTarget &target);
void resize_surface(std::uint32_t width, std::uint32_t height);
bool has_surface();
bool present(const DisplaySource &src);
double busy_ms();
void stats();

}
