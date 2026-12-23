#include "profile.hpp"

#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#ifdef _WIN32
#include <atomic>
#include <thread>
#include <windows.h>
#else
#include <csignal>
#include <dlfcn.h>
#include <link.h>
#include <sys/time.h>
#include <ucontext.h>
#endif

namespace {

constexpr std::size_t kSlots = 1u << 23;
constexpr std::size_t kOutside = 1u << 16;
std::uint32_t g_hits[kSlots];
std::uint32_t g_caller_hits[kSlots];
std::uintptr_t g_outside_pc[kOutside];
std::uint32_t g_outside_hits[kOutside];
std::uintptr_t g_base = 0;
std::uint64_t g_samples = 0, g_lost = 0;
std::uint64_t g_from = 0;

void record(std::uintptr_t pc, const std::uintptr_t *stack) {
    ++g_samples;
    const std::uintptr_t offset = (pc - g_base) >> 4;
    if (pc >= g_base && offset < kSlots) {
        ++g_hits[offset];
        return;
    }
    // The nearest address of the program on the stack is most likely who called
    for (int i = 0; i < 48; ++i) {
        const std::uintptr_t coff = (stack[i] - g_base) >> 4;
        if (stack[i] < g_base || coff >= kSlots) continue;
        ++g_caller_hits[coff];
        break;
    }
    const std::uintptr_t key = pc >> 4;
    for (std::size_t i = 0, h = (key * 0x9E3779B97F4A7C15ull) >> 48; i < 64; ++i, h = (h + 1) & (kOutside - 1)) {
        if (g_outside_pc[h] == key) { ++g_outside_hits[h]; return; }
        if (!g_outside_pc[h]) { g_outside_pc[h] = key; g_outside_hits[h] = 1; return; }
    }
    ++g_lost;
}

#ifdef _WIN32

// Windows has no profiling timer: another thread stops this one every
// millisecond and reads where it was. Only the thread that armed it is seen.
HANDLE g_target = nullptr;
std::atomic<bool> g_stop{false};
std::thread g_sampler;

void find_program() { g_base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }

void arm() {
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_target, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_sampler = std::thread([] {
        // Sleep() rounds up to the 15.6 ms system tick; this timer does not
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
        while (!g_stop.load(std::memory_order_relaxed)) {
            LARGE_INTEGER due;
            due.QuadPart = -10000;
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
            else Sleep(1);
            if (SuspendThread(g_target) == static_cast<DWORD>(-1)) break;
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            // Nothing here may allocate: the stopped thread can hold the heap lock
            if (GetThreadContext(g_target, &context)) record(context.Rip, reinterpret_cast<const std::uintptr_t *>(context.Rsp));
            ResumeThread(g_target);
        }
        if (timer) CloseHandle(timer);
    });
}

void disarm() {
    if (!g_sampler.joinable()) return;
    g_stop = true;
    g_sampler.join();
    CloseHandle(g_target);
}

std::string name_of(std::uintptr_t address) {
    HMODULE module = nullptr;
    char path[MAX_PATH];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char *>(address), &module)) return "?";
    if (!GetModuleFileNameA(module, path, sizeof path)) return "?";
    return path;
}

#else

void sample(int, siginfo_t *, void *context) {
    const auto *uc = static_cast<const ucontext_t *>(context);
    record(static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]), reinterpret_cast<const std::uintptr_t *>(uc->uc_mcontext.gregs[REG_RSP]));
}

int find_base(dl_phdr_info *info, std::size_t, void *) {
    if (!info->dlpi_name || !info->dlpi_name[0]) {
        g_base = info->dlpi_addr;
        return 1;
    }
    return 0;
}

void find_program() { dl_iterate_phdr(find_base, nullptr); }

void arm() {
    struct sigaction sa{};
    sa.sa_sigaction = sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    itimerval timer{};
    timer.it_interval.tv_usec = 1000;
    timer.it_value.tv_usec = 1000;
    setitimer(ITIMER_PROF, &timer, nullptr);
}

void disarm() {
    itimerval timer{};
    setitimer(ITIMER_PROF, &timer, nullptr);
}

std::string name_of(std::uintptr_t address) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(address), &info)) {
        if (info.dli_sname) return info.dli_sname;
        if (info.dli_fname) return info.dli_fname;
    }
    return "?";
}

#endif

}

void start_profile(std::uint64_t from_frame) {
    find_program();
    g_from = from_frame;
    if (!g_from) {
        arm();
        return;
    }
    auto previous = ps2::g_options.on_vblank;
    ps2::g_options.on_vblank = [previous]() {
        if (ps2::frame_count() == g_from) arm();
        if (previous) previous();
    };
}

void write_profile(const char *path) {
    disarm();
    std::FILE *f = std::fopen(path, "w");
    if (!f) return;
    std::fprintf(f, "# samples %llu lost %llu\n", static_cast<unsigned long long>(g_samples), static_cast<unsigned long long>(g_lost));
    for (std::size_t i = 0; i < kSlots; ++i)
        if (g_hits[i]) std::fprintf(f, "%zx %u\n", i << 4, g_hits[i]);
    for (std::size_t i = 0; i < kSlots; ++i)
        if (g_caller_hits[i]) std::fprintf(f, "^ %zx %u\n", i << 4, g_caller_hits[i]);
    std::map<std::string, std::uint64_t> outside;
    for (std::size_t i = 0; i < kOutside; ++i) {
        if (!g_outside_pc[i]) continue;
        outside[name_of(g_outside_pc[i] << 4)] += g_outside_hits[i];
    }
    for (const auto &[name, hits] : outside) std::fprintf(f, "@ %llu %s\n", static_cast<unsigned long long>(hits), name.c_str());
    std::fclose(f);
}
