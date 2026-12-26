#include "ps2/disc.hpp"
#include "ps2/generated.hpp"
#include "ps2/state.hpp"
#include "ps2/state_request.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#include <emscripten.h>
#include <emscripten/threading.h>
#include <malloc.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

void register_generated_code();
void register_generated_vu();

EM_JS_DEPS(ps2web, "$stringToNewUTF8,$UTF8ToString,$PThread");

EM_JS(void, ps2web_fetch, (const char *url, double offset, int size, void *out, std::atomic<std::uint32_t> *state), {
    const finish = (value) => {
        Atomics.store(HEAP32, state >> 2, value);
        Atomics.notify(HEAP32, state >> 2);
    };
    if (Module.discFile) {
        Module.discFile.slice(offset, offset + size).arrayBuffer()
            .then((buffer) => {
                const bytes = new Uint8Array(buffer);
                HEAPU8.set(bytes.subarray(0, Math.min(bytes.length, size)), out);
                finish(3);
            })
            .catch((e) => {
                console.warn('local disc read failed', e);
                if (Module.onDiscReadError) Module.onDiscReadError(e, true);
                finish(4);
            });
        return;
    }
    const target = UTF8ToString(url);
    fetch(target, {headers: {Range: 'bytes=' + offset + '-' + (offset + size - 1)}})
        .then((response) => {
            if (response.status !== 206 && response.status !== 200) throw new Error('status ' + response.status);
            return response.arrayBuffer().then((buffer) => {
                let bytes = new Uint8Array(buffer);
                if (response.status === 200) bytes = bytes.subarray(offset, offset + size);
                HEAPU8.set(bytes.subarray(0, Math.min(bytes.length, size)), out);
                finish(3);
            });
        })
        .catch((e) => {
            console.warn('disc read failed', e);
            if (Module.onDiscReadError) Module.onDiscReadError(e, false);
            finish(4);
        });
});

// Workers read the disc straight into the game's memory. Through the page's own
// thread every chunk would wait for whatever is being drawn. Where workers
// cannot start, service_disc() still reads from the page.
EM_JS(void, ps2web_start_disc, (const char *url, void *slots, int count, int stride, int chunk, void *work), {
    if (Module.noDiscWorker) return;
    const serve = () => {
        onmessage = (event) => {
            const {buffer, file, url, slots, count, stride, chunk, work} = event.data;
            const words = new Int32Array(buffer), bytes = new Uint8Array(buffer);
            const reader = file ? new FileReaderSync() : null;
            const read = (offset, size) => {
                if (reader) return new Uint8Array(reader.readAsArrayBuffer(file.slice(offset, offset + size)));
                const request = new XMLHttpRequest();
                request.open('GET', url, false);
                request.responseType = 'arraybuffer';
                request.setRequestHeader('Range', 'bytes=' + offset + '-' + (offset + size - 1));
                request.send();
                if (request.status !== 206 && request.status !== 200) throw new Error('status ' + request.status);
                const all = new Uint8Array(request.response);
                return request.status === 200 ? all.subarray(offset, offset + size) : all;
            };
            Atomics.add(words, work + 1, 1);
            for (;;) {
                const seen = Atomics.load(words, work);
                let slot = -1;
                let first = 0;
                for (let i = 0; i < count; ++i) {
                    const at = slots + i * stride;
                    if (Atomics.load(words, at) !== 1) continue;
                    const order = Atomics.load(words, at + 4) >>> 0;
                    if (slot < 0 || order < first) {
                        slot = at;
                        first = order;
                    }
                }
                if (slot < 0) {
                    Atomics.wait(words, work, seen);
                    continue;
                }
                if (Atomics.compareExchange(words, slot, 1, 2) !== 1) continue;
                let state = 3;
                try {
                    const size = words[slot + 2] >>> 0;
                    const got = read((words[slot + 1] >>> 0) * chunk, size);
                    if (got.length < size) throw new Error('short read');
                    bytes.set(got.subarray(0, size), words[slot + 3] >>> 0);
                } catch (error) {
                    state = 4;
                    postMessage(String(error));
                }
                Atomics.store(words, slot, state);
                Atomics.notify(words, slot);
            }
        };
    };
    try {
        const local = !!Module.discFile;
        const source = URL.createObjectURL(new Blob(['(' + serve + ')()'], {type: 'text/javascript'}));
        const setup = {
            buffer: HEAPU8.buffer, file: Module.discFile || null, url: local ? null : new URL(UTF8ToString(url), document.baseURI).href,
            slots: slots >>> 2, count, stride: stride >>> 2, chunk, work: work >>> 2
        };
        Module.discWorkers = [];
        // A server answers several requests at once
        for (let i = 0; i < (local ? 2 : 4); ++i) {
            const worker = new Worker(source);
            worker.onmessage = (event) => {
                console.warn('disc read failed', event.data);
                if (Module.onDiscReadError) Module.onDiscReadError(new Error(event.data), local);
            };
            worker.onerror = (event) => console.warn('disc worker', event.message);
            worker.postMessage(setup);
            Module.discWorkers.push(worker);
        }
    } catch (error) {
        console.warn('no disc workers', error);
    }
});

EM_JS(int, ps2web_save_program, (const char *name, const std::uint8_t *code, int size), {
    try {
        const xhr = new XMLHttpRequest();
        xhr.open('PUT', 'vu1/' + UTF8ToString(name), false);
        xhr.send(HEAPU8.slice(code, code + size));
        return xhr.status;
    } catch (e) {
        return 0;
    }
});

EM_JS(int, ps2web_save_entry, (const char *token), {
    try {
        const xhr = new XMLHttpRequest();
        xhr.open('PUT', 'entry/' + encodeURIComponent(UTF8ToString(token)), false);
        xhr.send();
        return xhr.status;
    } catch (e) {
        return 0;
    }
});

EM_JS(double, ps2web_disc_size, (), { return Module.discFile ? Module.discFile.size : (Module.discSize || 0); });
// A save picked on the page exists only there: the emulation's thread has a Module of its own, so the page's copies it over
EM_JS(double, ps2web_state_size, (), { return Module.stateBytes ? Module.stateBytes.length : 0; });
EM_JS(void, ps2web_state_take, (std::uint8_t *out), {
    HEAPU8.set(Module.stateBytes, out);
    Module.stateBytes = null;
});
EM_JS(char *, ps2web_state_url, (), {
    return Module.stateUrl ? stringToNewUTF8(new URL(Module.stateUrl, location.href).href) : 0;
});
EM_JS(double, ps2web_url_size, (const char *url), {
    const u = UTF8ToString(url);
    try {
        const xhr = new XMLHttpRequest();
        xhr.open('HEAD', u, false);
        xhr.send();
        return xhr.status === 200 ? Number(xhr.getResponseHeader('Content-Length') || 0) : 0;
    } catch (e) {
        return 0;
    }
});
EM_JS(double, ps2web_url_read, (const char *url, std::uint8_t *out, double size), {
    const u = UTF8ToString(url);
    try {
        const xhr = new XMLHttpRequest();
        xhr.open('GET', u, false);
        xhr.responseType = 'arraybuffer';
        xhr.send();
        if (xhr.status !== 200) return 0;
        const bytes = new Uint8Array(xhr.response);
        HEAPU8.set(bytes.subarray(0, size), out);
        return bytes.length;
    } catch (e) {
        return 0;
    }
});
EM_JS(char *, ps2web_disc_url, (), { return stringToNewUTF8(Module.discFile ? ('local://' + Module.discFile.name) : new URL(Module.discUrl, location.href).href); });
EM_JS(void, ps2web_frame_done, (), {
    if (!Module.shownChannel) {
        Module.shownChannel = new MessageChannel();
        Module.shownWaiters = [];
        Module.shownExtra = 0;
        Module.shownEvery = 0;
        // How often the screen refreshes, from the shorter gaps: a busy page misses some refreshes
        const gaps = [];
        let last = 0;
        const refresh = (now) => {
            if (now > last) gaps.push(now - last);
            last = now;
            if (gaps.length === 32) {
                gaps.sort((a, b) => a - b);
                Module.shownEvery = gaps[8];
                gaps.length = 0;
            }
            requestAnimationFrame(refresh);
        };
        requestAnimationFrame(refresh);
        Module.shownChannel.port1.onmessage = () => {
            Module.shownPending = false;
            // A screen that refreshes less often than the game draws, as an iPhone's in Low Power Mode does
            // with 30 a second, takes more than one picture at a time. The game would otherwise slow down to it.
            const kFrame = 1000 / 60;
            if (Module.shownEvery > kFrame * 1.05) Module.shownExtra = Math.min(Module.shownExtra + Module.shownEvery / kFrame - 1, 3);
            else Module.shownExtra = 0;
            const waiters = Module.shownWaiters;
            Module.shownWaiters = [];
            for (const resolve of waiters) resolve();
        };
    }
    Module.shownPending = true;
    // A page that is hidden or covered gets few animation frames or none. The
    // game must not wait for those: its sound, which paces it too, would stutter.
    const kLate = 50;
    const shown = () => Module.shownChannel.port2.postMessage(0);
    if (!Module.shownAsked) {
        const asked = Module.shownAsked = performance.now();
        requestAnimationFrame(() => {
            Module.shownAsked = 0;
            Module.shownLate = performance.now() - asked > kLate;
            shown();
        });
        if (!document.hidden && !Module.shownLate)
            setTimeout(() => {
                if (Module.shownAsked !== asked) return;
                Module.shownLate = true;
                shown();
            }, kLate);
    }
    if (document.hidden || Module.shownLate) shown();
    if (Module.onFrame) Module.onFrame();
});
EM_ASYNC_JS(void, ps2web_wait_shown, (), {
    if (Module.shownPending) await new Promise((resolve) => Module.shownWaiters.push(resolve));
});
EM_JS(void, ps2web_stream_frame, (const std::uint32_t *rgba, int width, int height), {
    if (Module.onStreamFrame) Module.onStreamFrame(HEAPU8.subarray(rgba, rgba + width * height * 4), width, height);
});

EM_JS(void, ps2web_blit, (const std::uint32_t *rgba, int width, int height, int wide), {
    const canvas = Module.canvas;
    if (!Module.blitContext) Module.blitContext = canvas.getContext('2d');
    if (!Module.blitImage || Module.blitImage.width !== width || Module.blitImage.height !== height) {
        Module.blitImage = new ImageData(width, height);
        Module.blitSource = new OffscreenCanvas(width, height);
    }
    Module.blitImage.data.set(HEAPU8.subarray(rgba, rgba + width * height * 4));
    Module.blitSource.getContext('2d').putImageData(Module.blitImage, 0, 0);
    const ctx = Module.blitContext;
    const across = wide ? 16 : 4, down = wide ? 9 : 3;
    const scale = Math.min(canvas.width / across, canvas.height / down);
    const w = scale * across, h = scale * down;
    const sx = Math.max(1, Math.floor(w / width)), sy = Math.max(1, Math.floor(h / height));
    let source = Module.blitSource;
    if (sx > 1 || sy > 1) {
        if (!Module.blitSharp || Module.blitSharp.width !== width * sx || Module.blitSharp.height !== height * sy)
            Module.blitSharp = new OffscreenCanvas(width * sx, height * sy);
        const sharp = Module.blitSharp.getContext('2d');
        sharp.imageSmoothingEnabled = false;
        sharp.drawImage(Module.blitSource, 0, 0, width * sx, height * sy);
        source = Module.blitSharp;
    }
    ctx.fillStyle = '#000';
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.imageSmoothingEnabled = true;
    ctx.drawImage(source, (canvas.width - w) / 2, (canvas.height - h) / 2, w, h);
});

namespace {

constexpr std::size_t kChunk = 256u << 10;
constexpr std::uint32_t kSlots = 256;
constexpr std::uint64_t kReadAhead = 16;
constexpr std::uint32_t kAudioFrames = 1u << 14;

enum : std::uint32_t { kEmpty, kWanted, kLoading, kReady, kFailed };

// The disc workers read the first five words
struct Slot {
    std::atomic<std::uint32_t> state{kEmpty};
    std::uint32_t index = 0, size = 0;
    std::uint8_t *data = nullptr;
    std::atomic<std::uint32_t> order{0};
    std::uint64_t used = 0;
    double asked = 0.0, failed = 0.0;
};
static_assert(offsetof(Slot, index) == 4 && offsetof(Slot, size) == 8 && offsetof(Slot, data) == 12 && offsetof(Slot, order) == 16 && sizeof(Slot) % 4 == 0);
constexpr std::uint32_t kAhead = 1u << 31;

struct AudioRing {
    std::atomic<std::uint32_t> write{0}, read{0};
    std::uint32_t capacity = kAudioFrames;
    std::atomic<std::uint32_t> active{0};
    std::atomic<std::uint32_t> gaps{0};    // times the queue ran dry
    std::atomic<std::uint32_t> target{0};  // frames the game likes to keep waiting
    std::atomic<std::uint32_t> played{0};  // frames the sound device took, silent ones too
    std::atomic<std::uint32_t> silences{0}; // times a dry queue was heard as silence
    std::int16_t samples[kAudioFrames * 2];
};
static_assert(offsetof(AudioRing, samples) == 32);

AudioRing g_audio;
Slot g_slots[kSlots];
std::uint64_t g_disc_size = 0, g_use_clock = 0, g_last_chunk = ~0ull, g_run = 0;
char *g_disc_url = nullptr;
std::atomic<std::uint32_t> g_disc_work[2]; // counts requests, and the workers that answer them
std::atomic<double> g_disc_waits{0.0}, g_disc_waited{0.0}, g_disc_longest{0.0};
char *g_state_url = nullptr;
std::vector<std::uint8_t> g_state;  // picked on the page
std::atomic<bool> g_past_end{false};

Slot *find_slot(std::uint64_t index) {
    for (Slot &s : g_slots)
        if (s.state.load(std::memory_order_acquire) != kEmpty && s.index == index) return &s;
    return nullptr;
}

void request(Slot &s) {
    s.failed = 0.0;
    s.state.store(kWanted, std::memory_order_release);
    g_disc_work[0].fetch_add(1);
    if (g_disc_work[1].load()) emscripten_futex_wake(&g_disc_work[0], 1);
    else ps2::wake_render_thread();
}

// Chunks the game waits for go before those it may want later
Slot *want(std::uint64_t index, bool ahead = false) {
    if (index * kChunk >= g_disc_size) return nullptr;
    if (Slot *s = find_slot(index)) {
        if (!ahead && s->order.load() & kAhead) {
            s->order.store(static_cast<std::uint32_t>(++g_use_clock) & ~kAhead);
            if (s->state.load(std::memory_order_acquire) != kReady) s->asked = emscripten_get_now();
        }
        return s;
    }
    Slot *victim = nullptr;
    for (Slot &s : g_slots) {
        const std::uint32_t state = s.state.load(std::memory_order_acquire);
        if (state == kEmpty) {
            victim = &s;
            break;
        }
        if ((state == kReady || state == kFailed) && (!victim || s.used < victim->used)) victim = &s;
    }
    if (!victim) return nullptr;
    if (!victim->data) victim->data = new std::uint8_t[kChunk];
    victim->index = static_cast<std::uint32_t>(index);
    victim->size = static_cast<std::uint32_t>(std::min<std::uint64_t>(kChunk, g_disc_size - index * kChunk));
    victim->used = ++g_use_clock;
    victim->order.store((static_cast<std::uint32_t>(g_use_clock) & ~kAhead) | (ahead ? kAhead : 0u));
    victim->asked = ahead ? 0.0 : emscripten_get_now();
    request(*victim);
    return victim;
}

void arrived(Slot &s) {
    if (s.asked == 0.0) return;
    const double took = emscripten_get_now() - s.asked;
    s.asked = 0.0;
    g_disc_waits.store(g_disc_waits.load() + 1.0);
    g_disc_waited.store(g_disc_waited.load() + took);
    g_disc_longest.store(std::max(g_disc_longest.load(), took));
}

void advance(std::uint64_t index) {
    if (index <= g_last_chunk && g_last_chunk - index <= kReadAhead * 4) return;
    g_run = index == g_last_chunk + 1 ? g_run + 1 : 0;
    g_last_chunk = index;
}

void read_ahead(std::uint64_t index) {
    for (std::uint64_t k = 1; k <= std::min(g_run * 2, kReadAhead); ++k) want(index + k, true);
}

const Slot *chunk(std::uint64_t index) {
    Slot *s = want(index);
    advance(index);
    read_ahead(std::max(index, g_last_chunk));
    for (int attempt = 0; s && attempt < 4; ++attempt) {
        for (std::uint32_t state = s->state.load(); state != kReady && state != kFailed; state = s->state.load())
            emscripten_futex_wait(&s->state, state, INFINITY);
        if (s->state.load() == kReady) {
            s->used = ++g_use_clock;
            arrived(*s);
            return s;
        }
        usleep(100000);
        request(*s);
    }
    return nullptr;
}

bool disc_ready(std::uint64_t offset, std::size_t size) {
    if (!size) return true;
    // What lies past the end never arrives; read_disc() stops there
    if (offset >= g_disc_size) {
        g_past_end.store(true);
        return true;
    }
    const std::uint64_t last = (std::min<std::uint64_t>(offset + size, g_disc_size) - 1) / kChunk;
    bool ready = true;
    for (std::uint64_t index = offset / kChunk; index <= last; ++index) {
        Slot *s = want(index);
        const std::uint32_t state = s ? s->state.load(std::memory_order_acquire) : kEmpty;
        if (state == kReady) arrived(*s);
        if (state == kFailed) {
            const double now = emscripten_get_now();
            if (s->failed == 0.0) s->failed = now;
            else if (now - s->failed > 100.0) request(*s);
        }
        ready = ready && state == kReady;
        advance(index);
    }
    read_ahead(std::max(last, g_last_chunk));
    return ready;
}

std::size_t read_disc(std::uint64_t offset, void *out, std::size_t size) {
    std::size_t done = 0;
    auto *to = static_cast<std::uint8_t *>(out);
    while (done < size && offset + done < g_disc_size) {
        const std::uint64_t at = offset + done;
        const Slot *c = chunk(at / kChunk);
        if (!c) break;
        const std::size_t within = static_cast<std::size_t>(at % kChunk);
        const std::size_t take = std::min<std::size_t>(size - done, c->size - within);
        std::memcpy(to + done, c->data + within, take);
        done += take;
    }
    return done;
}

void service_disc() {
    if (g_disc_work[1].load()) return;
    for (Slot &s : g_slots) {
        std::uint32_t expected = kWanted;
        if (s.state.compare_exchange_strong(expected, kLoading, std::memory_order_acq_rel))
            ps2web_fetch(g_disc_url, static_cast<double>(s.index) * kChunk, static_cast<int>(s.size), s.data, &s.state);
    }
}

// The browser may stop the sound device at any time: a phone call, unplugged
// headphones. Nothing plays the queue then, so nothing may wait for it.
bool g_audio_stopped = false;

void watch_audio(double now) {
    static std::uint32_t last_played = 0;
    static double last_moved = 0.0;
    const std::uint32_t played = g_audio.played.load(std::memory_order_acquire);
    if (played != last_played || last_moved == 0.0) last_moved = now;
    last_played = played;
    g_audio_stopped = now - last_moved > 150.0;
}

// Without a real sound device the browser plays to a clock of its own, which can
// run at two thirds of the speed. The game must not turn into slow motion with it.
bool g_audio_slow = false;

double audio_queued_ms() { return static_cast<double>(g_audio.write.load() - g_audio.read.load()) / 48.0; }

void watch_clock(double now) {
    static double from = 0.0;
    static std::uint32_t at = 0;
    const std::uint32_t played = g_audio.played.load(std::memory_order_acquire);
    const double took = now - from;
    if (took < 1500.0) return;
    const double rate = static_cast<double>(played - at) / 48.0 / took;
    g_audio_slow = took < 3000.0 && rate < (g_audio_slow ? 0.93 : 0.85);
    from = now;
    at = played;
}

bool audio_plays() { return g_audio.active.load() && !g_audio_stopped; }

void push_audio(const std::int16_t *samples, std::size_t frames) {
    if (g_audio_stopped || (g_audio_slow && audio_queued_ms() > 76.0)) return;
    std::uint32_t write = g_audio.write.load(std::memory_order_relaxed);
    const std::uint32_t read = g_audio.read.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < frames && write - read < kAudioFrames; ++i, ++write) {
        const std::uint32_t at = (write & (kAudioFrames - 1)) * 2;
        g_audio.samples[at] = samples[i * 2];
        g_audio.samples[at + 1] = samples[i * 2 + 1];
    }
    g_audio.write.store(write, std::memory_order_release);
}

// How much sound to keep ready. Every gap asks for more, and calm play gives it
// back, so that only machines that need the delay have it.
double g_audio_target = 48.0;

void adapt_audio(double now) {
    static std::uint32_t seen = 0;
    static double changed = 0.0;
    const std::uint32_t gaps = g_audio.gaps.load();
    if (gaps != seen) {
        if (now - changed > 250.0) g_audio_target = std::min(g_audio_target + 16.0, 112.0);
        seen = gaps;
        changed = now;
    } else if (g_audio_target > 48.0 && now - changed > 10000.0) {
        g_audio_target -= 8.0;
        changed = now;
    }
    g_audio.target.store(static_cast<std::uint32_t>(g_audio_target * 48.0));
}

double g_next_frame = 0.0;
std::atomic<double> g_emulation_idle{0.0}, g_render_idle{0.0};

void pace() {
    ps2::post_present();
    const double base_period = ps2::g_options.pal ? 20.0 : 1000.0 / 59.94;
    const double now = emscripten_get_now();
    if (g_next_frame == 0.0 || now - g_next_frame > 150.0) g_next_frame = now;
    double period = base_period;
    watch_audio(now);
    if (audio_plays()) watch_clock(now);
    const bool follow = audio_plays() && !g_audio_slow;
    if (follow) {
        adapt_audio(now);
        const double q = audio_queued_ms();
        // Gentle audio-clock PLL around the target for steady VBlank cadence and low latency.
        period = base_period + std::clamp((q - g_audio_target) * 0.08, -1.5, 2.5);
    }
    g_next_frame += period;
    if (g_next_frame > now) usleep(static_cast<useconds_t>((g_next_frame - now) * 1000.0));
    while (follow && audio_plays() && audio_queued_ms() > g_audio_target + 28.0) {
        usleep(1000);
        watch_audio(emscripten_get_now());
    }
}

std::atomic<bool> g_device_lost{false};

void on_vblank() {
    if (g_device_lost.load(std::memory_order_relaxed)) ps2::halt("the graphics device was lost");
    const double start = emscripten_get_now();
    pace();
    g_emulation_idle.store(g_emulation_idle.load() + emscripten_get_now() - start);
}

struct Launch {
    std::vector<std::string> args;
};

// The page's handler lives on its own thread, not on the emulation's
void tell_halted(const std::string &reason) {
    static std::string text;
    text = reason;
    if (g_past_end.load()) text += " (the game read past the end of the disc image, which seems to be cut short)";
    MAIN_THREAD_ASYNC_EM_ASM({
        if (Module.onHalt) Module.onHalt(UTF8ToString($0));
    }, text.c_str());
}

void *emulate(void *data) {
    const Launch &launch = *static_cast<const Launch *>(data);
    if (g_disc_size && !ps2::disc::open("disc", g_disc_size, read_disc, disc_ready)) std::fprintf(stderr, "[web] cannot read the disc image\n");
    std::uint32_t entry = 0;
    ps2::load_patches("/game/patches.txt");
    if (!ps2::load_elf("/game/core.elf", entry)) {
        std::fprintf(stderr, "cannot load the game executable\n");
        tell_halted("cannot load the game executable");
        return nullptr;
    }
    ps2::boot(entry, launch.args);
    if (!g_state.empty() || g_state_url) {
        std::vector<std::uint8_t> data = std::move(g_state);
        bool whole = !data.empty();
        if (!whole) {
            const double size = ps2web_url_size(g_state_url);
            data.resize(static_cast<std::size_t>(size));
            whole = size > 0 && ps2web_url_read(g_state_url, data.data(), size) == size;
        }
        if (!whole || !ps2::load_state(data.data(), data.size())) {
            std::fprintf(stderr, "[web] cannot load the state %s\n", whole ? "" : g_state_url);
            tell_halted("cannot load the saved state");
            return nullptr;
        }
    }
    ps2::run();
    tell_halted(ps2::halt_reason());
    return nullptr;
}

}

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_pad(int pad, int buttons, int lx, int ly, int rx, int ry) {
    ps2::set_pad_buttons(static_cast<std::uint16_t>(buttons), pad);
    ps2::set_pad_axis(0, static_cast<std::uint8_t>(rx), pad);
    ps2::set_pad_axis(1, static_cast<std::uint8_t>(ry), pad);
    ps2::set_pad_axis(2, static_cast<std::uint8_t>(lx), pad);
    ps2::set_pad_axis(3, static_cast<std::uint8_t>(ly), pad);
}

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_warm(std::uint32_t pc, std::uint32_t times) {
    static const bool registered = (::register_generated_code(), true);
    static_cast<void>(registered);
    ps2::warm(pc, times);
}

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_pad_connected(int pad, int connected) { ps2::set_pad_connected(pad, connected != 0); }

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_pressure(int pad, int a, int b, int c, int d) {
    const int packed[4] = {a, b, c, d};
    for (int i = 0; i < 16; ++i) ps2::set_pad_pressure(i, static_cast<std::uint8_t>(static_cast<unsigned>(packed[i / 4]) >> (i % 4 * 8)), pad);
}

extern "C" EMSCRIPTEN_KEEPALIVE int ps2web_rumble(int pad) { return ps2::pad_rumble(pad); }

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_resize(int width, int height) {
    ps2::resize_window(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
}

// A state is larger than what the heap has to spare, and copying it on the page's
// thread would hold up the picture. The emulation's thread collects it in an array
// of its own and hands that over whole. False where the browser has no memory for it.
EM_JS(int, ps2web_state_begin, (), {
    try {
        Module.stateOut = new Uint8Array(Module.stateRoom || 47 << 20);
    } catch (e) {
        return 0;
    }
    Module.stateAt = 0;
    return 1;
});
EM_JS(int, ps2web_state_bytes, (const void *from, int size), {
    const need = Module.stateAt + size;
    if (need > Module.stateOut.length) {
        try {
            const more = new Uint8Array(need + (need >> 3));
            more.set(Module.stateOut.subarray(0, Module.stateAt));
            Module.stateOut = more;
            Module.stateRoom = more.length;
        } catch (e) {
            return 0;
        }
    }
    Module.stateOut.set(HEAPU8.subarray(from, from + size), Module.stateAt);
    Module.stateAt = need;
    return 1;
});
EM_JS(void, ps2web_state_end, (int whole), {
    if (whole) postMessage({ps2State: Module.stateOut.buffer, size: Module.stateAt}, [Module.stateOut.buffer]);
    Module.stateOut = null;
});
// Listens to the emulation's thread for what ps2web_state_end sends
EM_JS(void, ps2web_hear_states, (pthread_t thread), {
    PThread.pthreads[thread].addEventListener('message', (e) => {
        if (e.data && e.data.ps2State && Module.onStateSaved) Module.onStateSaved(new Uint8Array(e.data.ps2State, 0, e.data.size));
    });
});

class PageStream : public ps2::state::Stream {
public:
    PageStream() : Stream(true) {}
    void bytes(void *data, std::size_t size) override {
        if (!size) return;
        if (!begun_) {
            need(ps2web_state_begin());
            begun_ = true;
            owner_ = pthread_self();
        }
        if (!pthread_equal(pthread_self(), owner_)) {
            // The graphics write theirs on the page's thread, which has no part of the array, while the owner waits
            const auto *from = static_cast<const std::uint8_t *>(data);
            if (visitor_.empty()) visitor_.reserve(5u << 20);
            visitor_.insert(visitor_.end(), from, from + size);
            return;
        }
        if (!visitor_.empty() || used_ + size > sizeof buffer_) flush();
        if (size > sizeof buffer_) {
            need(ps2web_state_bytes(data, static_cast<int>(size)));
            return;
        }
        std::memcpy(buffer_ + used_, data, size);
        used_ += size;
    }
    // Hands over what was written, if it is whole, and says whether it did
    bool end(bool whole) {
        try {
            if (whole) flush();
        } catch (const std::exception &) {
            whole = false;
        }
        if (begun_) ps2web_state_end(whole);
        whole = whole && begun_;
        begun_ = false;
        used_ = 0;
        visitor_ = {};
        return whole;
    }

private:
    static void need(int done) {
        if (!done) throw std::runtime_error("no memory");
    }
    void flush() {
        if (used_) need(ps2web_state_bytes(buffer_, static_cast<int>(used_)));
        used_ = 0;
        if (!visitor_.empty()) need(ps2web_state_bytes(visitor_.data(), static_cast<int>(visitor_.size())));
        visitor_ = {};
    }

    bool begun_ = false;
    pthread_t owner_{};
    std::vector<std::uint8_t> visitor_;
    std::size_t used_ = 0;
    std::uint8_t buffer_[65536];
};

PageStream g_page_stream;

extern "C" EMSCRIPTEN_KEEPALIVE int ps2web_quick_state(int loading) {
    static const auto complete = [](bool load, bool success) {
        if (!load) success = g_page_stream.end(success);
        if (load || !success)
            MAIN_THREAD_ASYNC_EM_ASM({
                if (Module.onQuickState) Module.onQuickState(!!$0, !!$1);
            }, load, success);
    };
    return (loading ? ps2::request_state_operation(true, "/quicksave.state", complete) : ps2::request_state_save(g_page_stream, complete)) ? 1 : 0;
}

// How much of the heap, which cannot grow, has ever been in use, and how much is now (slow)
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_heap_mb(int now) {
    const double bytes = now ? static_cast<double>(static_cast<std::uint32_t>(mallinfo().uordblks)) : static_cast<double>(reinterpret_cast<std::uintptr_t>(sbrk(0)));
    return bytes / 1048576.0;
}

std::atomic<bool> g_streaming{false};

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_stream(int on) { g_streaming.store(on != 0); }

extern "C" EMSCRIPTEN_KEEPALIVE void ps2web_video_options(int flags) { ps2::set_video_options(static_cast<std::uint32_t>(flags)); }

extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_gpu_ms() { return ps2::gpu_busy_ms(); }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_frames() { return static_cast<double>(ps2::frames_run()); }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_primitives() { return static_cast<double>(ps2::primitives_drawn()); }
extern "C" EMSCRIPTEN_KEEPALIVE void *ps2web_audio_ring() { return &g_audio; }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_audio_queued_ms() { return audio_queued_ms(); }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_audio_gaps() { return static_cast<double>(g_audio.gaps.load()); }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_disc_waits(int which) { return which == 0 ? g_disc_waits.load() : which == 1 ? g_disc_waited.load() : g_disc_longest.load(); }
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_vu_interpreted() { return static_cast<double>(ps2::vu1_interpreted_calls()); }
EM_JS(double, ps2web_loop_idle, (), { return Module.loopIdle || 0; });
extern "C" EMSCRIPTEN_KEEPALIVE double ps2web_idle_ms(int which) {
    if (which == 2) return ps2::vu_thread_idle_ms();
    return which ? g_render_idle.load() + ps2web_loop_idle() : g_emulation_idle.load();
}

namespace {

// What ps2web_tick tells the page's loop to do before the next call
enum Tick { kStop, kAgain, kWhenShown, kWhenWork };
struct TickWait {
    std::atomic<std::uint32_t> *word;
    std::uint32_t seen;
} g_tick_wait;

Launch g_launch;
bool g_surface = false, g_copy = false;

// The loop at the end of main, for a browser where main cannot wait
EM_JS(void, ps2web_run, (const TickWait *wait), {
    const kIdle = 50;
    if (!Module.yieldPort) {
        const channel = new MessageChannel();
        Module.yieldWaiters = [];
        channel.port1.onmessage = () => Module.yieldWaiters.shift()();
        Module.yieldPort = channel.port2;
    }
    const run = async () => {
        for (;;) {
            const next = Module._ps2web_tick();
            if (next === 0) return;
            if (next === 2 && Module.shownPending) {
                await new Promise((resolve) => Module.shownWaiters.push(resolve));
            } else if (next === 3) {
                const start = performance.now();
                const result = Atomics.waitAsync(HEAP32, HEAPU32[wait >> 2] >> 2, HEAP32[(wait >> 2) + 1], kIdle);
                if (result.async) await result.value;
                Module.loopIdle = (Module.loopIdle || 0) + performance.now() - start;
            } else {
                await new Promise((resolve) => { Module.yieldWaiters.push(resolve); Module.yieldPort.postMessage(0); });
            }
        }
    };
    run().catch((e) => {
        if (Module.onHalt) Module.onHalt('the player crashed: ' + (e && e.message || e));
        throw e;
    });
});
// Whether the next picture has to wait for the last one to be shown
EM_JS(int, ps2web_must_wait, (), {
    if (!Module.shownPending) return 0;
    if (Module.shownExtra < 1) return 1;
    Module.shownExtra -= 1;
    return 0;
});

bool start_game();
ps2::Rendered render_some();

}

int main(int argc, char **argv) {
    Launch &launch = g_launch;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--arg" && i + 1 < argc) launch.args.push_back(argv[++i]);
        else if (a == "--frames" && i + 1 < argc) ps2::g_options.max_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--widescreen") ps2::g_options.widescreen = true;
        else if (a == "--press" && i + 1 < argc) {
            ps2::Press press;
            if (ps2::parse_press(argv[++i], press)) ps2::g_options.presses.push_back(press);
        }
    }
    if (launch.args.empty()) {
        std::string boot = "/game/core.elf";
        if (std::FILE *f = std::fopen("/game/boot.txt", "rb")) {
            char text[256] = {};
            const std::size_t n = std::fread(text, 1, sizeof text - 1, f);
            std::fclose(f);
            std::string line(text, n);
            line.erase(line.find_last_not_of(" \r\n\t") + 1);
            if (!line.empty()) boot = line;
        }
        launch.args.push_back(boot);
    }
    if (std::FILE *f = std::fopen("/game/hot.txt", "rb")) {
        // The page takes the functions, this the batches
        std::string batches;
        for (char line[256]; std::fgets(line, sizeof line, f);)
            if (std::strncmp(line, "draw ", 5) == 0) batches += line + 5;
        std::fclose(f);
        ps2::know_batches(batches);
    }
    g_disc_size = static_cast<std::uint64_t>(ps2web_disc_size());
    g_disc_url = ps2web_disc_url();
    g_state_url = ps2web_state_url();
    if (const double size = ps2web_state_size(); size > 0) {
        g_state.resize(static_cast<std::size_t>(size));
        ps2web_state_take(g_state.data());
    }
    if (g_disc_size) ps2web_start_disc(g_disc_url, g_slots, static_cast<int>(kSlots), static_cast<int>(sizeof(Slot)), static_cast<int>(kChunk), g_disc_work);
    ps2::g_options.on_vblank = on_vblank;
    // The page is told at once, for the emulation may be waiting for a picture that never comes
    ps2::g_options.on_device_lost = [] {
        g_device_lost.store(true);
        MAIN_THREAD_ASYNC_EM_ASM({
            if (Module.onHalt) Module.onHalt('the graphics device was lost. Reload the page and continue from your last save');
        });
    };
    ps2::g_options.on_vu_program = [](const std::string &name, const std::uint8_t *code, std::size_t size) {
        static bool unsupported = false;
        if (unsupported) return;
        const int status = ps2web_save_program(name.c_str(), code, static_cast<int>(size));
        if (status == 200 || status == 201) std::fprintf(stderr, "[web] saved vector unit program %s\n", name.c_str());
        else unsupported = true;
    };
    ps2::g_options.on_miss = [](const std::string &token) {
        static bool unsupported = false;
        if (unsupported) return;
        const int status = ps2web_save_entry(token.c_str());
        if (status == 200 || status == 201) std::fprintf(stderr, "[web] saved entry point %s\n", token.c_str());
        else unsupported = true;
    };
    if (!EM_ASM_INT({ return Module.noCard ? 1 : 0; })) {
        ps2::g_options.memcard_path = "/memcard/Mcd001.ps2";
        ps2::g_options.on_memcard_saved = [] { MAIN_THREAD_ASYNC_EM_ASM({ if (Module.ps2CardSaved) Module.ps2CardSaved(); }); };
    }
    ps2::set_audio_sink(push_audio);
    register_generated_code();
    register_generated_vu();

    if (!ps2::can_suspend()) {
        ps2web_run(&g_tick_wait);
        return 0;
    }
    ps2::init_graphics();
    if (!start_game()) return 1;
    for (;;) {
        if (render_some() != ps2::Rendered::idle) {
            ps2::browser_yield();
        } else {
            const double start = emscripten_get_now();
            ps2::wait_render_work(50);
            g_render_idle.store(g_render_idle.load() + emscripten_get_now() - start);
        }
    }
}

extern "C" EMSCRIPTEN_KEEPALIVE int ps2web_tick() {
    static bool started = false;
    if (!started) {
        if (!ps2::init_graphics_step()) return kAgain;
        if (!start_game()) return kStop;
        started = true;
    }
    // what it waits for would never come
    if (g_device_lost.load()) return kStop;
    const ps2::Rendered rendered = render_some();
    if (rendered == ps2::Rendered::held) return kWhenShown;
    if (rendered != ps2::Rendered::idle) return kAgain;
    g_tick_wait.word = ps2::render_work_word(g_tick_wait.seen);
    return g_tick_wait.word ? kWhenWork : kAgain;
}

namespace {

// True when the picture may be drawn now. While the last one has not been shown it waits,
// or says false where it cannot, and is asked again.
bool may_present() {
    static int since_skip = 0;
    static double window_start = 0.0, window_gpu = 0.0, gpu_load = 1.0, asked = 0.0;
    if (asked == 0.0) {
        asked = emscripten_get_now();
        if (asked - window_start > 500.0) {
            const double gpu = ps2::gpu_busy_ms();
            gpu_load = window_start > 0.0 ? (gpu - window_gpu) / (asked - window_start) : 1.0;
            window_start = asked;
            window_gpu = gpu;
        }
        if (++since_skip > 8 && gpu_load < 0.8 && g_audio.active.load() && audio_queued_ms() < std::max(40.0, g_audio.target.load() / 96.0)) {
            since_skip = 0;
            asked = 0.0;
            return true;
        }
    }
    if (ps2web_must_wait()) {
        if (!ps2::can_suspend()) return false;
        ps2web_wait_shown();
    }
    g_render_idle.store(g_render_idle.load() + emscripten_get_now() - asked);
    asked = 0.0;
    return true;
}

ps2::Rendered render_some() {
    static const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> blit = [](const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height) {
        ps2web_blit(rgba, static_cast<int>(width), static_cast<int>(height), ps2::g_options.widescreen ? 1 : 0);
    };
    static const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> streamed = [](const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height) {
        if (g_copy) blit(rgba, width, height);
        if (g_streaming.load()) ps2web_stream_frame(rgba, static_cast<int>(width), static_cast<int>(height));
    };
    static const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> none;
    static const std::function<bool()> before = may_present;
    service_disc();
    const ps2::Rendered rendered = ps2::render_pending(g_surface, g_streaming.load() ? streamed : g_copy ? blit : none, before, 10.0);
    if (rendered == ps2::Rendered::presented) ps2web_frame_done();
    return rendered;
}

bool start_game() {
    const bool no_surface = EM_ASM_INT({ return Module.noSurface ? 1 : 0; });
    bool copy = EM_ASM_INT({ return Module.presentCopy ? 1 : 0; });
    bool surface = false;
    if (!copy && !no_surface) {
        ps2::WindowTarget target;
        target.kind = ps2::WindowTarget::Canvas;
        target.selector = "#canvas";
        target.width = static_cast<std::uint32_t>(EM_ASM_INT({ return Module.canvas.width; }));
        target.height = static_cast<std::uint32_t>(EM_ASM_INT({ return Module.canvas.height; }));
        surface = ps2::attach_window(target);
    }
    copy = copy || (!surface && !no_surface);
    EM_ASM({
        Module.videoEffectsAvailable = !!$0;
        if (Module.refreshVideoControls) Module.refreshVideoControls();
    }, surface);
    std::fprintf(stderr, "[web] %s\n", surface ? "presenting through WebGPU" : copy ? "presenting through a 2D canvas copy" : "not presenting");

    ps2::start_render_thread();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    if (!std::getenv("PS2_NO_VU_THREAD")) {
        ps2::start_vu_thread();
        pthread_t vu_thread;
        if (pthread_create(&vu_thread, &attr, [](void *) -> void * {
                ps2::run_vu_thread();
                return nullptr;
            }, nullptr) != 0) {
            std::fprintf(stderr, "[web] cannot start the VU thread\n");
            return false;
        }
    }
    pthread_t thread;
    if (pthread_create(&thread, &attr, emulate, &g_launch) != 0) {
        std::fprintf(stderr, "[web] cannot start the emulation thread\n");
        return false;
    }
    ps2web_hear_states(thread);
    g_surface = surface;
    g_copy = copy;
    return true;
}

}
