#include "host_allocations.h"
#include "pico_page/app.h"
#include "pico_page/host_work_probe.h"
#include "pico_page/store.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace pico_page;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
constexpr unsigned root_books = 480, shelf_books = 192, recent_books = 128;

enum Operation { OpenDirectory, ReadDirectory, Stat, FileOpen, FileRead, OperationCount };
struct Work {
    std::array<unsigned, OperationCount> owner{}, worker{};
    std::uint64_t rank_comparisons = 0;
};
std::array<std::atomic<unsigned>, OperationCount> owner{}, worker{};
thread_local bool on_owner = false;
std::atomic<unsigned> delay_us{0};
std::atomic<bool> capturing{false};
std::atomic<unsigned> shelf_opens{0};

void observe(Operation operation) {
    if (!capturing.load(std::memory_order_relaxed)) return;
    (on_owner ? owner : worker)[operation].fetch_add(1, std::memory_order_relaxed);
    if (const auto delay = delay_us.load(std::memory_order_relaxed)) {
        const int saved_errno = errno;
        std::this_thread::sleep_for(std::chrono::microseconds(delay));
        errno = saved_errno;
    }
}
Work snapshot() {
    Work work;
    for (unsigned i = 0; i < OperationCount; ++i) {
        work.owner[i] = owner[i].load(); work.worker[i] = worker[i].load();
    }
    work.rank_comparisons = host_work::counters[0][host_work::LibraryRankComparisons].load();
    return work;
}
template <class Action>
Work measure(const char* stage, Action action) {
    const auto before = snapshot();
    const auto begin = Clock::now();
    action();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin);
    auto work = snapshot();
    std::cout << "reader_perf: stage=" << stage << " us=" << elapsed.count() << " min_us=0";
    const char* names[] = {"opendir", "readdir", "stat", "open", "read"};
    for (unsigned i = 0; i < OperationCount; ++i) {
        work.owner[i] -= before.owner[i]; work.worker[i] -= before.worker[i];
        std::cout << " owner_" << names[i] << '=' << work.owner[i] << " worker_" << names[i] << '=' << work.worker[i];
    }
    work.rank_comparisons -= before.rank_comparisons;
    const auto heap = host_allocations::current();
    std::cout << " rank_comparisons=" << work.rank_comparisons << " live_bytes=" << heap.live
              << " peak_bytes=" << heap.peak << '\n';
    return work;
}
struct Card {
    fs::path root;
    explicit Card(const fs::path& epub_fixture) {
        auto pattern = (fs::temp_directory_path() / "pico-library-work-XXXXXX").string();
        assert(mkdtemp(pattern.data()));
        root = pattern;
        fs::create_directories(root / "Books/Shelf");
        fs::create_directories(root / "PicoPage/data");
        std::ofstream(root / "PicoPage/settings.toml")
            << "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='recent'\nview='list'\nfolders='first'\n";
        std::ofstream history(root / "PicoPage/data/recent-books.txt");
        history << "PPRECENT1\n";
        FileStore store(root.string());
        const ReadingRecord record{"fixture", "revision", "probe", 1, {"chapter", "node", 1}};
        const auto add_book = [&](const std::string& path, unsigned index) {
            if (index % 8 == 1) fs::copy_file(epub_fixture, root / path);
            else std::ofstream(root / path) << "Fixture book\n";
            if (index % 16 > 1) return;
            assert(store.save_progress(path, record).status == StoreStatus::Ok);
            if (index % 16 == 1) {
                const auto bytes = store.encode_cached_position(path, record, "Chapter", "42%", i18n::Language::SimplifiedChinese);
                assert(store.save_cache(store.position_cache_name(path), bytes) == StoreStatus::Ok);
            }
        };
        for (unsigned i = 0; i < root_books; ++i) {
            const auto name = "book-" + std::to_string(1000 + i) + (i % 8 == 1 ? ".epub" : ".txt");
            add_book("Books/" + name, i);
            if (i < shelf_books) add_book("Books/Shelf/" + name, i);
            if (i < recent_books) history << "0\tBooks/" << (i % 4 == 0 ? "Shelf/" : "") << name << '\n';
        }
        assert(history.good());
    }
    ~Card() { fs::remove_all(root); }
};
void present(ReaderApp& app) {
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (!app.pending_frame() && std::string_view(app.background_state()) == "library-scan") {
        app.poll_background();
        assert(Clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    assert(app.pending_frame());
    while (app.pending_frame()) {
        while (!app.prepare_frame()) {
            assert(Clock::now() < deadline);
            std::this_thread::yield();
        }
        app.complete_frame(true);
    }
}
void await_listing(ReaderApp& app) {
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (!app.can_long_press_at(120, 760)) {
        app.poll_background();
        if (app.pending_frame()) present(app);
        assert(Clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    assert(app.view() == View::Library && !app.pending_frame());
}
void settle(ReaderApp& app) {
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (app.background_due() || app.content_busy() || app.pending_frame()) {
        app.poll_background();
        app.background_step();
        if (app.pending_frame()) present(app);
        assert(Clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}
unsigned sequence = 0;
void input(ReaderApp& app, Input key, int x = 0, int y = 0) {
    AppInput event{{++sequence, Phase::Begin, key}, key == Input::TouchCenter, x, y};
    app.input(event); event.event.phase = Phase::End; app.input(event);
}
}

extern "C" DIR* __real_opendir(const char*);
extern "C" DIR* __wrap_opendir(const char* path) {
    observe(OpenDirectory);
    if (std::strstr(path, "/Books/Shelf")) ++shelf_opens;
    return __real_opendir(path);
}
extern "C" dirent* __real_readdir(DIR*);
extern "C" dirent* __wrap_readdir(DIR* dir) { observe(ReadDirectory); return __real_readdir(dir); }
extern "C" int __real_stat(const char*, struct stat*);
extern "C" int __wrap_stat(const char* path, struct stat* result) { observe(Stat); return __real_stat(path, result); }
extern "C" int __real_lstat(const char*, struct stat*);
extern "C" int __wrap_lstat(const char* path, struct stat* result) { observe(Stat); return __real_lstat(path, result); }
extern "C" int __real_fstat(int, struct stat*);
extern "C" int __wrap_fstat(int fd, struct stat* result) { observe(Stat); return __real_fstat(fd, result); }
extern "C" int __real_open(const char*, int, ...);
extern "C" int __wrap_open(const char* path, int flags, ...) {
    observe(FileOpen);
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        const auto mode = va_arg(args, mode_t);
        va_end(args);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}
extern "C" ssize_t __real_read(int, void*, size_t);
extern "C" ssize_t __wrap_read(int fd, void* data, size_t count) {
    observe(FileRead);
    return __real_read(fd, data, count);
}
extern "C" std::FILE* __real_fopen(const char*, const char*);
extern "C" std::FILE* __wrap_fopen(const char* path, const char* mode) { observe(FileOpen); return __real_fopen(path, mode); }
extern "C" size_t __real_fread(void*, size_t, size_t, std::FILE*);
extern "C" size_t __wrap_fread(void* data, size_t size, size_t count, std::FILE* file) {
    observe(FileRead); return __real_fread(data, size, count, file);
}

int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    delay_us = argc == 3 ? std::stoul(argv[2]) : 0;
    assert(delay_us <= 5000);
    Card card(argv[1]);
    on_owner = true;
    host_work::enabled = true;
    capturing = true;
    host_allocations::begin();
    {
        ReaderApp app(card.root.string(), "library-work", true, true);
        const auto first_titles = measure("library_first_titles", [&] {
            measure("library_first_frame", [&] { assert(app.initialize()); present(app); });
            await_listing(app);
        });
        assert(first_titles.rank_comparisons > 0 && first_titles.rank_comparisons < (root_books + recent_books) * 12);
        measure("library_first_idle", [&] { settle(app); });
        measure("library_folder_titles", [&] {
            measure("library_enter_folder", [&] { input(app, Input::TouchCenter, 120, 260); present(app); });
            await_listing(app);
        });
        measure("library_folder_idle", [&] { settle(app); });
        assert(app.view() == View::Library && shelf_opens > 0);
        const auto turn = [&](Input key) {
            input(app, key);
            present(app);
            assert(app.view() == View::Library);
        };
        for (unsigned i = 0; i < 8; ++i) {
            const auto work = measure("library_turn", [&] { turn(i < 4 ? Input::K3 : Input::K1); });
            assert(std::all_of(work.owner.begin(), work.owner.end(), [](auto calls) { return calls == 0; }));
            assert(work.rank_comparisons == 0);
        }
        measure("library_turn_idle", [&] { settle(app); });
        measure("library_parent_titles", [&] {
            measure("library_parent", [&] { input(app, Input::TouchCenter, 60, 50); present(app); });
            await_listing(app);
        });
        measure("library_parent_idle", [&] { settle(app); });
        input(app, Input::TouchCenter, 605, 50); present(app);
        assert(app.view() == View::Settings);
        measure("library_reenter", [&] { input(app, Input::TouchCenter, 60, 50); present(app); });
        measure("library_reenter_idle", [&] { settle(app); });
        assert(app.view() == View::Library);
        assert(app.open_book("Books/book-1004.txt"));
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        while (app.view() != View::Reading || app.pending_frame() || app.content_busy() || app.save_busy()) {
            app.poll_background();
            if (app.pending_frame()) present(app);
            if (app.save_due()) app.save_progress();
            assert(app.view() != View::Error && Clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        input(app, Input::TouchCenter, 342, 500); present(app);
        assert(app.view() == View::Tools);
        const auto book_return = measure("library_book_return_titles", [&] {
            measure("library_book_return", [&] { input(app, Input::TouchCenter, 60, 50); present(app); });
            await_listing(app);
        });
        assert(book_return.owner[ReadDirectory] == 0 && book_return.worker[ReadDirectory] == 0);
        measure("library_book_return_idle", [&] { settle(app); });
    }
    const auto heap = host_allocations::end();
    capturing = false;
    host_work::enabled = false;
    std::cout << "host_heap: calls=" << heap.calls << " allocated_bytes=" << heap.bytes << " peak_bytes=" << heap.peak << '\n';
}
