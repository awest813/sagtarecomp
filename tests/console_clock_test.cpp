#include "iop/kernel.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

int main() {
    using ps2::iop::kernel::clock_at;
    int failures = 0;
    const auto text = [](std::time_t t) {
        const std::array<std::uint8_t, 8> c = clock_at(t);
        char out[32];
        std::snprintf(out, sizeof out, "%02X-%02X-%02X %02X:%02X:%02X", c[7], c[6], c[5], c[3], c[2], c[1]);
        return std::string(out);
    };
    const auto check = [&](std::time_t t, const char *expected) {
        if (text(t) == expected) return;
        std::fprintf(stderr, "FAIL: %lld is %s, not %s\n", static_cast<long long>(t), text(t).c_str(), expected);
        ++failures;
    };
    check(1767193199, "25-12-31 23:59:59"); // 14:59:59 UTC
    check(1767193200, "26-01-01 00:00:00"); // the date changes with the hour
    check(1767225600, "26-01-01 09:00:00"); // midnight UTC
    check(1709132400, "24-02-29 00:00:00");
    // It never goes back
    for (std::time_t t = 1767139200; t < 1767139200 + 3 * 86400; t += 1800)
        if (text(t + 1800) <= text(t)) {
            std::fprintf(stderr, "FAIL: %s is followed by %s\n", text(t).c_str(), text(t + 1800).c_str());
            ++failures;
        }
    if (!failures) std::puts("console clock: ok");
    return failures ? 1 : 0;
}
