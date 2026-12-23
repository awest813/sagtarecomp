// The memory card: what the guest writes reaches the file whole, and a card
// looks newly inserted after a state is loaded, so that a driver holding an
// older directory reads it again instead of writing over newer saves.
#include "iop/sio2.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace sio2 = ps2::iop::sio2;
constexpr std::size_t kPage = 528, kCard = kPage * 0x4000;
int failures = 0;

void check(bool ok, const char *message) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

std::vector<std::uint8_t> command(std::vector<std::uint8_t> bytes, std::uint32_t out) {
    sio2::write(0x1F808268u, 0xCu);
    sio2::write(0x1F808200u, 2u | static_cast<std::uint32_t>(bytes.size()) << 8 | out << 18);
    for (const std::uint8_t b : bytes) sio2::write(0x1F808260u, b);
    std::vector<std::uint8_t> answer(out);
    for (std::uint8_t &b : answer) b = static_cast<std::uint8_t>(sio2::read(0x1F808264u));
    return answer;
}

std::uint8_t probe() { return command({0x81, 0x11, 0, 0}, 4)[3]; }

std::vector<std::uint8_t> file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

}

int main() {
    const std::string path = (std::filesystem::temp_directory_path() / "ps2_memory_card_test.ps2").string();
    std::filesystem::remove(path);
    ps2::g_options.memcard_path = path;
    int stored = 0;
    static int *count = &stored;
    ps2::g_options.on_memcard_saved = [] { ++*count; };
    sio2::reset();

    command({0x81, 0x22, 3, 0, 0, 0, 3, 0, 0}, 9);
    command({0x81, 0x42, 4, 1, 2, 3, 4, 4, 0, 0}, 10);
    for (int i = 0; i < 10; ++i) sio2::flush_cards();
    check(!std::filesystem::exists(path), "the file waits until the guest has stopped writing");
    for (int i = 0; i < 50; ++i) sio2::flush_cards();
    std::vector<std::uint8_t> card = file(path);
    check(card.size() == kCard && card[3 * kPage] == 1 && card[3 * kPage + 3] == 4, "written bytes reach the file");
    check(!std::filesystem::exists(path + ".new"), "the file is moved into place");
    check(stored == 1, "the host is told once");

    command({0x81, 0x42, 1, 9, 9, 0, 0}, 7);
    sio2::flush_cards(true);
    card = file(path);
    check(card.size() == kCard && card[3 * kPage + 4] == 9 && stored == 2, "stopping writes what is left at once");

    for (const std::uint8_t set : {0x55, 0x5A}) {
        command({0x81, 0x27, set, 0, 0}, 5);
        check(probe() == set, "a card that stayed in answers with the driver's byte");
        ps2::state::Writer writer;
        sio2::state(writer);
        check(probe() == set, "saving a state leaves the card in");
        ps2::state::Reader reader(writer.out.data(), writer.out.size());
        sio2::state(reader);
        check(probe() != set, "loading a state makes the card look newly inserted");
    }

    // A folder in the way of the file stands for one that cannot be written
    std::filesystem::create_directory(path + ".new");
    command({0x81, 0x22, 3, 0, 0, 0, 3, 0, 0}, 9);
    command({0x81, 0x42, 1, 7, 7, 0, 0}, 7);
    sio2::flush_cards(true);
    check(stored == 2 && file(path) == card, "a failed write leaves the old file alone");
    std::filesystem::remove(path + ".new");
    for (int i = 0; i < 500; ++i) sio2::flush_cards();
    card = file(path);
    check(stored == 3 && card[3 * kPage] == 7, "a failed write is tried again");

    std::filesystem::remove(path);
    if (!failures) std::puts("memory card: ok");
    return failures ? 1 : 0;
}
