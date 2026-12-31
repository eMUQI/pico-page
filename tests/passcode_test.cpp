#include "pico_page/passcode.h"
#include "pico_page/store.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace pico_page;
using passcode::State;

static std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

static void storage(const fs::path& card) {
    const auto root = card.string();
    const auto path = card / "PicoPage/lock.toml";
    passcode::Record record, loaded;
    std::string error;
    assert(passcode::load((card / "unmounted").string(), loaded) == State::Missing);
    assert(passcode::load(root, loaded) == State::Missing && !passcode::matches(loaded, "") && !passcode::matches(loaded, "0000"));
    for (const auto* invalid : {"", "123", "12345", "12a4"}) assert(!passcode::create(invalid, true, record));
    assert(passcode::create("0042", true, record) && passcode::save(root, record, error));
    assert(passcode::load(root, loaded) == State::Ready && loaded.lock_screen && loaded.salt == record.salt);
    assert(passcode::matches(loaded, "0042") && !passcode::matches(loaded, "0043") && !passcode::matches(loaded, "42"));
    const auto saved = read(path);
    assert(saved.find("0042") == std::string::npos);

    passcode::Record again;
    assert(passcode::create("0042", false, again) && again.salt != record.salt && again.digest != record.digest);
    assert(passcode::save(root, again, error) && passcode::load(root, loaded) == State::Ready && !loaded.lock_screen);
    assert(!fs::exists(path.string() + ".bak") && !fs::exists(path.string() + ".swap") && !fs::exists(path.string() + ".tmp"));

    for (const auto& invalid : {std::string(), std::string("["), saved.substr(0, saved.size() / 2), saved + "extra = 1\n",
                                std::string("schema_version = 2\n"), saved + std::string(1024, '#')}) {
        std::ofstream(path, std::ios::binary) << invalid;
        assert(passcode::load(root, loaded) == State::Unreadable && !passcode::matches(loaded, "0042") && read(path) == invalid);
    }
    fs::remove(path);
    std::ofstream(path.string() + ".tmp") << "partial";
    assert(passcode::load(root, loaded) == State::Missing && !fs::exists(path.string() + ".tmp"));
    std::ofstream(path.string() + ".swap") << saved;
    std::ofstream(path.string() + ".tmp") << "partial";
    assert(passcode::load(root, loaded) == State::Ready && loaded.lock_screen && read(path) == saved);
    fs::rename(path, path.string() + ".swap");
    assert(passcode::load(root, loaded) == State::Unreadable);
    assert(FileStore(root).remove_private("lock.toml") == StoreStatus::Ok && passcode::load(root, loaded) == State::Missing);
    fs::create_directories(path);
    assert(passcode::load(root, loaded) == State::Unreadable && !passcode::save(root, record, error));
}

static void attempts() {
    using passcode::Attempts;
    Attempts entries;
    const Attempts::Clock::time_point start{};
    for (int round = 0; round < 2; ++round) {
        const auto now = start + round * std::chrono::minutes(1);
        for (int i = 0; i < Attempts::limit; ++i) { assert(!entries.blocked(now)); entries.fail(now); }
        assert(entries.blocked(now) && entries.blocked(now + Attempts::wait - std::chrono::milliseconds(1)));
        assert(!entries.blocked(now + Attempts::wait));
    }
    const auto later = start + std::chrono::hours(1);
    for (int i = 0; i + 1 < Attempts::limit; ++i) entries.fail(later);
    entries.succeed();
    for (int i = 0; i + 1 < Attempts::limit; ++i) entries.fail(later);
    assert(!entries.blocked(later));
}

int main() {
    char directory[] = "/tmp/pico-page-passcode-XXXXXX";
    assert(mkdtemp(directory));
    storage(directory);
    attempts();
    fs::remove_all(directory);
    std::cout << "passcode: storage, interrupted replacement and retry limits passed\n";
}
