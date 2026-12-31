#include "../firmware/components/reader_app/content_job.h"
#include "../firmware/components/reader_app/controls.h"
#include "pico_page/app.h"
#include "pico_page/store.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace pico_page;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::atomic<unsigned> child_directory_opens{0};

class SlowCard {
  public:
    void block(const fs::path& path) {
        std::lock_guard<std::mutex> lock(mutex_);
        path_ = path.string();
        waiting = false;
    }

    void set_unavailable(const std::string& root) {
        std::lock_guard<std::mutex> lock(mutex_);
        unavailable_ = root;
    }

    void access(const char* path) {
        std::unique_lock<std::mutex> lock(mutex_);
        assert(unavailable_.empty() || std::string_view(path).compare(0, unavailable_.size(), unavailable_) != 0);
        if (path_ != path) return;
        assert(std::this_thread::get_id() != ui_thread_);
        waiting = true;
        assert(release_.wait_for(lock, 10s, [&] { return path_.empty(); }));
        waiting = false;
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        path_.clear();
        release_.notify_all();
    }

    std::atomic<bool> waiting{false};
  private:
    const std::thread::id ui_thread_ = std::this_thread::get_id();
    std::mutex mutex_;
    std::condition_variable release_;
    std::string path_, unavailable_;
} card;

void write(const fs::path& path, const std::string& contents) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path);
    output << contents;
    assert(output.good());
}

struct Library {
    ReaderApp app;
    std::uint64_t sequence = 0;

    Library(const fs::path& root, bool async, bool controlled = true) : app(root.string(), "library-test", controlled, async) {
        assert(app.initialize());
        present();
        assert(app.view() == View::Library);
    }

    void present() {
        while (app.pending_frame()) {
            assert(app.prepare_frame());
            app.complete_frame(true);
        }
    }

    template<class Predicate>
    void poll_until(Predicate ready) {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (!ready()) {
            app.poll_background();
            present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    }

    void settle() {
        poll_until([&] { return !app.background_due() && !app.pending_frame(); });
    }

    void press(Input key, int x = 0, int y = 0) {
        ++sequence;
        const bool touch = key == Input::TouchCenter;
        app.input({{sequence, Phase::Begin, key}, touch, x, y});
        app.input({{sequence, Phase::End, key}, touch, x, y});
        assert(app.pending_frame() || std::string_view(app.background_state()) == "library-scan");
        present();
    }
};

void rapid_pages(const fs::path& root) {
    std::vector<std::uint8_t> expected;
    {
        Library reference(root, false);
        reference.press(Input::K3);
        reference.press(Input::K3);
        expected = reference.app.canvas().pixels();
    }
    const auto progress = root / "Books/book19.txt.picopage/progress.json";
    fs::rename(progress, progress.string() + ".bak");
    FileStore store(root.string());
    const auto old_position = store.encode_cached_position("Books/book19.txt", {}, "First", "77%", i18n::Language::SimplifiedChinese);
    assert(store.save_cache(FileStore::position_cache_name("Books/book19.txt"), old_position) == StoreStatus::Ok);
    Library library(root, true);
    card.block(root / "Books/book10.txt.picopage/progress.json");
    library.press(Input::K3);
    library.poll_until([] { return card.waiting.load(); });
    library.press(Input::K3);
    assert(library.app.can_long_press_at(300, 250));
    assert(!library.app.can_long_press_at(300, 650));
    card.release();
    library.settle();
    const auto stride = library.app.canvas().stride();
    assert(std::equal(expected.begin() + 200 * stride, expected.begin() + 530 * stride,
                      library.app.canvas().pixels().begin() + 200 * stride));
}

void change_directory(const fs::path& root) {
    Library library(root, true);
    library.settle();
    const auto home = library.app.canvas().pixels();
    const auto before = child_directory_opens.load();
    card.block(root / "Books/Pending");
    library.press(Input::TouchCenter, 300, 250);
    library.poll_until([] { return card.waiting.load(); });
    assert(!library.app.save_due());
    library.app.save_progress();
    card.release();
    library.settle();
    assert(child_directory_opens == before + 1);
    assert(library.app.can_long_press_at(300, 250));
    assert(!library.app.can_long_press_at(300, 365));
    library.press(Input::TouchCenter, 50, 50);
    library.settle();
    assert(library.app.canvas().pixels() == home);
    card.block(root / "Books/Pending");
    library.press(Input::TouchCenter, 300, 250);
    library.poll_until([&] { return card.waiting && library.app.control_bounds_for_test(app_detail::Control::Back); });
    library.press(Input::TouchCenter, 50, 50);
    card.release();
    library.settle();
    assert(library.app.canvas().pixels() == home);
    assert(!library.app.can_long_press_at(300, 250));
    assert(library.app.can_long_press_at(300, 365));
}

void power_menu_during_scan(const fs::path& root) {
    Library library(root, true);
    card.block(root / "Books/Pending");
    library.press(Input::TouchCenter, 300, 250);
    library.poll_until([] { return card.waiting.load(); });
    assert(library.app.show_power_menu());
    library.present();
    assert(library.app.view() == View::PowerMenu && card.waiting);
    const auto menu = library.app.canvas().pixels();
    card.release();
    library.settle();
    assert(library.app.view() == View::PowerMenu && library.app.canvas().pixels() == menu);
    library.press(Input::TouchCenter, 300, 1120);
    library.settle();
    assert(library.app.view() == View::Library && library.app.can_long_press_at(300, 250));
    assert(!library.app.can_long_press_at(300, 365));
}

void failed_scan(const fs::path& root) {
    Library library(root, true);
    ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryScan, 1, ContentJob::StartFailure::InternalMemory);
    library.press(Input::TouchCenter, 300, 250);
    library.settle();
    assert(library.app.view() == View::Library && !library.app.can_long_press_at(300, 250));
    library.press(Input::TouchCenter, 50, 50);
    library.settle();
    library.press(Input::TouchCenter, 300, 250);
    library.settle();
    assert(library.app.can_long_press_at(300, 250));
    assert(!library.app.can_long_press_at(300, 365));
}

void replaced_book(const fs::path& root) {
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='list'\n");
    for (int i = 0; i < 9; ++i) write(root / "Books" / ("text" + std::to_string(i) + ".txt"), "");
    const auto replace = [&](const std::string& contents, char shade) {
        const std::string path = "Books/first.epub";
        write(root / path, contents);
        struct stat info{};
        assert(stat((root / path).c_str(), &info) == 0);
        const auto entry = cover_entry(path, info, kLibraryCoverWidth, kLibraryCoverHeight, true);
        assert(FileStore(root.string()).save_cache(entry.name, std::string(entry.bytes, shade), entry.header) == StoreStatus::Ok);
    };
    replace("original", 0x11);
    Library library(root, true, false);
    library.settle();
    assert(library.app.canvas().pixel(42, 232) == 1);
    replace("replacement", 0x55);
    library.press(Input::K3);
    library.press(Input::K1);
    library.settle();
    assert(library.app.canvas().pixel(42, 232) == 5);
}

void unavailable_text_status(const fs::path& root) {
    Library library(root, true);
    const auto initial = library.app.canvas().pixels();
    const auto notice = library.app.status();
    ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryCovers, 3, ContentJob::StartFailure::InternalMemory);
    library.settle();
    assert(library.app.status() == notice);
    const auto stride = library.app.canvas().stride();
    assert(!std::equal(initial.begin() + 325 * stride, initial.begin() + 450 * stride,
                       library.app.canvas().pixels().begin() + 325 * stride));
}

void handoff(const fs::path& root, bool usb) {
    Library library(root, true);
    card.block(root / "Books/Pending");
    library.press(Input::TouchCenter, 300, 250);
    library.poll_until([] { return card.waiting.load(); });
    std::thread finish_read([] {
        std::this_thread::sleep_for(20ms);
        card.release();
    });
    if (usb) {
        library.poll_until([&] { return library.app.prepare_usb_transfer(); });
        assert(!card.waiting);
        library.app.show_usb_transfer(true, "");
    } else {
        library.app.card_unavailable(CardIssue::Removed);
    }
    finish_read.join();
    card.set_unavailable(root.string());
    library.present();
    const auto pixels = library.app.canvas().pixels();
    library.press(Input::K2);
    library.app.poll_background();
    library.settle();
    assert(library.app.canvas().pixels() == pixels);
    assert(!library.app.can_long_press_at(300, 250));
    assert(library.app.view() == (usb ? View::UsbTransfer : View::Library));
    card.set_unavailable({});
}

}

extern "C" FILE* __real_fopen(const char*, const char*);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
    card.access(path);
    return __real_fopen(path, mode);
}

extern "C" DIR* __real_opendir(const char*);
extern "C" DIR* __wrap_opendir(const char* path) {
    if (std::string_view(path).find("/Books/Pending") != std::string_view::npos) ++child_directory_opens;
    card.access(path);
    return __real_opendir(path);
}

extern "C" std::time_t __wrap_time(std::time_t* result) {
    constexpr std::time_t fixed_time = 1'800'000'000;
    if (result) *result = fixed_time;
    return fixed_time;
}

int main() {
    char directory[] = "/tmp/pico-library-XXXXXX";
    assert(mkdtemp(directory));
    const fs::path root(directory);
    write(root / "PicoPage/settings.toml",
          "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='list'\n[system]\nlanguage='en'\n");
    write(root / "Books/Pending/only.txt", "Child book.\n");
    for (int i = 0; i < 21; ++i) {
        const auto path = "Books/book" + std::string(i < 10 ? "0" : "") + std::to_string(i) + ".txt";
        write(root / path, "First page.\n");
    }
    write(root / "Books/book19.txt.picopage/progress.json", "{\"revision\":1}");
    rapid_pages(root);
    change_directory(root);
    power_menu_during_scan(root);
    failed_scan(root);
    unavailable_text_status(root);
    replaced_book(root / "Uncontrolled");
    handoff(root, true);
    handoff(root, false);
    fs::remove_all(root);
}
