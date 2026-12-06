#include "../firmware/components/reader_app/clock_panel.h"
#include "../firmware/components/reader_app/content_cache.h"
#include "../firmware/components/reader_app/content_job.h"
#include "../firmware/components/reader_app/help_content.h"
#include "../firmware/components/reader_app/library_listing.h"
#include "../firmware/components/reader_app/reading_footer.h"
#include "image_fixtures.h"
#include "pico_page/app.h"
#include "pico_page/document.h"
#include "pico_page/host_work_probe.h"
#include "pico_page/store.h"
#include "pico_page/provision.h"
#include "pico_page/update.h"
#include "pico_page/released_tap.h"
#include "pico_page/sleep_input.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <thread>
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <cerrno>
#include <sys/resource.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace pico_page;

#ifdef PICO_PAGE_WRAP_MALLOC_TEST
static std::string counted_dictionary;
static std::atomic<unsigned> dictionary_preparations{0};
static std::string unreadable_cover;
static std::atomic<unsigned> cover_read_attempts{0}, cover_read_failures{0};
extern "C" FILE* __real_fopen(const char*, const char*);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
    if (path == counted_dictionary) ++dictionary_preparations;
    if (path == unreadable_cover) {
        ++cover_read_attempts;
        if (cover_read_failures.load() && cover_read_failures.fetch_sub(1)) { errno = EIO; return nullptr; }
    }
    return __real_fopen(path, mode);
}
static std::atomic<bool> fail_wait_footer_malloc{false};
static std::atomic<unsigned> failed_wait_footer_mallocs{0};
extern "C" void* __real_malloc(std::size_t size);
extern "C" void* __wrap_malloc(std::size_t size) {
    if (size == 342U * 88U && fail_wait_footer_malloc.load()) {
        ++failed_wait_footer_mallocs; return nullptr;
    }
    return __real_malloc(size);
}
#endif

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
static thread_local ino_t library_fault_inode = 0;
static thread_local dev_t library_fault_device = 0;
static thread_local int library_read_failure_after = -1, library_read_entries = 0;
static thread_local bool library_dirty_errno = false;
static thread_local std::string library_stat_failure_path;
static thread_local int library_stat_failure = 0;
extern "C" dirent* __real_readdir(DIR* directory);
extern "C" dirent* __wrap_readdir(DIR* directory) {
    bool target = false;
    if (library_fault_inode) {
        const int prior_errno = errno;
        struct stat info{};
        target = fstat(dirfd(directory), &info) == 0 && info.st_ino == library_fault_inode &&
                 info.st_dev == library_fault_device;
        errno = prior_errno;
    }
    if (target && library_read_failure_after >= 0 && library_read_entries >= library_read_failure_after) {
        errno = EIO; return nullptr;
    }
    auto* item = __real_readdir(directory);
    if (target && item) {
        if (item->d_name[0] != '.') ++library_read_entries;
        if (std::strcmp(item->d_name, "a.txt") == 0) item->d_type = DT_UNKNOWN;
        if (library_dirty_errno) errno = EIO;
    }
    return item;
}
extern "C" int __real_lstat(const char* path, struct stat* info);
extern "C" int __wrap_lstat(const char* path, struct stat* info) {
    if (library_stat_failure && library_stat_failure_path == path) {
        errno = library_stat_failure; return -1;
    }
    return __real_lstat(path, info);
}
#endif

static std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
static void write(const fs::path& path, const std::string& value) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary); output << value;
    assert(output.good());
}
static void use_unified_footer_layout(const fs::path& card) {
    const auto path = card / "PicoPage/settings.toml";
    auto config = fs::exists(path) ? read(path) : std::string("schema_version=1\n");
    const std::string keys = "fullscreen_reading=false\noriginal_epub=false\n";
    if (config.find(keys) != std::string::npos) return;
    const std::string header = "[reader]\n";
    const auto reader = config.find(header);
    if (reader == std::string::npos) config += header + keys;
    else config.insert(reader + header.size(), keys);
    write(path, config);
}
static void opened(ReaderApp& app, const std::string& book) {
    if (!app.open_book(book)) { std::cerr << "Open failed: " << app.status() << '\n'; std::abort(); }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (app.content_busy()) {
        if (app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body) break;
        if (app.pending_frame() && app.pending_frame()->purpose != FramePurpose::Body) app.complete_frame(true);
        app.poll_background();
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
}
static int dictionary_panel_top(const ReaderApp& app) {
    for (int y = 0; y < 1216; ++y) if (app.canvas().pixel(0, y) == 1) return y ? y + 1 : 0;
    assert(false); return 0;
}

static bool same_outside_source_row(const std::vector<std::uint8_t>& shown, const std::vector<std::uint8_t>& expected) {
    if (shown.size() != expected.size()) return false;
    for (std::size_t index = 0; index < shown.size(); ++index) {
        const auto y = index / 342;
        if ((y <= 1056 || y >= 1128) && shown[index] != expected[index]) return false;
    }
    return true;
}

static bool sleep_frame(ReaderApp& app) {
    if (!app.begin_sleep()) return false;
    if (app.pending_frame()) app.complete_frame(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!app.prepare_sleep()) {
        if (!app.sleep_pending()) return false;
        app.poll_background();
        if (app.pending_frame()) app.complete_frame(true);
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!app.sleep_pending());
    return true;
}
#define present() present_at(__LINE__)
#define check_remote() check_remote_at(__LINE__)
#define sync_view() sync_view_at(__LINE__)
struct Driver {
    ReaderApp& app;
    std::uint64_t sequence = 0;
    std::function<void(const Frame&)> frame_observer = {};
    void key(Input key) {
        ++sequence;
        app.input({{sequence, Phase::Begin, key}, false, 0, 0});
        app.input({{sequence, Phase::End, key}, false, 0, 0});
    }
    void tap(int x, int y) {
        ++sequence;
        app.input({{sequence, Phase::Begin, Input::TouchCenter}, true, x, y});
        app.input({{sequence, Phase::End, Input::TouchCenter}, true, x, y});
    }
    void drag(int x, int y, AppInput::TouchBounds bounds) {
        ++sequence;
        AppInput input{{sequence, Phase::Begin, Input::TouchCenter}, true, x, y};
        input.touch_bounds = bounds;
        app.input(input);
        input.event.phase = Phase::End;
        app.input(input);
    }
    void swipe(bool next, int x = 300, int y = 480, bool queued = false) {
        using namespace pico_page::platform;
        using namespace pico_page::input;
        const Event begin{EventKind::Touch, EventPhase::Begin, ++sequence, x, y, 1000};
        const Event end{EventKind::Touch, EventPhase::End, sequence, x + (next ? -100 : 100), y, 651000};
        const auto gesture = released_gesture(begin, end);
        assert(gesture == (next ? ReleasedGesture::Next : ReleasedGesture::Previous));
        AppInput input{{sequence, Phase::Begin, next ? Input::Next : Input::Previous}, false, x, y, queued};
        app.input(input);
        input.event.phase = Phase::End;
        app.input(input);
    }
    void hold(int x, int y) {
        ++sequence;
        app.input({{sequence, Phase::Begin, Input::TouchCenter}, true, x, y, false, true});
        app.input({{sequence, Phase::End, Input::TouchCenter}, true, x, y, false, true});
    }
    void input_during_refresh(Input key, bool touch = false, int x = 0, int y = 0) {
        ++sequence;
        app.input({{sequence, Phase::Begin, key}, touch, x, y, true});
        app.input({{sequence, Phase::End, key}, touch, x, y, true});
    }
    void present_at(int line) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!app.pending_frame() && app.view() == View::Loading && app.content_busy()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!app.pending_frame()) { std::cerr << "No frame to present at line " << line << '\n'; std::abort(); }
        while (app.pending_frame()) {
            while (app.pending_frame()) {
                while (!app.prepare_frame()) {
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (frame_observer) frame_observer(*app.pending_frame());
                app.complete_frame(true);
            }
            if (app.save_due()) app.save_progress();
            while (app.save_busy()) {
                app.poll_background();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        while (std::string_view(app.background_state()) == "library-scan") {
            app.poll_background();
            if (app.pending_frame()) {
                assert(app.prepare_frame());
                if (frame_observer) frame_observer(*app.pending_frame());
                app.complete_frame(true);
            }
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (app.view() == View::Onboarding) {
            tap(300, 1120);
            assert(app.pending_frame());
            present_at(line);
        }
    }
    void complete_content() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.content_busy()) {
            app.poll_background();
            if (app.pending_frame()) present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void present_pagination_footer() {
        const auto& frame = app.pending_frame();
        assert(frame && frame->purpose == FramePurpose::Overlay && frame->refresh == RefreshIntent::Content &&
               frame->changed_pixels_only && frame->preserves_input_targets && frame->region);
        const auto& region = *frame->region;
        assert(region.x == 0 && region.y == 1128 && region.width == 540 && region.height == 88);
        present();
    }
    void close() {
        if (app.view() == View::Tools) tap(342, 500);
        else if (app.view() == View::Typography) {
            for (const int strip_y : {492, 548, 580, 648}) {
                tap(628, strip_y);
                if (app.pending_frame() || app.view() != View::Typography) break;
            }
        }
        else if (app.view() == View::Contents) tap(628, 322);
        else if (app.view() == View::Refresh) tap(628, 474);
        else if (app.view() == View::Sync) {
            tap(628, 584);
            if (!app.pending_frame()) tap(100, 800);
        }
        else if (app.view() == View::Error || app.view() == View::Confirmation || app.view() == View::UsbTransfer) tap(100, 1100);
        else tap(60, 50);
    }
    void refresh() {
        const auto view = app.view();
        const auto pixels = app.canvas().pixels();
        const auto record = app.saved_record();
        key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
        assert(app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!app.pending_frame()->changed_pixels_only);
        const auto token = app.pending_frame()->token;
        key(Input::K2);
        assert(app.pending_frame()->token == token);
        present();
        assert(app.view() == view && app.canvas().pixels() == pixels && app.saved_record() == record);
        assert(!app.pending_frame());
    }
    void portal(PortalStatus status) {
        status.generation = app.portal_generation();
        app.show_portal(status);
    }
    void sync_view_at(int line) {
        tap(342, 500);
        if (app.view() != View::Tools) std::cerr << "Missing tools at line " << line << " view=" << static_cast<int>(app.view()) << "\n";
        assert(app.view() == View::Tools); present();
        tap(342, 1140); assert(app.view() == View::Sync); present();
    }
    NetworkOperation check_remote_at(int line) {
        tap(504, 1164); present();
        auto request = app.take_network_request();
        if (!request) std::cerr << "Missing sync request at line " << line << "\n";
        assert(request && request->request.method == "GET");
        return *request;
    }
    void typography() {
        tap(342, 500); assert(app.view() == View::Tools); present(); refresh();
        tap(205, 1140); assert(app.view() == View::Typography); present();
    }
};

static void network_setup_test(const fs::path& root, const fs::path& fixtures, bool async) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    const auto network_file = root / "PicoPage/network.toml", account_file = root / "PicoPage/sync.toml";
    ReaderApp app(root.string(), "setup-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto letter = [&](char c) {
        const std::string rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
        const int lefts[] = {40, 73, 140};
        for (int row = 0; row < 3; ++row)
            if (const auto column = rows[row].find(c); column != std::string::npos)
                return driver.tap(lefts[row] + 67 * static_cast<int>(column), 860 + 100 * row);
        std::abort();
    };
    const auto type = [&](const std::string& text) {
        for (const char c : text) letter(c);
        app.poll_background(); driver.present();
    };
    std::vector<provision::SavedWifi> saved; std::optional<provision::SavedWifi> pinned; std::string error;

    driver.tap(600, 50); driver.present(); driver.tap(300, 180); driver.present();
    driver.tap(300, 570); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(300, 740); assert(!app.pending_frame() && !app.take_wifi_request());
    driver.tap(300, 590); driver.present();
    auto scan = app.take_wifi_request();
    assert(scan && scan->kind == WifiOperation::Kind::Scan);
    app.complete_wifi(scan->id, {{"Office-2.4", -40, false}, {"Guest", -60, true}}, ""); driver.present();
    driver.tap(300, 220); driver.present(); assert(app.view() == View::TextEntry && app.keyboard_visible());
    driver.tap(579, 1160); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());

    const auto empty = app.canvas().pixels();
    driver.tap(40, 860);
    assert(!app.pending_frame() && app.canvas().pixels() == empty);
    driver.input_during_refresh(Input::TouchCenter, true, 107, 860);
    driver.key(Input::K1); driver.key(Input::K3);
    app.poll_background(true);
    assert(!app.pending_frame() && app.view() == View::TextEntry);
    app.poll_background();
    assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->region);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present(); assert(app.canvas().pixels() != empty);
    driver.tap(174, 860); app.poll_background();
    assert(app.pending_frame() && app.pending_frame()->region->y == 104 && app.pending_frame()->region->height == 416);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present();
    driver.tap(579, 1160); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());
    driver.drag(241, 860, {241, 860, 330, 860}); app.poll_background(); assert(!app.pending_frame());
    driver.tap(74, 1160);
    assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 796);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present();
    for (int digit = 0; digit < 5; ++digit) driver.tap(40 + 67 * digit, 860);
    app.poll_background(); driver.present();
    driver.tap(74, 1160); driver.present();
    driver.tap(57, 1060);
    assert(app.pending_frame() && app.pending_frame()->changed_pixels_only);
    driver.present();
    driver.tap(40, 860); driver.present();
    driver.tap(57, 1108); assert(!app.pending_frame());
    driver.tap(57, 1060); driver.present();
    letter('w'); driver.present();
    letter('q'); letter('z'); driver.tap(627, 1060);
    app.poll_background(); driver.present();
    driver.refresh();
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::WifiSettings);
    auto join = app.take_wifi_request();
    assert(join && join->kind == WifiOperation::Kind::Join && !join->targets.automatic && join->targets.networks.size() == 1);
    assert(join->targets.networks[0].ssid == "Office-2.4" && join->targets.networks[0].password == "qwe12345QWq");
    assert(!fs::exists(network_file));
    driver.tap(300, 1040); driver.present();
    assert(app.view() == View::TextEntry && join->cancelled->load());
    app.complete_wifi(join->id, {}, ""); assert(!app.pending_frame() && !fs::exists(network_file));
    for (int i = 0; i < 4; ++i) driver.tap(627, 1060);
    app.poll_background(); driver.present();
    driver.tap(579, 1160); assert(!app.pending_frame() && app.view() == View::TextEntry);
    driver.tap(74, 1160); driver.present();
    driver.tap(308, 860); assert(!app.pending_frame());
    driver.input_during_refresh(Input::TouchCenter, true, 579, 1160);
    driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].password == "qwe12345");
    app.complete_wifi(join->id, {}, "无法连接「Office-2.4」，密码可能不正确。", LinkFailure::Password);
    driver.present(); assert(app.view() == View::WifiSettings && !fs::exists(network_file));
    driver.tap(300, 920); driver.present(); assert(app.view() == View::TextEntry);
    driver.tap(579, 1160); driver.present();
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].password == "qwe12345");
    app.show_wifi({1, WifiPhase::Connected, "Office-2.4", "", false}); app.poll_background();
    assert(!app.pending_frame() && !fs::exists(network_file));
    app.complete_wifi(join->id, {}, ""); driver.present();
    app.show_wifi({2, WifiPhase::Offline, "", "", false}); app.poll_background();
    assert(provision::load_networks(root.string(), saved, error) && saved.size() == 1 &&
           saved[0].ssid == "Office-2.4" && saved[0].password == "qwe12345" && saved[0].last_connected > 0);
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);

    driver.tap(300, 1040); driver.present(); assert(app.view() == View::WifiSettings);
    for (int y = 1056; y < 1100; ++y)
        for (int x = 36; x < 648; ++x) assert(app.canvas().pixel(x, y) == 15);
    driver.tap(300, 590); driver.present();
    scan = app.take_wifi_request(); assert(scan);
    app.complete_wifi(scan->id, {}, ""); driver.present();
    driver.tap(300, 770); driver.present(); assert(app.view() == View::TextEntry);
    type("cafe");
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::TextEntry);
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].ssid == "cafe" && join->targets.networks[0].password.empty());
    driver.tap(300, 1040); driver.present(); assert(app.view() == View::TextEntry && join->cancelled->load());
    for (int i = 0; i < 64; ++i) letter('a');
    letter('a');
    app.poll_background(); driver.present();
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].ssid == "cafe" && join->targets.networks[0].password == std::string(64, 'a'));
    app.complete_wifi(join->id, {}, "找不到名为「cafe」的网络。", LinkFailure::NotNearby); driver.present();
    assert(provision::load_networks(root.string(), saved, error) && saved.size() == 1);
    driver.tap(300, 1040); driver.present(); driver.tap(300, 770); driver.present(); type("cafe");
    driver.tap(579, 1160); driver.present(); driver.tap(579, 1160); driver.present();
    join = app.take_wifi_request(); assert(join && join->targets.networks[0].password.empty());
    app.complete_wifi(join->id, {}, "无法连接「cafe」，密码可能不正确。", LinkFailure::Password); driver.present();
    driver.tap(300, 920); driver.present(); assert(app.view() == View::TextEntry && !app.take_wifi_request());
    driver.tap(60, 50); driver.present(); driver.tap(60, 50); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(300, 770); driver.present(); type("cafe");
    driver.tap(579, 1160); driver.present();
    for (int i = 0; i < 64; ++i) letter('z');
    app.poll_background(); driver.present();
    driver.tap(579, 1160); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());
    driver.tap(60, 50); driver.present(); driver.tap(60, 50); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(60, 50); driver.present(); driver.tap(60, 50); driver.present();
    driver.tap(300, 310); driver.present(); assert(app.view() == View::SyncSettings);

    driver.tap(300, 620); assert(!app.pending_frame() && !app.take_network_request());
    driver.tap(300, 310); driver.present(); assert(app.view() == View::TextEntry);
    type("reader");
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(300, 410); driver.present();
    type("secret");
    driver.tap(579, 1160); driver.present();
    driver.tap(300, 620); driver.present();
    auto check = app.take_network_request();
    assert(check && check->request.method == "GET" && check->request.url == std::string(provision::default_endpoint) + "/users/auth");
    assert(check->targets.automatic && check->targets.networks.size() == 1 && check->targets.networks[0].ssid == "Office-2.4");
    bool keyed = false;
    for (const auto& header : check->request.headers)
        keyed |= header.first == "x-auth-key" && header.second == "5ebe2294ecd0e0f08eab7690d2a6ee69";
    assert(keyed && !fs::exists(account_file));
    app.complete_network(check->id, 401, "{}", ""); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file) && !network::live(check->session));
    driver.tap(300, 620); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 0, "", "附近没有已保存的网络。", LinkFailure::NotNearby); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file));
    driver.tap(300, 620); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    sync::Config account;
    assert(sync::load_config(root.string(), account, error) && account.endpoint == provision::default_endpoint &&
           account.username == "reader" && account.userkey == "5ebe2294ecd0e0f08eab7690d2a6ee69" &&
           account.device_id == "setup-test");
    const auto account_bytes = read(account_file);
    driver.tap(300, 620); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    assert(read(account_file) == account_bytes);

    opened(app, "Books/book.epub"); driver.present();
    const auto reading = *app.saved_record();
    driver.sync_view();
    auto query = driver.check_remote();
    assert(query.targets.automatic);
    app.complete_network(query.id, 200, R"({"progress":"/body[1]/DocFragment[9]/body[1]/p[77]/text()[1].0","percentage":0.42,"device":"Kindle"})", "");
    driver.present(); driver.complete_content();
    assert(app.view() == View::Sync && *app.saved_record() == reading);
    driver.tap(504, 1164); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == reading);

    driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Library);
    driver.tap(600, 50); driver.present();
    driver.tap(300, 180); driver.present(); driver.tap(300, 570); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(300, 390); driver.present(); driver.tap(300, 370); driver.present();
    assert(provision::load_selected_network(root.string(), pinned, error) && pinned && pinned->ssid == "Office-2.4");
    driver.tap(300, 180); driver.present();
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);
    driver.tap(300, 370); driver.present();
    driver.tap(60, 50); driver.present(); driver.tap(300, 490); driver.present();
    driver.tap(300, 230); driver.present(); driver.tap(300, 420); driver.present();
    driver.refresh();
    driver.tap(500, 1120); driver.present();
    assert(provision::load_networks(root.string(), saved, error) && saved.empty());
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);

    driver.tap(60, 50); driver.present(); driver.tap(60, 50); driver.present();
    assert(app.view() == View::Settings);
    driver.tap(300, 310); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(300, 740); driver.present(); assert(fs::exists(account_file));
    driver.tap(500, 1120); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file));

    write(account_file, "schema_version = 1\ndom_version = 20260812\nendpoint = \"https://example.invalid\"\n"
                        "username = \"读者ab\"\nuserkey = \"test-only-placeholder\"\ndevice_id = \"setup-test\"\n");
    write(network_file, "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    driver.tap(60, 50); driver.present(); driver.tap(300, 310); driver.present();
    driver.tap(300, 310); driver.present(); assert(app.view() == View::TextEntry);
    for (int i = 0; i < 3; ++i) driver.tap(627, 1060);
    app.poll_background(); driver.present();
    driver.tap(579, 1160); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(300, 410); driver.present();
    type("secret");
    driver.tap(579, 1160); driver.present();
    driver.tap(300, 620); driver.present();
    check = app.take_network_request();
    bool named = false;
    for (const auto& header : check->request.headers) named |= header.first == "x-auth-user" && header.second == "读";
    assert(check && named);
    driver.tap(300, 1040); driver.present();
    assert(app.view() == View::NetworkClosing && check->cancelled->load());
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    assert(app.view() == View::SyncSettings && read(account_file).find("读者ab") != std::string::npos);

    driver.tap(60, 50); driver.present(); driver.tap(300, 180); driver.present();
    driver.tap(300, 570); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(300, 740); driver.present();
    const auto kept = app.take_wifi_request();
    assert(kept && kept->kind == WifiOperation::Kind::Connect && kept->targets.automatic);
    app.complete_wifi(kept->id, {}, "");
    app.show_wifi({101, WifiPhase::Connected, "home", "", true}); driver.present();
    app.show_wifi({102, WifiPhase::Offline, "", "手动连接已暂停，点「立即连接」可恢复。", false}); driver.present();
    assert(network::live(kept->cancelled));
    driver.tap(300, 740); driver.present();
    const auto resumed = app.take_wifi_request();
    assert(resumed && resumed->kind == WifiOperation::Kind::Connect && kept->cancelled->load());
    app.stop_wifi();
}

static void storage_feedback_test(const fs::path& root, bool async) {
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
    write(root / "Books/keep.txt", "Original text");
    write(root / "Books/keep.txt.picopage/progress.json", "saved position");
    write(root / "Dictionaries/keep.ifo", "dictionary source");
    write(root / "PicoPage/cache/entry", "derived data");
    const auto settings = read(root / "PicoPage/settings.toml");
    ReaderApp app(root.string(), "storage-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.tap(600, 50); driver.present();
    driver.tap(300, 760);
    assert(app.view() == View::Loading && app.pending_frame());
    driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings);
    driver.refresh();
    const auto keep = [&] {
        assert(read(root / "PicoPage/settings.toml") == settings);
        assert(read(root / "Books/keep.txt") == "Original text");
        assert(read(root / "Books/keep.txt.picopage/progress.json") == "saved position");
        assert(read(root / "Dictionaries/keep.ifo") == "dictionary source");
    };
    driver.tap(300, 1120); app.poll_background();
    assert(app.view() == View::Loading && fs::exists(root / "PicoPage/cache/entry"));
    driver.present();
    driver.tap(550, 1160); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "已取消清理，部分缓存可能已删除");
    keep();
    ContentJob::delay_starts_for_test(ContentJob::Kind::ClearCache, std::chrono::seconds(1));
    driver.tap(300, 1120); driver.present(); app.poll_background();
    assert(app.content_busy()); driver.refresh();
    driver.tap(550, 1160); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    ContentJob::delay_starts_for_test(ContentJob::Kind::ClearCache, std::chrono::milliseconds(0));
    keep();
    ContentJob::fail_starts_for_test(ContentJob::Kind::ClearCache, 1, ContentJob::StartFailure::TaskCreate);
    driver.tap(300, 1120); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "暂时无法开始，请稍后重试");
    keep();
    driver.tap(300, 1120); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && !fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "缓存已清理，书籍、设置和阅读进度保留");
    keep();
    write(root / "PicoPage/cache/entry", "derived data");
    driver.tap(300, 1120); assert(app.pending_frame()); app.complete_frame(false); driver.present();
    driver.complete_content();
    assert(fs::exists(root / "PicoPage/cache/entry"));
    keep();
}

static void help_test(const fs::path& root, const fs::path& fixtures, bool async, bool with_book) {
    ReaderApp app(root.string(), "help-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    if (with_book) {
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        opened(app, "Books/book.epub"); driver.present();
        driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Library);
    }
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    const auto recent = read(root / "PicoPage/data/last-book.txt");
    driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
    driver.tap(300, 948); driver.present(); assert(app.view() == View::Help);
    const auto first = app.canvas().pixels();
    driver.key(Input::K1); driver.tap(60, 1160); assert(!app.pending_frame());
    graphics::Font fallback; assert(fallback.open_fallback());
    for (std::size_t index = 0; index < kHelpPages.size(); ++index) {
        const auto& page = kHelpPages[index];
        for (const auto text : {page.title, page.sections[0].title, page.sections[0].body,
                              page.sections[1].title, page.sections[1].body, page.sections[2].title, page.sections[2].body})
            for (const auto scalar : graphics::decode_utf8(text)) assert(fallback.contains(scalar));
        for (int y = 1100; index != 3 && y < 1119; ++y)
            for (int x = 24; x < 660; ++x)
                if (app.canvas().pixel(x, y) != 15) {
                    std::cerr << "Help page " << index + 1 << " overlaps the pager at " << x << ',' << y << '\n';
                    std::abort();
                }
        if (index == 2 || index == 3) {
            const auto original = app.canvas().pixels();
            driver.tap(index == 2 ? 60 : 600, index == 2 ? 350 : 400); driver.present();
            assert(app.canvas().pixels() != original && app.view() == View::Help);
            if (index == 2) {
                for (const int x : {235, 236, 448}) {
                    driver.tap(x, 929); driver.present();
                    const int selected = x < 236 ? 0 : x < 448 ? 1 : 2;
                    for (int cell = 0; cell < 3; ++cell)
                        assert(app.canvas().pixel(32 + cell * 212, 850) == (cell == selected ? 1 : 15));
                }
            }
            if (index == 3) {
                for (const auto& cycle : {std::pair<int, int>{100, 5}, {600, 3}}) {
                    driver.tap(cycle.first, 1160); driver.present();
                    const auto selected = app.canvas().pixels();
                    for (int step = 0; step < cycle.second; ++step) {
                        driver.tap(cycle.first, 1160); driver.present();
                    }
                    assert(app.canvas().pixels() == selected);
                    for (int step = 0; step < cycle.second - 2; ++step) {
                        driver.tap(cycle.first, 1160); driver.present();
                    }
                    assert(app.canvas().pixel(cycle.first, 1140) == 15);
                    driver.refresh();
                    assert(app.canvas().pixel(cycle.first, 1140) == 15);
                    driver.tap(cycle.first, 1160); driver.present();
                    assert(app.canvas().pixel(cycle.first, 1140) == 1);
                }
            }
        }
        driver.refresh();
        const auto pixels = app.canvas().pixels();
        driver.input_during_refresh(Input::K3); driver.input_during_refresh(Input::TouchCenter, true, 600, 1160);
        assert(!app.pending_frame() && app.canvas().pixels() == pixels);
        assert(app.saved_record() == saved && !app.take_network_request());
        assert(app.take_portal_action() == PortalAction::None && app.take_usb_transfer_action() == UsbTransferAction::None);
        if (index + 1 < kHelpPages.size()) {
            if (index == 3) driver.key(Input::K3);
            else if (index % 2) driver.tap(600, 1160); else driver.swipe(true);
            assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
            driver.present(); assert(app.canvas().pixels() != pixels);
        }
    }
    driver.key(Input::K3); driver.tap(600, 1160); assert(!app.pending_frame());
    for (std::size_t index = 1; index < kHelpPages.size(); ++index) {
        if (kHelpPages.size() - index == 3) driver.key(Input::K1);
        else if (index % 2) driver.tap(60, 1160); else driver.swipe(false);
        driver.present(); assert(app.view() == View::Help);
    }
    assert(app.canvas().pixels() == first && app.saved_record() == saved);
    assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
    assert(read(root / "PicoPage/data/last-book.txt") == recent);
    driver.key(Input::K3); driver.present();
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
    driver.tap(300, 948); driver.present(); assert(app.canvas().pixels() == first);
    assert(app.show_power_menu()); driver.present(); driver.tap(300, 1120); driver.present();
    assert(app.view() == View::Help && app.canvas().pixels() == first && app.saved_record() == saved);
    if (!with_book) assert(!fs::exists(root));
}

static void content_font_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    const std::string folder = "歡龘abc", book = "Books/" + folder + "/book.epub";
    std::vector<std::uint8_t> header;
    const auto crop = [](const graphics::Canvas& canvas, int x, int y, int width, int height) {
        std::vector<std::uint8_t> pixels;
        for (int row = y; row < y + height; ++row)
            for (int column = x; column < x + width; ++column) pixels.push_back(canvas.pixel(column, row));
        return pixels;
    };
    for (const std::string mode : {"valid", "missing", "corrupt"}) {
        const auto card = root / mode;
        fs::create_directories(card / "Books" / folder); fs::create_directories(card / "Fonts");
        fs::copy_file(fixtures / "valid.epub", card / book);
        fs::copy_file(fixtures / "valid.epub", card / "Books" / folder / "global.epub");
        if (mode == "valid") fs::copy_file(font, card / "Fonts/Library.ttf");
        if (mode == "corrupt") write(card / "Fonts/Library.ttf", "invalid font");
        fs::copy_file(fs::path(__FILE__).parent_path().parent_path() /
                      "firmware/components/reader_graphics/fonts/PicoPageFallback.otf", card / "Fonts/Book.otf");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Library.ttf'\n[library]\nview='list'\n");
        FileStore store(card.string()); std::string error;
        const auto snapshot = store.settings_snapshot(book);
        auto settings = snapshot.config.settings; settings.font = "Fonts/Book.otf";
        assert(store.apply_settings(snapshot, settings, true, error) == StoreStatus::Ok);
        const auto config = read(card / "PicoPage/settings.toml");
        ReaderApp app(card.string(), "content-font", true, async); Driver d{app};
        assert(app.initialize()); d.present();
        graphics::Font expected_font;
        const auto caches = app.cache_usage();
        assert(caches.library_glyph_bytes <= 128U * 1024 && caches.library_advances <= 1024);
        assert(!caches.library_glyph_bytes);
        if (mode == "valid") assert(caches.body_glyph_bytes > 0);
        assert(mode == "valid" ? expected_font.open(font.string()) : expected_font.open_fallback());
        assert(expected_font.set_pixel_size(28));
        graphics::Canvas expected;
        int above_baseline = 0, glyph_rows = 0;
        assert(expected_font.ink_rows(U'中', above_baseline, glyph_rows) && glyph_rows > 0);
        const int row_middle = 202 + 110 / 2;
        int x = 36;
        for (const auto c : graphics::decode_utf8(folder)) {
            assert(expected_font.draw(expected, c, x, row_middle + above_baseline - glyph_rows / 2));
            x += expected_font.advance(c);
        }
        const auto label = crop(expected, 36, 232, 300, 65);
        assert(crop(app.canvas(), 36, 232, 300, 65) == label);
        const auto current_header = crop(app.canvas(), 0, 0, 684, 104);
        if (header.empty()) header = current_header;
        else assert(current_header == header);
        d.refresh();
        opened(app, book); d.present();
        assert(!app.cache_usage().library_glyph_bytes);
        const auto body = crop(app.canvas(), 0, 104, 684, 900);
        const auto saved = app.saved_record();
        d.tap(342, 500); d.present(); d.tap(68, 1150); d.present();
        assert(app.view() == View::Contents);
        graphics::Font book_font; assert(book_font.open_fallback() && book_font.set_pixel_size(28));
        EpubDocument document; assert(document.open((card / book).string(), error));
        expected.clear(1);
        const auto metrics = book_font.metrics();
        const int baseline = 538 + (97 - metrics.ascender - metrics.descender) / 2 + metrics.ascender;
        x = 36;
        for (const auto c : graphics::decode_utf8(document.toc().front().label)) {
            assert(book_font.draw(expected, c, x, baseline, 15, true)); x += book_font.advance(c);
        }
        assert(crop(app.canvas(), 36, 538, 300, 90) == crop(expected, 36, 538, 300, 90));
        d.close(); d.present();
        assert(app.view() == View::Reading && crop(app.canvas(), 0, 104, 684, 900) == body);
        assert(app.saved_record() == saved);
        d.tap(342, 500); d.present(); d.tap(50, 50); d.present();
        assert(app.view() == View::Library);
        assert(crop(app.canvas(), 36, 482, 300, 65) == label);
        assert((app.cache_usage().library_glyph_bytes > 0) == (mode == "valid"));
        assert(read(card / "PicoPage/settings.toml") == config);
        if (mode == "valid") {
            const auto check_sleep_chapter = [&](graphics::Font& chapter_font) {
                assert(sleep_frame(app)); d.present();
                assert(chapter_font.set_pixel_size(22));
                expected.clear(1);
                int chapter_x = 364;
                for (const auto scalar : graphics::decode_utf8(document.toc().front().label)) {
                    assert(chapter_font.draw(expected, scalar, chapter_x, 1064 + chapter_font.metrics().ascender, 15));
                    chapter_x += chapter_font.advance(scalar);
                }
                assert(crop(app.canvas(), 364, 1064, 284, 40) == crop(expected, 364, 1064, 284, 40));
                app.wake(); d.present(); d.complete_content();
            };
            opened(app, book); d.present();
            check_sleep_chapter(book_font);
            opened(app, "Books/" + folder + "/global.epub"); d.present();
            assert(!app.cache_usage().library_glyph_bytes);
            check_sleep_chapter(expected_font);
            d.tap(342, 500); d.present(); d.tap(50, 50); d.present();
            assert(sleep_frame(app)); d.present(); app.wake(); d.present();
            assert(app.view() == View::Library && crop(app.canvas(), 36, 482, 300, 65) == label);
        }
        assert(app.prepare_usb_transfer());
        const auto released = app.cache_usage();
        assert(!released.library_glyph_bytes && !released.library_glyphs && !released.library_advances);
    }
}

static void original_layout_test(const fs::path& fixtures, const fs::path& font) {
    EpubDocument document;
    Chapter chapter;
    std::string error;
    assert(document.open((fixtures / "original-layout.epub").string(), error));
    assert(document.load_chapter(0, chapter, error, ChapterLoad::Original));
    graphics::Font body;
    assert(body.open(font.string()));
    graphics::LayoutSpec spec;
    spec.original_epub = true;
    const auto page = plan_content(body, chapter, 0, spec, true);
    assert(page.error.empty() && page.images.size() == 2);
    const auto& banner = page.images.front();
    assert(banner.x == 0 && banner.width == 684 && banner.y == spec.top && banner.height == 342);
    const auto line_of = [&](char32_t scalar) -> const graphics::TextLine& {
        const auto offset = chapter.text.find(scalar);
        const auto found = std::find_if(page.lines.begin(), page.lines.end(),
            [&](const auto& line) { return line.start <= offset && offset < line.end; });
        assert(found != page.lines.end());
        return *found;
    };
    const auto glyph = [&](char32_t scalar) -> const graphics::PositionedGlyph& {
        const auto found = std::find_if(page.glyphs.begin(), page.glyphs.end(),
            [&](const auto& item) { return item.scalar == scalar; });
        assert(found != page.glyphs.end());
        return *found;
    };
    assert(line_of(U'山').top == line_of(U'第').bottom);
    assert(line_of(U'丙').top == line_of(U'甲').bottom);
    assert(line_of(U'庚').top == line_of(U'戊').bottom);
    assert(line_of(U'甲').bottom - line_of(U'甲').top == spec.font_px);
    assert(glyph(U'甲').x == spec.left + 2 * spec.font_px && glyph(U'丙').x == spec.left);
    const auto& photo = page.images.back();
    assert(photo.x == spec.left && photo.width == spec.width && photo.height == spec.width / 2 &&
           photo.y == line_of(U'庚').bottom);
    spec.bleed_to_screen_top = true;
    const auto fullscreen = plan_content(body, chapter, 0, spec, true);
    assert(fullscreen.images.size() == 2 && fullscreen.images.front().y == 0 && fullscreen.images.front().height == 342);
    assert(fullscreen.images.back().y == photo.y - spec.top);
    Chapter long_text;
    assert(document.load_chapter(1, long_text, error, ChapterLoad::Reading));
    graphics::LayoutSpec reading;
    const auto filled = plan_content(body, long_text, 0, reading, true);
    const auto natural = graphics::layout_page(body, long_text.text, 0, reading, true);
    assert(filled.error.empty() && filled.end == natural.end && filled.end < long_text.text.size());
    assert(filled.lines.front().top == natural.lines.front().top);
    assert(natural.lines.back().bottom < reading.top + reading.height &&
           filled.lines.back().bottom == reading.top + reading.height);
    assert(plan_content(body, long_text, 0, reading, false).end == filled.end);
}

static void original_epub_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "font-layout.epub", root / "Books/book.epub");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    {
        EpubDocument document;
        Chapter chapter;
        std::string error;
        assert(document.open((root / "Books/book.epub").string(), error));
        ContentCacheEntry original_entry;
        assert(load_content(store, document, 0, chapter, error, ChapterLoad::Original, 0, {}, &original_entry));
        assert(!original_entry.bytes.empty() && save_content_cache(store, original_entry));
        Chapter restored;
        ContentCacheEntry cached;
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(cached.from_disk && restored.text == chapter.text && restored.author_styles == chapter.author_styles);
        assert(restored.author_fonts.size() == chapter.author_fonts.size() &&
               restored.author_fonts.front().crc32 == chapter.author_fonts.front().crc32);
        const std::string current_revision = "content-original-v5", old_revision = "content-original-v4";
        assert(original_entry.name.find(current_revision) != std::string::npos);
        auto old_name = original_entry.name;
        old_name.replace(old_name.find(current_revision), current_revision.size(), old_revision);
        auto old_payload = original_entry.bytes.substr(0, original_entry.bytes.size() - 32);
        old_payload.replace(old_payload.find(current_revision), current_revision.size(), old_revision);
        old_payload += md5_hex(old_payload);
        assert(store.save_cache(old_name, old_payload) == StoreStatus::Ok);
        fs::remove(root / "PicoPage/cache" / original_entry.name);
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource,
                                  0, 0, restored, {}, nullptr, nullptr, true));
        assert(read(root / "PicoPage/cache" / old_name) == old_payload);
        assert(store.save_cache(original_entry.name, old_payload) == StoreStatus::Ok);
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource,
                                  0, 0, restored, {}, nullptr, nullptr, true));
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(!cached.from_disk && restored.author_styles == chapter.author_styles);
        assert(save_content_cache(store, cached));
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource, 0, 0, restored));
        write(root / "PicoPage/cache" / original_entry.name, "damaged original content");
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(!cached.from_disk && restored.author_styles == chapter.author_styles);
        bool stable = false;
        auto faces = prepare_embedded_fonts(store, document, chapter, stable);
        assert(stable && faces.faces.size() == 2 && faces.faces.front() && faces.faces.back());
        graphics::Font body;
        assert(body.open(font.string()));
        graphics::LayoutSpec spec;
        spec.original_epub = true;
        const auto page = plan_content(body, chapter, 0, spec, true, {}, &faces);
        assert(page.error.empty() && page.end == plan_content(body, chapter, 0, spec, false, {}, &faces).end);
        const auto glyph = [&](char32_t scalar) -> const graphics::PositionedGlyph& {
            const auto found = std::find_if(page.glyphs.begin(), page.glyphs.end(),
                [&](const auto& item) { return item.scalar == scalar; });
            assert(found != page.glyphs.end());
            return *found;
        };
        assert(glyph(U'一').font_slot == 1 && glyph(U'内').font_slot == 0 && glyph(U'甲').font_slot == 2);
        graphics::Canvas canvas;
        assert(graphics::render_page(canvas, body, page, 1, {}, &faces));
        assert(page.images.size() == 1);
        const auto image_key = page_image_cache_key(document.metadata().book_id, page, spec);
        auto moved_image = page;
        ++moved_image.images.front().y;
        assert(!image_key.empty() && image_key != page_image_cache_key(document.metadata().book_id, moved_image, spec));
        faces.clear();
        const auto cache = root / "PicoPage/cache/epub-fonts-v1";
        for (const auto& payload : fs::directory_iterator(cache))
            if (payload.file_size() == chapter.author_fonts.front().bytes)
                write(payload.path(), std::string(payload.file_size(), '\0'));
        faces = prepare_embedded_fonts(store, document, chapter, stable);
        assert(stable && faces.faces.size() == 2 && faces.faces.front() && faces.faces.front()->contains(U'一'));

        EpubDocument repeated;
        assert(repeated.open((fixtures / "font-reuse.epub").string(), error));
        ContentJob::Request request;
        request.root = root.string(); request.path = (fixtures / "font-reuse.epub").string();
        request.font = font.string(); request.identity = repeated.metadata(); request.layout = spec;
        request.book_index = repeated.verified_epub_index(); request.session = std::make_shared<PaginationSession>();
        request.offset = 1;
        const auto count_part = [&] {
            ContentJob job(request);
            assert(job.start()); job.wait();
            return std::move(job.result);
        };
        const auto first = count_part();
        assert(first.error.empty() && first.part_done && !first.starts.empty());
        const auto name = "epub-fonts-v1/" + request.identity.book_id + "-" + md5_hex(chapter.author_fonts.front().resource);
        const auto payload_path = root / "PicoPage/cache" / name;
        const auto payload = read(payload_path);
        assert(payload.size() == chapter.author_fonts.front().bytes);
        assert(store.save_cache(name, std::string(payload.size(), '\0')) == StoreStatus::Ok);
        request.chapter = 1;
        const auto retry = count_part();
        assert(retry.error.empty() && retry.starts.empty() && retry.offset == request.offset && !retry.part_done);
        const auto repaired = count_part();
        assert(repaired.error.empty() && repaired.part_done && repaired.starts == first.starts && repaired.offset == first.offset);
        assert(read(payload_path) == payload);
    }
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "original-epub", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    const std::string book = "Books/book.epub";
    opened(app, book); driver.present(); driver.complete_content();
    const auto saved = app.saved_record();
    assert(saved && !store.load_settings(book).settings.original_epub);
    constexpr int original_segment_x = 180, unified_segment_x = 504;
    constexpr int unified_panel_style_y = 672, original_panel_style_y = 728;
    const auto preview = [&](int segment_x) {
        driver.tap(342, 500); driver.present();
        assert(app.view() == View::Tools);
        driver.tap(205, 1140); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        const auto before = app.canvas().pixels();
        const int style_y = segment_x == original_segment_x ? unified_panel_style_y : original_panel_style_y;
        driver.tap(segment_x == original_segment_x ? unified_segment_x : original_segment_x, style_y);
        assert(!app.pending_frame() && app.canvas().pixels() == before);
        driver.tap(segment_x, style_y); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
    };
    preview(original_segment_x);
    driver.close(); driver.present();
    assert(app.saved_record() == saved && !store.load_settings(book).settings.original_epub);
    preview(original_segment_x);
    driver.tap(500, 1140); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_settings(book).settings.original_epub);
    assert(!store.load_settings().settings.original_epub && app.saved_record()->anchor == saved->anchor);
    const auto count_idle = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    count_idle();
    assert(app.book_pages());
    const auto total = app.book_pages()->total;
    EpubDocument verified;
    std::string cache_error;
    assert(verified.open((root / book).string(), cache_error));
    Chapter persisted;
    assert(load_content_cache(store, verified.metadata().book_id, verified.spine().front().resource,
                              0, 0, persisted, {}, nullptr, nullptr, true));
    const auto pages = root / "PicoPage/cache/pages-original";
    const auto cache = fs::directory_iterator(pages)->path();
    auto old_pages = read(cache);
    const std::string current_revision = ":original-pagination-v6\n";
    assert(old_pages.find(current_revision) != std::string::npos);
    old_pages.replace(old_pages.find(current_revision), current_revision.size(), ":original-pagination-v5\n");
    old_pages.resize(old_pages.size() - 32);
    old_pages += md5_hex(old_pages);
    write(cache, old_pages);
    opened(app, book); driver.present(); driver.complete_content();
    assert(app.saved_record()->anchor == saved->anchor);
    count_idle();
    assert(app.book_pages() && app.book_pages()->total == total);
    assert(read(cache).find(current_revision) != std::string::npos);
    opened(app, book); driver.present(); driver.complete_content();
    assert(app.saved_record()->anchor == saved->anchor);
    count_idle();
    assert(app.book_pages() && app.book_pages()->total == total);
    preview(unified_segment_x);
    driver.tap(500, 1140); driver.present();
    assert(!store.load_settings(book).settings.original_epub && app.saved_record()->anchor == saved->anchor);

    const auto defaults = store.load_settings().settings;
    const int default_size = defaults.font_size_px == 40 ? 42 : 40;
    write(root / (book + ".picopage/settings.toml"),
          "schema_version = 1\nreader.original_epub = true\nreader.font_size_px = " + std::to_string(default_size) +
          "\nreader.line_height = 1.6\nreader.indent_chars = 0\nreader.fullscreen_reading = true\n");
    opened(app, book); driver.present(); driver.complete_content();
    driver.tap(342, 500); driver.present();
    driver.tap(205, 1140); driver.present(); driver.complete_content();
    assert(app.view() == View::Typography);
    driver.tap(180, 1164); driver.present(); driver.complete_content();
    const auto updated = store.load_settings().settings;
    assert(updated.font_size_px == default_size && updated.fullscreen_reading && updated.original_epub);
    assert(updated.line_height == defaults.line_height && updated.indent_chars == defaults.indent_chars);
    assert(store.load_settings(book).settings.original_epub);
}

static void typography_overrides_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    const std::string epub = "Books/book.epub", txt = "Books/book.txt";
    fs::create_directories(root / "Books");
    fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "valid.epub", root / epub);
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    write(root / txt, "The morning light came over the rooftops as the ferry headed out to sea. "
        "The water was still and the wind barely stirred the sails. Walking along the quiet deck, "
        "the passengers watched the town slide away behind them.\n");
    FileStore store(root.string());
    ReaderApp app(root.string(), "typography-overrides", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto apply = [&] {
        driver.tap(500, 1164); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
    };
    const auto body = [&] {
        const auto& canvas = app.canvas();
        return std::vector(canvas.data(), canvas.data() + 392 * canvas.stride());
    };
    opened(app, epub); driver.present(); driver.complete_content();
    const auto anchor = app.saved_record()->anchor;
    const auto author = body();
    driver.typography();
    driver.tap(304, 1024); driver.present(); driver.complete_content();
    assert(body() != author && store.load_settings(epub).settings.original_weight_adjustment == 0);
    apply();
    const auto heavier = body();
    assert(heavier != author && app.saved_record()->anchor == anchor);
    assert(store.load_settings(epub).settings.original_weight_adjustment == 1);

    driver.typography();
    driver.tap(504, 728); driver.present(); driver.complete_content();
    driver.tap(594, 1068); driver.present(); driver.complete_content();
    apply();
    auto settings = store.load_settings(epub).settings;
    assert(!settings.original_epub && settings.justify && settings.original_weight_adjustment == 1);
    driver.typography();
    driver.tap(180, 1164); driver.present(); driver.complete_content();
    auto defaults = store.load_settings().settings;
    assert(!defaults.original_epub && defaults.justify && defaults.original_weight_adjustment == 0);

    opened(app, epub); driver.present(); driver.complete_content();
    driver.typography();
    driver.tap(180, 672); driver.present(); driver.complete_content();
    apply();
    assert(body() == heavier && app.saved_record()->anchor == anchor);
    assert(store.load_settings(epub).settings.justify);
    driver.typography();
    driver.tap(180, 1164); driver.present(); driver.complete_content();
    defaults = store.load_settings().settings;
    assert(defaults.original_epub && defaults.justify && defaults.original_weight_adjustment == 1);

    opened(app, txt); driver.present(); driver.complete_content();
    const auto justified = body();
    driver.typography();
    driver.tap(594, 1068); driver.present(); driver.complete_content();
    apply();
    const auto left = body();
    assert(left != justified && !store.load_settings(txt).settings.justify);
    opened(app, txt); driver.present(); driver.complete_content();
    assert(body() == left);
}

static void fullscreen_reading_test(const fs::path& root, const fs::path& font) {
    const std::string book = "Books/sample.txt";
    std::string text;
    for (int i = 0; i < 100; ++i)
        text += "The morning light came over the rooftops. Along the river, the streets were beginning to stir.\n";
    write(root / book, text);
    fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    Anchor position;
    const auto contains_ink = [](const ReaderApp& app, int top, int bottom) {
        for (int y = top; y < bottom; ++y)
            for (int x = 36; x < 648; ++x)
                if (app.canvas().pixel(x, y) < 15) return true;
        return false;
    };
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "fullscreen", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        driver.key(Input::K3); driver.present();
        position = app.saved_record()->anchor;
        const auto ordinary = app.canvas().pixels();
        assert(!contains_ink(app, 24, 64) && !contains_ink(app, 1128, 1156));
        driver.typography(); driver.tap(504, 1068); driver.present();
        driver.close(); driver.present();
        assert(app.canvas().pixels() == ordinary && app.saved_record()->anchor == position);
        assert(!store.load_settings(book).settings.fullscreen_reading);
        driver.typography(); driver.tap(504, 1068); driver.present();
        driver.tap(500, 1140); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == position);
        assert(store.load_settings(book).settings.fullscreen_reading && !store.load_settings().settings.fullscreen_reading);
        assert(contains_ink(app, 24, 64) && contains_ink(app, 1128, 1156));
        const auto fullscreen = app.canvas().pixels();
        app.set_battery(75, true);
        assert(!app.pending_frame() && app.canvas().pixels() == fullscreen);
        assert(app.begin_sleep()); driver.present();
        assert(app.canvas().pixels() != fullscreen);
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == fullscreen && app.saved_record()->anchor == position);
        driver.tap(650, 1168); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor != position);
        driver.tap(34, 1168); driver.present();
        assert(app.saved_record()->anchor == position && app.canvas().pixels() == fullscreen);
    }
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "fullscreen", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor == position && contains_ink(app, 1128, 1156));
        driver.typography(); driver.tap(504, 1068); driver.present();
        driver.tap(500, 1140); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == position);
        assert(!store.load_settings(book).settings.fullscreen_reading);
        assert(!contains_ink(app, 24, 64) && !contains_ink(app, 1128, 1156));
    }
}

static void reading_defaults_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    const std::string epub = "Books/book.epub", txt = "Books/sample.txt";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "multi-part.epub", root / epub);
    std::string text;
    for (int i = 0; i < 100; ++i) text += "The morning light came over the rooftops.\n";
    write(root / txt, text);
    fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    const auto epub_settings = store.load_settings(epub).settings;
    const auto txt_settings = store.load_settings(txt).settings;
    assert(epub_settings.original_epub && epub_settings.fullscreen_reading);
    assert(!txt_settings.original_epub && txt_settings.fullscreen_reading);

    ReaderApp app(root.string(), "reading-defaults", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, txt); driver.present(); driver.complete_content();
    const auto marker_shown = [&] { return app.canvas().pixel(634, 4) < 15; };
    assert(app.view() == View::Reading && !marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(634, 50); driver.present();
    driver.close(); driver.present();
    assert(app.view() == View::Reading && marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(634, 50); driver.present();
    driver.close(); driver.present();
    assert(app.view() == View::Reading && !marker_shown());

    const int size = store.load_settings().settings.font_size_px;
    driver.typography(); driver.tap(628, 768); driver.present();
    driver.tap(180, 1164); driver.present(); driver.complete_content();
    const auto defaults = store.load_settings().settings;
    assert(defaults.font_size_px > size && defaults.original_epub && defaults.fullscreen_reading);
    assert(read(root / "PicoPage/settings.toml").find("original_epub = false") == std::string::npos);

    fs::copy_file(fixtures / "image-flow.epub", root / "Books/image.epub");
    opened(app, "Books/image.epub"); driver.present(); driver.complete_content();
    const auto image_ink = [&] { return app.canvas().pixel(100, 300) < 15; };
    assert(app.view() == View::Reading && image_ink());
    driver.tap(342, 500); driver.present();
    driver.tap(205, 1140); driver.present();
    assert(app.view() == View::Typography && image_ink() && !app.content_busy() && !app.pending_frame());
    driver.tap(628, 824); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Typography && image_ink());
    driver.close(); driver.present();

    fs::copy_file(fixtures / "original-layout.epub", root / "Books/bleed.epub");
    opened(app, "Books/bleed.epub"); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Reading && !marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(634, 50); driver.present();
    driver.close(); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Reading && marker_shown());
}

static void font_picker_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    const auto local_font = root / "Fonts/LXGWWenKai-Regular.ttf";
    for (int i = 0; i < 14; ++i) {
        const auto name = (i < 10 ? "0" : "") + std::to_string(i) +
            (i == 13 ? "-a-very-long-font-name-that-wraps-onto-two-lines.ttf" : ".ttf");
        fs::create_hard_link(local_font, root / "Fonts" / name);
    }
    write(root / "Fonts/z-broken.ttf", "not a font");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont_weight='bold'\n");
    const auto library_header = [&] {
        ReaderApp reference(root.string(), "font-picker", true, async); Driver driver{reference};
        assert(reference.initialize()); driver.present();
        assert(reference.view() == View::Library);
        const auto& canvas = reference.canvas();
        return std::vector(canvas.data(), canvas.data() + 104 * canvas.stride());
    }();
    fs::create_hard_link(local_font, root / "Fonts/NotoSansSC-Regular.otf");
    FileStore store(root.string());
    ReaderApp app(root.string(), "font-picker", true, async); Driver d{app};
    assert(app.initialize()); d.present();
    assert(app.view() == View::Library);
    assert(std::equal(library_header.begin(), library_header.end(), app.canvas().pixels().begin()));
    opened(app, "Books/book.epub"); d.present();
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    const auto config = read(root / "PicoPage/settings.toml");
    const auto original_size = store.load_settings("Books/book.epub").settings.font_size_px;
    d.typography();
    d.tap(628, 824); d.present();
    const auto typography = app.canvas().pixels();
    d.tap(180, 824); d.present();
    assert(app.view() == View::Typography && app.canvas().pixel(624, 849) == 1);
    const auto initial = app.canvas().pixels();
    d.refresh();
    d.tap(540, 1040); d.present();
    assert(std::equal(initial.begin(), initial.begin() + 500 * 342, app.canvas().pixels().begin()));
    d.tap(540, 1040); assert(!app.pending_frame());
    d.tap(300, 760); assert(!app.pending_frame());
    d.tap(300, 660); d.present();
    d.tap(500, 1140); assert(!app.pending_frame());
    assert(read(root / "PicoPage/settings.toml") == config);
    d.tap(150, 1140); d.present();
    assert(app.canvas().pixels() == typography);
    d.tap(180, 824); d.present();
    assert(app.canvas().pixels() == initial);
    d.tap(300, 660); d.present();
    assert(app.canvas().pixel(624, 669) == 1 && app.canvas().pixel(624, 849) == 15);
    d.tap(140, 1040); d.present();
    d.refresh();
    d.tap(540, 1040); d.present();
    assert(app.canvas().pixel(624, 669) == 1);
    d.tap(150, 1140); d.present();
    assert(app.canvas().pixels() == typography);
    d.tap(180, 824); d.present();
    d.tap(300, 660); d.present();
    d.tap(140, 1040); d.present();
    d.tap(500, 1140); d.present();
    assert(store.load_settings("Books/book.epub").settings.font == "Fonts/LXGWWenKai-Regular.ttf");
    assert(read(root / "PicoPage/settings.toml") == config);
    const auto confirmed = app.canvas().pixels();
    d.tap(180, 824); d.present();
    assert(app.canvas().pixel(624, 669) == 1);
    for (int i = 0; i < 3; ++i) { d.tap(140, 1040); d.present(); }
    d.tap(140, 1040); assert(!app.pending_frame());
    d.tap(300, 660); d.present();
    d.tap(150, 1140); d.present();
    assert(app.canvas().pixels() == confirmed);
    assert(app.saved_record() == saved && read(root / "Books/book.epub.picopage/progress.json") == progress);
    d.tap(500, 1130); d.present(); d.complete_content();
    const auto settings = store.load_settings("Books/book.epub").settings;
    assert(settings.font == "Fonts/12.ttf" && settings.font_weight == "regular" && settings.font_size_px == original_size + 2);
    assert(app.saved_record()->anchor == saved->anchor);
    assert(read(root / "PicoPage/settings.toml") == config);
    d.typography(); d.tap(180, 824); d.present();
    d.tap(150, 1140); d.present();
    d.close(); d.present();
    assert(app.view() == View::Reading);
}

static void font_picker_image_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "image-cover.epub", root / "Books/book.epub");
    const auto local_font = root / "Fonts/LXGWWenKai-Regular.ttf";
    fs::copy_file(font, local_font);
    for (int i = 0; i < 6; ++i)
        fs::create_hard_link(local_font, root / ("Fonts/Picker" + std::to_string(i) + ".ttf"));
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "font-picker-image", true, true); Driver d{app};
    assert(app.initialize()); d.present(); opened(app, "Books/book.epub"); d.present(); d.complete_content();
    const auto global_before = read(root / "PicoPage/settings.toml");
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    d.tap(342, 500); d.present();
    d.tap(205, 1140); d.present(); d.complete_content();
    assert(app.view() == View::Typography);
    d.tap(180, 768); d.present(); d.complete_content();
    assert(app.view() == View::Typography && !app.content_busy());
    const auto pixels = app.canvas().pixels();
    const auto decodes = graphics::image_decode_count();
    auto browse = [&](int x) {
        d.tap(x, 1040);
        assert(app.view() == View::Typography && !app.content_busy());
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        d.present();
        assert(graphics::image_decode_count() == decodes);
        assert(std::equal(pixels.begin(), pixels.begin() + 500 * app.canvas().stride(), app.canvas().pixels().begin()));
        assert(app.saved_record() == saved && read(root / "Books/book.epub.picopage/progress.json") == progress);
    };
    browse(540); d.refresh(); browse(140); browse(540);
    d.tap(300, 660);
    assert(app.view() == View::Loading && app.content_busy());
    d.present(); d.complete_content();
    const auto selected = app.canvas().pixels();
    const auto selected_decodes = graphics::image_decode_count();
    d.tap(140, 1040);
    assert(app.view() == View::Typography && !app.content_busy());
    d.present();
    assert(graphics::image_decode_count() == selected_decodes);
    assert(std::equal(selected.begin(), selected.begin() + 500 * app.canvas().stride(), app.canvas().pixels().begin()));
    d.tap(150, 1140); d.present(); d.complete_content();
    assert(app.view() == View::Typography);
    d.tap(628, 768); d.present(); d.complete_content();
    d.tap(304, 868); d.present(); d.complete_content();
    const auto draft_pixels = app.canvas().pixels();
    auto assert_draft = [&] {
        assert(app.view() == View::Typography);
        assert(std::equal(draft_pixels.begin() + 605 * app.canvas().stride(), draft_pixels.end(),
                          app.canvas().pixels().begin() + 605 * app.canvas().stride()));
        assert(app.saved_record() == saved);
        assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
        assert(read(root / "PicoPage/settings.toml") == global_before);
    };
    for (int mode = 0; mode < 4; ++mode) {
        d.tap(180, 768); d.present(); d.complete_content();
        if (mode == 1) ContentJob::delay_starts_for_test(ContentJob::Kind::Image, std::chrono::seconds(30));
        if (mode == 3) ContentJob::fail_starts_for_test(ContentJob::Kind::Image, 1, ContentJob::StartFailure::InternalMemory);
        d.tap(300, 760); d.present();
        if (mode == 1) app.poll_background();
        if (mode >= 2) d.complete_content();
        d.tap(mode == 1 ? 300 : 150, mode == 1 ? 400 : 1140); d.present();
        assert_draft();
        d.complete_content();
        assert_draft();
        assert(!app.pending_frame());
        ContentJob::delay_starts_for_test(ContentJob::Kind::Image, std::chrono::milliseconds{});
        const auto cancelled = app.canvas().pixels();
        d.refresh();
        assert(app.canvas().pixels() == cancelled && !app.content_busy());
    }
    d.close(); d.present(); d.complete_content();
    assert(app.view() == View::Reading && app.saved_record() == saved);
    assert(read(root / "PicoPage/settings.toml") == global_before);
}

static void layout_review_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    if (async) fs::copy_file(font, root / "Fonts/LXGWWenKai-Medium.ttf");
    for (const auto name : {"a", "b", "c"}) fs::copy_file(fixtures / "valid.epub", root / (std::string("Books/") + name + ".epub"));
    FileStore store(root.string()); std::string detail;
    assert(store.save_last_book("Books/b.epub", detail, 0) == StoreStatus::Ok);
    assert(store.save_last_book("Books/a.epub", detail, 1704067200) == StoreStatus::Ok);
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "layout-review", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    assert(app.can_long_press_at(300, 220));
    driver.tap(300, 480); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/b.epub"));
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/b.epub.picopage/progress.json");
    driver.typography();
    const auto regular = app.canvas().pixels();
    driver.tap(240, 868); assert(!app.pending_frame());
    driver.tap(304, 868); driver.present(); assert(app.canvas().pixels() != regular);
    driver.refresh(); driver.close(); driver.present();
    assert(app.saved_record() == saved && read(root / "Books/b.epub.picopage/progress.json") == progress);
    assert(store.load_settings("Books/b.epub").settings.font_weight == "regular");
    driver.typography(); driver.tap(304, 868); driver.present();
    driver.tap(500, 1130); driver.present(); driver.complete_content();
    assert(store.load_settings("Books/b.epub").settings.font_weight == "medium" && app.saved_record()->anchor == saved->anchor);
    if (async) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.poll_background(); app.background_step();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool native_cache = false;
        for (const auto& item : fs::directory_iterator(root / "PicoPage/cache/pages"))
            native_cache = native_cache || read(item.path()).find("Fonts/LXGWWenKai-Medium.ttf") != std::string::npos;
        assert(native_cache);
    }
    driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
    driver.tap(380, 384); driver.present();
    assert(store.load_settings().settings.library_sort == "name");
    driver.tap(380, 384); driver.present(); assert(store.load_settings().settings.library_sort == "name_desc");
    write(root / "PicoPage/settings.toml", "schema_version=9\n");
    driver.tap(380, 384); driver.present();
    assert(app.status() == "排序未保存，请检查 TF 卡或设置文件" && read(root / "PicoPage/settings.toml") == "schema_version=9\n");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='recent'\n");
    const auto library_root = root / "LibraryReview";
    fs::create_directories(library_root / "Books/z-folder");
    for (const auto name : {"a", "b", "c"})
        fs::copy_file(fixtures / "valid.epub", library_root / (std::string("Books/") + name + ".epub"));
    FileStore library_store(library_root.string());
    assert(library_store.save_last_book("Books/b.epub", detail, 0) == StoreStatus::Ok);
    assert(library_store.save_last_book("Books/a.epub", detail, 0) == StoreStatus::Ok);
    {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, async); Driver d{library};
        assert(library.initialize()); d.present();
        assert(!library.can_long_press_at(300, 480));
        d.tap(600, 50); d.present(); d.tap(300, 560); d.present();
        assert(library.view() == View::InputSettings);
        d.tap(300, 260); d.present();
        assert(library_store.load_settings().settings.library_folders == "recent");
        d.tap(60, 50); d.present(); d.tap(60, 50); d.present();
        assert(library.view() == View::Library && library.can_long_press_at(300, 480));
    }
    write(library_root / "PicoPage/data/recent-books.txt", "invalid");
    write(library_root / "PicoPage/data/recent-books.txt.bak", "invalid");
    write(library_root / "Books/c.epub.picopage/progress.json", progress);
    {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, async); Driver d{library};
        assert(library.initialize()); d.present();
        assert(!library.can_long_press_at(300, 480));
        d.tap(600, 50); d.present(); d.tap(300, 560); d.present();
        d.tap(300, 260); d.present();
        assert(library.status() == "最近阅读记录无法读取，暂按书名排序");
        d.tap(60, 50); d.present(); d.tap(60, 50); d.present();
        d.tap(300, 610); d.present(); d.complete_content();
        assert(library_store.load_last_book(detail) == std::optional<std::string>("Books/a.epub"));
        const auto last = library_root / "PicoPage/data/last-book.txt";
        const auto stamp = fs::file_time_type::clock::now() - std::chrono::hours(24);
        fs::last_write_time(last, stamp);
        const auto recorded_stamp = fs::last_write_time(last);
        const auto saved = library.saved_record();
        for (int i = 0; i < 2; ++i) { d.key(Input::K3); d.present(); d.complete_content(); }
        assert(fs::last_write_time(last) == recorded_stamp);
        assert(library.saved_record() && !(library.saved_record() == saved));
    }
    const auto canvas = [&] {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, false); Driver d{library};
        assert(library.initialize()); d.present();
        return library.canvas().pixels();
    };
    const auto with_primary = canvas();
    fs::rename(library_root / "Books/c.epub.picopage/progress.json", library_root / "Books/c.epub.picopage/progress.json.bak");
    assert(canvas() == with_primary);
    fs::create_directory(library_root / "Books/c.epub.picopage/progress.json");
    assert(canvas() != with_primary);
    fs::remove(library_root / "Books/c.epub.picopage/progress.json");
    assert(canvas() == with_primary);
    fs::remove(library_root / "Books/c.epub.picopage/progress.json.bak");
    assert(canvas() != with_primary);
    if (async) {
        fs::create_directories(library_root / "Fonts");
        write(library_root / "PicoPage/data/recent-books.txt", "PPRECENT1\n");
        write(library_root / "PicoPage/data/recent-books.txt.bak", "PPRECENT1\n");
        fs::copy_file(font, library_root / "Fonts/Legacy-Regular.ttf");
        fs::copy_file(font, library_root / "Fonts/Legacy-Bold.ttf");
        write(library_root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Legacy-Bold.ttf'\n");
        use_unified_footer_layout(library_root);
        ReaderApp legacy(library_root.string(), "legacy-weight", true, true); Driver d{legacy};
        assert(legacy.initialize()); d.present(); opened(legacy, "Books/b.epub"); d.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (legacy.background_due()) {
            legacy.poll_background(); legacy.background_step();
            if (legacy.pending_frame()) d.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool bold_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            bold_cache = bold_cache || read(item.path()).find("Fonts/Legacy-Bold.ttf") != std::string::npos;
        assert(bold_cache);
        d.typography(); d.tap(304, 868); d.present();
        d.tap(500, 1130); d.present(); d.complete_content();
        const auto medium_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (legacy.background_due()) {
            legacy.poll_background(); legacy.background_step();
            if (legacy.pending_frame()) d.present();
            assert(std::chrono::steady_clock::now() < medium_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool regular_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            regular_cache = regular_cache || read(item.path()).find("Fonts/Legacy-Regular.ttf") != std::string::npos;
        assert(regular_cache);
        fs::remove(library_root / "Books/b.epub.picopage/settings.toml");
        fs::remove(library_root / "Fonts/Legacy-Regular.ttf");
        write(library_root / "Books/weight.txt", "A plain text page for the unavailable weight notice.\n");
        for (const auto weight : {"medium", "light"}) {
            write(library_root / "PicoPage/settings.toml", std::string("schema_version=1\n[reader]\nfont='Fonts/Legacy-Bold.ttf'\nfont_weight='") + weight + "'\n");
            use_unified_footer_layout(library_root);
            ReaderApp unavailable(library_root.string(), "weight-unavailable", true, false); Driver check{unavailable};
            assert(unavailable.initialize()); check.present(); opened(unavailable, "Books/weight.txt"); check.present();
            assert(unavailable.status() == "所选字重不可用，保留字体原有字重");
        }
        fs::remove(library_root / "Fonts/Legacy-Bold.ttf");
        fs::copy_file(font, library_root / "Fonts/Legacy-Regular.ttf");
        fs::remove_all(library_root / "PicoPage/cache/pages");
        write(library_root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Legacy-Regular.ttf'\nfont_weight='bold'\n");
        use_unified_footer_layout(library_root);
        ReaderApp receiver(library_root.string(), "font-upload", true, true); Driver r{receiver};
        assert(receiver.initialize()); r.present();
        assert(receiver.prepare_portal()); r.present();
        r.portal({PortalPhase::Waiting, "PicoPage-0000", "12345678", "http://192.168.4.1", "", "", 0, ""}); r.present();
        fs::copy_file(font, library_root / "Fonts/Legacy-Bold.ttf");
        fs::copy_file(font, library_root / "Fonts/._Legacy-Bold.ttf");
        r.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); r.present();
        assert(receiver.view() == View::Library);
        opened(receiver, "Books/b.epub"); r.present();
        const auto upload_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (receiver.background_due()) {
            receiver.poll_background(); receiver.background_step();
            if (receiver.pending_frame()) r.present();
            assert(std::chrono::steady_clock::now() < upload_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool uploaded_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            uploaded_cache = uploaded_cache || read(item.path()).find("Fonts/Legacy-Bold.ttf") != std::string::npos;
        assert(uploaded_cache);
    }
}

static void release_review_test(const fs::path& root, const fs::path& fixtures, bool async) {
    fs::create_directories(root / "Books");
    ReaderApp app(root.string(), "release-review", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.tap(300, 620); assert(!app.pending_frame() && app.view() == View::Library);
    driver.tap(300, 350);
    driver.key(Input::K2);
    assert(app.pending_frame() && app.take_usb_transfer_action() == UsbTransferAction::None);
    driver.present();
    assert(app.take_usb_transfer_action() == UsbTransferAction::Start);
    driver.tap(300, 350);
    driver.tap(300, 790); driver.present(); assert(app.view() == View::Help);
    assert(app.take_usb_transfer_action() == UsbTransferAction::None);
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Library);
    driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
    driver.tap(300, 1030); driver.present(); assert(app.view() == View::About);
    driver.refresh();
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Library);
    driver.tap(300, 480); assert(app.take_portal_action() == PortalAction::Upload);
    driver.portal({PortalPhase::Closed, "", "", "", "设备热点没有启动，请重试。", "", 0, ""}); driver.present();
    assert(app.view() == View::Import && app.status() == "设备热点没有启动，请重试。");
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Library);

    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    opened(app, "Books/book.epub"); driver.present();
    driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
    driver.tap(342, 1046); driver.present(); driver.complete_content(); assert(app.view() == View::Reading);
    driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
    driver.tap(683, 1150);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
    driver.present(); driver.close(); driver.present(); driver.complete_content();

    const auto save = [&] {
        app.save_progress();
        while (app.save_busy()) { app.poll_background(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        if (app.pending_frame()) driver.present();
    };
    const auto saved = app.saved_record();
    const auto sidecar = root / "Books/book.epub.picopage";
    fs::remove_all(sidecar); write(sidecar, "not a directory");
    driver.key(Input::K3); driver.present(); driver.complete_content(); save();
    assert(app.view() == View::Error && app.saved_record() == saved);
    driver.tap(100, 1100); assert(app.view() == View::Reading); app.complete_frame(true);
    app.show_error("进度未保存。请重试。"); driver.present();
    driver.tap(500, 1120); driver.present(); assert(app.view() == View::Error && app.saved_record() == saved);
    fs::remove(sidecar);
    driver.tap(500, 1120); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !(app.saved_record() == saved));

    const fs::path offline = root.string() + "Offline";
    fs::create_directories(offline / "Books");
    write(offline / "PicoPage/settings.toml", "schema_version=1\n[network]\nwifi_enabled=false\n");
    ReaderApp disabled(offline.string(), "release-review-offline", true, async); Driver offline_driver{disabled};
    assert(disabled.initialize()); offline_driver.present();
    offline_driver.tap(300, 480); offline_driver.present();
    assert(disabled.view() == View::Import && disabled.take_portal_action() == PortalAction::None);
    offline_driver.tap(342, 700); offline_driver.present(); assert(disabled.view() == View::WifiSettings);
    offline_driver.tap(300, 288); offline_driver.present(); assert(disabled.wifi_enabled());
    offline_driver.tap(60, 50); offline_driver.present(); assert(disabled.view() == View::Import);
    offline_driver.tap(60, 50); offline_driver.present(); assert(disabled.view() == View::Library);

    const auto first_use = [&](const char* name, const std::string& library) {
        const fs::path card = root.string() + name;
        fs::create_directories(card / library);
        write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['" + library + "']\n");
        ReaderApp app(card.string(), "release-review-roots", true, async); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.view() == View::Library);
        return app.canvas().pixels();
    };
    const auto trimmed = first_use("RootA", std::string(40, 'a') + "/Shelf/Books");
    assert(trimmed == first_use("RootB", std::string(40, 'b') + "/Shelf/Books"));
    assert(trimmed != first_use("RootC", std::string(40, 'a') + "/Shelf/Texts"));
}
static void shot(const char* name, const ReaderApp& shown) {
    const char* folder = std::getenv("PICO_PAGE_UI_SHOTS");
    if (!folder) return;
    fs::create_directories(folder);
    std::ofstream file(fs::path(folder) / (std::string(name) + ".pgm"), std::ios::binary);
    file << "P5\n684 1216\n255\n";
    for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x) file.put(static_cast<char>(shown.canvas().pixel(x, y) * 17));
    assert(file.good());
}

static void sync_clock_panel_test(const fs::path& root, const fs::path& fixtures) {
    const auto config = root / "PicoPage/settings.toml";
    const auto network = root / "PicoPage/network.toml";
    const auto history = root / "PicoPage/data/last-clock-sync.txt";
    write(config, "schema_version=1\n[network]\nwifi_enabled=false # retain\n");
    use_unified_footer_layout(root);
    write(network, "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    write(root / "Books/note.txt", "这是一篇测试文章。\n");
    const FileStore store(root.string());
    ReaderApp app(root.string(), "sync-clock", true, true); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
    const auto position = app.saved_record();
    driver.sync_view();
    shot("sync-clock-disabled-zh-Hans", app);
    assert(!app.wifi_enabled() && !app.take_network_request() && !app.take_wifi_request());
    const auto disabled = app.canvas().pixels();
    fs::create_directory(config.string() + ".tmp");
    driver.tap(504, 1164); driver.present();
    assert(app.view() == View::Sync && !app.wifi_enabled() && !app.take_wifi_request());
    assert(app.canvas().pixels() != disabled && read(config).find("wifi_enabled=false # retain") != std::string::npos);
    fs::remove(config.string() + ".tmp");

    const auto start = [&] {
        driver.tap(504, 1164); driver.present();
        const auto request = app.take_wifi_request();
        assert(request && request->kind == WifiOperation::Kind::Clock && !app.take_network_request());
        return *request;
    };
    auto request = start();
    assert(app.wifi_enabled() && read(config).find("wifi_enabled=true # retain") != std::string::npos);
    assert(request.targets.automatic && request.targets.networks.size() == 1 && request.targets.networks[0].ssid == "home");
    const auto busy = app.canvas().pixels();
    app.show_wifi({1, WifiPhase::Connecting, "home", "", false});
    app.show_wifi({2, WifiPhase::Clock, "home", "", true});
    driver.tap(180, 764);
    driver.tap(300, 1008);
    driver.tap(180, 1164);
    assert(!app.pending_frame() && app.canvas().pixels() == busy && network::live(request.cancelled));
    driver.refresh();
    assert(network::live(request.cancelled) && !app.take_wifi_request());
    driver.tap(504, 1164); driver.present();
    assert(!network::live(request.cancelled) && app.canvas().pixels() != busy);
    driver.tap(504, 1164);
    assert(!app.pending_frame() && !app.take_wifi_request());
    app.complete_wifi(request.id, {}, ""); driver.present();
    assert(app.view() == View::Sync && !fs::exists(history));

    auto previous = request.id;
    request = start();
    app.complete_wifi(previous, {}, "");
    assert(!app.pending_frame() && network::live(request.cancelled));
    const auto getting_time = app.canvas().pixels();
    app.complete_wifi(request.id, {}, "时间未校准，请检查互联网连接后重试。"); driver.present();
    assert(app.canvas().pixels() != getting_time && !fs::exists(history));

    request = start();
    const auto last = static_cast<std::int64_t>(std::time(nullptr)) - 2 * 86400;
    fs::create_directory(history.string() + ".tmp");
    app.record_clock_sync(last);
    app.complete_wifi(request.id, {}, "", LinkFailure::None, true); driver.present();
    const auto successful = app.canvas().pixels();
    app.save_clock_sync();
    assert(!fs::exists(history) && app.canvas().pixels() == successful);
    fs::remove(history.string() + ".tmp");
    app.record_clock_sync(last + 1);
    assert(!fs::exists(history));
    app.save_clock_sync();
    assert(store.last_clock_sync() == last + 1);

    driver.tap(300, 1008); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
    request = start();
    for (const auto& close_at : {std::pair{60, 50}, std::pair{628, 584}, std::pair{300, 450}}) {
        driver.tap(close_at.first, close_at.second); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record() == position && !network::live(request.cancelled));
        app.complete_wifi(request.id, {}, "");
        assert(!app.pending_frame());
        driver.sync_view();
        request = start();
    }
    driver.tap(260, 660); driver.present();
    assert(app.view() == View::Typography && !network::live(request.cancelled));
    app.complete_wifi(request.id, {}, "");
    assert(!app.pending_frame());
    driver.close(); driver.present(); driver.complete_content();
    driver.sync_view(); request = start();
    app.stop_wifi(true);
    if (app.pending_frame()) driver.present();
    assert(!network::live(request.cancelled));
    app.complete_wifi(request.id, {}, "");
    if (app.pending_frame()) driver.present();
    assert(sleep_frame(app)); driver.present();
    app.wake(); driver.present(); driver.complete_content();

    opened(app, "Books/note.txt"); driver.present();
    fs::remove(network);
    driver.sync_view();
    driver.tap(504, 1164);
    assert(!app.pending_frame() && !app.take_wifi_request() && !app.take_network_request());
    driver.tap(180, 1164); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
    driver.tap(180, 764); driver.present();
    driver.tap(504, 1164); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.last_clock_sync() == last + 1);
}

static void sync_panel_localization_test(const fs::path& root, const fs::path& fixtures, const std::string& sync_config) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    write(root / "PicoPage/sync.toml", sync_config);
    const auto history = root / "PicoPage/data/last-clock-sync.txt";
    const auto recent = std::time(nullptr);
    graphics::Font font;
    assert(font.open_fallback() && font.set_pixel_size(24));
    const auto expect_clock_text = [&](const ReaderApp& app, const std::string& value, int baseline, int left = 36) {
        graphics::Canvas expected(684, 1216);
        int right = left;
        for (const auto scalar : graphics::decode_utf8(value)) {
            assert(font.draw(expected, scalar, right, baseline, 3));
            right += font.advance(scalar);
        }
        for (int y = baseline - 24; y < baseline + 7; ++y)
            for (int x = left; x < right; ++x)
                if (expected.pixel(x, y) != 15) assert(app.canvas().pixel(x, y) == expected.pixel(x, y));
    };
    int above_baseline = 0, glyph_rows = 0;
    assert(font.ink_rows(U'中', above_baseline, glyph_rows));
    for (const std::string language : {"zh-Hans", "zh-Hant", "en", "vi"}) {
        write(root / "PicoPage/network.toml", "schema_version=2\nselected_ssid='Long network name for the reader'\n"
              "[[wifi]]\nssid='Long network name for the reader'\npassword='password'\n");
        write(history, std::to_string(recent + (language == "en" ? 2 : -2) * 86400) + "\n");
        write(root / "PicoPage/settings.toml", "schema_version=1\n[system]\nlanguage='" + language + "'\ntimezone='UTC+12:45'\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.sync_view();
        const auto progress = app.canvas().pixels();
        shot(("sync-progress-" + language).c_str(), app);
        if (language == "en") {
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, "{}", ""); driver.present();
            shot("sync-progress-no-record-en", app);
        }
        driver.tap(504, 764); driver.present();
        const auto& clock = app.canvas();
        assert(clock.pixel(24, 728) == 1 && clock.pixel(348, 728) == 1);
        assert(clock.pixel(24, 816) == 1 && clock.pixel(348, 816) == 1);
        assert(clock.pixel(24, 964) == 1 && clock.pixel(596, 1008) == 1);
        assert(clock.pixel(24, 1128) == 1 && clock.pixel(348, 1199) == 1);
        assert(std::equal(progress.begin() + 964 * clock.stride(), progress.begin() + 1052 * clock.stride(),
                          clock.pixels().begin() + 964 * clock.stride()));
        const auto timezone = "UTC+12:45";
        expect_clock_text(app, i18n::format(app.language(), "设备时钟 · {tz}", {{"tz", timezone}}),
                          584 + above_baseline - glyph_rows / 2);
        if (language == "en") {
            int detail_above_baseline = 0, detail_glyph_rows = 0;
            assert(font.set_pixel_size(22) && font.ink_rows(U'中', detail_above_baseline, detail_glyph_rows));
            expect_clock_text(app, "mismatch", 937 + detail_above_baseline - detail_glyph_rows / 2, 368);
            assert(font.set_pixel_size(24));
        }
        shot(("sync-clock-" + language).c_str(), app);
        driver.tap(180, 1164); driver.present(); assert(app.view() == View::WifiSettings);
        const auto last = FileStore(root.string()).last_clock_sync();
        const auto local_record = clock_panel::local_date(last, 765) + " " + reading_footer::clock(last, 765);
        expect_clock_text(app, i18n::format(app.language(), "{tz} · 上次 {time}", {{"tz", timezone}, {"time", local_record}}),
                          972 + font.metrics().ascender);
        shot(("wifi-timezone-" + language).c_str(), app);
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
        if (language == "en") {
            const auto config = root / "PicoPage/settings.toml";
            write(config, read(config) + "\n[network]\nwifi_enabled=false\n");
            driver.close(); driver.present(); driver.sync_view();
            shot("sync-progress-disabled-en", app);
            driver.tap(504, 764); driver.present();
            shot("sync-clock-disabled-en", app);
            fs::remove(root / "PicoPage/network.toml");
            driver.close(); driver.present(); driver.sync_view();
            driver.tap(504, 1164);
            assert(app.view() == View::Sync && !app.pending_frame() && !app.take_network_request());
            driver.tap(180, 1164); driver.present();
            assert(app.view() == View::WifiSettings);
        }
    }
}

static void sync_clock_format_test() {
    constexpr std::int64_t last = 1704074400;
    const auto summary = [](std::int64_t now, std::int64_t recorded, int offset_minutes = clock_time::default_offset_minutes) {
        return clock_panel::last_calibration(now, recorded, true, i18n::Language::SimplifiedChinese,
                                             *clock_time::timezone(offset_minutes));
    };
    assert(summary(last, 0).value == "无记录");
    assert(summary(0, last).value == "01-01 10:00" && summary(0, last).detail == "断电后需重新校准");
    assert(summary(last - 1, last, -570).value == "12-31 16:30" && summary(last - 1, last, -570).detail == "UTC-9:30 · 时间异常");
    assert(summary(last + 119, last).value == "刚刚" && summary(last + 119, last).detail == "今天 10:00");
    assert(summary(last + 120, last).value == "今天 10:00" && summary(last + 120, last).detail == "约 2 分钟前");
    assert(summary(last + 3600, last).detail == "约 1 小时前");
    assert(summary(last + 14 * 3600, last).value == "昨天 10:00" && summary(last + 14 * 3600, last).detail == "01-01 10:00");
    const auto midnight = last + 14 * 3600;
    assert(summary(midnight, midnight - 60).value == "刚刚" &&
           summary(midnight, midnight - 60).detail == "昨天 23:59");
    assert(summary(last + 38 * 3600, last).value == "2 天前");
    const auto negative_midnight = last + 7 * 3600 + 30 * 60;
    assert(summary(negative_midnight, negative_midnight - 60, -570).detail == "昨天 23:59");
}

static void library_root_state_test(const fs::path& base, bool async) {
    const auto open = [&](const fs::path& card, const char* name) {
        if (!fs::exists(card / "PicoPage/settings.toml")) write(card / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
        auto app = std::make_unique<ReaderApp>(card.string(), "library-root-state", true, async);
        Driver driver{*app}; assert(app->initialize()); driver.present();
        assert(app->view() == View::Library); shot(name, *app);
        return app;
    };
    const auto fresh = base / "Fresh"; fs::create_directories(fresh);
    const auto fresh_pixels = open(fresh, "library-new-card")->canvas().pixels();
    for (const auto* directory : {"Books", "Fonts", "LockScreens", "Dictionaries"})
        assert(fs::is_directory(fresh / directory));
    const auto existing = base / "Existing"; fs::create_directories(existing / "Books");
    write(existing / "Fonts/license.txt", "font license");
    write(existing / "LockScreens/notes.txt", "lock screen notes");
    write(existing / "Dictionaries/license.txt", "dictionary license");
    for (int i = 0; i < 2; ++i) {
        assert(open(existing, "library-empty")->canvas().pixels() == fresh_pixels);
        assert(read(existing / "Fonts/license.txt") == "font license");
        assert(read(existing / "LockScreens/notes.txt") == "lock screen notes");
        assert(read(existing / "Dictionaries/license.txt") == "dictionary license");
    }

    const auto custom = base / "Custom";
    write(custom / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['Shelf']\n[onboarding]\ndone=true\n");
    const auto custom_pixels = open(custom, "library-custom-missing")->canvas().pixels();
    assert(!fs::exists(custom / "Shelf") && !fs::exists(custom / "Books") && custom_pixels != fresh_pixels);

    for (const auto* directory : {"Fonts", "LockScreens", "Dictionaries"})
        assert(fs::is_directory(custom / directory));

    for (const auto* directory : {"Fonts", "LockScreens", "Dictionaries"}) {
        const auto blocked = base / (std::string("Blocked-") + directory);
        write(blocked / directory, "not a directory");
        assert(open(blocked, "library-asset-file")->canvas().pixels() == fresh_pixels);
        assert(read(blocked / directory) == "not a directory");
        for (const auto* other : {"Fonts", "LockScreens", "Dictionaries"})
            if (std::string(other) != directory) assert(fs::is_directory(blocked / other));
    }

    const auto absent = base / "Absent";
    { ReaderApp app(absent.string(), "library-no-card", true, async); assert(app.initialize()); }
    assert(!fs::exists(absent));

    const auto file = base / "File"; write(file / "Books", "not a directory");
    const auto file_pixels = open(file, "library-not-directory")->canvas().pixels();
    assert(read(file / "Books") == "not a directory" && file_pixels != fresh_pixels && file_pixels != custom_pixels);

    const auto recent = base / "Recent"; write(recent / "Books/a.txt", "book");
    write(recent / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='recent'\n[onboarding]\ndone=true\n");
    { std::string detail; assert(FileStore(recent.string()).save_last_book("Books/a.txt", detail) == StoreStatus::Ok); }
    {
        auto app = open(recent, "library-recent");
        Driver driver{*app};
        app->card_unavailable(CardIssue::Removed); driver.present();
        for (int y = 400; y < 1000 && app->view() != View::PowerMenu; y += 24) {
            driver.tap(300, y);
            if (app->pending_frame()) driver.present();
        }
        assert(app->view() == View::PowerMenu);
    }

    if (geteuid() != 0) {
        const auto shared = base / "SharedLocked"; write(shared / "Shelf/b.txt", "book");
        write(shared / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['Books','Shelf']\n[onboarding]\ndone=true\n");
        fs::permissions(shared, fs::perms::owner_read | fs::perms::owner_exec);
        {
            auto app = open(shared, "library-roots-read-only");
            Driver driver{*app};
            driver.tap(300, 250); assert(app->pending_frame());
        }
        fs::permissions(shared, fs::perms::owner_all);
        assert(!fs::exists(shared / "Books"));

        const auto asset_locked = base / "AssetsLocked"; fs::create_directories(asset_locked / "Books");
        write(asset_locked / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
        fs::permissions(asset_locked, fs::perms::owner_read | fs::perms::owner_exec);
        assert(open(asset_locked, "library-assets-read-only")->canvas().pixels() == fresh_pixels);
        fs::permissions(asset_locked, fs::perms::owner_all);
        for (const auto* directory : {"Fonts", "LockScreens", "Dictionaries"})
            assert(!fs::exists(asset_locked / directory));

        const auto locked = base / "Locked"; fs::create_directories(locked);
        write(locked / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
        fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec);
        auto app = open(locked, "library-read-only");
        fs::permissions(locked, fs::perms::owner_all);
        assert(!fs::exists(locked / "Books") && app->canvas().pixels() != fresh_pixels);
    }

    std::vector<std::vector<std::uint8_t>> pages;
    for (const auto issue : {CardIssue::NotInserted, CardIssue::NoFilesystem, CardIssue::Unreadable, CardIssue::Removed}) {
        auto app = open(existing, "library-before-card");
        Driver driver{*app};
        app->card_unavailable(issue); driver.present();
        assert(app->view() == View::Library);
        static const char* names[] = {"card-removed", "card-not-inserted", "card-no-filesystem", "card-unreadable"};
        shot(names[static_cast<int>(issue)], *app);
        pages.push_back(app->canvas().pixels());
        driver.tap(450, 50); assert(!app->pending_frame());
        for (int y = 400; y < 1000 && app->view() != View::PowerMenu; y += 24) {
            driver.tap(300, y);
            if (app->pending_frame()) driver.present();
        }
        assert(app->view() == View::PowerMenu);
    }
    for (std::size_t i = 0; i < pages.size(); ++i)
        for (std::size_t j = i + 1; j < pages.size(); ++j) assert(pages[i] != pages[j]);
}

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
static void library_scan_failure_test(const fs::path& base) {
    for (int mode = 0; mode < 7; ++mode) {
        const auto root = base / std::to_string(mode);
        fs::create_directories(root / "Books");
        write(root / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='name'\nview='list'\n");
        const auto config = read(root / "PicoPage/settings.toml");
        if (mode != 5) {
            write(root / "Books/a.txt", "first book");
            write(root / "Books/b.txt", "second book");
        }
        if (mode == 6) for (int i = 0; i < 511; ++i)
            write(root / ("Books/extra" + std::to_string(i) + ".txt"), "book");
        struct stat info{};
        assert(stat((root / "Books").c_str(), &info) == 0);
        library_fault_inode = info.st_ino; library_fault_device = info.st_dev;
        library_read_entries = 0; library_read_failure_after = mode < 2 ? mode : -1;
        library_stat_failure_path = (root / "Books/a.txt").string();
        library_stat_failure = mode == 2 ? EIO : mode == 3 ? ENOENT : 0;
        library_dirty_errno = mode == 4 || mode == 5;
        ReaderApp app(root.string(), "library-scan-failure", true, true); Driver d{app};
        assert(app.initialize()); d.present();
        if (mode == 0) {
            assert(app.status().empty());
            const auto failed = app.canvas().pixels();
            const auto scanned = library_read_entries;
            d.refresh();
            assert(app.canvas().pixels() == failed && library_read_entries == scanned);
            library_read_failure_after = -1; library_stat_failure = 0;
            d.tap(300, 570); d.present();
            assert(app.view() == View::Library && app.status().empty());
            assert(app.canvas().pixels() != failed);
        } else if (mode < 3) {
            assert(app.status() == "部分文件读取失败，列表可能不完整");
        } else if (mode == 6) {
            assert(app.status() == "当前目录仅显示前 512 项，请分目录存放");
            assert(library_read_entries == 512);
        } else assert(app.status().empty());
        assert(read(root / "PicoPage/settings.toml") == config);
        library_fault_inode = 0; library_stat_failure = 0; library_dirty_errno = false;
    }
}
#endif

static void library_recent_ranking_test(const fs::path& card) {
    ReaderSettings options;
    options.library_roots = {"Shelf/A", "Shelf/A/Nested", "Shelf/A-other", "Shelf/B"};
    options.library_folders = "recent";
    for (const auto& root : options.library_roots) fs::create_directories(card / root);
    write(card / "Shelf/A/direct.EPUB", "");
    write(card / "Shelf/A/older.TxT", "");
    fs::create_symlink(card / "Shelf/A/direct.EPUB", card / "Shelf/A/link.epub");
    const auto history = card / "PicoPage/data/recent-books.txt";
    write(history, "PPRECENT1\n50\tShelf/A-other/deleted.epub\n40\tShelf/A/Nested/deleted.epub\n"
                   "30\tShelf/A/direct.EPUB\n20\tShelf/A\n10\tShelf/B-book/deleted.epub\n");
    FileStore store(card.string());
    auto roots = app_detail::scan_library_directory(store, card.string(), options, "", "");
    assert(roots.status == app_detail::LibraryScan::Complete && roots.recent && roots.folder_count == 4);
    assert(roots.entries[0].path == "Shelf/A-other" && roots.entries[0].recent_rank == 0);
    assert(roots.entries[1].path == "Shelf/A" && roots.entries[1].opened_at == 40);
    assert(roots.entries[2].path == "Shelf/A/Nested" && roots.entries[2].opened_at == 40);
    assert(roots.entries[3].path == "Shelf/B" && roots.entries[3].recent_rank == RecentBook::limit);

    auto shelf = app_detail::scan_library_directory(store, card.string(), options, "Shelf/A", "Shelf/A/direct.EPUB");
    assert(shelf.entries.size() == 2 && shelf.folder_count == 1 && shelf.resume_opened_at == 30);
    assert(shelf.omitted_entry && shelf.omitted_entry->path == "Shelf/A/direct.EPUB");
    assert(shelf.entries[0].path == "Shelf/A/Nested" && shelf.entries[0].recent_rank == 1);
    assert(shelf.entries[1].path == "Shelf/A/older.TxT" && shelf.entries[1].recent_rank == RecentBook::limit);
    shelf.entries[1].status = "Unread";
    shelf.entries[1].described = true;
    write(history, "PPRECENT1\n60\tShelf/A/older.TxT\n");
    fs::rename(card / "Shelf/A", card / "moved");
    auto reranked = app_detail::scan_library_directory(store, card.string(), options, "Shelf/A", "Shelf/A/older.TxT", {}, &shelf);
    assert(reranked.entries.size() == 2 && reranked.resume_opened_at == 60);
    assert(reranked.omitted_entry && reranked.omitted_entry->path == "Shelf/A/older.TxT");
    assert(reranked.omitted_entry->status.empty() && !reranked.omitted_entry->described);
    assert(reranked.entries[1].path == "Shelf/A/direct.EPUB" && reranked.entries[1].opened_at == 0);
    options.library_sort = "name_desc";
    auto by_name = app_detail::scan_library_directory(store, card.string(), options, "Shelf/A", "", {}, &reranked);
    assert(!by_name.recent && !by_name.omitted_entry && by_name.entries.size() == 3);
    assert(by_name.entries[0].directory && by_name.entries[1].name == "older.TxT");
    options.library_sort = "recent";
    write(card / "PicoPage/data/recent-books.txt.bak", "PPRECENT1\n99\tShelf/A/direct.EPUB\n");
    host_work::memory_pressure = true;
    auto fallback = app_detail::scan_library_directory(store, card.string(), options, "Shelf/A", "", {}, &by_name);
    auto no_memory = app_detail::scan_library_directory(store, card.string(), options, "", "");
    host_work::memory_pressure = false;
    assert(fallback.history_error && !fallback.recent && !fallback.omitted_entry && fallback.entries.size() == 3);
    assert(fallback.entries[1].name == "direct.EPUB" && fallback.entries[1].recent_rank == RecentBook::limit);
    assert(no_memory.status == app_detail::LibraryScan::NoMemory && no_memory.entries.empty());
    write(history, "broken");
    fs::rename(card / "moved", card / "Shelf/A");
    auto recovered = app_detail::scan_library_directory(store, card.string(), options, "Shelf/A", "");
    assert(recovered.recent && !recovered.history_error && recovered.entries[0].opened_at == 99);
}

static void library_navigation_cover_cache_test(const fs::path& root, const fs::path& fixtures) {
    const std::string path = "Books/Child/book.epub";
    fs::create_directories(root / "Books/Child");
    fs::copy_file(fixtures / "image-cover.epub", root / path);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='list'\n");
    FileStore store(root.string());
    const auto old_position = store.encode_cached_position(path, {}, "Chapter", "77%", i18n::Language::SimplifiedChinese);
    assert(store.save_cache(FileStore::position_cache_name(path), old_position) == StoreStatus::Ok);
    ReaderApp app(root.string(), "library-navigation-cover-cache", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.tap(300, 250); driver.present();
    const auto title_pixels = [&] {
        std::vector<std::uint8_t> pixels;
        for (int y = 220; y < 300; ++y)
            for (int x = 112; x < 550; ++x) pixels.push_back(app.canvas().pixel(x, y));
        return pixels;
    };
    assert(!app.cache_usage().cover_pixels);
    const auto pending_cover_border = app.canvas().pixel(36, 216);
    assert(app.canvas().pixel(56, 245) == 15);
    const auto title_before_cover = title_pixels();
    const auto settle = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    settle();
    const auto cached_bytes = app.cache_usage().cover_pixels;
    const auto cover_border = app.canvas().pixel(36, 216);
    assert(cached_bytes && cover_border == 1 && pending_cover_border == cover_border);
    assert(app.canvas().pixel(56, 245) != 15);
    const auto title_after_cover = title_pixels();
    assert(std::any_of(title_after_cover.begin(), title_after_cover.end(), [](auto pixel) { return pixel != 15; }));
    assert(title_after_cover == title_before_cover);
    driver.tap(50, 50); driver.present();
    assert(app.cache_usage().cover_pixels == cached_bytes);
    driver.tap(300, 250); driver.present();
    assert(app.can_long_press_at(300, 250) && app.canvas().pixel(36, 216) == cover_border);

    driver.tap(50, 50);
    assert(app.pending_frame() && app.prepare_frame());
    app.complete_frame(true);
    assert(app.cache_usage().cover_pixels == cached_bytes);
    host_work::memory_pressure = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (app.cache_usage().cover_pixels) {
        app.poll_background();
        assert(!app.pending_frame() && std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(std::string_view(app.background_state()) == "library-scan");
    host_work::memory_pressure = false;
    settle();
    driver.tap(300, 250); driver.present();
    assert(app.can_long_press_at(300, 250));
    settle();
    assert(app.cache_usage().cover_pixels == cached_bytes);

    const auto progress_pixels = [&] {
        std::vector<std::uint8_t> pixels;
        for (int y = 230; y < 282; ++y)
            for (int x = 580; x < 648; ++x) pixels.push_back(app.canvas().pixel(x, y));
        return pixels;
    };
    const auto has_progress = [](const auto& pixels) {
        return std::any_of(pixels.begin(), pixels.end(), [](auto pixel) { return pixel != 15; });
    };
    const auto old_progress = progress_pixels();
    assert(has_progress(old_progress));
    driver.tap(300, 250); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);
    driver.tap(342, 500); driver.present();
    assert(app.view() == View::Tools);
    driver.tap(50, 50);
    assert(app.view() == View::Library && app.pending_frame());
    assert(progress_pixels() == old_progress);
    driver.frame_observer = [&](const Frame&) { assert(has_progress(progress_pixels())); };
    driver.present();
    settle();
    driver.frame_observer = {};
    assert(has_progress(progress_pixels()) && progress_pixels() != old_progress);
    assert(app.prepare_usb_transfer() && app.cache_usage().cover_pixels == 0);
}

static void library_resume_pagination_test(const fs::path& root, const fs::path& fixtures, bool grid, bool async) {
    fs::create_directories(root / "Books");
    fs::create_directories(root / "Archive");
    fs::copy_file(fixtures / "valid.epub", root / "Archive/resume.epub");
    constexpr int page_size = 6, books = page_size * 2 + 1;
    const auto book_path = [](int index) {
        return "Books/book" + std::string(index < 10 ? "0" : "") + std::to_string(index) + ".epub";
    };
    for (int i = 0; i < books; ++i) fs::copy_file(fixtures / "valid.epub", root / book_path(i));
    write(root / "PicoPage/settings.toml", std::string("schema_version=1\n[library]\nsort='name'\nview='") +
          (grid ? "grid" : "list") + "'\n");
    FileStore store(root.string()); std::string detail;
    for (int target = 0; target < 3; ++target) {
        assert(store.save_last_book("Archive/resume.epub", detail, 0) == StoreStatus::Ok);
        ReaderApp app(root.string(), "library-resume-pages", true, async); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto first = app.canvas().pixels();
        const auto stride = app.canvas().stride();
        const auto card_begin = first.begin() + 128 * stride, card_end = first.begin() + 334 * stride;
        for (int page = 0; page < target; ++page) {
            if (page == 0) driver.key(Input::K3); else driver.swipe(true);
            assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
            assert(app.pending_frame()->refresh == RefreshIntent::Content && !app.pending_frame()->region);
            assert(app.pending_frame()->changed_pixels_only);
            driver.present();
            assert(std::equal(card_begin, card_end, app.canvas().pixels().begin() + 128 * stride));
            assert(app.can_long_press_at(300, 220));
        }
        if (target == 2) {
            driver.refresh();
            const auto last = app.canvas().pixels();
            driver.tap(600, 1160); assert(!app.pending_frame() && app.canvas().pixels() == last);
            driver.key(Input::K1); driver.present();
            driver.tap(600, 1160); driver.present(); assert(app.canvas().pixels() == last);
            assert(!app.can_long_press_at(grid ? 300 : 100, grid ? 700 : 640));
        }
        const int slot = target == 2 ? 0 : page_size - 1;
        const int x = grid ? 36 + (slot % 3) * 214 + 80 : 100;
        const int y = grid ? 466 + (slot / 3) * 320 + 100 : 452 + slot * 110 + 55;
        if (target == 0) {
            using namespace pico_page::platform;
            using namespace pico_page::input;
            for (const auto& point : {std::pair<int, int>{300, 220}, {x, y}}) {
                ReleasedTap contact;
                const Event begin{EventKind::Touch, EventPhase::Begin, ++driver.sequence,
                                  point.first, point.second, 1000};
                assert(!contact.accept(begin, 1));
                assert(!contact.due(begin.time_us + kLongPressUs - 1, 1));
                const auto held = contact.due(begin.time_us + kLongPressUs, 1);
                assert(held && app.can_long_press_at(held->x, held->y));
                assert(contact.accept({EventKind::Touch, EventPhase::End, begin.sequence,
                                       held->x, held->y, begin.time_us + kLongPressUs}, 1));
                AppInput input{{driver.sequence, Phase::Begin, Input::TouchCenter}, true,
                               held->x, held->y, false, true};
                app.input(input);
                input.event.phase = Phase::End;
                app.input(input);
                driver.present(); driver.complete_content();
                assert(app.view() == View::BookDetails && !app.saved_record());
                const auto pixels = app.canvas().pixels();
                input.long_press = false;
                input.x = input.y = 50;
                input.event.phase = Phase::Move;
                assert(!contact.accept({EventKind::Touch, EventPhase::Move, begin.sequence,
                                        50, 50, begin.time_us + kLongPressUs + 1}, 2));
                app.input(input);
                input.event.phase = point.first == 300 ? Phase::End : Phase::Cancel;
                app.input(input);
                assert(!contact.accept({EventKind::Touch, EventPhase::End, begin.sequence,
                                        50, 50, begin.time_us + 2 * kLongPressUs}, 2));
                assert(app.view() == View::BookDetails && !app.pending_frame() && app.canvas().pixels() == pixels);
                assert(store.load_last_book(detail) == std::optional<std::string>("Archive/resume.epub"));
                driver.tap(50, 50); driver.present();
                assert(app.view() == View::Library);
            }
        }
        driver.tap(x, y); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        assert(store.load_last_book(detail) == std::optional<std::string>(book_path(target * page_size + slot)));
    }
    assert(store.save_last_book("Archive/resume.epub", detail, 0) == StoreStatus::Ok);
    ReaderApp app(root.string(), "library-resume-open", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.key(Input::K3); driver.present(); driver.key(Input::K3); driver.present();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (async && std::string_view(app.background_state()) == "covers") {
        app.poll_background();
        if (app.pending_frame()) driver.present();
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto footer_offset = 1120 * app.canvas().stride();
    const auto& pixels = app.canvas().pixels();
    const std::vector<std::uint8_t> page_footer(pixels.begin() + footer_offset, pixels.end());
    const auto title_pixels = [&] {
        const bool has_list_cover_slot = !grid && app.canvas().pixel(36, 466) == 1;
        const int left = grid ? 54 : (has_list_cover_slot ? 118 : 36);
        const int width = grid ? 148 : 188;
        const int top = grid ? 486 : 480, bottom = grid ? 568 : 542;
        std::vector<std::uint8_t> title;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < left + width; ++x) title.push_back(app.canvas().pixel(x, y));
        return title;
    };
    const auto expected_title = title_pixels();
    driver.tap(300, 220); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Archive/resume.epub"));
    if (!async) return;

    driver.tap(342, 500); driver.present();
    assert(app.view() == View::Tools);
    driver.tap(50, 50);
    assert(app.view() == View::Library && app.pending_frame() &&
           app.pending_frame()->refresh == RefreshIntent::FullClean);
    assert(std::any_of(expected_title.begin(), expected_title.end(), [](auto pixel) { return pixel != 15; }));
    assert(title_pixels() == expected_title);
    assert(std::equal(page_footer.begin(), page_footer.end(), pixels.begin() + footer_offset));
    assert(app.prepare_frame()); app.complete_frame(true);
    app.poll_background();
    const int first_row_y = grid ? 566 : 507;
    assert(!app.pending_frame() && app.can_long_press_at(100, first_row_y));
    driver.tap(100, first_row_y); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>(book_path(12)));
}

static void library_recent_return_test(const fs::path& root) {
    write(root / "PicoPage/settings.toml",
          "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='recent'\nview='list'\n");
    write(root / "Books/a.txt", "First book.\n");
    write(root / "Books/b.txt", "Second book.\n");
    write(root / "Books/c.txt", "Third book.\n");
    FileStore store(root.string()); std::string detail;
    assert(store.save_last_book("Books/a.txt", detail, 0) == StoreStatus::Ok);
    ReaderApp app(root.string(), "library-recent-return", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    constexpr int first_row_y = 507;
    driver.tap(100, first_row_y); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/b.txt"));
    driver.tap(342, 500); driver.present();
#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    struct stat info{};
    assert(stat((root / "Books").c_str(), &info) == 0);
    library_fault_inode = info.st_ino;
    library_fault_device = info.st_dev;
    library_read_entries = 0;
#endif
    driver.tap(50, 50);
    assert(app.view() == View::Library && app.pending_frame() &&
           app.pending_frame()->refresh == RefreshIntent::FullClean);
    assert(app.can_long_press_at(100, first_row_y));
    assert(app.can_long_press_at(100, first_row_y + 110));
    assert(!app.can_long_press_at(100, first_row_y + 220));
    assert(app.prepare_frame()); app.complete_frame(true);
    app.poll_background();
#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    assert(library_read_entries == 0);
    library_fault_inode = 0;
    library_fault_device = 0;
#endif
    assert(!app.pending_frame());
    driver.tap(100, first_row_y); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/a.txt"));
}

static void swipe_test(const fs::path& root, const fs::path& fixtures, bool grid) {
    fs::create_directories(root / "Books");
    for (int i = 0; i < 17; ++i)
        fs::copy_file(fixtures / "swipe.epub", root / ("Books/book" + std::to_string(i) + ".epub"));
    write(root / "PicoPage/settings.toml", std::string("schema_version = 1\n[library]\nview = '") + (grid ? "grid" : "list") + "'\n");
    ReaderApp app(root.string(), "swipe-test", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto first = app.canvas().pixels();
    if (!grid) {
        assert(app.can_long_press_at(300, 202 + 7 * 110 + 55));
        assert(!app.can_long_press_at(300, 202 + 8 * 110));
    }
    driver.swipe(false); assert(!app.pending_frame() && app.canvas().pixels() == first);
    assert(app.can_long_press_at(300, 480));
    driver.swipe(true); assert(app.view() == View::Library); driver.present();
    assert(app.canvas().pixels() != first && !app.saved_record());
    driver.swipe(true); driver.present();
    const auto last = app.canvas().pixels();
    driver.swipe(true); assert(!app.pending_frame() && app.canvas().pixels() == last);
    driver.swipe(false); driver.present(); driver.swipe(false); driver.present();
    assert(app.canvas().pixels() == first);
    opened(app, "Books/book0.epub"); driver.present();
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book0.epub.picopage/progress.json");
    driver.swipe(true);
    assert(app.pending_frame() && app.saved_record() == saved);
    assert(app.pending_frame()->purpose == FramePurpose::Body && !app.pending_frame()->changed_pixels_only);
    app.complete_frame(true);
    assert(app.save_due() && app.saved_record() == saved);
    assert(read(root / "Books/book0.epub.picopage/progress.json") == progress);
    driver.swipe(true, 300, 925, true);
    assert(app.pending_frame() && app.pending_frame()->page_turn_origin == PageTurnOrigin::Bottom); driver.present();
    assert(app.saved_record()->anchor != saved->anchor);
    driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
    const auto after_turn = app.saved_record();
    for (bool next : {false, true}) driver.swipe(next);
    assert(!app.pending_frame() && app.view() == View::Tools && app.saved_record() == after_turn);
    driver.tap(205, 1140); driver.present(); assert(app.view() == View::Typography);
    const auto preview = app.canvas().pixels();
    for (bool next : {false, true}) driver.swipe(next);
    assert(!app.pending_frame() && app.canvas().pixels() == preview && app.saved_record() == after_turn);
    driver.close(); driver.present();
    if (app.view() == View::Reading) { driver.tap(342, 500); driver.present(); }
    driver.tap(68, 1140); driver.present(); assert(app.view() == View::Contents);
    const auto contents = app.canvas().pixels();
    driver.swipe(true);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
    assert(app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->changed_pixels_only);
    driver.present(); assert(app.view() == View::Contents && app.canvas().pixels() != contents);
    driver.swipe(false);
    assert(app.pending_frame() && app.pending_frame()->changed_pixels_only);
    driver.present(); assert(app.view() == View::Contents && app.canvas().pixels() == contents);
    assert(app.saved_record() == after_turn);
}

static std::vector<std::uint8_t> footer_pixels(const ReaderApp& app, int left, int right) {
    std::vector<std::uint8_t> pixels;
    for (int y = 1128; y < 1216; ++y)
        for (int x = left; x < right; ++x) pixels.push_back(app.canvas().pixel(x, y));
    return pixels;
}

static void footer_test(const fs::path& root, const fs::path& fixtures, bool asynchronous,
                        const std::string& fixture = "valid.epub", const std::string& title = "第一章") {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / fixture, root / "Books/book.epub");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "footer-test", true, asynchronous); Driver driver{app};
    assert(app.initialize()); driver.present();
    app.set_battery(75);
    opened(app, "Books/book.epub"); driver.present();
    for (int i = 0; i < 5; ++i) { driver.tap(36, 1160); driver.present(); }
    if (fixture == "empty-label.epub" || fixture == "whitespace-label.epub") {
        driver.tap(342, 500); driver.present();
        assert(app.view() == View::Tools);
        graphics::Canvas expected;
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(30));
        int above_baseline = 0, glyph_rows = 0;
        assert(font.ink_rows(U'中', above_baseline, glyph_rows, true));
        const int baseline = 33 + above_baseline - glyph_rows / 2;
        int x = 132;
        for (auto scalar : graphics::decode_utf8(title)) {
            font.draw(expected, scalar, x, baseline, 1, true);
            x += font.advance(scalar);
        }
        for (int y = 0; y < 55; ++y)
            for (int column = 132; column < 400; ++column)
                assert(app.canvas().pixel(column, y) == expected.pixel(column, y));
        driver.close(); driver.present();
    }
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    const auto body = app.canvas().pixels();
    const auto battery = footer_pixels(app, 540, 684);
    if (fixture == "valid.epub") shot("footer-battery-75", app);
    const auto page_waiting = footer_pixels(app, 0, 540);
    const auto unchanged = [&]() {
        assert(app.view() == View::Reading && app.saved_record() == saved && !app.save_due());
        assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
        assert(std::equal(body.begin(), body.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
        assert(!app.take_network_request());
    };
    const auto expect_text = [&](const std::string& value) {
        graphics::Canvas expected;
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(24));
        int x = 36, width = 0;
        const auto scalars = graphics::decode_utf8(value);
        for (auto scalar : scalars) width += font.advance(scalar);
        const int available = width > 476 ? 476 - font.advance(U'…') : 476;
        for (const auto scalar : scalars) {
            if (x - 36 + font.advance(scalar) > available) {
                font.draw(expected, U'…', x, 1156 + font.metrics().ascender, 3);
                break;
            }
            font.draw(expected, scalar, x, 1156 + font.metrics().ascender, 3);
            x += font.advance(scalar);
        }
        for (int y = 1128; y < 1216; ++y)
            for (int column = 0; column < 540; ++column)
                assert(app.canvas().pixel(column, y) == expected.pixel(column, y));
    };
    const auto toggle = [&](int x) {
        driver.tap(x, 1160);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->region);
        assert(app.pending_frame()->changed_pixels_only);
        const auto region = *app.pending_frame()->region;
        assert(region.x == 0 && region.y == 1128 && region.width == 684 && region.height == 88);
        const auto frame = app.pending_frame()->token;
        const auto pixels = app.canvas().pixels();
        driver.tap(x == 600 ? 36 : 600, 1160);
        assert(app.pending_frame()->token == frame && app.canvas().pixels() == pixels);
        driver.present(); unchanged();
    };
    toggle(36);
    const auto estimated = footer_pixels(app, 0, 540);
    assert(estimated != page_waiting && footer_pixels(app, 540, 684) == battery);
    toggle(540);
    assert(footer_pixels(app, 0, 540) == estimated && footer_pixels(app, 540, 684) != battery);
    toggle(600);
    const auto hidden_device = footer_pixels(app, 540, 684);
    assert(std::all_of(hidden_device.begin(), hidden_device.end(), [](auto pixel) { return pixel == 15; }));
    assert(footer_pixels(app, 0, 540) == estimated);
    toggle(600);
    assert(footer_pixels(app, 0, 540) == estimated && footer_pixels(app, 540, 684) == battery);
    toggle(539);
    const auto chapters = footer_pixels(app, 0, 540);
    assert(chapters != estimated && footer_pixels(app, 540, 684) == battery);
    expect_text("第 1 章 / 共 2 章");
    toggle(36);
    const auto chapter_name = footer_pixels(app, 0, 540);
    assert(chapter_name != chapters && footer_pixels(app, 540, 684) == battery);
    expect_text(title);
    toggle(36);
    expect_text("");
    assert(footer_pixels(app, 540, 684) == battery);
    toggle(600); toggle(600);
    assert(footer_pixels(app, 540, 684) == hidden_device);
    const auto hidden_pixels = app.canvas().pixels();
    driver.refresh(); unchanged();
    assert(app.canvas().pixels() == hidden_pixels);
    if (fixture == "valid.epub") {
        assert(app.begin_sleep()); driver.present();
        assert(app.canvas().pixels() != hidden_pixels);
        app.cancel_sleep(); driver.present(); unchanged();
        assert(app.canvas().pixels() == hidden_pixels);
    }
    app.set_battery(75, true);
    assert(!app.pending_frame() && app.canvas().pixels() == hidden_pixels);
    app.set_battery(75, false);
    assert(!app.pending_frame() && app.canvas().pixels() == hidden_pixels);
    toggle(600);
    expect_text("");
    toggle(36);
    assert(footer_pixels(app, 0, 540) == page_waiting && footer_pixels(app, 540, 684) == battery);
    const auto pixels = app.canvas().pixels();
    driver.drag(600, 1160, {530, 1150, 610, 1180});
    driver.drag(100, 1160, {90, 1120, 110, 1180});
    driver.input_during_refresh(Input::TouchCenter, true, 36, 1160);
    driver.input_during_refresh(Input::TouchCenter, true, 600, 1160);
    assert(!app.pending_frame() && app.canvas().pixels() == pixels);
    driver.key(Input::K2);
    assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean && !app.pending_frame()->region);
    assert(!app.pending_frame()->changed_pixels_only);
    driver.present(); unchanged();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    unsigned pagination_frames = 0;
    while (app.background_due()) {
        app.background_step(); app.poll_background();
        if (app.pending_frame()) {
            assert(++pagination_frames == 1);
            driver.present_pagination_footer(); unchanged();
        }
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto counted = app.book_pages();
    assert(counted && counted->total > 0 && pagination_frames == 1);
    expect_text(std::to_string(counted->page) + " / " + std::to_string(counted->total));
    assert(footer_pixels(app, 540, 684) == battery);
    app.poll_background();
    assert(!app.pending_frame());
    toggle(36);
    const auto value = reading_footer::percent(static_cast<double>(counted->page) / counted->total);
    expect_text(value);
    toggle(600);
    toggle(36);
    assert(footer_pixels(app, 0, 540) != page_waiting);
    toggle(600);
    toggle(600);
    assert(footer_pixels(app, 540, 684) == battery);
    unchanged();

    const auto position = footer_pixels(app, 0, 540);
    const auto before_charging = app.canvas().pixels();
    app.set_battery(75, true, false);
    assert(!app.pending_frame() && app.canvas().pixels() == before_charging);
    driver.key(Input::K2);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
    assert(app.canvas().pixels() == before_charging);
    driver.present(); unchanged();
    app.set_battery(75, true);
    assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->changed_pixels_only);
    assert(app.pending_frame()->purpose == FramePurpose::Overlay && app.pending_frame()->region->y == 1128);
    const auto charging = footer_pixels(app, 540, 684);
    assert(charging != battery && footer_pixels(app, 0, 540) == position);
    driver.present(); unchanged();
    app.set_battery(75, true);
    assert(!app.pending_frame());
    const auto charging_margin = footer_pixels(app, 540, 599);
    assert(std::all_of(charging_margin.begin(), charging_margin.end(), [](auto pixel) { return pixel == 15; }));
    for (int percent : {0, 100}) {
        app.set_battery(percent, true);
        assert(!app.pending_frame());
        toggle(600); toggle(600); toggle(600);
        assert(footer_pixels(app, 540, 684) == charging);
    }
    app.set_battery(75, true);
    toggle(600);
    const auto charging_clock = footer_pixels(app, 540, 684);
    assert(charging_clock != charging);
    const auto clock_pixels = app.canvas().pixels();
    app.set_battery(75, false);
    assert(!app.pending_frame() && app.canvas().pixels() == clock_pixels);
    app.set_battery(75, true);
    assert(!app.pending_frame() && app.canvas().pixels() == clock_pixels);
    toggle(600);
    assert(footer_pixels(app, 540, 684) == hidden_device);
    toggle(600);
    assert(footer_pixels(app, 540, 684) == charging);
    app.set_battery(75, false);
    assert(app.pending_frame());
    const auto frame_pixels = app.canvas().pixels();
    app.set_battery(75, true);
    assert(app.canvas().pixels() == frame_pixels);
    driver.present(); unchanged();
    app.set_battery(75, true);
    assert(app.pending_frame() && footer_pixels(app, 540, 684) == charging);
    driver.present(); unchanged();
    app.set_battery(75, false);
    assert(app.pending_frame() && footer_pixels(app, 540, 684) == battery);
    driver.present(); unchanged();
    app.set_battery(75, false);
    assert(!app.pending_frame());

    app.set_battery(std::nullopt, true);
    assert(app.pending_frame());
    const auto unknown_charging = footer_pixels(app, 540, 684);
    assert(unknown_charging == charging);
    driver.present(); unchanged();
    app.set_battery(std::nullopt, false);
    assert(app.pending_frame() && footer_pixels(app, 540, 684) != unknown_charging);
    driver.present(); unchanged();
    app.set_battery(75, false);
    toggle(600); toggle(600); toggle(600);
    assert(footer_pixels(app, 540, 684) == battery);

    if (fixture == "valid.epub") {
        std::vector<std::uint8_t> empty_battery;
        for (const auto& [percent, cells] : {std::pair{0, 0}, {1, 1}, {20, 1}, {21, 2}, {40, 2},
                                          {41, 3}, {60, 3}, {61, 4}, {80, 4}, {81, 5}, {100, 5}}) {
            app.set_battery(percent);
            assert(!app.pending_frame());
            toggle(600); toggle(600); toggle(600);
            for (int y = 1128; y < 1216; ++y) {
                for (int x = 540; x < 684; ++x) {
                    const bool edge = x >= 599 && x < 645 && y >= 1164 && y < 1186 &&
                        (x < 601 || x >= 643 || y < 1166 || y >= 1184);
                    const bool terminal = x >= 645 && x < 648 && y >= 1171 && y < 1179;
                    bool filled = false;
                    for (int cell = 0; cell < cells; ++cell)
                        filled |= x >= 603 + cell * 8 && x < 609 + cell * 8 && y >= 1168 && y < 1182;
                    assert(app.canvas().pixel(x, y) == (edge || terminal ? 3 : filled ? 5 : 15));
                }
            }
            shot(("footer-battery-" + std::to_string(percent)).c_str(), app);
            if (!percent) empty_battery = footer_pixels(app, 540, 684);
        }
        app.set_battery(std::nullopt);
        toggle(600); toggle(600); toggle(600);
        const auto unknown = footer_pixels(app, 540, 684);
        assert(unknown != empty_battery && unknown != battery && unknown != charging);
        assert(std::all_of(unknown.begin(), unknown.end(), [](auto pixel) { return pixel == 15; }));
        shot("footer-battery-unknown", app);
        app.set_battery(std::nullopt, true);
        assert(app.pending_frame() && footer_pixels(app, 540, 684) == charging);
        shot("footer-battery-charging", app);
        driver.present(); unchanged();
        app.set_battery(75, false);
        driver.present(); unchanged();
        assert(footer_pixels(app, 540, 684) == battery);
    }

    if (fixture == "nonlinear-footer.epub") {
        driver.tap(342, 500); driver.present();
        driver.tap(68, 1140); driver.present();
        assert(app.view() == View::Contents);
        driver.tap(300, 675); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        for (int i = 0; i < 9; ++i) { driver.tap(36, 1160); driver.present(); }
        expect_text("100.00%");
        return;
    }
    if (fixture == "valid.epub") {
        assert(app.begin_sleep()); driver.present();
        const auto sleep_pixels = app.canvas().pixels();
        app.set_battery(75, true);
        assert(!app.pending_frame() && app.canvas().pixels() == sleep_pixels);
        app.cancel_sleep(); driver.present(); unchanged();
        app.set_battery(75, true);
    } else driver.tap(36, 1160);
    assert(app.pending_frame() && app.pending_frame()->region);
    app.complete_frame(false);
    assert(app.view() == View::Error && app.saved_record() == saved);
    assert(app.status() == "屏幕局部更新失败。返回将恢复已确认位置。");
    assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean && !app.pending_frame()->region);
    assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
    driver.present();
}

static void lock_screen_test(const fs::path& root, const fs::path& fixtures) {
    std::vector<std::uint8_t> encoded;
    std::string detail;
    assert(EpubDocument::read_cover((fixtures / "image-cover.epub").string(), encoded, detail));
    const std::string png(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    {
        const auto card = root / "SelectionLayout";
        const std::string long_name = "06-用于验证单行省略且不覆盖保存状态的长文件名.png";
        for (const auto& name : {std::string("01.png"), std::string("02.png"), std::string("03.png"),
                                 std::string("04.png"), std::string("05.png"), long_name})
            write(card / "LockScreens" / name, png);
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "selection-layout", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        FileStore settings_store(card.string());
        const auto saved_settings = read(card / "PicoPage/settings.toml");
        const std::pair<int, int> cell_hits[] = {{341, 283}, {342, 192}, {36, 284}, {647, 375}};
        for (int selected = 0; selected < 4; ++selected) {
            driver.tap(cell_hits[selected].first, cell_hits[selected].second); driver.present();
            for (int cell = 0; cell < 4; ++cell)
                assert(app.canvas().pixel(44 + (cell % 2) * 306, 200 + (cell / 2) * 92) == (cell == selected ? 1 : 15));
            assert(read(card / "PicoPage/settings.toml") == saved_settings);
        }
        const auto overlay_off = app.canvas().pixels();
        driver.tap(24, 552); driver.present();
        assert(app.canvas().pixels() != overlay_off && !settings_store.load_settings().settings.sleep_overlay);
        driver.refresh();
        driver.tap(659, 655); driver.present(); assert(app.canvas().pixels() == overlay_off);
        driver.tap(24, 552); driver.present(); driver.tap(150, 1120); driver.present();
        assert(read(card / "PicoPage/settings.toml") == saved_settings);
        driver.tap(340, 640); driver.present();
        assert(app.canvas().pixel(44, 200) == 1);
        driver.tap(647, 375); driver.present(); driver.tap(659, 655); driver.present();
        driver.tap(500, 1120); driver.present();
        assert(settings_store.load_settings().settings.sleep_screen == "custom" && settings_store.load_settings().settings.sleep_overlay);
        driver.tap(340, 640); driver.present(); driver.tap(150, 450); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreens);
        for (int selected = 0; selected < 6; ++selected) {
            driver.tap(24, 300 + selected * 90); driver.present();
            for (int row = 0; row < 6; ++row)
                assert(app.canvas().pixel(624, 345 + row * 90) == (row == selected ? 1 : 15));
            assert(settings_store.load_settings().settings.sleep_image.empty());
        }
        driver.refresh(); driver.tap(300, 848); assert(!app.pending_frame());
        driver.tap(450, 1020); driver.present(); driver.tap(500, 1120); driver.present();
        assert(settings_store.load_settings().settings.sleep_image == long_name);
    }
    write(root / "LockScreens/01.png", png);
    write(root / "LockScreens/02.PNG", png);
    write(root / "LockScreens/._ignored.png", png);
    write(root / "LockScreens/sub/hidden.png", png);
    fs::create_symlink(root / "LockScreens/01.png", root / "LockScreens/link.png");
    FileStore store(root.string());
    std::vector<std::string> names;
    assert(store.lock_screen_files(names) == StoreStatus::Ok &&
           names == std::vector<std::string>({"01.png", "02.PNG"}));
    assert(!valid_lock_screen_name("../outside.png") && !valid_lock_screen_name(".hidden.png"));
    assert(!valid_lock_screen_name(std::string("a\0.png", 6)));
    assert(store.read_lock_screen("link.png", encoded) == StoreStatus::UnsafePath);
    auto run = [&](bool sleeping, const std::string& name = std::string(), const std::string& shown = std::string(), bool overlay = false) {
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
        request.sleep_image = name; request.lock_screen_prepare = !sleeping; request.preview = sleeping;
        request.lock_screen_shown = shown;
        request.sleep_overlay = overlay;
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        return std::move(job.result);
    };
    auto cold = run(true);
    assert(cold.image && cold.cache_finished && cold.error.empty() && store.last_lock_screen().empty());
    auto first = run(false);
    assert(first.cache_finished && first.lock_screen == "01.png" && !first.image);
    assert(store.last_lock_screen().empty());
    auto ready = run(true);
    assert(ready.image && ready.image->width() == 684 && ready.image->height() == 1216);
    assert(store.last_lock_screen().empty());
    assert(store.save_lock_screen(ready.lock_screen) == StoreStatus::Ok);
    const auto cache_path = root / "PicoPage/cache/lockscreens/current";
    auto damaged_cache = read(cache_path);
    damaged_cache[damaged_cache.size() - 33] ^= 1;
    write(cache_path, damaged_cache);
    const auto before_repair = graphics::image_decode_count();
    assert(run(true, "01.png").image && graphics::image_decode_count() == before_repair + 1);
    assert(run(false, "01.png").cache_finished && run(true, "01.png").image);
    assert(run(false).lock_screen == "02.PNG");
    auto second = run(true);
    assert(second.image && second.lock_screen == "02.PNG" && store.last_lock_screen() == "01.png");
    fs::create_directory(root / "PicoPage/data/last-lock-screen.txt.tmp");
    const auto unsaved = run(false, "", second.lock_screen);
    assert(!unsaved.cursor_saved && unsaved.lock_screen == "01.png" && store.last_lock_screen() == "01.png");
    fs::remove(root / "PicoPage/data/last-lock-screen.txt.tmp");
    const auto recorded = run(false, "", second.lock_screen);
    assert(recorded.cursor_saved && recorded.lock_screen == "01.png" && store.last_lock_screen() == "02.PNG");
    assert(std::distance(fs::directory_iterator(cache_path.parent_path()), fs::directory_iterator{}) == 1);
    assert(store.clear_cache() == StoreStatus::Ok && store.last_lock_screen() == "02.PNG");
    assert(run(true, "01.png").image);
    assert(run(false, "01.png").cache_finished);
    assert(run(true, "01.png").image && store.last_lock_screen() == "02.PNG");
    const auto original_time = fs::last_write_time(root / "LockScreens/01.png");
    write(root / "LockScreens/01.png", std::string(png.size(), 'x'));
    fs::last_write_time(root / "LockScreens/01.png", original_time);
    assert(!run(true, "01.png").image);
    write(root / "LockScreens/01.png", png);
    fs::last_write_time(root / "LockScreens/01.png", original_time);
    assert(run(true, "01.png").image);
    write(root / "LockScreens/01.png", "broken PNG");
    assert(!run(true, "01.png").image && !run(false, "01.png").cache_finished);
    fs::remove(root / "LockScreens/01.png");
    assert(!run(true, "01.png").image);
    write(root / "LockScreens/01.png", png);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='01.png'\n");
    auto snapshot = store.settings_snapshot();
    assert(snapshot.config.diagnostics.empty() && snapshot.config.settings.sleep_image == "01.png");
    auto values = snapshot.config.settings; values.sleep_image = "../outside.png";
    assert(store.apply_settings(snapshot, values, false, detail) != StoreStatus::Ok);
    values.sleep_image = "02.PNG";
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok);
    assert(store.load_settings().settings.sleep_image == "02.PNG");
    assert(!store.load_settings().settings.sleep_overlay);
    snapshot = store.settings_snapshot(); values = snapshot.config.settings; values.sleep_overlay = true;
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok && store.load_settings().settings.sleep_overlay);
    snapshot = store.settings_snapshot(); values.sleep_overlay = false;
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok && !store.load_settings().settings.sleep_overlay);
    {
        write(root / "LockScreens/alpha.png", std::string(reinterpret_cast<const char*>(kRgbaPng), sizeof(kRgbaPng)));
        write(root / "LockScreens/opaque.png", std::string(reinterpret_cast<const char*>(kOpaqueRgbaPng), sizeof(kOpaqueRgbaPng)));
        {
            assert(store.clear_cache() == StoreStatus::Ok);
            struct rlimit original{}, limited{};
            assert(getrlimit(RLIMIT_NOFILE, &original) == 0);
            limited = original; limited.rlim_cur = std::min<rlim_t>(original.rlim_cur, 64);
            assert(setrlimit(RLIMIT_NOFILE, &limited) == 0);
            std::vector<int> held;
            for (int fd; (fd = ::open("/dev/null", O_RDONLY)) >= 0;) held.push_back(fd);
            assert(held.size() >= 2);
            for (int n = 0; n < 2; ++n) { ::close(held.back()); held.pop_back(); }
            const auto prepared = run(false, "alpha.png");
            assert(setrlimit(RLIMIT_NOFILE, &original) == 0);
            for (int fd : held) ::close(fd);
            assert(prepared.cache_finished && !prepared.image && prepared.error.empty());
        }
        assert(run(false, "alpha.png").cache_finished);
        assert(fs::file_size(cache_path) > 512 * 1024);
        {
            const auto cache_bytes = read(cache_path);
            const auto header = cache_bytes.substr(0, cache_bytes.size() - 684U * 1216 * 2 - 33);
            std::unique_ptr<CacheReader> reader;
            assert(store.open_cache("lockscreens/current", cache_bytes.size(), reader) == StoreStatus::Ok);
            bool alpha = false;
            unsigned checks = 0;
            assert(!read_lock_screen_cache(*reader, header, nullptr, alpha, [&] { return ++checks == 4; }));
            assert(read_lock_screen_cache(*reader, header, nullptr, alpha, {}) && alpha);
            graphics::Canvas output; output.clear(7);
            checks = 0;
            assert(!read_lock_screen_cache(*reader, header, &output, alpha, [&] { return ++checks == 4; }));
            reader.reset();
            std::string layer; bool source_alpha = false;
            const std::vector<std::uint8_t> source(std::begin(kRgbaPng), std::end(kRgbaPng));
            assert(graphics::decode_png_layer(source, 684, 1216, layer, source_alpha, detail));
            graphics::Canvas expected; expected.clear(7);
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            const auto check_overlay = [&](bool cold) {
                ContentJob::Request request;
                request.kind = ContentJob::Kind::LockScreen; request.root = root.string(); request.sleep_image = "alpha.png";
                request.sleep_overlay = true; request.lock_background = std::make_shared<graphics::Canvas>();
                request.lock_background->clear(7); request.lock_cache_limit_for_test = 684 * 2;
                const auto* storage = request.lock_background->data();
                const auto decoded = graphics::image_decode_count();
                ContentJob job(std::move(request)); assert(job.start()); job.wait();
                assert(job.result.image && job.result.cache_finished && job.result.error.empty());
                assert(job.result.image->data() == storage && job.result.image->pixels() == expected.pixels());
                assert(graphics::image_decode_count() == decoded + (cold ? 1 : 0));
            };
            check_overlay(false);
            for (bool truncated : {false, true}) {
                ContentJob::Request request;
                request.kind = ContentJob::Kind::LockScreen; request.root = root.string(); request.sleep_image = "alpha.png";
                request.sleep_overlay = true; request.lock_background = std::make_shared<graphics::Canvas>();
                request.lock_background->clear(7);
                request.lock_cache_validated_for_test = [&] {
                    auto changed = cache_bytes;
                    if (truncated) changed.resize(changed.size() - 1);
                    else changed.back() ^= 1;
                    write(cache_path, changed);
                };
                const auto decoded = graphics::image_decode_count();
                ContentJob failed(std::move(request)); assert(failed.start()); failed.wait();
                assert(!failed.result.image && !failed.result.cache_finished && failed.result.retryable_failure());
                assert(failed.result.error.find("缓存读取失败") != std::string::npos);
                assert(graphics::image_decode_count() == decoded);
                write(cache_path, cache_bytes);
            }
            for (int failure = 0; failure < 5; ++failure) {
                auto damaged = cache_bytes;
                if (failure == 0) damaged[header.size() + 10000] ^= 1;
                if (failure == 1) damaged.back() ^= 1;
                if (failure == 2) damaged.resize(damaged.size() - 9);
                if (failure == 3) damaged[header.size()] = 'Z';
                if (failure == 4) damaged[0] = 'X';
                write(cache_path, damaged);
                check_overlay(true);
            }
            check_overlay(false);
        }
        {
            ContentJob::Request blocked;
            blocked.kind = ContentJob::Kind::LockScreen; blocked.root = root.string(); blocked.sleep_image = "alpha.png";
            blocked.lock_canvas_limit_for_test = 342 * 1216 - 1;
            const auto before = graphics::image_decode_count();
            ContentJob refused(std::move(blocked)); assert(refused.start()); refused.wait();
            assert(refused.result.cache_finished && refused.result.retryable_failure() && !refused.result.image);
            assert(!refused.result.error.empty() && graphics::image_decode_count() == before);
        }
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
        request.sleep_image = "opaque.png"; request.lock_cache_limit_for_test = 512 * 1024;
        const auto decoded = graphics::image_decode_count();
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        assert(job.result.image && job.result.cache_finished && job.result.error.empty());
        assert(graphics::image_decode_count() == decoded + 1 && fs::file_size(cache_path) < 512 * 1024);
        graphics::Canvas expected;
        const std::vector<std::uint8_t> opaque(std::begin(kOpaqueRgbaPng), std::end(kOpaqueRgbaPng));
        assert(graphics::render_image(expected, opaque, 0, 0, 684, 1216, detail));
        assert(job.result.image->pixels() == expected.pixels());
        const auto before_hot = graphics::image_decode_count();
        auto hot = run(true, "opaque.png", "", true);
        assert(hot.image && hot.image->pixels() == expected.pixels() && graphics::image_decode_count() == before_hot);
        fs::remove(cache_path);
        assert(run(false, "opaque.png").cache_finished);
        hot = run(true, "opaque.png", "", true);
        assert(hot.image && hot.image->pixels() == expected.pixels() && fs::file_size(cache_path) < 512 * 1024);
        fs::remove(root / "LockScreens/alpha.png"); fs::remove(root / "LockScreens/opaque.png");
    }
    {
        const std::vector<std::uint8_t> source(std::begin(kAdam7Png), std::end(kAdam7Png));
        write(root / "LockScreens/adam7.png", std::string(source.begin(), source.end()));
        std::string layer; bool alpha = false;
        assert(graphics::decode_png_layer(source, 684, 1216, layer, alpha, detail) && alpha);
        for (bool cold : {true, false}) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
            request.sleep_image = "adam7.png"; request.sleep_overlay = true;
            request.lock_background = std::make_shared<graphics::Canvas>();
            for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x)
                request.lock_background->pixel(x, y, static_cast<std::uint8_t>((x + y) % 16));
            auto expected = *request.lock_background;
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            const auto decoded = graphics::image_decode_count();
            ContentJob job(std::move(request)); assert(job.start()); job.wait();
            assert(job.result.image && job.result.cache_finished && job.result.image->pixels() == expected.pixels());
            assert(graphics::image_decode_count() == decoded + (cold ? 1 : 0));
        }
        fs::remove(root / "LockScreens/adam7.png");
    }
    {
        const auto rotation_root = root / "DamagedRotation";
        const std::vector<std::uint8_t> source(std::begin(kRgbaPng), std::end(kRgbaPng));
        std::string broken(source.begin(), source.end()); broken.back() ^= 1;
        write(rotation_root / "LockScreens/01-broken.png", broken);
        write(rotation_root / "LockScreens/02.png", std::string(source.begin(), source.end()));
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = rotation_root.string(); request.sleep_overlay = true;
        request.lock_background = std::make_shared<graphics::Canvas>();
        request.lock_background->clear(7);
        auto expected = *request.lock_background;
        std::string layer; bool alpha = false;
        assert(graphics::decode_png_layer(source, 684, 1216, layer, alpha, detail));
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        assert(job.result.image && job.result.cache_finished && job.result.lock_screen == "02.png");
        assert(job.result.image->pixels() == expected.pixels());
    }
    {
        const auto overlay_root = root / "Overlay";
        const std::vector<std::uint8_t> rgba(std::begin(kRgbaPng), std::end(kRgbaPng));
        write(overlay_root / "LockScreens/01.png", std::string(reinterpret_cast<const char*>(rgba.data()), rgba.size()));
        write(overlay_root / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='01.png'\nsleep_overlay=true\n");
        use_unified_footer_layout(overlay_root);
        ReaderApp app(overlay_root.string(), "overlay", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        std::string layer, error; bool alpha = false;
        assert(graphics::decode_png_layer(rgba, 684, 1216, layer, alpha, error) && alpha);
        auto original = app.canvas();
        assert(app.begin_sleep()); driver.present();
        const auto feedback = app.canvas().pixels();
        assert(!app.prepare_sleep() && app.sleep_pending());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.canvas().pixels() == feedback);
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending());
        assert(app.cache_usage().cover_pixels == 0);
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(100));
        assert(app.begin_sleep()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep(); driver.present();
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending() && app.cache_usage().cover_pixels == 0);
        const auto decoded = graphics::image_decode_count();
        auto expected = original;
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixels() == expected.pixels() && graphics::image_decode_count() == decoded);
        app.wake(); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(300, 610); driver.present();
        assert(FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        ContentJob::fail_starts_for_test(ContentJob::Kind::LockScreenPreview, 1, ContentJob::StartFailure::TaskCreate);
        driver.tap(480, 470); driver.present(); driver.complete_content();
        assert(app.view() == View::PowerSettings && FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        driver.tap(480, 470); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreenPreview);
        driver.refresh(); driver.tap(300, 1140); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(300, 610); driver.present();
        auto preview_expected = app.canvas();
        assert(graphics::composite_image_layer(preview_expected, layer, 0, 1216));
        const auto before_preview = graphics::image_decode_count();
        driver.tap(480, 470); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreenPreview && graphics::image_decode_count() == before_preview);
        assert(std::equal(preview_expected.pixels().begin() + 120 * 342, preview_expected.pixels().begin() + 1048 * 342,
                          app.canvas().pixels().begin() + 120 * 342));
        driver.tap(300, 1140); driver.present(); driver.tap(150, 1120); driver.present();
        assert(app.view() == View::Settings && FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        for (bool started : {false, true}) {
            use_unified_footer_layout(overlay_root);
            ReaderApp sleeping(overlay_root.string(), "preview-sleep", true, true); Driver sleep_driver{sleeping};
            assert(sleeping.initialize()); sleep_driver.present();
            sleep_driver.tap(600, 50); sleep_driver.present(); sleep_driver.tap(340, 640); sleep_driver.present();
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreenPreview, std::chrono::seconds(30));
            sleep_driver.tap(480, 470); sleep_driver.present();
            if (started) sleeping.poll_background();
            assert(sleeping.view() == View::Loading && sleeping.content_busy());
            assert(sleep_frame(sleeping)); sleep_driver.present();
            sleeping.wake(); sleep_driver.present(); sleeping.poll_background();
            assert(sleeping.view() == View::Settings && !sleeping.content_busy());
            const auto returned = sleeping.canvas().pixels();
            sleeping.poll_background();
            assert(sleeping.view() == View::Settings && sleeping.canvas().pixels() == returned);
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreenPreview, std::chrono::milliseconds{});
        }
        fs::create_directories(overlay_root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", overlay_root / "Books/cover.epub");
        FileStore overlay_store(overlay_root.string());
        auto book_snapshot = overlay_store.settings_snapshot("Books/cover.epub");
        auto book_values = book_snapshot.config.settings; book_values.sleep_overlay = false;
        assert(overlay_store.apply_settings(book_snapshot, book_values, true, error) == StoreStatus::Invalid);
        app.set_battery(75, true);
        opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        original = app.canvas(); expected = original;
        const auto reading_device = footer_pixels(app, 540, 684);
        assert(std::any_of(reading_device.begin(), reading_device.end(), [](auto pixel) { return pixel != 15; }));
        expected.fill_rect(0, 1128, 684, 88, 15);
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        assert(app.begin_sleep()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep(); driver.present();
        const auto cancelled_until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < cancelled_until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending());
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixels() == expected.pixels());
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && footer_pixels(app, 540, 684) == reading_device);
    }
    assert(run(false, "02.PNG").cache_finished);
    {
        const auto rotating = root / "Rotation";
        write(rotating / "LockScreens/00-broken.png", "broken PNG");
        write(rotating / "LockScreens/01.png", png);
        write(rotating / "LockScreens/02.png", png);
        write(rotating / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        FileStore rotating_store(rotating.string());
        use_unified_footer_layout(rotating);
        ReaderApp app(rotating.string(), "rotation", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto settle = [&] {
            while (app.background_due()) {
                app.background_step(); app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        assert(rotating_store.last_lock_screen().empty());
        assert(sleep_frame(app));
        app.complete_frame(false);
        assert(app.view() == View::Error && rotating_store.last_lock_screen().empty());
        app.cancel_sleep(); driver.present(); driver.close(); driver.present();
        assert(sleep_frame(app) && app.view() == View::Sleeping && rotating_store.last_lock_screen().empty());
        driver.present();
        assert(rotating_store.last_lock_screen().empty());
        app.wake(); driver.present(); settle();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(sleep_frame(app)); driver.present(); app.wake(); driver.present();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(sleep_frame(app) && rotating_store.last_lock_screen() == "02.png");
        driver.present(); app.wake(); driver.present(); settle();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(rotating_store.clear_cache() == StoreStatus::Ok);
        const auto decoded = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(rotating_store.last_lock_screen() == "01.png" && graphics::image_decode_count() == decoded + 1);
        fs::create_directory(rotating / "PicoPage/data/last-lock-screen.txt.tmp");
        app.wake(); driver.present(); settle(); app.poll_background();
        assert(app.view() == View::Library && !app.pending_frame() && app.status().find("未保存") == std::string::npos);
        assert(rotating_store.last_lock_screen() == "01.png");
        fs::remove(rotating / "PicoPage/data/last-lock-screen.txt.tmp");
        assert(sleep_frame(app) && rotating_store.last_lock_screen() == "02.png");
        driver.present();
    }
    {
        const auto rotating = root / "Rotation";
        use_unified_footer_layout(rotating);
        ReaderApp rebooted(rotating.string(), "rotation-reboot", true, true); Driver driver{rebooted};
        assert(rebooted.initialize()); driver.present();
        assert(FileStore(rotating.string()).last_lock_screen() == "02.png");
        assert(sleep_frame(rebooted)); driver.present(); rebooted.wake(); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (rebooted.background_due()) {
            rebooted.background_step(); rebooted.poll_background();
            if (rebooted.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(FileStore(rotating.string()).last_lock_screen() == "01.png");
    }
    for (const auto* mode : {"cover", "reading", "simple", "custom"}) {
        const auto feedback = root / (std::string("ImmediateFeedback-") + mode);
        write(feedback / "PicoPage/settings.toml", std::string("schema_version=1\n[power]\nsleep_screen='") + mode + "'\n");
        use_unified_footer_layout(feedback);
        ReaderApp app(feedback.string(), "immediate-feedback", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        assert(app.begin_sleep() && app.pending_frame());
        assert(app.view() == View::Library && !app.sleep_pending());
        const auto feedback_pixels = app.canvas().pixels();
        assert(feedback_pixels != original);
        app.poll_background();
        assert(app.canvas().pixels() == feedback_pixels);
        app.cancel_sleep();
        assert(app.canvas().pixels() == feedback_pixels);
        driver.present();
        assert(app.canvas().pixels() == original && !app.pending_frame());
        app.show_error("测试错误。"); driver.present();
        const auto error_pixels = app.canvas().pixels();
        assert(app.begin_sleep()); driver.present();
        app.cancel_sleep(); driver.present();
        assert(app.view() == View::Error && app.canvas().pixels() == error_pixels);
        assert(app.begin_sleep()); driver.present();
        app.show_error("新的测试错误。");
        const auto newer_error = app.canvas().pixels();
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == newer_error);
    }
    for (int action : {0, 1, 2}) {
        const bool fail_frame = action == 1, open_menu = action == 2;
        const auto waiting = root / (fail_frame ? "WaitFrameFailure" : open_menu ? "WaitPowerMenu" : "WaitCancel");
        write(waiting / "LockScreens/01.png", png);
        write(waiting / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        use_unified_footer_layout(waiting);
        ReaderApp app(waiting.string(), "wait-footer", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        const auto decodes = graphics::image_decode_count();
        assert(app.begin_sleep());
        assert(app.pending_frame() && !app.sleep_pending());
        assert(app.pending_frame()->region && app.pending_frame()->region->y == 1128 && app.pending_frame()->region->height == 88);
        assert(std::equal(original.begin(), original.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
        assert(!app.prepare_sleep() && graphics::image_decode_count() == decodes);
        app.poll_background();
        assert(std::string(app.background_state()) != "sleep-cover");
        app.complete_frame(!fail_frame);
        if (!fail_frame) {
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(1500));
            assert(!app.prepare_sleep() && app.sleep_pending());
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        app.cancel_sleep();
        assert(!app.sleep_pending());
        if (open_menu) {
            assert(app.show_power_menu());
            assert(app.power_menu_pending());
            pico_page::input::SleepInput suppressed;
            suppressed.begin();
            const auto before_menu = app.canvas().pixels();
            for (const auto kind : {pico_page::platform::EventKind::Touch, pico_page::platform::EventKind::K1,
                                    pico_page::platform::EventKind::K2, pico_page::platform::EventKind::K3}) {
                suppressed.accept({kind, pico_page::platform::EventPhase::Begin, 1, 600, 50});
                suppressed.accept({kind, pico_page::platform::EventPhase::End, 1, 600, 50});
                assert(suppressed.active() && !suppressed.power() && !suppressed.menu());
                assert(app.power_menu_pending() && app.canvas().pixels() == before_menu);
            }
            driver.present();
            while (app.view() != View::PowerMenu) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(!app.power_menu_pending());
            suppressed.clear();
            driver.tap(300, 1120); driver.present();
            assert(app.view() == View::Library && app.canvas().pixels() == original);
        } else if (fail_frame) {
            assert(app.view() == View::Error && app.status().find("屏幕局部更新失败") != std::string::npos);
            const auto error_pixels = app.canvas().pixels();
            driver.present(); app.wake(false);
            assert(app.view() == View::Error && !app.pending_frame() && app.canvas().pixels() == error_pixels);
        } else {
            assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 1128 &&
                   app.pending_frame()->region->height == 88);
            driver.present();
            assert(app.view() == View::Library && app.canvas().pixels() == original);
        }
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(FileStore(waiting.string()).last_lock_screen().empty());
    }
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    {
        const auto waiting = root / "WaitAllocationFailure";
        write(waiting / "LockScreens/01.png", png);
        write(waiting / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        use_unified_footer_layout(waiting);
        ReaderApp app(waiting.string(), "wait-allocation-failure", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(1500));
        fail_wait_footer_malloc = true;
        assert(app.begin_sleep());
        assert(!app.prepare_sleep() && app.sleep_pending());
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!failed_wait_footer_mallocs.load()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.view() == View::Library && !app.pending_frame() && app.canvas().pixels() == original);
        app.cancel_sleep(); fail_wait_footer_malloc = false;
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.pending_frame() && app.cache_usage().cover_pixels == 0);
        assert(FileStore(waiting.string()).last_lock_screen().empty());
        const auto decodes = graphics::image_decode_count();
        assert(sleep_frame(app) && app.view() == View::Sleeping);
        assert(graphics::image_decode_count() == decodes + 1);
        driver.present();
    }
#endif
    for (bool slept : {false, true}) {
        const auto blocked = root / (slept ? "CommitFailuresSlept" : "CommitFailuresCancelled");
        write(blocked / "LockScreens/01.png", png);
        write(blocked / "PicoPage/cache/lockscreens", "blocked");
        write(blocked / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        fs::create_directories(blocked / "PicoPage/data/last-lock-screen.txt.tmp");
        use_unified_footer_layout(blocked);
        ReaderApp app(blocked.string(), "commit-failures", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto decodes = graphics::image_decode_count();
        assert(sleep_frame(app) && app.view() == View::Sleeping && graphics::image_decode_count() == decodes + 1);
        driver.present(); app.wake(slept); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.poll_background();
        assert(app.view() == View::Library && !app.pending_frame());
        assert(app.status().find("未保存") == std::string::npos && app.status().find("简洁屏保") == std::string::npos);
        assert(FileStore(blocked.string()).last_lock_screen().empty());
    }
    for (bool overlay : {false, true}) {
        const auto blocked = root / (overlay ? "AlphaCacheFailure" : "CacheFailure");
        const std::string source = overlay ? std::string(reinterpret_cast<const char*>(kRgbaPng), sizeof(kRgbaPng)) : png;
        write(blocked / "LockScreens/01.png", source);
        write(blocked / "PicoPage/cache/lockscreens", "blocked");
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = blocked.string(); request.preview = true;
        request.sleep_overlay = overlay;
        if (overlay) request.lock_background = std::make_shared<graphics::Canvas>();
        ContentJob job(request); assert(job.start()); job.wait();
        assert(job.result.image && !job.result.cache_finished && job.result.retryable_failure());
        assert(job.result.error.find("缓存未保存") != std::string::npos);
        if (overlay) {
            std::string layer; bool alpha = false;
            assert(graphics::decode_png_layer(std::vector<std::uint8_t>(source.begin(), source.end()), 684, 1216, layer, alpha, detail) && alpha);
            graphics::Canvas expected;
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            assert(job.result.image->pixels() == expected.pixels());
        }
        request.lock_screen_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        const auto decoded = graphics::image_decode_count();
        ContentJob expired(request); assert(expired.start()); expired.wait();
        assert(!expired.result.image && !expired.result.cache_finished && expired.result.retryable_failure());
        assert(graphics::image_decode_count() == decoded);
    }
    {
        const auto resumed = root / "WakeFailure";
        fs::create_directories(resumed / "Books");
        fs::copy_file(fixtures / "image-cover.epub", resumed / "Books/cover.epub");
        write(resumed / "LockScreens/broken.png", "broken PNG");
        write(resumed / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='broken.png'\n");
        use_unified_footer_layout(resumed);
        ReaderApp app(resumed.string(), "wake-failure", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        const auto saved = *app.saved_record();
        const auto body = app.canvas().pixels();
        assert(sleep_frame(app)); driver.present();
        assert(FileStore(resumed.string()).clear_cache() == StoreStatus::Ok);
        const auto decodes = graphics::image_decode_count();
        bool notice_seen = false;
        driver.frame_observer = [&](const Frame& frame) {
            if (app.status().find("简洁屏保") != std::string::npos && frame.region && frame.region->y == 1128) {
                assert(app.view() == View::Reading);
                notice_seen = true;
            }
        };
        app.wake(); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.content_busy() || !notice_seen) {
            app.poll_background();
            if (app.pending_frame()) {
                driver.present();
            }
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.view() == View::Reading && !app.content_busy());
        driver.frame_observer = {};
        assert(graphics::image_decode_count() > decodes);
        assert(*app.saved_record() == saved);
        assert(std::equal(body.begin(), body.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
        driver.tap(342, 500); driver.present(); driver.tap(50, 50); driver.present();
        assert(app.view() == View::Library);
        for (int i = 0; i < 2; ++i) {
            assert(sleep_frame(app)); driver.present();
            app.wake(); driver.present(); app.poll_background();
            assert(app.view() == View::Library && !app.content_busy() && *app.saved_record() == saved);
            assert(app.status().find("简洁屏保") != std::string::npos);
            assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 1120);
            driver.present();
        }
    }
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "locks", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::LockScreen, 1, ContentJob::StartFailure::TaskCreate);
        assert(app.background_due()); app.background_step();
        assert(!app.background_due());
        const auto retry_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app.background_due()) {
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.background_step();
        while (app.background_due()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.sleep_pending() && app.view() == View::Library && app.cache_usage().cover_pixels == 0);
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        auto expected = run(true, "02.PNG"); assert(expected.image);
        assert(app.canvas().pixels() == expected.image->pixels());
        app.wake(); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(480, 350); driver.present(); driver.tap(330, 470); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreens); driver.refresh();
        driver.tap(300, 190); driver.present(); driver.tap(450, 1020); driver.present();
        driver.tap(500, 1120); driver.present();
        assert(store.load_settings().settings.sleep_image.empty());
    }
    {
        const auto switched = root / "CoverSwitch";
        write(switched / "LockScreens/custom.png", png);
        write(switched / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='cover'\nsleep_image='custom.png'\n");
        fs::create_directories(switched / "Books");
        fs::copy_file(fixtures / "image-cover.epub", switched / "Books/cover.epub");
        use_unified_footer_layout(switched);
        ReaderApp app(switched.string(), "cover-switch", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app)); driver.present();
        const auto default_sleep_pixels = app.canvas().pixels();
        app.wake(); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        driver.tap(480, 350); driver.present(); driver.tap(500, 1120); driver.present();
        driver.tap(60, 50); driver.present();
        opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        driver.tap(342, 500); driver.present(); driver.tap(50, 50); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        assert(app.view() == View::PowerSettings);
        const auto prepare_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) != "sleep-cover") {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            app.background_step();
            assert(std::chrono::steady_clock::now() < prepare_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        driver.tap(150, 240); driver.present(); driver.tap(500, 1120); driver.present();
        assert(app.view() == View::Settings);
        assert(!app.prepare_sleep() && app.sleep_pending());
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixels() == default_sleep_pixels);
    }
    for (const bool usb : {true, false}) {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "lock-transfer", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        app.background_step();
        assert(std::string(app.background_state()) == "sleep-cover");
        driver.tap(600, 50); driver.present(); driver.tap(300, 180); driver.present();
        assert(app.view() == View::Import);
        driver.tap(342, usb ? 330 : 660);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            const bool ready = usb ? app.take_usb_transfer_action() == UsbTransferAction::Start :
                                     app.take_portal_action() == PortalAction::Upload;
            if (ready) break;
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(usb ? app.prepare_usb_transfer() : app.prepare_portal());
        if (app.pending_frame()) driver.present();
    }
    for (int i = 0; i < 257; ++i) write(root / "LockScreens" / ("overflow-" + std::to_string(i) + ".png"), png);
    assert(store.lock_screen_files(names) == StoreStatus::Invalid && names.empty());
    fs::remove_all(root / "LockScreens");
    const auto missing = run(false);
    assert(!run(true).image && !missing.cache_finished && !missing.retryable_failure());
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "empty-locks", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        app.wake(); driver.present(); app.poll_background();
        assert(app.view() == View::Library && app.status().find("简洁屏保") != std::string::npos);
        if (app.pending_frame()) driver.present();
        for (const auto& point : {std::pair{150, 240}, std::pair{480, 240}, std::pair{150, 350}}) {
            driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
            driver.tap(point.first, point.second); driver.present(); driver.tap(500, 1120); driver.present();
            assert(sleep_frame(app)); driver.present(); app.wake(); driver.present(); app.poll_background();
            assert(app.view() == View::Settings);
            driver.close(); driver.present(); assert(app.view() == View::Library);
        }
    }
}

static std::string update_manifest(const std::string& version, int progress_schema = update::progress_schema,
                                   const std::string& notes = "## 新增\\n- **书签**：可添加。", int config_schema = update::config_schema) {
    return "{\"manifest\":2,\"board\":\"read_pico\",\"layout\":\"ota7\",\"version\":\"" + version + "\",\"published_at\":\"2026-10-18\","
           "\"url\":\"https://picopage.wulu.zone/firmware/pico-page-" + version + "-read_pico-release.bin\",\"size\":2936012,"
           "\"sha256\":\"" + std::string(64, 'a') + "\",\"data_schema\":{\"progress\":" + std::to_string(progress_schema) +
           ",\"config\":" + std::to_string(config_schema) + "},\"notes\":\"" + notes + "\"}";
}
static void update_test(const fs::path& root) {
    fs::remove_all(root);
    write(root / "PicoPage/network.toml", provision::network_toml({{{"home", "password123"}, 0}}));
    const auto state = [&] {
        update::State loaded;
        assert(update::decode_state(read(root / "PicoPage/cache" / update::state_cache), loaded));
        return loaded;
    };
    const auto step = [](ReaderApp& app, Driver& driver, int x, int y) {
        driver.tap(x, y);
        if (app.pending_frame()) driver.present();
    };
    const auto open_page = [&](ReaderApp& app, Driver& driver) {
        assert(app.initialize()); driver.present(); assert(app.view() == View::Library);
        driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 856); driver.present(); assert(app.view() == View::Update);
    };
    const auto check = [&](ReaderApp& app, Driver& driver, int y, const std::string& body, int status = 200,
                           UpdateFailure failure = UpdateFailure::None, const std::string& detail = "", int x = 300) {
        driver.tap(x, y); driver.present();
        assert(app.update_busy());
        const auto request = app.take_update_request();
        assert(request && request->kind == UpdateOperation::Kind::Check && request->url == update::manifest_url &&
               request->targets.networks.size() == 1 && network::live(request->cancelled) && !app.take_update_request());
        app.complete_update(request->id, failure, status, body, detail);
        driver.present();
        assert(!app.update_busy() && app.view() == View::Update);
    };
    {
        const auto card = root / "localized";
        write(card / "PicoPage/network.toml", provision::network_toml({{{"home", "password123"}, 0}}));
        write(card / "PicoPage/settings.toml", "schema_version=1\n[system]\nlanguage='vi'\n");
        auto manifest = update_manifest("0.2.0-beta.2");
        std::string vietnamese_notes = "## Ghi chú phát hành\\n";
        for (int i = 0; i < 40; ++i) vietnamese_notes += "- Các thay đổi đã hoàn tất.\\n";
        manifest.insert(manifest.size() - 1, ",\"notes_i18n\":{\"vi\":\"" + vietnamese_notes + "\"}");
        const auto choose_language = [&](ReaderApp& app, Driver& driver, int y, i18n::Language language) {
            step(app, driver, 30, 50);
            step(app, driver, 30, 50);
            assert(app.view() == View::Settings);
            step(app, driver, 300, 370);
            assert(app.view() == View::LanguageTimezoneSettings);
            step(app, driver, 300, 155);
            assert(app.view() == View::LanguageSettings);
            step(app, driver, 300, y);
            assert(app.language() == language);
            step(app, driver, 30, 50);
            step(app, driver, 30, 50);
            step(app, driver, 300, 856);
            assert(app.view() == View::Update && !app.take_update_request());
        };
        {
            ReaderApp app(card.string()); Driver driver{app};
            app.set_firmware_version("0.2.0-beta.1");
            open_page(app, driver);
            check(app, driver, 1130, manifest);
            step(app, driver, 300, 760);
            const auto first_page = app.canvas().pixels();
            driver.key(Input::K3); driver.present();
            assert(app.canvas().pixels() != first_page);
            choose_language(app, driver, 480, i18n::Language::English);
            step(app, driver, 300, 760);
            driver.key(Input::K3);
            assert(!app.pending_frame());
            choose_language(app, driver, 625, i18n::Language::Vietnamese);
        }
        ReaderApp reboot(card.string()); Driver driver{reboot};
        reboot.set_firmware_version("0.2.0-beta.1");
        open_page(reboot, driver);
        assert(reboot.language() == i18n::Language::Vietnamese && !reboot.take_update_request());
        step(reboot, driver, 300, 760);
        const auto cached_first_page = reboot.canvas().pixels();
        driver.key(Input::K3); driver.present();
        assert(reboot.canvas().pixels() != cached_first_page);
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_layout_supported(false);
        open_page(app, driver);
        step(app, driver, 300, 1130);
        assert(!app.update_busy() && !app.take_update_request());
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.1");
        open_page(app, driver);
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache));
        check(app, driver, 1130, "", 0, UpdateFailure::Link, "找不到网络「home」。");
        check(app, driver, 1130, "not found", 404);
        check(app, driver, 1130, "{\"manifest\":2,\"board\":\"other\"}", 200, UpdateFailure::None, "", 500);
        check(app, driver, 1130, update_manifest("0.2"), 200, UpdateFailure::None, "", 500);
        check(app, driver, 1130, "", 0, UpdateFailure::Internet, "无法解析更新服务器的地址", 500);
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache));
        driver.tap(500, 1130); driver.present(); assert(app.update_busy());
        driver.tap(300, 1130); driver.present(); assert(!app.update_busy() && !app.take_update_request());
        driver.tap(500, 1130); driver.present();
        auto held = app.take_update_request(); assert(held);
        driver.tap(300, 1130); driver.present();
        assert(app.update_busy() && !network::live(held->cancelled));
        step(app, driver, 300, 1130); assert(app.update_busy());
        app.complete_update(held->id + 1, UpdateFailure::None, 200, update_manifest("0.2.0-beta.2"), "");
        assert(app.update_busy() && !app.pending_frame());
        app.complete_update(held->id, UpdateFailure::None, 200, update_manifest("0.2.0-beta.2"), "");
        driver.present(); assert(!app.update_busy() && !fs::exists(root / "PicoPage/cache" / update::state_cache));

        check(app, driver, 1130, update_manifest("0.2.0-beta.2", update::progress_schema,
              "## 新增\\n" + [] { std::string items; for (int i = 0; i < 60; ++i) items += "- 第 " + std::to_string(i) + " 项改动，说明文字较长以便换行和分屏。\\n"; return items; }()), 200, UpdateFailure::None, "", 500);
        auto cached = state();
        assert(cached.manifest && cached.manifest->version == "0.2.0-beta.2" && cached.pending_to.empty());
        driver.tap(300, 760); driver.present();
        const auto first = app.canvas().pixels();
        driver.key(Input::K3); driver.present(); assert(app.canvas().pixels() != first);
        driver.key(Input::K1); driver.present(); assert(app.canvas().pixels() == first);
        driver.key(Input::K1); assert(!app.pending_frame());
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Update);

        step(app, driver, 300, 1040); assert(!app.update_busy());
        assert(app.canvas().pixel(24, 1040) == 1);
        app.set_battery(19); step(app, driver, 300, 1040); assert(!app.update_busy());
        assert(app.canvas().pixel(24, 1040) == 1);
        app.set_battery(std::nullopt, true); driver.tap(300, 1040); driver.present();
        assert(app.update_busy() && !app.open_book("Books/none.epub"));
        auto download = app.take_update_request();
        assert(download && download->kind == UpdateOperation::Kind::Download && download->size == 2936012 &&
               download->url == cached.manifest->url && download->sha256 == std::string(64, 'a') &&
               download->version == "0.2.0-beta.2");
        app.update_progress(download->id, 2936012 / 2);
        assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 300);
        driver.present();
        app.update_progress(download->id, 2936012 / 2 + 4096); assert(!app.pending_frame());
        app.update_progress(download->id + 1, 2936012); assert(!app.pending_frame());
        app.update_progress(download->id, 2936012); assert(app.pending_frame() && !app.pending_frame()->region);
        driver.present();
        app.complete_update(download->id, UpdateFailure::Mismatch, 0, "", ""); driver.present();
        assert(!app.update_busy() && app.take_power_request().action == PowerAction::None);
        driver.tap(300, 1020); driver.present(); assert(app.update_busy());
        download = app.take_update_request(); assert(download && download->kind == UpdateOperation::Kind::Download);
        app.stop_wifi(); if (app.pending_frame()) driver.present();
        assert(!network::live(download->cancelled) && app.update_busy());
        app.complete_update(download->id, UpdateFailure::Cancelled, 0, "", ""); driver.present();
        assert(!app.update_busy() && app.view() == View::Update);
        driver.tap(300, 1040); driver.present();
        download = app.take_update_request(); assert(download);
        app.complete_update(download->id, UpdateFailure::None, 0, "", ""); driver.present();
        driver.tap(300, 1130); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 856); driver.present(); assert(app.view() == View::Update);
        app.set_battery(19);
        step(app, driver, 300, 1020); assert(app.take_power_request().action == PowerAction::None);
        app.set_battery(40);
        driver.tap(300, 1020);
        auto drained = app.take_power_request(); assert(drained.install);
        app.set_battery(std::nullopt);
        assert(!app.prepare_power(drained) && app.view() == View::Update); driver.present();
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache) || state().pending_to.empty());
        app.set_battery(std::nullopt, true);
        driver.tap(300, 1020);
        const auto power = app.take_power_request();
        assert(power.action == PowerAction::Restart && power.install && !power.without_save);
        assert(app.prepare_power(power) && app.view() == View::PowerOff); driver.present();
        assert(app.close_power_files() && state().pending_to.empty() && state().pending_from.empty());
        app.record_install();
        cached = state();
        assert(cached.pending_from == "0.2.0-beta.1" && cached.pending_to == "0.2.0-beta.2" &&
               cached.manifest && cached.manifest->version == "0.2.0-beta.2");

    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.2");
        assert(app.initialize() && app.view() == View::Update); driver.present();
        const auto summary = app.canvas().pixels();
        driver.key(Input::K3); driver.present(); assert(app.canvas().pixels() != summary);
        driver.tap(300, 1050); driver.present();
        assert(app.view() == View::Library && state().pending_to.empty() && state().skipped.empty());
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.2");
        assert(app.initialize() && app.view() == View::Library); driver.present();
    }
    {
        update::State pending;
        pending.pending_from = "0.2.0-beta.1"; pending.pending_to = "0.2.0-beta.2";
        write(root / "PicoPage/cache" / update::state_cache, update::encode_state(pending));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.1"); app.set_battery(80);
        assert(app.initialize() && app.view() == View::Update); driver.present();
        step(app, driver, 300, 300); step(app, driver, 600, 50);
        driver.key(Input::K3); assert(!app.pending_frame() && app.view() == View::Update);
        driver.tap(300, 1130); driver.present();
        assert(app.view() == View::Library && state().pending_to.empty() && state().skipped == "0.2.0-beta.2");
        driver.tap(600, 50); driver.present(); driver.tap(300, 856); driver.present(); assert(app.view() == View::Update);
        check(app, driver, 1130, update_manifest("0.2.0-beta.2"));
        step(app, driver, 300, 1040); assert(!app.update_busy() && state().skipped == "0.2.0-beta.2");
        check(app, driver, 1130, update_manifest("0.2.0-beta.3", update::progress_schema + 1));
        assert(state().skipped.empty());
        driver.tap(300, 1040); driver.present(); assert(!app.update_busy());
        driver.tap(300, 1130); driver.present(); assert(!app.update_busy());
        driver.tap(300, 1040); driver.present(); driver.tap(300, 1020); driver.present();
        const auto download = app.take_update_request();
        assert(download && download->version == "0.2.0-beta.3");
        app.complete_update(download->id, UpdateFailure::Network, 0, "", ""); driver.present();
        driver.tap(300, 1130); driver.present(); assert(!app.update_busy() && app.view() == View::Update);
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.9+g1234567.dirty"); app.set_battery(80);
        open_page(app, driver);
        const auto shown = *state().manifest;
        const auto unchanged = update_manifest(shown.version, shown.progress_schema);
        driver.tap(300, 1040); driver.present();
        auto confirm = app.take_update_request();
        assert(confirm && confirm->kind == UpdateOperation::Kind::Check);
        app.complete_update(confirm->id, UpdateFailure::None, 200, unchanged, ""); driver.present();
        assert(!app.update_busy() && !app.take_update_request());
        driver.tap(300, 1020); driver.present();
        auto download = app.take_update_request();
        assert(download && download->kind == UpdateOperation::Kind::Download && download->version == "0.2.0-beta.3" &&
               download->url == shown.url && download->sha256 == shown.sha256);
        app.complete_update(download->id, UpdateFailure::Cancelled, 0, "", ""); driver.present();
        assert(!app.update_busy());
    }
    for (bool cached : {false, true}) {
        for (int formats = 0; formats < 4; ++formats) {
            const auto card = root / "schema-confirmation";
            fs::remove_all(card);
            write(card / "PicoPage/network.toml", provision::network_toml({{{"home", "password123"}, 0}}));
            const auto body = update_manifest("0.4.0", update::progress_schema + (formats & 1), "",
                                               update::config_schema + ((formats >> 1) & 1));
            update::Manifest manifest;
            std::string error;
            assert(update::parse_manifest(body, manifest, error));
            update::State saved;
            saved.manifest = manifest;
            write(card / "PicoPage/cache" / update::state_cache, update::encode_state(saved));
            ReaderApp app(card.string()); Driver driver{app};
            app.set_firmware_version("0.3.0+g1234567.dirty"); app.set_battery(80);
            open_page(app, driver);
            if (!cached) check(app, driver, 920, body);
            driver.tap(300, 1040); driver.present();
            if (cached) {
                const auto request = app.take_update_request();
                assert(request && request->kind == UpdateOperation::Kind::Check);
                app.complete_update(request->id, UpdateFailure::None, 200, body, ""); driver.present();
            }
            if (formats) {
                assert(!app.update_busy() && !app.take_update_request());
                driver.key(Input::K2); assert(app.pending_frame()); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(300, 1130); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(300, 1040); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(300, 1020); driver.present();
            }
            const auto download = app.take_update_request();
            assert(download && download->kind == UpdateOperation::Kind::Download && download->version == manifest.version &&
                   download->url == manifest.url && download->sha256 == manifest.sha256);
            app.complete_update(download->id, UpdateFailure::Cancelled, 0, "", ""); driver.present();
            assert(!app.update_busy() && !app.take_update_request());
        }
    }
    fs::remove_all(root / "schema-confirmation");
    {
        auto forged = state();
        forged.manifest->url = "https://example.com/firmware/pico-page-0.2.0-beta.3-read_pico-release.bin";
        forged.manifest->sha256 = std::string(64, 'f');
        write(root / "PicoPage/cache" / update::state_cache, update::encode_state(forged));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.9+g1234567.dirty"); app.set_battery(80);
        open_page(app, driver);
        driver.tap(300, 1040); driver.present();
        const auto confirm = app.take_update_request();
        assert(confirm && confirm->kind == UpdateOperation::Kind::Check && confirm->url == update::manifest_url);
        app.complete_update(confirm->id, UpdateFailure::None, 200, update_manifest("0.2.0-beta.3", update::progress_schema + 1), "");
        driver.present();
        assert(!app.update_busy() && !app.take_update_request() && state().manifest->sha256 == std::string(64, 'a'));
        write(root / "PicoPage/cache" / update::state_cache, update::encode_state(forged));
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.9+g1234567.dirty"); app.set_battery(80);
        open_page(app, driver);
        driver.tap(300, 1040); driver.present();
        const auto confirm = app.take_update_request();
        assert(confirm && confirm->kind == UpdateOperation::Kind::Check);
        app.complete_update(confirm->id, UpdateFailure::Network, 0, "", ""); driver.present();
        assert(!app.update_busy() && !app.take_update_request());
        const auto failed = app.canvas().pixels();
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 890); driver.present(); assert(app.view() == View::Update && app.canvas().pixels() == failed);
        driver.tap(300, 1040); driver.present();
        const auto again = app.take_update_request();
        assert(again && again->kind == UpdateOperation::Kind::Check);
        app.complete_update(again->id, UpdateFailure::Cancelled, 0, "", ""); driver.present();
    }
    {
        write(root / "PicoPage/settings.toml", "schema_version=1\n[network]\nwifi_enabled=false\n");
        {
            ReaderApp app(root.string()); Driver driver{app};
            app.set_firmware_version("0.2.0-beta.3"); app.set_battery(80);
            open_page(app, driver);
            driver.tap(300, 1130); driver.present();
            assert(app.view() == View::WifiSettings && !app.update_busy());
        }
        for (const bool configured : {true, false}) {
            if (!configured) {
                fs::remove(root / "PicoPage/settings.toml");
                fs::remove(root / "PicoPage/network.toml");
            }
            for (const bool notes : {false, true}) {
                ReaderApp app(root.string()); Driver driver{app};
                app.set_firmware_version("0.2.0-beta.1"); app.set_battery(80);
                open_page(app, driver);
                if (notes) { driver.tap(300, 760); driver.present(); assert(app.view() == View::Update); }
                driver.tap(300, 1040); driver.present();
                assert(app.view() == View::WifiSettings && !app.update_busy() && !app.take_update_request());
            }
        }
        write(root / "PicoPage/network.toml", provision::network_toml({{{"home", "password123"}, 0}}));
        fs::remove(root / "PicoPage/settings.toml");
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.3"); app.set_battery(80);
        open_page(app, driver);
        step(app, driver, 300, 1040); assert(!app.update_busy());
        check(app, driver, 1130, update_manifest("0.3.0", update::progress_schema - 1));
        assert(state().manifest->version == "0.3.0");
        step(app, driver, 300, 1040); assert(!app.update_busy());
    }
}
static void return_origin_test(const fs::path& root, const fs::path& fixtures, bool async,
                               const std::string& scenario) {
    fs::create_directories(root / "Books/Sub");
    fs::copy_file(fixtures / "long-chapter.epub", root / "Books/book.epub");
    for (int i = 0; i < 10; ++i)
        fs::copy_file(fixtures / "valid.epub", root / ("Books/Sub/a" + std::to_string(i) + ".epub"));
    const auto config = root / "PicoPage/settings.toml";
    write(config, "schema_version=1\n[library]\nsort='name'\n[power]\nsleep_screen='" +
                  std::string(scenario == "sleep-settings-custom" ? "custom" : "simple") + "'\n");
    ReaderApp app(root.string(), "return-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, "Books/book.epub");
    if (scenario == "first-frame") {
        assert(!app.saved_record()); app.complete_frame(false);
        assert(app.view() == View::Error && app.status() == "屏幕更新失败。返回将回到书库。");
        driver.present();
        const auto failure = app.canvas().pixels();
        driver.close(); driver.present(); assert(app.view() == View::Library && !app.saved_record());
        app.show_error("屏幕更新失败。返回将回到书库。"); driver.present();
        assert(std::equal(failure.begin() + 1080 * app.canvas().stride(),
                          failure.begin() + 1176 * app.canvas().stride(),
                          app.canvas().pixels().begin() + 1080 * app.canvas().stride()));
        driver.close(); driver.present(); assert(app.view() == View::Library && !app.saved_record());
        return;
    }
    driver.present();
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto saved = *app.saved_record();
    const auto body = app.canvas().pixels();
    const auto library = [&] {
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library);
    };
    const auto settings = [&] {
        library(); driver.tap(600, 50); driver.present();
        assert(app.view() == View::Settings);
    };
    View expected = View::Library;
    std::vector<std::uint8_t> library_pixels;
    if (scenario == "reading" || scenario == "sleep-reading" || scenario == "offline-reading") expected = View::Reading;
    else if (scenario == "settings" || scenario == "invalid-settings" || scenario == "typography-settings" ||
             scenario == "sleep-settings" || scenario == "sleep-settings-custom" || scenario == "sleep-power" || scenario == "offline-settings" || scenario == "card-settings" || scenario == "local-settings") {
        settings(); expected = View::Settings;
        if (scenario == "settings" || scenario == "sleep-power") {
            driver.tap(340, 640); driver.present(); assert(app.view() == View::PowerSettings);
            driver.tap(600, 750); driver.present();
        } else if (scenario == "typography-settings") {
            driver.tap(300, 480); driver.present(); assert(app.view() == View::Refresh);
            driver.tap(300, 280); driver.present(); driver.complete_content();
            assert(app.view() == View::Typography);
        }
    } else {
        library();
        if (scenario == "retry-save" || scenario == "retry-settings") {
            opened(app, "Books/book.epub"); driver.present();
            driver.key(Input::K3); app.complete_frame(true);
            const auto sidecar = root / "Books/book.epub.picopage";
            fs::rename(sidecar, sidecar.string() + ".held"); write(sidecar, "blocked");
            assert(app.open_book("Books/Sub/a0.epub"));
            app.complete_frame(true);
            driver.tap(580, 1170); assert(app.view() == View::Library);
            app.complete_frame(true);
            if (scenario == "retry-settings") { driver.tap(600, 50); app.complete_frame(true); }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background(); assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.view() == View::Error && *app.saved_record() == saved);
            driver.present();
            if (scenario == "retry-settings") {
                driver.close(); driver.present(); assert(app.view() == View::Settings);
                driver.tap(342, 1160); driver.present(); assert(app.view() == View::Error);
            } else {
                driver.tap(500, 1120); driver.present(); assert(app.view() == View::Error);
            }
            fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
            driver.tap(500, 1120); driver.present(); driver.complete_content();
            assert(app.view() == (scenario == "retry-settings" ? View::Settings : View::Library) &&
                   app.saved_record()->local_revision == saved.local_revision + 1);
            return;
        }
        driver.tap(300, 480); driver.present(); assert(app.view() == View::Library);
        driver.key(Input::K3); driver.present();
        library_pixels = app.canvas().pixels();
        if (scenario == "details" || scenario == "management") {
            driver.hold(300, 220); driver.present(); driver.complete_content();
            assert(app.view() == View::BookDetails);
            if (scenario == "management") {
                driver.tap(342, 918); driver.present(); assert(app.view() == View::BookManagement);
                for (int i = 0; i < 10; ++i)
                    write(root / ("Books/Sub/a" + std::to_string(i) + ".epub"), "changed");
                driver.tap(500, 1120);
                assert(app.view() == View::Error);
            }
        }
    }
    if (scenario.rfind("offline-", 0) == 0) {
        write(root / "PicoPage/sync.toml", "schema_version=1\ndom_version=20260812\nendpoint='https://example.invalid'\n"
                    "username='reader'\nuserkey='test-only-placeholder'\ndevice_id='return-test'\n");
        write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
        std::optional<NetworkOperation> request;
        if (scenario == "offline-settings") {
            driver.tap(300, 310); driver.present(); assert(app.view() == View::SyncSettings);
            driver.tap(300, 620); driver.present(); request = app.take_network_request();
            driver.tap(300, 1040);
        } else {
            driver.sync_view(); request = driver.check_remote(); driver.close();
        }
        assert(request && request->cancelled->load() && app.view() == View::NetworkClosing);
        driver.present(); driver.tap(300, 1120); driver.present();
        const auto returned = app.canvas().pixels();
        app.complete_network(request->id, 200, "{}", "");
        assert(!app.pending_frame() && app.canvas().pixels() == returned && app.view() == expected && *app.saved_record() == saved);
        return;
    }
    if (scenario.rfind("sleep-", 0) == 0) {
        assert(sleep_frame(app)); driver.present(); app.wake();
    } else {
        if (scenario == "settings") {
            fs::create_directory(config.string() + ".tmp");
            driver.tap(500, 1120); assert(app.view() == View::Error);
        } else if (scenario == "invalid-settings") {
            write(config, "schema_version=9\n");
            driver.tap(300, 480); assert(app.view() == View::Error);
        } else if (scenario == "local-settings") {
            driver.tap(300, 310); driver.present();
            driver.tap(300, 210); driver.present(); assert(app.view() == View::TextEntry);
            driver.tap(40, 860); app.poll_background();
            assert(app.pending_frame() && app.pending_frame()->region);
            app.complete_frame(false);
            assert(app.status() == "屏幕局部更新失败。返回将回到设置首页。");
        } else if (scenario == "screen") {
            driver.key(Input::K2); app.complete_frame(false);
            assert(app.status() == "屏幕更新失败。返回将回到书库。");
        } else if (scenario == "card-library") {
            app.card_unavailable(CardIssue::Removed); driver.present();
            assert(app.view() == View::Library);
            return;
        } else if (scenario.rfind("card-", 0) == 0) app.card_unavailable(CardIssue::Removed);
        else if (scenario != "management") app.show_error("测试错误。请返回。");
        driver.present(); assert(app.view() == View::Error); driver.refresh();
        driver.close();
    }
    driver.present(); driver.complete_content();
    if (scenario == "sleep-settings-custom") {
        app.poll_background();
        assert(app.view() == View::Settings && app.status().find("简洁屏保") != std::string::npos &&
               app.pending_frame() && app.pending_frame()->region);
        driver.present(); app.poll_background(); assert(!app.pending_frame());
    }
    assert(app.view() == expected && *app.saved_record() == saved);
    if (expected == View::Reading) assert(std::equal(body.begin(), body.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
    if (expected == View::Library && scenario != "card-library")
        assert(std::equal(library_pixels.begin(), library_pixels.begin() + 1120 * app.canvas().stride(), app.canvas().pixels().begin()));
}

static void body_image_cache_checks(const fs::path& root, const fs::path& fixtures) {
    fs::create_directories(root);
    FileStore store(root.string());
    const std::string name = "images/gray-v1/regression";
    const auto path = root / "PicoPage/cache" / name;
    graphics::Canvas original, readback;
    for (std::size_t i = 0; i < original.pixels().size(); ++i)
        original.data()[i] = static_cast<std::uint8_t>(i * 37);
    const std::string pixels(reinterpret_cast<const char*>(original.data()), original.pixels().size());
    const auto legacy = pixels + md5_hex(pixels);
    assert(store.save_cache(name, legacy) == StoreStatus::Ok);
    const auto read = [&](const std::function<bool()>& stop = {}) {
        std::unique_ptr<CacheReader> reader;
        assert(store.open_cache(name, legacy.size(), reader) == StoreStatus::Ok);
        return read_body_image_cache(*reader, readback, stop);
    };
    assert(read() && readback.pixels() == original.pixels());
    readback.clear(7);
    bool cancel_after_payload = false;
    assert(!read([&] {
        if (cancel_after_payload) return true;
        cancel_after_payload = readback.pixels() == original.pixels();
        return false;
    }));
    assert(cancel_after_payload && readback.pixels() == original.pixels());
    unsigned checks = 0;
    assert(!read([&] { return ++checks == 3; }));
    checks = 0;
    assert(!read([&] {
        if (++checks == 2) fs::resize_file(path, 16 * 1024);
        return false;
    }));
    assert(write_body_image_cache(store, name, original, {}));
    std::string saved;
    assert(store.load_cache(name, legacy.size(), saved) == StoreStatus::Ok && saved == legacy);
    for (bool damage_digest : {false, true}) {
        auto damaged = legacy;
        damaged[damage_digest ? damaged.size() - 1 : 0] ^= 1;
        assert(store.save_cache(name, damaged) == StoreStatus::Ok && !read());
    }
    assert(store.save_cache(name, legacy.substr(0, legacy.size() - 1)) == StoreStatus::Ok && !read());
    assert(store.save_cache(name, legacy) == StoreStatus::Ok);
    original.clear(7);
    checks = 0;
    assert(!write_body_image_cache(store, name, original, [&] { return ++checks == 3; }));
    assert(!fs::exists(path.string() + ".tmp"));
    assert(store.load_cache(name, legacy.size(), saved) == StoreStatus::Ok && saved == legacy);
    struct rlimit previous{};
    assert(getrlimit(RLIMIT_FSIZE, &previous) == 0);
    auto limited = previous; limited.rlim_cur = 16 * 1024;
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    assert(handler != SIG_ERR && setrlimit(RLIMIT_FSIZE, &limited) == 0);
    const bool written = write_body_image_cache(store, name, original, {});
    assert(setrlimit(RLIMIT_FSIZE, &previous) == 0);
    std::signal(SIGXFSZ, handler);
    assert(!written && !fs::exists(path.string() + ".tmp"));
    assert(store.load_cache(name, legacy.size(), saved) == StoreStatus::Ok && saved == legacy);

    ContentJob::Request request;
    request.kind = ContentJob::Kind::Image; request.root = root.string(); request.cache_name = name;
    request.path = (fixtures / "image-cover.epub").string();
    EpubDocument document; std::string error;
    assert(document.open(request.path, error)); request.identity = document.metadata();
    request.layout.width = 684; request.layout.height = 1216;
    request.page.images.push_back({0, 0, 0, 684, 1216, "EPUB/cover.png"});
    fs::remove(path);
    ContentJob cold(request); assert(cold.start()); cold.wait();
    assert(cold.result.error.empty() && cold.result.image && cold.result.failed_images.empty());
    const auto decoded = graphics::image_decode_count();
    auto unavailable = request; unavailable.path = (root / "missing.epub").string();
    ContentJob hot(unavailable); assert(hot.start()); hot.wait();
    assert(hot.result.image && hot.result.image->pixels() == cold.result.image->pixels());
    assert(graphics::image_decode_count() == decoded && hot.result.error.empty());
    assert(store.load_cache(name, legacy.size(), saved) == StoreStatus::Ok);
    saved[0] ^= 1;
    assert(store.save_cache(name, saved) == StoreStatus::Ok);
    fs::create_directory(path.string() + ".tmp");
    ContentJob fallback(request); assert(fallback.start()); fallback.wait();
    assert(fallback.result.error.empty() && fallback.result.failed_images.empty() && fallback.result.image);
    assert(fallback.result.image->pixels() == cold.result.image->pixels());
    assert(graphics::image_decode_count() == decoded + 1);
    fs::remove(path.string() + ".tmp");
}

static void dictionary_query_failure_test(const fs::path& root, const fs::path& fixtures, const char* font) {
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    fs::create_directories(root / "Fonts"); fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    write(root / "Books/query.txt", "中文甲乙丙丁戊己\n");
    fs::create_directories(root / "Dictionaries");
    const auto dict = fixtures.parent_path() / "dictionary-fixtures";
    for (const auto* name : {"bad", "good"})
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string("query-short") + suffix),
                          root / "Dictionaries" / (std::string(name) + suffix));
    { std::fstream index(root / "Dictionaries/bad.idx", std::ios::binary | std::ios::in | std::ios::out);
      index.seekp(-1, std::ios::end); index.put(static_cast<char>(255)); }
    write(root / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['bad.ifo','good.ifo']\n");
    counted_dictionary = (root / "Dictionaries/bad.dict.dz").string(); dictionary_preparations = 0;
    ReaderApp app(root.string(), "dictionary-query", true, true); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, "Books/query.txt"); driver.present();
    const auto saved = app.saved_record();
    int hit_x = -1, hit_y = -1;
    for (int y = 64; y < 150 && hit_x < 0; ++y)
        for (int x = 36; x < 640; ++x) if (app.can_long_press_at(x, y)) { hit_x = x; hit_y = y; break; }
    assert(hit_x >= 0);
    driver.hold(hit_x, hit_y); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && dictionary_preparations == 1);
    const auto short_hit = app.canvas().pixels();
    driver.tap(342, 1092); driver.present(); driver.complete_content();
    driver.tap(100, 230); driver.present(); driver.complete_content();
    assert(dictionary_preparations == 1 && app.canvas().pixels() != short_hit);
    driver.tap(342, 1172); driver.present(); driver.complete_content();
    assert(dictionary_preparations == 2);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    driver.hold(hit_x, hit_y); driver.present(); driver.complete_content();
    assert(dictionary_preparations == 2 && app.canvas().pixels() == short_hit);
    assert(app.saved_record() == saved);
    counted_dictionary.clear();
#else
    (void)root; (void)fixtures; (void)font;
#endif
}

static void dictionary_ui_test(const fs::path& root, const fs::path& fixtures, const char* font) {
    fs::create_directories(root / "Fonts"); fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    write(root / "Books/dictionary.txt", "omega apple alias duplicate 中文\nReading continues on the same page.\n");
    const auto dict = fixtures.parent_path() / "dictionary-fixtures";
    fs::create_directories(root / "Dictionaries/English");
    for (const auto* suffix : {".ifo", ".idx", ".dict.dz", ".syn.dz"})
        fs::copy_file(dict / (std::string("compressed") + suffix), root / "Dictionaries/English" / (std::string("main") + suffix));
    write(root / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['Missing/main.ifo','English/main.ifo']\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "dictionary", true, true); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, "Books/dictionary.txt"); driver.present();
    const auto saved = app.saved_record(); assert(saved);
    const auto body = app.canvas().pixels();
    int hit_x = -1, hit_y = -1;
    for (int y = 64; y < 150 && hit_x < 0; ++y)
        for (int x = 36; x < 640; ++x) if (app.can_long_press_at(x, y)) { hit_x = x; hit_y = y; break; }
    assert(hit_x >= 0);
    const auto shot = [&](const char* name, const ReaderApp& shown) {
        const char* folder = std::getenv("PICO_PAGE_DICTIONARY_SHOTS");
        if (!folder) return;
        fs::create_directories(folder);
        std::ofstream file(fs::path(folder) / (std::string(name) + ".pgm"), std::ios::binary);
        file << "P5\n684 1216\n255\n";
        for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x) file.put(static_cast<char>(shown.canvas().pixel(x, y) * 17));
        assert(file.good());
    };
    std::uint64_t contact_sequence = 0;
    const auto contact = [&](Phase phase, int x, int y, bool hold = false, bool deferred = false) {
        if (phase == Phase::Begin) contact_sequence = ++driver.sequence;
        AppInput input{{contact_sequence, phase, Input::TouchCenter}, true, x, y, deferred, hold};
        input.continuous = true; app.input(input);
    };
    contact(Phase::Begin, hit_x, hit_y, true);
    assert(app.view() == View::Dictionary && !app.content_busy() && app.pending_frame());
    const auto selecting = app.canvas().pixels();
    contact(Phase::Move, 400, hit_y + 130);
    contact(Phase::Move, 250, hit_y + 130);
    assert(app.canvas().pixels() == selecting && !app.content_busy());
    driver.present(); app.poll_background(); driver.present();
    assert(app.canvas().pixels() != selecting && !app.content_busy());
    shot("dictionary-selection", app);
    const auto before_release = app.canvas().pixels();
    contact(Phase::Move, 260, hit_y + 130, false, true);
    app.poll_background(true);
    assert(!app.pending_frame() && app.canvas().pixels() == before_release);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(3300));
    contact(Phase::End, 250, hit_y + 130);
    assert(app.content_busy() && !app.pending_frame());
    app.poll_background(); assert(!app.pending_frame() && app.canvas().pixels() == before_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    app.poll_background(); assert(app.pending_frame() && app.content_busy());
    driver.present();
    const auto loading = app.canvas().pixels();
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    app.poll_background(); assert(app.pending_frame() && app.content_busy() && app.canvas().pixels() != loading);
    driver.present(); shot("dictionary-slow", app);
    app.poll_background(); assert(!app.pending_frame());
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(0));
    unsigned slow_frames = 0;
    driver.frame_observer = [&](const Frame&) { ++slow_frames; };
    driver.complete_content();
    driver.frame_observer = {};
    assert(slow_frames == 1 && app.view() == View::Dictionary);
    assert(app.saved_record() == saved);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    assert(app.canvas().pixels() == body);
    contact(Phase::Begin, hit_x, hit_y, true);
    contact(Phase::Cancel, hit_x, hit_y);
    assert(app.view() == View::Dictionary && app.pending_frame());
    driver.present(); app.poll_background(); driver.present();
    contact(Phase::End, hit_x, hit_y);
    assert(app.view() == View::Reading && !app.pending_frame() && !app.content_busy());
    assert(app.canvas().pixels() == body && app.saved_record() == saved);
    contact(Phase::Begin, hit_x, hit_y, true, true);
    contact(Phase::End, hit_x, hit_y);
    assert(app.view() == View::Reading && !app.pending_frame());
    contact(Phase::Begin, hit_x, hit_y, true); driver.present();
    contact(Phase::Cancel, 0, 0, false, true);
    assert(!app.pending_frame() && app.begin_sleep()); driver.present();
    app.cancel_sleep(); if (app.pending_frame()) driver.present();
    app.poll_background(); if (app.pending_frame()) driver.present();
    contact(Phase::End, hit_x, hit_y);
    assert(app.view() == View::Reading && app.canvas().pixels() == body && app.saved_record() == saved);
    contact(Phase::Begin, hit_x, hit_y, true); driver.present();
    opened(app, "Books/dictionary.txt"); driver.present();
    contact(Phase::Move, 400, hit_y + 130);
    contact(Phase::End, 400, hit_y + 130);
    assert(app.view() == View::Reading && !app.pending_frame() && app.saved_record() == saved);
    driver.refresh();
    contact(Phase::Begin, hit_x, hit_y, true);
    const auto preview = app.canvas().pixels();
    contact(Phase::End, hit_x, hit_y);
    assert(!app.content_busy() && app.canvas().pixels() == preview);
    driver.present(); app.poll_background(); driver.complete_content();
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryPage, std::chrono::milliseconds(800));
    contact(Phase::Begin, hit_x, hit_y, true); driver.present();
    contact(Phase::End, hit_x, hit_y); app.poll_background();
    assert(!app.pending_frame());
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    app.poll_background(); app.poll_background();
    assert(app.pending_frame() && app.content_busy());
    driver.present();
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryPage, std::chrono::milliseconds(0));
    driver.complete_content();
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    contact(Phase::Begin, hit_x, hit_y, true); driver.present();
    contact(Phase::End, hit_x, hit_y);
    assert(app.content_busy() && !app.pending_frame());
    unsigned fast_frames = 0;
    driver.frame_observer = [&](const Frame&) { ++fast_frames; };
    driver.complete_content();
    driver.frame_observer = {};
    assert(fast_frames == 1);
    const auto automatic = app.canvas().pixels();
    driver.tap(480, dictionary_panel_top(app) + 36);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == automatic);
    int handle_x = -1, handle_y = -1;
    for (int y = 0; y < 1128 && handle_x < 0; ++y)
        for (int x = 0; x < 684; ++x) if (app.can_drag_selection_at(x, y)) { handle_x = x + 22; handle_y = y + 22; break; }
    assert(handle_x >= 0);
    contact(Phase::Begin, handle_x, handle_y);
    driver.present();
    driver.key(Input::K3); assert(!app.pending_frame());
    contact(Phase::End, handle_x, handle_y);
    app.poll_background(); driver.complete_content();
    assert(app.canvas().pixels() == automatic);
    contact(Phase::Begin, handle_x, handle_y);
    driver.present();
    contact(Phase::Move, 400, hit_y); driver.present();
    contact(Phase::End, 400, hit_y); driver.complete_content();
    assert(app.canvas().pixels() != automatic && app.saved_record() == saved);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    driver.hold(hit_x, hit_y); assert(app.view() == View::Dictionary && app.content_busy());
    driver.present();
    unsigned lookup_frames = 0;
    driver.frame_observer = [&](const Frame&) { ++lookup_frames; };
    driver.complete_content();
    driver.frame_observer = {};
    assert(lookup_frames == 1);
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    assert(app.canvas().pixels() != body); shot("dictionary-panel", app);
    const auto first = app.canvas().pixels();
    driver.refresh();
    driver.key(Input::K3); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() != first && app.saved_record() == saved);
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    fs::rename(root / "Fonts/LXGWWenKai-Regular.ttf", root / "Fonts/held.ttf");
    driver.key(Input::K3); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    fs::rename(root / "Fonts/held.ttf", root / "Fonts/LXGWWenKai-Regular.ttf");
    driver.key(Input::K3); driver.present(); driver.complete_content();
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    driver.tap(342, 1092); driver.present(); driver.complete_content(); shot("dictionary-sources", app);
    driver.refresh(); driver.tap(600, 50); driver.present();
    assert(app.canvas().pixels() == first && app.saved_record() == saved);
    driver.tap(342, 1092); driver.present(); driver.complete_content();
    driver.tap(100, 350); driver.present();
    assert(app.canvas().pixels() == first && !app.content_busy());
    driver.tap(342, 1092); driver.present(); driver.complete_content();
    driver.tap(400, 1140); driver.present(); driver.complete_content();
    assert(app.view() == View::DictionarySettings);
    driver.tap(100, 1140); driver.present(); driver.complete_content();
    driver.tap(500, 1140); driver.present();
    assert(app.view() == View::Dictionary && app.canvas().pixels() == first);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryList, std::chrono::milliseconds(200));
    driver.tap(342, 1092); driver.present(); app.poll_background();
    driver.tap(600, 50); driver.present();
    assert(app.canvas().pixels() == first);
    std::this_thread::sleep_for(std::chrono::milliseconds(220)); app.poll_background();
    assert(app.canvas().pixels() == first && !app.pending_frame());
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryList, std::chrono::milliseconds(0));
    driver.tap(342, 1092); driver.present(); driver.complete_content();
    driver.tap(100, 230); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() != first && app.saved_record() == saved);
    shot("dictionary-source-error", app);
    const auto unavailable_source = app.canvas().pixels();
    driver.tap(342, 1172); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == unavailable_source);
    driver.tap(342, 1092); driver.present(); driver.complete_content();
    driver.tap(100, 350); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    const auto chosen_source = app.canvas().pixels();
    const auto chosen_canvas = app.canvas();
    assert(chosen_source == first);
    driver.tap(300, 750);
    driver.tap(300, 750);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == chosen_source);
    driver.tap(598, 1092);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == chosen_source);
    driver.tap(85, 1092); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved && app.canvas().pixels() != chosen_source);
    for (int y = 730; y < 984; ++y)
        for (int x = 0; x < 684; ++x)
            assert(app.canvas().pixel(x, y) == chosen_canvas.pixel(x, y));
    const auto exhausted = app.canvas().pixels();
    driver.tap(85, 1092);
    assert(!app.content_busy() && !app.pending_frame());
    driver.tap(598, 1092);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == exhausted);
    shot("dictionary-source-navigation", app);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present(); driver.hold(hit_x, hit_y); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto second_page = app.canvas().pixels();
    const auto second_canvas = app.canvas();
    const int second_definition_top = dictionary_panel_top(app) + 108;
    fs::rename(root / "Fonts/LXGWWenKai-Regular.ttf", root / "Fonts/held.ttf");
    driver.tap(342, 1172); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    fs::rename(root / "Fonts/held.ttf", root / "Fonts/LXGWWenKai-Regular.ttf");
    driver.tap(342, 1172); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == second_page);
    driver.tap(342, 1172); driver.present(); driver.complete_content(); shot("dictionary-expanded", app);
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    for (int y = 0; y < 42; ++y)
        for (int x = 36; x < 648; ++x)
            assert(app.canvas().pixel(x, 108 + y) == second_canvas.pixel(x, second_definition_top + y));
    driver.tap(342, 1172); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == second_page);
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    assert(app.view() == View::Reading && app.saved_record() == saved && app.canvas().pixels() == body);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    assert(app.view() == View::Reading && app.saved_record() == saved);
    std::this_thread::sleep_for(std::chrono::milliseconds(220)); app.poll_background();
    assert(app.view() == View::Reading && !app.pending_frame());
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    contact(Phase::Begin, handle_x, handle_y); driver.present();
    const auto edited = app.canvas().pixels();
    std::this_thread::sleep_for(std::chrono::milliseconds(220)); app.poll_background();
    assert(app.view() == View::Dictionary && !app.pending_frame() && app.canvas().pixels() == edited);
    contact(Phase::Cancel, handle_x, handle_y); driver.present();
    assert(app.view() == View::Reading && app.canvas().pixels() == body);
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    assert(app.show_power_menu() && app.power_menu_pending());
    const auto menu_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (app.power_menu_pending()) {
        app.poll_background(); if (app.pending_frame()) driver.present();
        assert(std::chrono::steady_clock::now() < menu_deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(app.view() == View::PowerMenu && app.saved_record() == saved);
    driver.tap(300, 1120); driver.present(); assert(app.view() == View::Dictionary);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    assert(app.begin_sleep()); driver.present();
    assert(!app.prepare_sleep() && app.sleep_pending());
    app.cancel_sleep(); if (app.pending_frame()) driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    driver.tap(636, dictionary_panel_top(app) + 36); driver.present();
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    assert(sleep_frame(app)); driver.present();
    assert(app.view() == View::Sleeping && app.saved_record() == saved);
    app.wake(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record() == saved);
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    assert(!app.prepare_usb_transfer());
    driver.complete_content();
    assert(app.prepare_usb_transfer() && app.saved_record() == saved);
    app.show_usb_transfer(true, {}); driver.present();
    assert(app.view() == View::UsbTransfer);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(0));
    use_unified_footer_layout(root);
    ReaderApp management(root.string(), "dictionary", true, true); Driver manager{management};
    assert(management.initialize()); manager.present();
    opened(management, "Books/dictionary.txt"); manager.present();
    const auto manage = [&] {
    auto& app = management; auto& driver = manager;
    driver.tap(340, 500); driver.present(); assert(app.view() == View::Tools);
    driver.tap(60, 50); driver.present(); assert(app.view() == View::Library);
    driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
    driver.tap(300, 480); driver.present(); assert(app.view() == View::Refresh);
    driver.tap(300, 980); driver.present(); driver.complete_content();
    assert(app.view() == View::DictionarySettings); shot("dictionary-settings", app);
    driver.refresh();
    FileStore store(root.string());
    driver.tap(580, 190); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"English/main.ifo"}));
    driver.tap(580, 370); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"English/main.ifo", "Missing/main.ifo"}));
    driver.tap(120, 480); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"Missing/main.ifo", "English/main.ifo"}));
    const auto management_frame = app.canvas().pixels();
    driver.tap(540, 480);
    assert(app.view() == View::DictionarySettings && !app.content_busy() && !app.pending_frame());
    assert(app.canvas().pixels() == management_frame);
    const auto prior = read(root / "PicoPage/settings.toml");
    write(root / "PicoPage/settings.toml", prior + "\n# external modification\n");
    driver.tap(580, 190); driver.present();
    assert(read(root / "PicoPage/settings.toml") == prior + "\n# external modification\n");
    driver.tap(500, 1140); driver.present(); assert(app.view() == View::Settings);
    };
    manage();
    {
        const auto card = root / "Rich";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries/Sample");
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string("ui-rich") + suffix), card / "Dictionaries/Sample" / (std::string("main") + suffix));
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['Sample/main.ifo']\n");
        const std::vector<std::string> queries{"sample", "abcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefgh", "missing", "發"};
        for (std::size_t query = 0; query < queries.size(); ++query) {
            const auto book = "Books/sample-" + std::to_string(query) + ".txt";
            write(card / book, queries[query] + "\n");
            use_unified_footer_layout(card);
            ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
            assert(reader.initialize()); d.present(); opened(reader, book); d.present();
            const auto original = reader.canvas().pixels();
            const auto position = reader.saved_record();
            int x = -1, y = -1;
            for (int row = 64; row < 150 && x < 0; ++row)
                for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
            assert(x >= 0); d.hold(x, y); d.present(); d.complete_content();
            assert(reader.view() == View::Dictionary);
            shot(query == 0 ? "dictionary-rich-text" : query == 1 ? "dictionary-long-query" :
                 query == 2 ? "dictionary-missing-glyph" : "dictionary-traditional-headword", reader);
            if (query == 3) {
                graphics::Font expected_font; assert(expected_font.open(font) && expected_font.set_pixel_size(30));
                assert(!expected_font.missing(U'發'));
                graphics::Canvas expected;
                expected.clear();
                int above = 0, rows = 0; assert(expected_font.ink_rows(U'中', above, rows));
                const int heading_top = dictionary_panel_top(reader) + 36 + above - rows / 2 - expected_font.metrics().ascender;
                assert(expected_font.draw(expected, U'發', 24, heading_top + expected_font.metrics().ascender, 1, true));
                for (int row = heading_top; row < heading_top + 36; ++row)
                    for (int col = 24; col < 64; ++col)
                        assert(reader.canvas().pixel(col, row) == expected.pixel(col, row));
            }
            if (query == 0) {
                const auto first_page = reader.canvas().pixels();
                auto previous = first_page;
                for (int page = 0; page < 130; ++page) {
                    d.key(Input::K3); d.present(); d.complete_content();
                    assert(reader.canvas().pixels() != previous && reader.saved_record() == position);
                    previous = reader.canvas().pixels();
                }
                shot("dictionary-page-131", reader);
                for (int page = 0; page < 130; ++page) {
                    d.key(Input::K1); d.present(); d.complete_content();
                    assert(reader.canvas().pixels() != previous && reader.saved_record() == position);
                    previous = reader.canvas().pixels();
                }
                assert(reader.canvas().pixels() == first_page);
            }
            d.refresh(); d.tap(636, dictionary_panel_top(reader) + 36); d.present();
            assert(reader.view() == View::Reading && reader.canvas().pixels() == original && reader.saved_record() == position);
        }
    }
    {
        const auto card = root / "Placement";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        std::string lines;
        for (int i = 0; i < 16; ++i) lines += "apple\n";
        write(card / "Books/sample.txt", lines);
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        const auto original = reader.canvas().pixels();
        const auto position = reader.saved_record();
        const auto first_hit = [&](int from, int until) {
            for (int y = from; y < until; ++y)
                for (int x = 36; x < 640; ++x)
                    if (reader.can_long_press_at(x, y)) return std::pair<int, int>{x, y};
            assert(false); return std::pair<int, int>{0, 0};
        };
        const auto upper_start = first_hit(450, 550), lower_end = first_hit(850, 1000);
        const auto lower_start = first_hit(650, 750), upper_end = first_hit(280, 380);
        for (bool downward : {true, false}) {
            const auto start = downward ? upper_start : lower_start;
            const auto end = downward ? lower_end : upper_end;
            ++d.sequence;
            AppInput input{{d.sequence, Phase::Begin, Input::TouchCenter}, true, start.first, start.second, false, true};
            input.continuous = true; reader.input(input); d.present();
            input.event.phase = Phase::End; input.x = end.first; input.y = end.second; input.long_press = false;
            reader.input(input); d.present(); d.complete_content();
            const int top = downward ? 0 : 656;
            assert(reader.view() == View::Dictionary && reader.saved_record() == position);
            assert(reader.canvas().pixel(0, top) == 1);
            assert(reader.canvas().pixel(0, downward ? 656 : 0) == 15);
            d.tap(85, top + 364); assert(!reader.pending_frame() && !reader.content_busy());
            d.tap(114, top + 516); assert(!reader.pending_frame() && !reader.content_busy());
            d.tap(342, top + 516); assert(!reader.pending_frame() && !reader.content_busy());
            shot(downward ? "dictionary-panel-top" : "dictionary-panel-bottom", reader);
            const auto empty_result = reader.canvas().pixels();
            d.tap(342, top + 436); d.present(); d.complete_content();
            assert(reader.view() == View::DictionarySettings);
            d.tap(500, 1140); d.present();
            assert(reader.view() == View::Dictionary && reader.canvas().pixels() == empty_result);
            d.refresh();
            d.tap(600, top + 36); d.present();
            assert(reader.view() == View::Reading && reader.canvas().pixels() == original);
        }
    }
    {
        const auto card = root / "Sources";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        write(card / "Books/sample.txt", "apple\n");
        std::string enabled;
        for (int i = 0; i < 6; ++i) {
            const auto name = std::to_string(i);
            fs::create_directories(card / "Dictionaries" / name);
            for (const auto* suffix : {".ifo", ".idx", ".dict.dz", ".syn.dz"})
                fs::copy_file(dict / (std::string("compressed") + suffix), card / "Dictionaries" / name / (std::string("main") + suffix));
            if (i) enabled += ",";
            enabled += "'" + name + "/main.ifo'";
        }
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=[" + enabled + "]\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        const auto original = reader.canvas().pixels(); const auto saved_position = reader.saved_record();
        d.hold(130, 94); d.present(); d.complete_content();
        d.tap(342, 1092); d.present(); d.complete_content();
        const auto first_list = reader.canvas().pixels();
        d.key(Input::K3); d.present(); assert(reader.canvas().pixels() != first_list);
        d.key(Input::K1); d.present(); assert(reader.canvas().pixels() == first_list);
        d.key(Input::K3); d.present(); d.tap(100, 230); d.present(); d.complete_content();
        d.tap(342, 1092); d.present(); d.complete_content(); shot("dictionary-sources-page-2", reader);
        d.tap(400, 1140); d.present(); d.complete_content();
        assert(reader.view() == View::DictionarySettings);
        d.tap(580, 190); d.present();
        d.tap(500, 1140); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary && reader.saved_record() == saved_position);
        d.tap(636, dictionary_panel_top(reader) + 36); d.present(); assert(reader.canvas().pixels() == original);
    }
    {
        const auto card = root / "Navigation";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries");
        for (const auto* source : {"first", "bad", "absent", "last"})
            for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
                fs::copy_file(dict / (std::string(std::string_view(source) == "absent" ? "ui-rich" : "compressed") + suffix),
                              card / "Dictionaries" / (std::string(source) + suffix));
        for (const auto* source : {"first", "bad", "last"})
            fs::copy_file(dict / "compressed.syn.dz", card / "Dictionaries" / (std::string(source) + ".syn.dz"));
        { std::fstream index(card / "Dictionaries/bad.idx", std::ios::binary | std::ios::in | std::ios::out);
          index.seekp(-1, std::ios::end); index.put(static_cast<char>(255)); }
        write(card / "Books/sample.txt", "omega\n");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['first.ifo','bad.ifo','missing.ifo','absent.ifo','last.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        const auto original = reader.canvas().pixels(); const auto position = reader.saved_record();
        int hit_x = -1, hit_y = -1;
        for (int y = 64; y < 150 && hit_x < 0; ++y)
            for (int x = 36; x < 640; ++x) if (reader.can_long_press_at(x, y)) { hit_x = x; hit_y = y; break; }
        assert(hit_x >= 0); d.hold(hit_x, hit_y); d.present(); d.complete_content();
        const auto first_result = reader.canvas().pixels();
        ContentJob::fail_starts_for_test(ContentJob::Kind::DictionaryLookup, 1, ContentJob::StartFailure::TaskCreate);
        d.tap(598, 1092); d.present(); d.complete_content();
        assert(reader.saved_record() == position);
        const auto failed_navigation = reader.canvas().pixels(); assert(failed_navigation != first_result);
        d.tap(342, 1172); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary && reader.saved_record() == position);
        const auto last_result = reader.canvas().pixels(); assert(last_result != first_result);
        d.tap(598, 1092); assert(!reader.content_busy() && !reader.pending_frame());
        shot("dictionary-navigation-skipped", reader);
        d.tap(85, 1092); d.present(); d.complete_content();
        assert(reader.canvas().pixels() != first_result);
        assert(same_outside_source_row(reader.canvas().pixels(), first_result) && reader.saved_record() == position);
        d.tap(85, 1092); assert(!reader.content_busy() && !reader.pending_frame());
        ContentJob::fail_starts_for_test(ContentJob::Kind::DictionaryPage, 1, ContentJob::StartFailure::TaskCreate);
        d.tap(598, 1092); d.present(); d.complete_content();
        const auto failed_first_page = reader.canvas().pixels();
        d.tap(570, 1172); d.key(Input::K3);
        assert(!reader.content_busy() && !reader.pending_frame() && reader.canvas().pixels() == failed_first_page);
        d.tap(342, 1172); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == last_result && reader.saved_record() == position);
        d.tap(85, 1092); d.present(); d.complete_content();
        assert(same_outside_source_row(reader.canvas().pixels(), first_result));
        d.tap(342, 1092); d.present(); d.complete_content();
        d.tap(400, 1140); d.present(); d.complete_content();
        assert(reader.view() == View::DictionarySettings); shot("dictionary-known-source-error", reader);
        d.tap(500, 1140); d.present();
        assert(same_outside_source_row(reader.canvas().pixels(), first_result));
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
        d.tap(598, 1092); d.present(); reader.poll_background();
        d.tap(636, dictionary_panel_top(reader) + 36); d.present();
        std::this_thread::sleep_for(std::chrono::milliseconds(220)); reader.poll_background();
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(0));
        assert(reader.view() == View::Reading && !reader.pending_frame() && !reader.content_busy());
        assert(reader.canvas().pixels() == original && reader.saved_record() == position);
        write(card / "Books/unlisted.txt", "unlisted\n");
        opened(reader, "Books/unlisted.txt"); d.present();
        hit_x = hit_y = -1;
        for (int y = 64; y < 150 && hit_x < 0; ++y)
            for (int x = 36; x < 640; ++x) if (reader.can_long_press_at(x, y)) { hit_x = x; hit_y = y; break; }
        assert(hit_x >= 0); d.hold(hit_x, hit_y); d.present(); d.complete_content();
        const auto empty_result = reader.canvas(); const auto empty_position = reader.saved_record();
        d.tap(598, 1092); d.present(); d.complete_content();
        for (int y = 730; y < 984; ++y)
            for (int x = 0; x < 684; ++x) assert(reader.canvas().pixel(x, y) == empty_result.pixel(x, y));
        d.tap(342, 1092); d.present(); d.complete_content();
        d.tap(100, 470); d.present(); d.complete_content();
        d.tap(85, 1092); d.present(); d.complete_content();
        for (int y = 730; y < 984; ++y)
            for (int x = 0; x < 684; ++x) assert(reader.canvas().pixel(x, y) == empty_result.pixel(x, y));
        assert(reader.saved_record() == empty_position);
    }
    {
        const auto card = root / "AllMissing";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries");
        for (const auto* source : {"first", "second"})
            for (const auto* suffix : {".ifo", ".idx", ".dict.dz", ".syn.dz"})
                fs::copy_file(dict / (std::string("compressed") + suffix), card / "Dictionaries" / (std::string(source) + suffix));
        write(card / "Books/sample.txt", "unlisted\n");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['first.ifo','second.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        int x = -1, y = -1;
        for (int row = 64; row < 150 && x < 0; ++row)
            for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
        assert(x >= 0); d.hold(x, y); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary);
        const auto missing = reader.canvas().pixels();
        d.tap(598, 1092); d.tap(85, 1092);
        assert(!reader.content_busy() && !reader.pending_frame() && reader.canvas().pixels() == missing);
    }
    {
        const auto card = root / "Entries";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries/Sample");
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string("ui-entries") + suffix), card / "Dictionaries/Sample" / (std::string("main") + suffix));
        write(card / "Books/sample.txt", "sample\n");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['Sample/main.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        const auto position = reader.saved_record();
        d.hold(130, 94); d.present(); d.complete_content();
        const auto first_entry = reader.canvas().pixels();
        const int next_entry_y = dictionary_panel_top(reader) + 130;
        for (int index = 0; index < 33; ++index) {
            d.tap(570, next_entry_y); d.present(); d.complete_content();
            assert(reader.saved_record() == position);
            if (index == 31) { assert(reader.canvas().pixels() != first_entry); shot("dictionary-entry-33", reader); }
        }
        assert(reader.canvas().pixels() == first_entry);
    }
    std::vector<std::uint8_t> complete_definition;
    for (const auto* source : {"known-only", "binary-last"}) {
        const auto card = root / source;
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        write(card / "Books/sample.txt", "sample\n");
        fs::create_directories(card / "Dictionaries/Sample");
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string(source) + suffix), card / "Dictionaries/Sample" / (std::string("main") + suffix));
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['Sample/main.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/sample.txt"); d.present();
        int x = -1, y = -1;
        for (int row = 64; row < 150 && x < 0; ++row)
            for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
        assert(x >= 0); d.hold(x, y); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary);
        if (std::string_view(source) == "known-only") complete_definition = reader.canvas().pixels();
        else {
            assert(reader.canvas().pixels() != complete_definition);
            shot("dictionary-partial-fields", reader);
        }
    }
    std::vector<std::uint8_t> chinese_result;
    for (bool short_first : {false, true}) {
        const auto card = root / (short_first ? "ChineseBoth" : "ChineseLong");
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        write(card / "Books/chinese.txt", "中文词典\n");
        for (const auto* name : {"han-short", "han-long"}) {
            fs::create_directories(card / "Dictionaries" / name);
            for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
                fs::copy_file(dict / (std::string(name) + suffix), card / "Dictionaries" / name / (std::string("main") + suffix));
        }
        write(card / "PicoPage/settings.toml", std::string("schema_version=1\n[dictionary]\nenabled=[") +
            (short_first ? "'han-short/main.ifo'," : "") + "'han-long/main.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/chinese.txt"); d.present();
        int x = -1, y = -1;
        for (int row = 64; row < 150 && x < 0; ++row)
            for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
        assert(x >= 0); d.hold(x, y); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary);
        if (!short_first) chinese_result = reader.canvas().pixels();
        else {
            const auto& actual = reader.canvas().pixels();
            for (int y = 0; y < 1216; ++y) {
                for (int x = 0; x < 342; ++x) {
                    if (y > 1056 && y < 1128) continue;
                    assert(actual[y * 342 + x] == chinese_result[y * 342 + x]);
                }
            }
        }
    }
    {
        const auto card = root / "Range";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries/han-long");
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string("han-long") + suffix), card / "Dictionaries/han-long" / (std::string("main") + suffix));
        write(card / "Books/chinese.txt", "中文词典\n");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['han-long/main.ifo']\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present(); opened(reader, "Books/chinese.txt"); d.present();
        const auto position = reader.saved_record();
        int x = -1, y = -1;
        for (int row = 64; row < 150 && x < 0; ++row)
            for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
        assert(x >= 0); d.hold(x, y); d.present(); d.complete_content();
        const auto whole = reader.canvas().pixels();
        constexpr int range_y = 1020, start_previous = 85, end_previous = 427, end_next = 598;
        d.tap(start_previous, range_y);
        assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == whole);
        d.tap(end_previous, range_y);
        assert(reader.content_busy() && reader.pending_frame());
        d.present(); d.complete_content();
        const auto shorter = reader.canvas().pixels();
        assert(shorter != whole && reader.view() == View::Dictionary && reader.saved_record() == position);
        shot("dictionary-range-shorter", reader);
        d.tap(end_next, range_y); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == whole);
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
        d.tap(end_previous, range_y); d.present();
        assert(reader.content_busy());
        d.tap(end_next, range_y); d.present();
        assert(reader.content_busy());
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(0));
        d.complete_content();
        assert(reader.canvas().pixels() == whole && reader.saved_record() == position);
        d.hold(end_previous, range_y); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == shorter);
        d.tap(end_next, range_y); d.present(); d.complete_content();
        d.tap(342, 1172); d.present(); d.complete_content();
        assert(reader.canvas().pixel(0, 656) != 1);
        d.tap(end_previous, range_y); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == shorter && reader.saved_record() == position);
    }
    {
        const auto card = root / "RangeEnglish";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        fs::create_directories(card / "Dictionaries/English");
        for (const auto* suffix : {".ifo", ".idx", ".dict.dz"})
            fs::copy_file(dict / (std::string("compressed") + suffix), card / "Dictionaries/English" / (std::string("main") + suffix));
        write(card / "PicoPage/settings.toml", "schema_version=1\n[dictionary]\nenabled=['English/main.ifo']\n");
        write(card / "Books/trailing.txt", "apple. \n");
        write(card / "Books/leading.txt", " .apple\n");
        write(card / "Books/long.txt", "apple " + std::string(70, 'a') + "\n");
        use_unified_footer_layout(card);
        ReaderApp reader(card.string(), "dictionary", true, true); Driver d{reader};
        assert(reader.initialize()); d.present();
        constexpr int range_y = 1020, start_previous = 85, start_next = 256, end_previous = 427, end_next = 598;
        for (const auto* book : {"trailing", "leading", "long"}) {
            opened(reader, "Books/" + std::string(book) + ".txt"); d.present();
            const auto position = reader.saved_record();
            int x = -1, y = -1;
            for (int row = 64; row < 150 && x < 0; ++row)
                for (int col = 36; col < 640; ++col) if (reader.can_long_press_at(col, row)) { x = col; y = row; break; }
            assert(x >= 0);
            if (std::string(book) == "leading") x += 32;
            if (std::string(book) == "long") {
                const auto sequence = ++d.sequence;
                AppInput input{{sequence, Phase::Begin, Input::TouchCenter}, true, x, y, false, true};
                input.continuous = true; reader.input(input); d.present();
                input.event.phase = Phase::End; input.x = 450; reader.input(input);
                d.complete_content();
                const auto prefix = reader.canvas().pixels();
                d.tap(end_next, range_y);
                assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == prefix);
                d.hold(end_next, range_y);
                assert(reader.pending_frame() && reader.content_busy());
                d.present(); d.complete_content();
                assert(reader.canvas().pixels() != prefix);
                d.hold(end_previous, range_y); d.present(); d.complete_content();
                assert(reader.canvas().pixels() == prefix);
            } else {
                d.hold(x, y); d.present(); d.complete_content();
                assert(reader.view() == View::Dictionary);
                const auto whole = reader.canvas().pixels();
                const bool trailing = std::string(book) == "trailing";
                d.tap(trailing ? end_next : start_previous, range_y);
                assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == whole);
                d.hold(trailing ? end_next : start_previous, range_y);
                assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == whole);
                d.tap(trailing ? end_previous : start_next, range_y);
                assert(reader.pending_frame() && reader.content_busy());
                d.present(); d.complete_content();
                assert(reader.canvas().pixels() != whole);
            }
            assert(reader.view() == View::Dictionary && reader.saved_record() == position);
            d.tap(636, dictionary_panel_top(reader) + 36); d.present();
        }
    }
}

static void content_failure_test(const fs::path& root, const fs::path& fixtures) {
    using Failure = ContentFailureKind;
    std::vector<std::uint8_t> bytes;
    std::string error;
    Failure failure = Failure::IoError;
    assert(EpubDocument::read_cover((fixtures / "image-cover.epub").string(), bytes, error, {}, &failure));
    assert(failure == Failure::None && error.empty());
    graphics::Canvas canvas;
    auto corrupt = bytes; corrupt.resize(33);
    assert(!graphics::render_image(canvas, corrupt, 0, 0, 684, 1216, error, false, {}, &failure));
    assert(failure == Failure::InvalidFormat && content_failure_is_permanent(failure));
    assert(!graphics::render_image(canvas, bytes, 0, 0, 684, 1216, error, false, [] { return true; }, &failure));
    assert(failure == Failure::Cancelled && !content_failure_is_permanent(failure));
    graphics::ImageBox painted{};
    bool alpha = false;
    assert(!graphics::decode_png_stream(bytes.size(), [](std::size_t, char*, std::size_t) { return false; },
        684, 1216, [](int, int, int, int, std::uint8_t, std::uint8_t) {}, painted, alpha, error, {}, &failure));
    assert(failure == Failure::IoError && content_failure_is_retryable(failure));
    assert(!EpubDocument::read_cover((fixtures / "valid.epub").string(), bytes, error, {}, &failure));
    assert(failure == Failure::NoCover && content_failure_is_permanent(failure));
    assert(!EpubDocument::read_cover((fixtures / "image-cover.epub").string(), bytes, error,
        [] { return true; }, &failure));
    assert(failure == Failure::Cancelled);
    assert(cover_failure_payload(std::string(64, 'a'), Failure::Cancelled).empty());
    assert(cover_failure_payload(std::string(64, 'a'), Failure::IoError).empty());

    fs::create_directories(root);
    const auto good = read(fixtures / "image-cover.epub");
    const auto source = root / "book.epub";
    write(source, std::string(good.size(), 'x'));
    const auto modified = fs::last_write_time(source);
    ContentJob::Request request;
    request.kind = ContentJob::Kind::SleepCover; request.root = root.string(); request.path = source.string();
    request.cache_name = "covers/content-identity"; request.cache_header = "PPCOVER4\nidentity-test\n";
    request.layout.width = 684; request.layout.height = 1040;
    const auto run = [&] {
        ContentJob job(request); assert(job.start()); job.wait(); return std::move(job.result);
    };
    auto invalid = run();
    assert(invalid.failure_kind == Failure::InvalidFormat && invalid.cache_finished && !invalid.image);
    const auto cached = read(root / "PicoPage/cache" / request.cache_name);
    assert(cached.size() == request.cache_header.size() + kCoverFailureBytes);
    assert(cached_cover_failure(std::string_view(cached).substr(request.cache_header.size()), sha256_file(source.string())) == Failure::InvalidFormat);
    auto repeated = run();
    assert(repeated.failure_kind == Failure::InvalidFormat && repeated.cache_finished && !repeated.image);
    write(source, good); fs::last_write_time(source, modified);
    auto replaced = run();
    assert(replaced.failure_kind == Failure::None && replaced.cache_finished && replaced.image);

#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    const auto custom = root / "CustomRetry";
    assert(EpubDocument::read_cover((fixtures / "image-cover.epub").string(), bytes, error));
    write(custom / "LockScreens/test.png", std::string(bytes.begin(), bytes.end()));
    write(custom / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='test.png'\n");
    ReaderApp app(custom.string(), "custom-io-bound", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    unreadable_cover = (custom / "LockScreens/test.png").string();
    cover_read_attempts = 0; cover_read_failures = 10;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(16);
    while (std::chrono::steady_clock::now() < deadline) {
        app.poll_background();
        if (app.pending_frame()) driver.present();
        app.background_step();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(cover_read_attempts == 3 && !app.background_due());
    assert(!fs::exists(custom / "PicoPage/cache/lockscreens/current"));
    unreadable_cover.clear(); cover_read_failures = 0;
    assert(sleep_frame(app)); driver.present();
    assert(app.view() == View::Sleeping && app.canvas().pixel(50, 300) == 0);
    assert(fs::exists(custom / "PicoPage/cache/lockscreens/current"));
#endif
}

static void open_contents(Driver& driver) {
    if (driver.app.view() == View::Reading) { driver.tap(342, 500); driver.present(); }
    assert(driver.app.view() == View::Tools);
    driver.tap(68, 1150); driver.present();
    assert(driver.app.view() == View::Contents);
}

static void jump_digits(Driver& driver, std::string_view digits) {
    for (const auto digit : digits) {
        const int key = digit == '0' ? 10 : digit - '1';
        driver.tap(126 + key % 3 * 216, 844 + key / 3 * 72);
        driver.present();
    }
}

static void quick_chapter_jump_test(const fs::path& root, const fs::path& fixtures, bool async) {
    const std::string book = "Books/chapters.epub";
    const auto progress = root / (book + ".picopage/progress.json");
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "large-toc-deep.epub", root / book);
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "quick-jump", true, async); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, book); driver.present();
    const auto origin = *app.saved_record();
    const auto saved = read(progress);
    const auto has_return = [&] { return app.canvas().pixel(0, 102) == 1; };
    const auto target_row_y = [&] {
        for (int y = 545; y < 1105; ++y)
            if (app.canvas().pixel(2, y) == 1 && app.canvas().pixel(16, y) == 15) return y;
        return -1;
    };
    const auto enter_jump = [&] {
        driver.tap(620, 452); driver.present();
        assert(app.view() == View::Contents && app.canvas().pixel(24, 630) == 1);
    };

    open_contents(driver);
    driver.tap(215, 490); driver.present();
    driver.tap(620, 490);
    assert(!app.pending_frame());
    driver.tap(65, 490); driver.present();
    enter_jump();
    const auto empty = app.canvas().pixels();
    assert(app.canvas().pixel(348, 1116) == 15);
    driver.input_during_refresh(Input::TouchCenter, true, 342, 908);
    driver.tap(126, 1066); driver.tap(558, 1066); driver.tap(500, 1160);
    driver.key(Input::K1); driver.key(Input::K3);
    driver.swipe(false, 300, 829); driver.swipe(true, 300, 829);
    assert(!app.pending_frame() && app.canvas().pixels() == empty && app.saved_record() == origin);
    driver.refresh();

    jump_digits(driver, "0");
    assert(app.canvas().pixel(26, 651) == 1 && app.canvas().pixel(348, 1116) == 15);
    driver.tap(160, 1160); driver.tap(500, 1160);
    assert(!app.pending_frame() && app.saved_record() == origin);
    driver.tap(620, 662); driver.present();
    assert(app.canvas().pixel(26, 651) == 15);
    driver.tap(126, 1066); driver.present();
    driver.tap(540, 662); driver.present();
    const auto decremented = app.canvas().pixels();
    driver.tap(126, 1066); driver.present(); jump_digits(driver, "1");
    assert(app.canvas().pixels() == decremented);
    driver.tap(126, 1066); driver.present(); jump_digits(driver, "2");
    assert(app.canvas().pixel(348, 1116) == 15);
    driver.tap(126, 1066); driver.present();
    driver.tap(620, 662); driver.present();
    assert(app.canvas().pixel(348, 1116) == 1);
    if (async) {
        driver.tap(65, 490); driver.present();
    } else {
        driver.tap(256, 400); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        driver.close(); driver.present(); driver.complete_content();
        open_contents(driver);
    }
    enter_jump();
    assert(app.canvas().pixel(348, 1116) == 15);

    jump_digits(driver, "499");
    const auto before_step = app.canvas().pixels();
    driver.tap(620, 662); driver.present();
    driver.tap(540, 662); driver.present();
    assert(app.canvas().pixels() == before_step);
    driver.tap(620, 662); driver.present();
    driver.tap(160, 1160); driver.present();
    assert(app.view() == View::Contents && target_row_y() >= 530);
    assert(app.canvas().pixel(680, 538 + 5 * 97 - 1) == 1 && app.canvas().pixel(680, 1118) == 15 &&
           app.canvas().pixel(680, 1119) == 1);
    assert(app.saved_record() == origin && read(progress) == saved);
    driver.key(Input::K3); driver.present();
    driver.key(Input::K1); driver.present();
    assert(target_row_y() < 0);

    if (async) {
        enter_jump(); jump_digits(driver, "5");
        for (int zero = 0; zero < 2; ++zero) {
            driver.input_during_refresh(Input::TouchCenter, true, 342, 1066);
            driver.present();
        }
        const auto entered_while_refreshing = app.canvas().pixels();
        driver.input_during_refresh(Input::TouchCenter, true, 500, 1160);
        driver.input_during_refresh(Input::TouchCenter, true, 65, 490);
        assert(!app.pending_frame() && app.canvas().pixels() == entered_while_refreshing);
        driver.tap(126, 1066); driver.present(); jump_digits(driver, "500");
        assert(app.canvas().pixels() == entered_while_refreshing);
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(5000));
        driver.tap(500, 1160); driver.present();
        assert(app.view() == View::Loading && app.saved_record() == origin && read(progress) == saved);
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        driver.tap(560, 1170); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && !has_return() && app.saved_record()->anchor == origin.anchor);
        open_contents(driver);
    }

    enter_jump(); jump_digits(driver, "500");
    driver.frame_observer = [&](const Frame& frame) {
        if (frame.purpose == FramePurpose::Body) assert(app.saved_record() == origin && read(progress) == saved);
    };
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    driver.frame_observer = {};
    const auto jumped = *app.saved_record();
    assert(app.view() == View::Reading && has_return() && jumped.anchor.resource == "EPUB/chapter494.xhtml");
    const auto jumped_file = read(progress);
    open_contents(driver); enter_jump(); jump_digits(driver, "502");
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    assert(app.view() == View::Error && app.saved_record() == jumped && read(progress) == jumped_file);
    driver.close(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor == jumped.anchor);
    driver.refresh();
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !has_return() && app.saved_record()->anchor == origin.anchor);

    open_contents(driver); enter_jump(); jump_digits(driver, "500");
    driver.tap(160, 1160); driver.present();
    const int y = target_row_y();
    assert(y >= 530);
    driver.tap(200, y + 12); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == jumped.anchor);

    open_contents(driver); enter_jump(); jump_digits(driver, "20");
    driver.tap(500, 580); driver.present();
    assert(app.canvas().pixel(348, 1116) == 15);
    jump_digits(driver, "100");
    driver.tap(620, 662);
    assert(!app.pending_frame());
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor.resource == "EPUB/chapter2999.xhtml");
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !has_return());
}

static void quick_jump_estimated_percent_test(const fs::path& root, const fs::path& fixtures) {
    const std::string book = "Books/parts.epub";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "multi-part-percent.epub", root / book);
    write(root / "PicoPage/settings.toml", "schema_version=1\nonboarding.done=true\n[reader]\noriginal_epub=false\n");
    ReaderApp app(root.string(), "quick-jump-estimated-percent", true, true); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, book); driver.present();
    const auto origin = app.saved_record()->anchor;
    const auto enter_jump = [&](bool percent) {
        open_contents(driver);
        driver.tap(620, 490); driver.present();
        if (percent) { driver.tap(500, 580); driver.present(); }
    };

    enter_jump(true);
    jump_digits(driver, "41");
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    const auto target = app.saved_record()->anchor;
    assert(app.view() == View::Reading && target.resource == origin.resource && target != origin);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);

    enter_jump(false);
    jump_digits(driver, "2");
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    const auto before = app.saved_record()->anchor;
    assert(app.view() == View::Reading && before.resource == target.resource && before != target && before != origin);

    enter_jump(true);
    driver.tap(540, 674); driver.present();
    const auto decremented = app.canvas().pixels();
    driver.tap(126, 1066); driver.present(); jump_digits(driver, "40");
    assert(app.canvas().pixels() == decremented);
    driver.tap(126, 1066); driver.present(); jump_digits(driver, "41");
    driver.tap(500, 1160);
    assert(app.pending_frame());
    driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == target);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == before);

    enter_jump(false);
    jump_digits(driver, "2");
    assert(app.canvas().pixel(348, 1116) == 15);
    driver.close(); driver.present(); driver.complete_content();
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto interior = app.saved_record()->anchor;
    assert(app.view() == View::Reading && interior.resource == before.resource && interior != before);

    enter_jump(false);
    jump_digits(driver, "2");
    assert(app.canvas().pixel(348, 1116) == 1);
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == before && app.canvas().pixel(0, 102) == 1);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == interior);

    enter_jump(false);
    jump_digits(driver, "2");
    driver.tap(160, 1160); driver.present();
    assert(app.view() == View::Contents && app.canvas().pixel(0, 674) == 1);
    driver.tap(200, 674); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == before && app.canvas().pixel(0, 102) == 1);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == interior);

    const std::string text = "Books/bom.txt";
    write(root / text, "\xef\xbb\xbf" "Enough words.\n");
    opened(app, text); driver.present();
    const auto initial = app.saved_record();
    assert(initial);
    enter_jump(false);
    jump_digits(driver, "10");
    driver.tap(500, 1160);
    assert(app.pending_frame());
    driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record() == initial && app.canvas().pixel(0, 102) == 15);
}

static void quick_jump_localization_test(const fs::path& root, const fs::path& fixtures) {
    const std::string book = "Books/book.epub";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / book);
    EpubDocument document;
    Chapter chapter;
    std::string error;
    assert(document.open((root / book).string(), error) && document.load_chapter(1, chapter, error));
    FileStore store(root.string());
    const auto& identity = document.metadata().book_id;
    const auto original = store.load_bookmarks(book, identity, "epub-native-v1");
    BookmarkList committed;
    std::vector<Bookmark> bookmarks;
    for (std::uint32_t offset = 0; offset < chapter.text.size() && bookmarks.size() < kMaxBookmarks; ++offset) {
        Bookmark mark;
        if (!chapter.anchor_at(offset, mark.anchor)) continue;
        mark.sequence = bookmarks.size() + 1;
        bookmarks.push_back(mark);
    }
    assert(bookmarks.size() == kMaxBookmarks && store.save_bookmarks(book, identity, "epub-native-v1", original,
        bookmarks, bookmarks.size() + 1, committed) == StoreStatus::Ok);
    for (const std::string language : {"zh-Hans", "zh-Hant", "en"}) {
        write(root / "PicoPage/settings.toml", "schema_version=1\n[system]\nlanguage='" + language + "'\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "quick-jump-localization"); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, book); driver.present(); open_contents(driver);
        int divider = 683;
        while (divider > 300 && !(app.canvas().pixel(divider, 455) == 1 && app.canvas().pixel(divider, 520) == 1)) --divider;
        while (app.canvas().pixel(divider - 1, 455) == 1) --divider;
        assert(divider > 300 && divider < 600);
        const auto dark_ink = [&](int left, int right) {
            for (int y = 470; y < 510; ++y)
                for (int x = left; x < right; ++x)
                    if (app.canvas().pixel(x, y) < 12) return true;
            return false;
        };
        assert(dark_ink(24, 137) && dark_ink(146, divider - 12) && dark_ink(divider + 8, 652));
        assert(!dark_ink(divider - 12, divider));
        shot(("quick-jump-entrance-" + language).c_str(), app);
        driver.tap(215, 490); driver.present();
        assert(app.canvas().pixel(divider, 455) == 15);
        driver.tap(65, 490); driver.present();
        driver.tap(620, 452); driver.present(); jump_digits(driver, "2");
        assert(app.canvas().pixel(348, 1116) == 1);
        shot(("quick-jump-" + language).c_str(), app);
    }
}

static void quick_jump_without_contents_test(const fs::path& root, const fs::path& fixtures, bool txt) {
    const std::string book = txt ? "Books/no-headings.txt" : "Books/no-navigation.epub";
    if (txt) {
        std::string text;
        for (int line = 0; line < 1200; ++line) text += "The wind moves slowly across the quiet field and the garden.\n";
        write(root / book, text);
    } else {
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "no-navigation.epub", root / book);
    }
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "jump-without-contents", true, txt); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, book); driver.present();
    const auto origin = app.saved_record()->anchor;
    open_contents(driver);
    driver.tap(620, 490); driver.present();
    assert(app.view() == View::Contents && app.canvas().pixel(24, 550) == 15 && app.canvas().pixel(348, 550) == 15);
    driver.tap(140, 580); driver.tap(160, 1160);
    assert(!app.pending_frame());
    jump_digits(driver, "0");
    assert(app.canvas().pixel(26, 651) == 15 && app.canvas().pixel(348, 1116) == 15);
    driver.tap(126, 1066); driver.present();
    jump_digits(driver, "101");
    assert(app.canvas().pixel(26, 651) == 1 && app.canvas().pixel(348, 1116) == 15);
    driver.tap(558, 1066); driver.present();
    assert(app.canvas().pixel(30, 1116) == 1 && app.canvas().pixel(348, 1116) == 1);
    assert(sleep_frame(app)); driver.present();
    app.wake(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);
    open_contents(driver); driver.tap(620, 490); driver.present();
    assert(app.canvas().pixel(348, 1116) == 15);
    jump_digits(driver, txt ? "75" : "100");
    driver.tap(500, 1160); driver.present(); driver.complete_content();
    const auto target = app.saved_record()->anchor;
    assert(app.view() == View::Reading && target != origin && app.canvas().pixel(0, 102) == 1);
    assert(txt ? target.node == "part:1" : target.resource == "EPUB/chapter2.xhtml");
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);
}

static void card_removal_during_refresh_test(const fs::path& card, const fs::path& fixtures) {
    fs::create_directories(card / "Books");
    fs::copy_file(fixtures / "multi-part.epub", card / "Books/long.epub");
    use_unified_footer_layout(card);
    EpubDocument source;
    Chapter part;
    std::string detail;
    assert(source.open((card / "Books/long.epub").string(), detail));
    assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, 1));
    Anchor first;
    std::uint32_t start = 0;
    while (start < part.text.size() && !part.anchor_at(start, first)) ++start;
    assert(start < part.text.size());
    const ReadingRecord seeded{source.metadata().book_id, "epub-native-v1", "fixture", 1, first};
    FileStore store(card.string());
    assert(store.save_progress("Books/long.epub", seeded).status == StoreStatus::Ok);
    ReaderApp app(card.string(), "card-removal", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/long.epub"); driver.present();
    const auto saved = app.saved_record();
    assert(saved && saved->anchor == first);

    for (auto key : {Input::K3, Input::K1}) {
        driver.key(key);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        assert(app.prepare_frame());
        app.complete_frame(true);
    }
    assert(app.save_due());
    ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::seconds(3));
    driver.swipe(false, 300, 900);
    assert(app.view() == View::Loading && app.content_busy() && !app.pending_frame());
    app.poll_background();
    app.save_progress();
    assert(app.save_busy());
    driver.key(Input::K2);
    assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
    const auto refresh = app.pending_frame()->token;
    app.prepare_frame();
    app.card_unavailable(CardIssue::Removed);
    ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(0));
    assert(app.view() == View::Error && app.pending_frame() && app.saved_record() == saved);
    assert(app.pending_frame()->purpose == FramePurpose::Overlay && !(app.pending_frame()->token == refresh));
    app.complete_frame(false);
    assert(app.view() == View::Error && !app.pending_frame());
    driver.refresh();
    app.save_progress();
    app.poll_background();
    assert(!app.save_due() && !app.save_busy() && !app.content_busy());
    assert(store.load_progress("Books/long.epub", seeded.book_id, seeded.content_revision).record == saved);
    driver.tap(100, 1120); driver.present();
    assert(app.view() == View::Library && !app.content_busy());

    const auto custom = card / "CustomSleep";
    fs::create_directories(custom / "Books");
    fs::copy_file(fixtures / "multi-part.epub", custom / "Books/long.epub");
    write(custom / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
    use_unified_footer_layout(custom);
    ReaderApp resting(custom.string(), "card-removal-sleep", true, true);
    Driver rest_driver{resting};
    assert(resting.initialize()); rest_driver.present();
    opened(resting, "Books/long.epub"); rest_driver.present();
    const auto resting_record = resting.saved_record();
    assert(resting_record && !resting.save_due());
    resting.card_unavailable(CardIssue::Removed); rest_driver.present();
    assert(resting.begin_sleep());
    if (resting.pending_frame()) rest_driver.present();
    assert(resting.prepare_sleep() && !resting.sleep_pending());
    rest_driver.present();
    resting.wake(); rest_driver.present();
    assert(resting.view() == View::Library && resting.saved_record() == resting_record && !resting.content_busy());
}

int main(int argc, char** argv) {
    assert(argc == 3 || argc == 4);
    char temporary[] = "/tmp/pico-app-XXXXXX";
    const char* directory = mkdtemp(temporary); assert(directory);
    const fs::path card(directory), fixtures(argv[1]);
    const bool card_removal_only = argc == 4 && std::string_view(argv[3]) == "card-removal-during-refresh";
    if (argc == 3 || card_removal_only) card_removal_during_refresh_test(card / "CardRemoval", fixtures);
    if (card_removal_only) { fs::remove_all(card); return 0; }
    const bool quick_jump_only = argc == 4 && std::string_view(argv[3]) == "quick-chapter-jump";
    if (argc == 3 || quick_jump_only) {
        quick_chapter_jump_test(card / "QuickJumpSync", fixtures, false);
        quick_chapter_jump_test(card / "QuickJumpAsync", fixtures, true);
        quick_jump_estimated_percent_test(card / "QuickJumpEstimatedPercent", fixtures);
        quick_jump_without_contents_test(card / "QuickJumpNoEpubToc", fixtures, false);
        quick_jump_without_contents_test(card / "QuickJumpNoTxtToc", fixtures, true);
        quick_jump_localization_test(card / "QuickJumpLocalization", fixtures);
    }
    if (quick_jump_only) { fs::remove_all(card); return 0; }
    dictionary_query_failure_test(card / "DictionaryQuery", fixtures, argv[2]);
    dictionary_ui_test(card / "Dictionary", fixtures, argv[2]);
    body_image_cache_checks(card / "body-image-cache", fixtures);
    bool tested_origin = false;
    for (bool async : {false, true})
        for (const std::string scenario : {"first-frame", "management", "details", "settings", "invalid-settings", "screen", "reading",
                                            "typography-settings", "sleep-settings", "sleep-settings-custom", "sleep-power", "sleep-library", "sleep-reading", "retry-save", "retry-settings", "offline-settings", "offline-reading", "card-library", "card-settings", "local-settings"}) {
            if (scenario.rfind("retry-", 0) == 0 && !async) continue;
            if (argc == 4 && scenario != argv[3]) continue;
            tested_origin = true;
            return_origin_test(card / (scenario + (async ? "Async" : "Sync")), fixtures, async, scenario);
        }
    assert(tested_origin);
    if (argc == 4) { fs::remove_all(card); return 0; }
    content_failure_test(card / "ContentFailure", fixtures);
    update_test(card / "Update");
    lock_screen_test(card / "CustomLocks", fixtures);
    assert(reading_footer::percent(0) == "0.00%");
    assert(reading_footer::percent(.2697, false) == "27%");
    assert(reading_footer::percent(.2649, false) == "26%");
    assert(reading_footer::percent(.265, false) == "27%");
    assert(reading_footer::percent(0, false) == "0%");
    assert(reading_footer::percent(1, false) == "100%");
    assert(reading_footer::percent(-1, false) == "0%" && reading_footer::percent(2, false) == "100%");
    assert(reading_footer::percent(std::numeric_limits<double>::quiet_NaN(), false) == "—");
    assert(reading_footer::percent(.05) == "5.00%");
    assert(reading_footer::percent(.2137) == "21.37%");
    assert(reading_footer::percent(1.0 / 3) == "33.33%");
    assert(reading_footer::percent(2.0 / 3) == "66.67%");
    assert(reading_footer::percent(1) == "100.00%");
    assert(reading_footer::percent(-1) == "0.00%" && reading_footer::percent(2) == "100.00%");
    assert(reading_footer::percent(std::numeric_limits<double>::quiet_NaN()) == "—");
    assert(reading_footer::clock(0, 480) == "—");
    assert(reading_footer::clock(provision::clock_floor - 1, 480) == "—");
    assert(reading_footer::clock(provision::clock_floor, 480) == "08:00");
    assert(reading_footer::clock(provision::clock_floor + 86340, 480) == "07:59");
    assert(reading_footer::clock(provision::clock_floor, -300) == "19:00");
    footer_test(card / "FooterSync", fixtures, false);
    footer_test(card / "FooterAsync", fixtures, true);
    for (bool async : {false, true}) {
        const auto suffix = async ? "Async" : "Sync";
        footer_test(card / ("FooterEmpty" + std::string(suffix)), fixtures, async, "empty-label.epub", "第 1 章");
        footer_test(card / ("FooterWhitespace" + std::string(suffix)), fixtures, async, "whitespace-label.epub", "第 1 章");
        footer_test(card / ("FooterLong" + std::string(suffix)), fixtures, async, "long-label.epub",
                    std::string("甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲甲…"));
        footer_test(card / ("FooterNonlinear" + std::string(suffix)), fixtures, async, "nonlinear-footer.epub");
    }
    assert(reading_footer::chapter_label({}, 2) == "第 3 章");
    assert(reading_footer::chapter_label(std::string(32768, 'x'), 0) == std::string(128, 'x') + "…");
    std::string wide_label;
    for (int i = 0; i < 100; ++i) wide_label += "甲";
    const auto bounded = reading_footer::chapter_label(wide_label, 0);
    assert(bounded.size() == 129 && graphics::decode_utf8(bounded).size() == 43);

    layout_review_test(card / "LayoutSync", fixtures, argv[2], false);
    layout_review_test(card / "LayoutAsync", fixtures, argv[2], true);
    content_font_test(card / "ContentFontSync", fixtures, argv[2], false);
    content_font_test(card / "ContentFontAsync", fixtures, argv[2], true);
    original_layout_test(fixtures, argv[2]);
    original_epub_test(card / "OriginalEpub", fixtures, argv[2]);
    typography_overrides_test(card / "TypographyOverrides", fixtures, argv[2]);
    fullscreen_reading_test(card / "FullscreenReading", argv[2]);
    reading_defaults_test(card / "ReadingDefaults", argv[1], argv[2]);
    font_picker_test(card / "FontPickerSync", fixtures, argv[2], false);
    font_picker_test(card / "FontPickerAsync", fixtures, argv[2], true);
    font_picker_image_test(card / "FontPickerImage", fixtures, argv[2]);
#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    library_scan_failure_test(card / "LibraryScanFailure");
#endif
    library_recent_ranking_test(card / "LibraryRecentRanking");
    for (bool async : {false, true}) library_root_state_test(card / (async ? "RootStateAsync" : "RootStateSync"), async);
    library_navigation_cover_cache_test(card / "LibraryNavigationCoverCache", fixtures);
    for (bool async : {false, true})
        for (bool grid : {false, true})
            library_resume_pagination_test(card / (std::string("ResumePages") + (grid ? "Grid" : "List") +
                                           (async ? "Async" : "Sync")), fixtures, grid, async);
    library_recent_return_test(card / "LibraryRecentReturn");
    swipe_test(card / "SwipeList", fixtures, false);
    swipe_test(card / "SwipeGrid", fixtures, true);
    storage_feedback_test(card / "StorageFeedbackSync", false);
    storage_feedback_test(card / "StorageFeedbackAsync", true);
    help_test(card / "HelpNoCard", fixtures, false, false);
    help_test(card / "HelpSync", fixtures, false, true);
    help_test(card / "HelpAsync", fixtures, true, true);
    release_review_test(card / "ReleaseReviewSync", fixtures, false);
    release_review_test(card / "ReleaseReviewAsync", fixtures, true);
    network_setup_test(card / "NetworkSetupSync", fixtures, false);
    network_setup_test(card / "NetworkSetupAsync", fixtures, true);
    for (bool async : {false, true}) {
        const auto root = card / (async ? "EffectsAsync" : "EffectsSync");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "effects", async, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        assert(app.page_effect() == PageEffect::Off);
        bool reverse = false;
        unsigned body_frames = 0;
        PageTurnOrigin origin = PageTurnOrigin::Middle;
        driver.frame_observer = [&](const Frame& frame) {
            if (frame.purpose == FramePurpose::Body) {
                assert(frame.reverse_page_effect == reverse && frame.page_turn_origin == origin);
                ++body_frames;
            } else assert(!frame.reverse_page_effect && frame.page_turn_origin == PageTurnOrigin::Middle);
        };
        for (int y : {-1, 338, 339, 789, 790}) {
            origin = y < 0 ? PageTurnOrigin::Middle : y == 338 ? PageTurnOrigin::Top :
                     y == 790 ? PageTurnOrigin::Bottom : PageTurnOrigin::Middle;
            for (bool previous : {false, true}) {
                reverse = previous;
                const auto before_frames = body_frames;
                if (y < 0) driver.key(previous ? Input::K1 : Input::K3);
                else if (previous) driver.tap(32, y);
                else driver.swipe(true, 300, y);
                driver.present(); driver.complete_content();
                assert(body_frames == before_frames + 1);
                driver.refresh();
            }
        }
        driver.frame_observer = {};
        const auto record = app.saved_record();
        const auto config = root / "PicoPage/settings.toml";
        const auto before = read(config);
        driver.tap(342, 500); driver.present();
        driver.tap(479, 1140); driver.present(); assert(app.view() == View::Refresh);
        driver.tap(490, 1060); driver.present(); assert(app.view() == View::PageEffects);
        const auto initial_effect_pixels = app.canvas().pixels();
        driver.tap(300, 260);
        assert(!app.pending_frame() && app.canvas().pixels() == initial_effect_pixels);
        for (const auto& [effect, y] : {std::pair{PageEffect::Ripple, 396}, std::pair{PageEffect::Diagonal, 532},
                                      std::pair{PageEffect::TouchPosition, 668}, std::pair{PageEffect::Off, 260}}) {
            driver.tap(300, y); driver.present();
            assert(app.page_effect() == effect);
            const auto pixels = app.canvas().pixels();
            driver.tap(300, y);
            assert(!app.pending_frame() && app.canvas().pixels() == pixels);
            driver.refresh();
            assert(app.view() == View::PageEffects && app.page_effect() == effect);
            assert(app.saved_record() == record && read(config) == before);
        }
        app.set_page_effect(PageEffect::Diagonal);
        assert(app.pending_frame() && app.page_effect() == PageEffect::Diagonal);
        driver.present(); driver.refresh();
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Refresh);
        use_unified_footer_layout(root);
        ReaderApp restarted(root.string()); assert(restarted.page_effect() == PageEffect::Off);
    }
    fs::create_directories(card / "Books");
    fs::create_directories(card / "PicoPage");
    fs::copy_file(fixtures / "valid.epub", card / "Books/book.epub");
    fs::copy_file(fixtures / "nested-toc.epub", card / "Books/nested.epub");
    fs::copy_file(fixtures / "image-cover.epub", card / "Books/cover.epub");
    fs::copy_file(fixtures / "image-flow.epub", card / "Books/images.epub");
    fs::create_directories(card / "Txt");
    fs::copy_file(fixtures / "sample.txt", card / "Txt/sample.txt");
    {
        const auto home = card / "LibraryHome";
        fs::create_directories(home / "Books/Articles");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        fs::copy_file(fixtures / "nested-toc.epub", home / "Books/Articles/article.epub");
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(100, 230); driver.present();
        driver.tap(60, 50); driver.present();
        driver.tap(100, 355); driver.present();
        assert(app.view() == View::Reading && app.saved_record());
    }
    {
        const auto home = card / "CustomLibraryRoot";
        fs::create_directories(home / "PicoPage");
        fs::create_directories(home / "Manage");
        fs::create_directories(home / "Books");
        const auto screens = [&](const char *root) {
            write(home / "PicoPage/settings.toml", std::string("schema_version = 1\n[library]\nroots = ['/") + root + "']\n");
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
            const auto library = app.canvas().pixels();
            driver.tap(600, 50); driver.present();
            driver.tap(300, 760); driver.present(); driver.complete_content();
            assert(app.view() == View::StorageSettings);
            return std::pair{library, app.canvas().pixels()};
        };
        const auto custom = screens("Manage");
        const auto defaults = screens("Books");
        assert(custom.first != defaults.first && custom.second != defaults.second);
    }
    write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='name'\n");
    const auto progress = card / "Books/book.epub.picopage/progress.json";
    const auto settings = card / "Books/book.epub.picopage/settings.toml";
    ReadingRecord confirmed;
    ReadingRecord txt_saved;
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Txt/sample.txt"); driver.present();
        assert(app.saved_record() && app.saved_record()->content_revision == "txt-utf8-v1");
        driver.key(Input::K3); driver.complete_content(); driver.present();
        txt_saved = *app.saved_record();
        driver.sync_view();
        assert(!app.take_network_request());
        assert(sleep_frame(app)); driver.present();
        const auto progress = FileStore(card.string()).load_progress("Txt/sample.txt", txt_saved.book_id, txt_saved.content_revision);
        assert(progress.record && progress.record->anchor == txt_saved.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Txt/sample.txt");
        assert(app.pending_frame()->anchor == txt_saved.anchor);
        driver.present();
    }
    for (const bool async : {false, true}) {
        const auto home = card / (async ? "txt-reflow-async" : "txt-reflow-sync");
        fs::create_directories(home / "Books");
        fs::create_directories(home / "Fonts");
        fs::copy_file(argv[2], home / "Fonts/LXGWWenKai-Regular.ttf");
        const std::string path = "Books/reflow.txt";
        write(home / path,
            "Chapter I\r\n\r\n"
            "The first line of this English paragraph is deliberately wrapped before\r\n"
            "the next phrase.\r\n\r\n"
            "A verse line,\r\n"
            "And another verse line.\r\n\r\n"
            "This long line leads directly into a numbered heading in the next line.\r\n"
            "Chapter II\r\n");
        use_unified_footer_layout(home);
        {
            EpubDocument document;
            Chapter part;
            std::string error;
            assert(document.open((home / path).string(), error));
            assert(document.load_chapter(0, part, error));
            assert(document.metadata().txt_headings.size() == 2);
            const auto join = part.text.find(U"\r\nthe next phrase");
            assert(join != std::u32string::npos);
            assert(part.txt_soft_breaks == std::vector<std::uint32_t>{static_cast<std::uint32_t>(join)});
        }
        Anchor start;
        std::vector<std::uint8_t> reflowed;
        {
            ReaderApp app(home.string(), "txt-reflow", true, async); Driver driver{app};
            assert(app.initialize()); driver.present();
            opened(app, path); driver.present();
            const auto original = app.canvas().pixels();
            start = app.saved_record()->anchor;
            assert(!FileStore(home.string()).load_settings(path).settings.txt_reflow);
            driver.typography();
            driver.tap(504, 672); driver.present();
            assert(!FileStore(home.string()).load_settings(path).settings.txt_reflow);
            driver.tap(504, 1160);
            assert(app.pending_frame() || app.content_busy());
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == start);
            reflowed = app.canvas().pixels();
            assert(reflowed != original && FileStore(home.string()).load_settings(path).settings.txt_reflow);
            assert(!FileStore(home.string()).load_settings().settings.txt_reflow);
        }
        {
            ReaderApp app(home.string(), "txt-reflow", true, async); Driver driver{app};
            assert(app.initialize()); driver.present();
            opened(app, path); driver.present();
            assert(app.saved_record()->anchor == start && app.canvas().pixels() == reflowed);
        }
    }
    {
        const auto home = card / "txt-part-indent";
        FileStore store(home.string());
        graphics::Font font;
        assert(font.open(argv[2]));
        const graphics::LayoutSpec spec;
        for (const std::string encoding : {"utf-8", "gb18030", "utf-16-le", "utf-16-be"})
        for (const bool after_newline : {false, true}) {
            const bool utf16 = encoding == "utf-16-le" || encoding == "utf-16-be";
            const bool big_endian = encoding == "utf-16-be";
            std::string bytes;
            if (utf16) bytes = big_endian ? "\xfe\xff" : "\xff\xfe";
            else if (encoding == "gb18030") bytes = "\xd6\xd0";
            const auto append_ascii = [&](char scalar) {
                if (big_endian) bytes.push_back('\0');
                bytes.push_back(scalar);
                if (utf16 && !big_endian) bytes.push_back('\0');
            };
            const auto prefix_bytes = kTxtPartBytes - (after_newline ? (utf16 ? 2 : 1) : 0);
            while (bytes.size() < prefix_bytes) append_ascii('x');
            if (after_newline) { append_ascii('\r'); append_ascii('\n'); }
            for (const char scalar : std::string_view("first\nsecond")) append_ascii(scalar);
            const auto path = home / "Books" / (encoding + (after_newline ? "-new.txt" : "-continued.txt"));
            write(path, bytes);
            EpubDocument document;
            std::string error;
            assert(document.open(path.string(), error));
            Chapter part;
            assert(load_content(store, document, 0, part, error, ChapterLoad::Reading, 1));
            const auto check_indent = [&](const Chapter& text) {
                assert(text.text == U"first\nsecond");
                const auto page = plan_content(font, text, 0, spec, true);
                assert(page.error.empty() && page.lines.size() == 2 && !page.glyphs.empty());
                assert(page.glyphs.front().x == spec.left + (after_newline ? spec.indent_chars * spec.font_px : 0));
                const auto second = std::find_if(page.glyphs.begin(), page.glyphs.end(),
                                                 [](const graphics::PositionedGlyph& glyph) { return glyph.index == 6; });
                assert(second != page.glyphs.end() && second->x == spec.left + spec.indent_chars * spec.font_px);
            };
            check_indent(part);
            Chapter cached;
            assert(load_content_cache(store, document.metadata().book_id, document.spine()[0].resource, 0, 1, cached));
            check_indent(cached);
        }
    }
    for (const std::string encoding : {"utf-8", "gb18030", "utf-16-le", "utf-16-be"})
    for (const bool async : {false, true}) {
        const auto home = card / ("toc-" + encoding + (async ? "-async" : "-sync"));
        fs::create_directories(home / "Books");
        const std::string path = "Books/book.txt";
        fs::copy_file(fixtures / ("toc-" + encoding + ".txt"), home / path);
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((home / path).string(), detail));
        const auto heading = source.metadata().txt_headings[1];
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, heading.part));
        Anchor expected;
        assert(part.anchor_at(heading.offset, expected));
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-toc", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        const auto original = *app.saved_record();
        driver.tap(342, 500); driver.present();
        const auto first_heading_pixels = app.canvas().pixels();
        driver.tap(68, 1150); driver.present();
        assert(app.view() == View::Contents && *app.saved_record() == original);
        driver.key(Input::K2); driver.present();
        if (encoding == "utf-8") {
            driver.tap(620, 490); driver.present(); jump_digits(driver, "2");
            driver.tap(500, 1160); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == expected && app.canvas().pixel(0, 102) == 1);
            driver.tap(100, 50); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == original.anchor);
            open_contents(driver);
        }
        driver.tap(200, 660); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == expected);
        driver.tap(342, 500); driver.present();
        bool heading_changed = false;
        for (int y = 0; y < 54; ++y)
            for (int x = 132; x < 636; ++x) {
                const auto at = static_cast<std::size_t>(y) * 342 + x / 2;
                if (first_heading_pixels[at] != app.canvas().pixels()[at]) heading_changed = true;
            }
        assert(heading_changed);
        driver.close(); driver.present();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor.node == "part:1");
        driver.key(Input::K1); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor == expected);
        if (encoding == "utf-8" && async) {
            std::vector<Anchor> shown{expected};
            for (unsigned turn = 0; turn < 40; ++turn) {
                driver.key(Input::K3); driver.present(); driver.complete_content();
                shown.push_back(app.saved_record()->anchor);
            }
            for (unsigned turn = 0; turn < 40; ++turn) {
                driver.key(Input::K1); driver.present(); driver.complete_content();
                assert(app.saved_record()->anchor == shown[39 - turn]);
            }
        }
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present(); driver.complete_content();
        opened(app, path); driver.present();
        assert(app.saved_record()->anchor == expected);
    }
    {
        const auto home = card / "txt-continuous-stress";
        fs::create_directories(home / "Books");
        const std::string path = "Books/stress.txt";
        fs::copy_file(fixtures / "txt-stress.txt", home / path);
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-stress", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        std::vector<Anchor> shown{app.saved_record()->anchor};
        for (unsigned turn = 0; turn < 1200; ++turn) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor != shown.back());
            const auto& current = app.saved_record()->anchor;
            const auto& previous = shown.back();
            const auto part = std::stoul(current.node.substr(5)), prior_part = std::stoul(previous.node.substr(5));
            assert(part > prior_part || (part == prior_part && current.offset > previous.offset));
            shown.push_back(current);
        }
        for (unsigned turn = 0; turn < 200; ++turn) {
            driver.key(Input::K1); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == shown[1199 - turn]);
        }
        for (unsigned turn = 0; turn < 200; ++turn) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == shown[1001 + turn]);
        }
        driver.key(Input::K3); driver.present(); driver.complete_content();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        const auto two_pages_later = app.saved_record()->anchor;
        driver.key(Input::K1); driver.present(); driver.complete_content();
        driver.key(Input::K1); driver.present(); driver.complete_content();
        unsigned queued_body_frames = 0;
        driver.frame_observer = [&](const Frame& frame) { if (frame.purpose == FramePurpose::Body) ++queued_body_frames; };
        driver.key(Input::K3);
        assert(app.pending_frame());
        driver.present(); driver.complete_content();
        for (unsigned input = 0; input < 8; ++input) driver.input_during_refresh(Input::K3);
        driver.present(); driver.complete_content();
        assert(queued_body_frames == 2 && app.saved_record()->anchor == two_pages_later);
        driver.frame_observer = {};
        driver.key(Input::K2); driver.present();
        assert(app.saved_record()->anchor == two_pages_later);
        const auto final = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present(); driver.complete_content();
        use_unified_footer_layout(home);
        ReaderApp restarted(home.string(), "txt-stress-restarted", true, true); Driver again{restarted};
        assert(restarted.initialize()); again.present(); opened(restarted, path); again.present();
        assert(restarted.saved_record()->anchor == final.anchor);
    }
    for (const auto encoding : {TxtEncoding::Gb18030, TxtEncoding::Utf16Le, TxtEncoding::Utf16Be})
    for (const bool async : {false, true}) {
        const std::string name = encoding == TxtEncoding::Gb18030 ? "gb18030" :
            encoding == TxtEncoding::Utf16Le ? "utf-16-le" : "utf-16-be";
        const auto home = card / (name + (async ? "-async" : "-sync"));
        fs::create_directories(home / "Books");
        const std::string path = "Books/book.txt";
        fs::copy_file(fixtures / (name + ".txt"), home / path);
        const auto original = read(home / path);
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((home / path).string(), detail));
        assert(source.metadata().txt_encoding == encoding && source.metadata().txt_offsets.front() == 0);
        assert(source.metadata().txt_offsets.back() == original.size());
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, 1));
        Anchor anchor;
        assert(part.anchor_at(2, anchor) && anchor.node == "part:1" && anchor.offset == 2);
        const std::string revision = encoding == TxtEncoding::Gb18030 ? "txt-gb18030-v1" :
            encoding == TxtEncoding::Utf16Le ? "txt-utf16le-v1" : "txt-utf16be-v1";
        const ReadingRecord seed{source.metadata().book_id, revision, "fixture", 1, anchor};
        assert(FileStore(home.string()).save_progress(path, seed).status == StoreStatus::Ok);
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-encoding", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        assert(app.saved_record()->anchor == anchor && app.saved_record()->content_revision == revision);
        if (async && encoding == TxtEncoding::Gb18030) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Open;
            request.root = home.string(); request.relative_path = path; request.path = (home / path).string();
            request.book_index = source.txt_index();
            ContentJob job(request); assert(job.start()); job.wait();
            assert(job.result.error.empty() && job.result.document->txt_index() == source.txt_index());
            assert(job.result.chapter.part == 1 && job.result.offset == anchor.offset);
            assert(job.result.document->read_stats().source_read_bytes <= kTxtPartBytes + 6);

            const auto confirmed = *app.saved_record();
            const auto pixels = app.canvas().pixels();
            assert(sleep_frame(app)); driver.present();
            app.wake(); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && *app.saved_record() == confirmed && app.canvas().pixels() == pixels);
        }
        driver.key(Input::K1); driver.present(); driver.complete_content();
        const auto saved = *app.saved_record();
        assert(saved.anchor != anchor && saved.content_revision == revision);
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present(); driver.complete_content();
        assert(app.view() == View::Library);
        const auto hashes = identity_hash_count();
        opened(app, path); driver.present();
        assert(app.saved_record()->anchor == saved.anchor && app.saved_record()->content_revision == revision);
        assert(identity_hash_count() == hashes && read(home / path) == original);
        if (async) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Chapter; request.root = home.string(); request.path = (home / path).string();
            request.identity = source.metadata(); request.chapter_resource = source.spine()[0].resource;
            request.part = 1;
            ContentJob::delay_starts_for_test(request.kind, std::chrono::milliseconds(100));
            ContentJob cancelled(request); assert(cancelled.start()); cancelled.cancel(); cancelled.wait();
            ContentJob::delay_starts_for_test(request.kind, std::chrono::milliseconds{});
            assert(cancelled.result.chapter.text.empty() && cancelled.result.error == kChapterCancelled);
            assert(FileStore(home.string()).load_progress(path, saved.book_id, revision).record->anchor == saved.anchor);
        }
        if (async && encoding == TxtEncoding::Gb18030) {
            assert(sleep_frame(app)); driver.present();
            const auto progress_path = home / (path + ".picopage/progress.json");
            const auto progress = read(progress_path);
            const auto modified = fs::last_write_time(home / path);
            auto changed = original;
            changed.replace(0, 2, "\xd2\xd2");
            assert(changed != original && changed.size() == original.size());
            write(home / path, changed);
            fs::last_write_time(home / path, modified);
            app.wake(); driver.present(); driver.complete_content();
            assert(app.view() == View::Error && read(progress_path) == progress);
        }
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(610, 384); driver.present();
        assert(app.canvas().pixel(300, 572) == 0 && app.canvas().pixel(270, 622) == 5);
        driver.refresh();
        const auto original_cover = read(card / "Books/cover.epub");
        write(card / "Books/cover.epub", "broken");
        driver.tap(520, 384); driver.present(); driver.tap(610, 384); driver.present();
        assert(app.canvas().pixel(300, 572) == 15);
        write(card / "Books/cover.epub", original_cover);
        driver.tap(520, 384); driver.present(); driver.tap(610, 384); driver.present();
        assert(app.canvas().pixel(300, 572) == 0 && app.canvas().pixel(270, 622) == 5);
        driver.tap(520, 384); driver.present();
        assert(app.view() == View::Library);
        opened(app, "Books/cover.epub");
        assert(app.canvas().pixel(100, 400) == 0 && app.canvas().pixel(100, 800) == 5);
        driver.present(); const auto cover = *app.saved_record();
        driver.key(Input::K3);
        assert(app.view() == View::Reading && app.pending_frame() && *app.saved_record() == cover);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library && app.canvas().pixel(47, 183) == 1);
        assert(app.canvas().pixel(60, 200) < 15);
    }
    {
        constexpr std::size_t thumbnail_bytes = 92 * 250;
        fs::path cached;
        for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/covers")) {
            const auto bytes = read(item.path());
            if (bytes.find("\nBooks/cover.epub\n") != std::string::npos && bytes.size() > thumbnail_bytes) cached = item.path();
        }
        assert(!cached.empty());
        auto bytes = read(cached);
        std::fill(bytes.end() - thumbnail_bytes, bytes.end(), '\xff');
        write(cached, bytes);
        const auto grid_pixel = [&](int x, int y) {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
            driver.tap(610, 384); driver.present();
            return app.canvas().pixel(x, y);
        };
        assert(grid_pixel(300, 572) == 15 && grid_pixel(270, 694) == 1);
        write(cached, "stale");
        assert(grid_pixel(300, 572) == 0 && grid_pixel(270, 622) == 5);
        assert(read(cached).size() > thumbnail_bytes);
        auto obsolete = read(cached);
        assert(obsolete.find("PPCOVER4\n") == 0);
        obsolete[7] = '3';
        obsolete.resize(obsolete.size() - thumbnail_bytes);
        write(cached, obsolete);
        const auto decodes = graphics::image_decode_count();
        assert(grid_pixel(300, 572) == 0 && grid_pixel(270, 622) == 5);
        assert(graphics::image_decode_count() == decodes + 1);
        assert(read(cached).find("PPCOVER4\n") == 0 && read(cached).size() > thumbnail_bytes);
    }
    for (const auto* fixture : {"gif-image-cover", "image-cover", "valid"}) {
        const auto home = card / (std::string("CoverDecoderUpgrade-") + fixture);
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / (std::string(fixture) + ".epub"), home / "Books/book.epub");
        write(home / "PicoPage/settings.toml", "schema_version=1\n[library]\nview='grid'\n");
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        const auto covers = home / "PicoPage/cache/covers";
        const auto cache = fs::directory_iterator(covers)->path();
        constexpr std::size_t thumbnail_bytes = 92 * 250;
        const bool has_cover = std::string_view(fixture) != "valid";
        const auto previous = read(cache);
        const auto header_bytes = previous.size() - (has_cover ? thumbnail_bytes : kCoverFailureBytes);
        auto obsolete = previous.substr(0, header_bytes);
        obsolete[7] = '3';
        write(cache, obsolete);
        const auto decodes = graphics::image_decode_count();
        if (std::string_view(fixture) == "gif-image-cover") {
            set_chapter_memory_probe([](std::size_t) { return false; });
            {
                use_unified_footer_layout(home);
                ReaderApp app(home.string()); Driver driver{app};
                assert(app.initialize()); driver.present();
            }
            set_chapter_memory_probe(nullptr);
            assert(read(cache) == obsolete && graphics::image_decode_count() == decodes);
        }
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        assert(graphics::image_decode_count() == decodes + (has_cover ? 1 : 0));
        const auto recovered = read(cache);
        assert(recovered.find("PPCOVER4\n") == 0);
        assert(recovered.size() == header_bytes + (has_cover ? thumbnail_bytes : kCoverFailureBytes));
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        assert(graphics::image_decode_count() == decodes + (has_cover ? 1 : 0));
        assert(read(cache) == recovered);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "sleep-library", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library);
        const auto saved = *app.saved_record();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping);
        app.wake(); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
    }
    {
        const auto root = card / "CoverWorker";
        fs::create_directories(root / "Books");
        fs::create_directories(root / "PicoPage");
        for (const auto name : {"a.epub", "b.epub"}) fs::copy_file(fixtures / "image-cover.epub", root / "Books" / name);
        for (const bool cancel : {false, true}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "cover-worker", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            driver.tap(610, 134); driver.present();
            assert(app.background_due() && !app.pending_frame());
            app.poll_background(); driver.refresh();
            if (cancel) { driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings); }
            const auto before = app.canvas().pixels();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            unsigned frames = 0;
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) { ++frames; driver.present(); }
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (cancel) assert(frames == 0 && app.canvas().pixels() == before);
            else {
                assert(frames == 1 && app.view() == View::Library);
                assert(app.canvas().pixel(60, 250) == 0 && app.canvas().pixel(270, 400) == 5);
            }
        }
    }
    {
        const auto root = card / "CoverWorkerBatch";
        fs::create_directories(root / "Books");
        write(root / "PicoPage/settings.toml",
              "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='grid'\n");
        for (const auto name : {"a.epub", "b.epub", "c.epub"}) fs::copy_file(fixtures / "image-cover.epub", root / "Books" / name);
        FileStore store(root.string());
        for (const auto& [relative, gray] : {std::pair{"Books/b.epub", '\x22'}, std::pair{"Books/c.epub", '\x77'}}) {
            struct stat info{};
            assert(stat((root / relative).c_str(), &info) == 0);
            const auto entry = cover_entry(relative, info, kLibraryCoverWidth, kLibraryCoverHeight, true);
            assert(store.save_cache(entry.name, entry.header, {}, std::string(entry.bytes, gray)) == StoreStatus::Ok);
        }
        for (const bool mixed : {true, false}) {
            ReaderApp app(root.string(), "cover-worker-batch", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            assert(app.canvas().pixel(56, 400) == 15 && app.canvas().pixel(270, 400) == 15 &&
                   app.canvas().pixel(484, 400) == 15);
            const auto decodes = graphics::image_decode_count();
            std::vector<std::uint8_t> first_cover_pixels;
            driver.frame_observer = [&](const Frame&) {
                assert(app.canvas().pixel(270, 400) == 2 && app.canvas().pixel(484, 400) == 7);
                first_cover_pixels.push_back(app.canvas().pixel(56, 400));
            };
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto expected = mixed ? std::vector<std::uint8_t>{15, 5} : std::vector<std::uint8_t>{5};
            assert(first_cover_pixels == expected);
            assert(graphics::image_decode_count() == decodes + (mixed ? 1 : 0));
        }
    }
    {
        const auto root = card / "CoverRetry";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/book.epub");
        write(root / "PicoPage/settings.toml", "schema_version=1\n[library]\nview='grid'\n");
        for (const unsigned failures : {0U, 1U, 3U}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "cover-retry", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryCovers, failures, ContentJob::StartFailure::TaskCreate);
            static std::atomic<bool> refuse_cover_memory{false};
            refuse_cover_memory = failures == 0;
            if (failures == 0) set_chapter_memory_probe([](std::size_t) { return !refuse_cover_memory.exchange(false); });
            const auto decodes = graphics::image_decode_count();
            app.poll_background();
            assert(app.background_due() && !app.pending_frame());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            set_chapter_memory_probe(nullptr);
            assert(app.view() == View::Library && !app.saved_record());
            if (failures < 3) {
                assert(graphics::image_decode_count() == decodes + 1);
                assert(app.canvas().pixel(60, 250) == 0);
            } else {
                assert(graphics::image_decode_count() == decodes);
                assert(app.status() == "封面暂未生成，可继续阅读");
                driver.key(Input::K2); driver.present();
                assert(!app.background_due());
                driver.tap(500, 134); driver.present();
                driver.complete_content();
                while (app.background_due()) {
                    app.poll_background();
                    if (app.pending_frame()) driver.present();
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(graphics::image_decode_count() == decodes + 1);
            }
        }
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
        for (const bool recover : {false, true}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp io_app(root.string(), "cover-io-retry", true, true); Driver io_driver{io_app};
            assert(io_app.initialize()); io_driver.present();
            unreadable_cover = (root / "Books/book.epub").string(); cover_read_attempts = 0; cover_read_failures = recover ? 1 : 3;
            io_app.poll_background();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (io_app.background_due()) {
                io_app.poll_background();
                if (io_app.pending_frame()) io_driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            unreadable_cover.clear();
            if (recover) {
                assert(cover_read_attempts == 3 && cover_read_failures == 0 && io_app.canvas().pixel(60, 250) == 0);
            } else {
                assert(cover_read_attempts == 3 && io_app.status() == "封面暂未生成，可继续阅读");
                assert(!fs::exists(root / "PicoPage/cache/covers") || fs::is_empty(root / "PicoPage/cache/covers"));
                io_driver.key(Input::K2); io_driver.present();
                assert(!io_app.background_due() && cover_read_attempts == 3);
            }
        }
#endif
        fs::remove_all(root / "PicoPage/cache/covers");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "cover-retry-cancel", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryCovers, 1, ContentJob::StartFailure::TaskCreate);
        const auto decodes = graphics::image_decode_count();
        app.poll_background();
        assert(app.background_due() && !app.pending_frame());
        driver.tap(600, 50); driver.present();
        app.poll_background();
        assert(app.view() == View::Settings && !app.background_due());
        assert(graphics::image_decode_count() == decodes);
    }
    {
        const auto root = card / "CoverWorker";
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "details-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(610, 134); driver.present();
        driver.hold(100, 300); driver.present();
        assert(app.view() == View::Loading); driver.refresh();
        app.poll_background(); driver.tap(580, 1170); driver.present(); driver.complete_content();
        assert(app.view() == View::Library && !app.saved_record());
        driver.hold(100, 300); driver.present(); driver.complete_content();
        assert(app.view() == View::BookDetails && !app.saved_record());
        assert(app.canvas().pixel(50, 180) == 0);
        const auto hashes = identity_hash_count();
        driver.tap(300, 660); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record());
        assert(identity_hash_count() == hashes);
    }
    {
        const auto root = card / "BuiltinFont";
        fs::create_directories(root / "PicoPage");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/book.epub");
        assert(app.view() == View::Reading && app.status() == "部分字符无法显示，可在排版中更换字体");
        assert(app.canvas().pixels() != graphics::Canvas().pixels());
        driver.present(); assert(app.saved_record());
        const auto first = *app.saved_record();
        driver.key(Input::K3); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor != first.anchor);
        assert(app.status().empty());
        driver.key(Input::K1); driver.present();
        assert(app.status() == "部分字符无法显示，可在排版中更换字体");
    }
    {
        const auto root = card / "BuiltinFont";
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "builtin-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.open_book("Books/book.epub")); driver.complete_content();
        for (int i = 0; i < 200; ++i) {
            app.background_step(); app.poll_background(true);
            assert(app.background_state() != std::string("failed"));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.poll_background(); app.background_step();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.view() == View::Reading && app.background_state() == std::string("idle"));
        assert(app.book_pages() && app.book_pages()->total > 1);
    }
    fs::create_directories(card / "Fonts");
    fs::copy_file(argv[2], card / "Fonts/LXGWWenKai-Regular.ttf");
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); driver.refresh();
        opened(app, "Books/book.epub"); assert(!app.saved_record()); driver.present();
        assert(app.saved_record()); const auto first = *app.saved_record();
        driver.key(Input::K3); assert(app.pending_frame());
        assert(app.pending_frame()->purpose == FramePurpose::Body && !app.pending_frame()->changed_pixels_only);
        const auto failed_anchor = app.pending_frame()->anchor;
        assert(failed_anchor != first.anchor);
        app.complete_frame(false);
        assert(app.saved_record() && *app.saved_record() == first && app.view() == View::Error);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!app.pending_frame()->changed_pixels_only);
        driver.present();
        driver.key(Input::K3); assert(!app.pending_frame() && *app.saved_record() == first);
        driver.close(); assert(app.pending_frame() && app.pending_frame()->anchor == first.anchor); driver.present();
        driver.key(Input::K3); assert(app.pending_frame() && app.pending_frame()->anchor == failed_anchor); driver.present();
        confirmed = *app.saved_record(); const auto before_refresh = read(progress);
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == confirmed && read(progress) == before_refresh);
        driver.typography();
        driver.tap(500, 1164); driver.present();
        assert(app.view() == View::Reading && !fs::exists(settings));
        driver.typography();
        const auto applied_preview = app.canvas().pixels();
        driver.tap(628, 768); driver.present();
        assert(app.canvas().pixels() != applied_preview);
        driver.refresh(); assert(!fs::exists(settings));
        driver.close(); assert(app.view() == View::Reading); driver.present();
        assert(!fs::exists(settings) && *app.saved_record() == confirmed);
        driver.tap(342, 500); driver.present(); driver.tap(68, 1150); driver.present();
        assert(app.view() == View::Contents); driver.refresh();
        driver.tap(256, 400); driver.present(); assert(app.view() == View::Typography);
        driver.close(); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(60, 50);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.view() == View::Library); driver.refresh();
        assert(fs::exists(card / "PicoPage/cache/positions") && !fs::is_empty(card / "PicoPage/cache/positions"));
        driver.tap(610, 384); driver.present(); driver.refresh();
        driver.tap(520, 384); driver.present();
        driver.tap(390, 384); driver.present();
        assert(*app.saved_record() == confirmed);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub");
        assert(app.pending_frame()->anchor == confirmed.anchor);
        app.complete_frame(false); driver.present();
        assert(*app.saved_record() == confirmed);
        driver.close();
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body && app.pending_frame()->anchor == confirmed.anchor);
        driver.present();
        driver.typography(); driver.tap(628, 768); driver.present(); driver.tap(500, 1130);
        assert(app.view() == View::Reading && app.pending_frame() && app.pending_frame()->anchor == confirmed.anchor);
        driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == 40);
        assert(*app.saved_record() == confirmed);
    }
    const auto valid_progress = read(progress);
    for (const auto& invalid : {std::string("{broken"), std::string("{\"schema_version\":999}")}) {
        write(progress, invalid); fs::remove(progress.string() + ".bak");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/book.epub") && app.view() == View::Error);
        driver.present(); driver.close(); driver.present();
        assert(read(progress) == invalid);
    }
    write(progress, valid_progress);
    {
        fs::copy_file(fixtures / "missing-chinese-resource.epub", card / "Books/missing-resource.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/missing-resource.epub") && app.view() == View::Error);
        assert(app.status().find("无法解析文件内容") != std::string::npos);
        assert(app.status().find("Missing EPUB resource") == std::string::npos);
    }
    {
        const auto root = card / "SettingsWriteFailure";
        const auto config = root / "PicoPage/settings.toml";
        write(config, "schema_version=1\n");
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(600, 50); driver.present(); driver.tap(340, 640); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(600, 750); driver.present();
        fs::create_directory(config.string() + ".tmp");
        driver.tap(500, 1120); driver.present();
        assert(app.view() == View::Error && app.status() == "休眠设置未保存。操作失败。");
        assert(read(config) == "schema_version=1\n");
    }
    for (const auto& item : {std::pair{"invalid", "EPUB 格式标识不正确"},
                             std::pair{"read-failure", "EPUB 格式标识读取失败"},
                             std::pair{"missing", "EPUB 缺少格式标识"},
                             std::pair{"oversized", "EPUB 格式标识过长"}}) {
        const auto name = std::string("mimetype-") + item.first + ".epub";
        fs::copy_file(fixtures / name, card / "Books" / name);
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/" + name) && app.view() == View::Error);
        assert(app.status().find(item.second) != std::string::npos);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        assert(app.saved_record() && app.saved_record()->anchor.node == "/html[1]/body[1]/img[1]" && app.saved_record()->anchor.offset == 0);
        const auto saved = *app.saved_record();
        const auto decodes = graphics::image_decode_count();
        const auto body_pixels = app.canvas().pixels();
        driver.tap(342, 500); driver.present(); driver.close(); driver.present();
        assert(app.canvas().pixels() == body_pixels && graphics::image_decode_count() == decodes);
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(app.canvas().pixel(100, 400) == 0 && app.canvas().pixel(100, 800) == 5);
        const auto sleeping_decodes = graphics::image_decode_count();
        app.wake(); driver.present(); assert(*app.saved_record() == saved);
        assert(graphics::image_decode_count() == sleeping_decodes);
        use_unified_footer_layout(card);
        ReaderApp reopened(card.string()); Driver again{reopened};
        assert(reopened.initialize()); again.present();
        const auto before_open = graphics::image_decode_count();
        opened(reopened, "Books/cover.epub"); again.present();
        assert(graphics::image_decode_count() == before_open);
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='name'\n");
        fs::copy_file(fixtures / "long-chapter.epub", card / "Books/long.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(240, 432 + 3 * 126 + 40);
        assert(app.view() == View::Library && app.pending_frame()->purpose == FramePurpose::Overlay && !app.saved_record());
        app.complete_frame(true);
        assert(app.view() == View::Reading && app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        driver.tap(342, 500); driver.present();
        driver.tap(68, 1140); assert(app.view() == View::Contents); driver.present();
        driver.tap(300, 675); assert(app.view() == View::Reading); driver.present();
        const auto second = *app.saved_record();
        assert(second.anchor.resource.find("chapter2") != std::string::npos);
        driver.key(Input::K1);
        assert(app.pending_frame()->purpose == FramePurpose::Overlay && *app.saved_record() == second);
        app.complete_frame(true);
        assert(app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        const auto last = *app.saved_record();
        assert(last.anchor.resource.find("chapter1") != std::string::npos);
        driver.key(Input::K1);
        assert(app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        assert(!(app.saved_record()->anchor == last.anchor));
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor == last.anchor);
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor == second.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/long.epub"); driver.present();
        const auto start = *app.saved_record();
        driver.key(Input::K3); app.complete_frame(true);
        assert(app.save_due() && *app.saved_record() == start);
        driver.key(Input::K3); app.complete_frame(true);
        assert(app.save_due() && *app.saved_record() == start);
        app.save_progress();
        const auto second = *app.saved_record();
        assert(!app.save_due() && !app.pending_frame() && second.local_revision == start.local_revision + 2);
        app.set_battery(75, false, false);
        driver.key(Input::K3); app.complete_frame(true);
        assert(*app.saved_record() == second);
        driver.tap(342, 500);
        assert(app.view() == View::Tools && *app.saved_record() == second);
        assert(app.canvas().pixel(518, 76) == 5);
        driver.present();
        assert(app.saved_record()->local_revision == second.local_revision + 1);
        driver.close(); driver.present();
        driver.key(Input::K3); app.complete_frame(true);
        const auto unsaved = app.saved_record()->local_revision;
        assert(sleep_frame(app) && app.saved_record()->local_revision == unsaved + 1);
        driver.present();
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/long.epub"); driver.present();
        const auto first = app.canvas().pixels();
        driver.input_during_refresh(Input::K3);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 600);
        assert(!app.pending_frame() && app.canvas().pixels() == first);
        driver.key(Input::K3); driver.present();
        const auto second = app.canvas().pixels();
        driver.input_during_refresh(Input::TouchCenter, true, 342, 600);
        driver.input_during_refresh(Input::K2);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 1180);
        assert(!app.pending_frame() && app.view() == View::Reading);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 600);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        assert(app.canvas().pixels() != second);
        driver.input_during_refresh(Input::K1); driver.present();
        assert(app.canvas().pixels() == second);
        const AppInput::TouchBounds library_back{55, 45, 65, 55};
        assert(!app.is_tools_library_tap(library_back));
        driver.tap(342, 500);
        assert(app.view() == View::Tools && app.pending_frame() && !app.is_tools_library_tap(library_back));
        assert(app.prepare_frame());
        app.complete_frame(true);
        driver.input_during_refresh(Input::TouchCenter, true, 68, 1140);
        driver.input_during_refresh(Input::K3);
        assert(!app.pending_frame() && app.view() == View::Tools);
        assert(!app.is_tools_library_tap({55, 45, 65, 104}));
        assert(app.is_tools_library_tap(library_back));
        const auto saved = *app.saved_record();
        driver.tap(60, 50);
        assert(app.view() == View::Library && !app.is_tools_library_tap(library_back));
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(*app.saved_record() == saved);
    }
    {
        EpubDocument source;
        Chapter content;
        graphics::Font font;
        graphics::LayoutSpec spec;
        std::string error;
        assert(font.open(argv[2]));
        assert(source.open((fixtures / "valid.epub").string(), error));
        assert(source.load_chapter(0, content, error));
        auto heading = plan_content(font, content, 0, spec, true);
        assert(heading.error.empty() && heading.glyphs.size() > 10);
        assert(heading.glyphs.front().bold && heading.glyphs.front().font_px > spec.font_px);
        assert(heading.glyphs.front().x == spec.left);
        assert(std::any_of(heading.glyphs.begin(), heading.glyphs.end(),
                           [&spec](const auto& glyph) { return !glyph.bold && glyph.font_px == spec.font_px; }));
        assert(source.open((fixtures / "image-flow.epub").string(), error));
        assert(source.load_chapter(0, content, error));
        auto first = plan_content(font, content, 0, spec, true);
        assert(first.error.empty() && first.images.size() == 1 && !first.glyphs.empty());
        assert(first.glyphs.front().index < first.images.front().begin);
        assert(first.glyphs.back().index > first.images.front().begin);
        assert(plan_content(font, content, 0, spec, false).end == first.end);
        auto second = plan_content(font, content, first.end, spec, true);
        assert(second.error.empty() && second.images.size() == 1 && !second.glyphs.empty());
        assert(second.glyphs.back().index > second.images.front().begin);
        assert(plan_content(font, content, first.end, spec, false).end == second.end);
    }
    {
        const auto root = card / "ProgressiveImages";
        fs::create_directories(root / "Books");
        write(root / "PicoPage/settings.toml", "schema_version = 1\n[reader]\nmargin_x_px = 37\n");
        fs::copy_file(fixtures / "image-flow.epub", root / "Books/images.epub");
        fs::copy_file(fixtures / "valid.epub", root / "Books/text.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "progressive", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
#ifdef CONFIG_PICO_PAGE_TRACE_EVENTS
        diagnostics::start();
#endif
        const auto decodes = graphics::image_decode_count();
        opened(app, "Books/images.epub");
        assert(app.view() == View::Reading && app.content_busy());
        assert(app.pending_frame()->purpose == FramePurpose::Body && !app.pending_frame()->region);
        const auto first_anchor = app.pending_frame()->anchor;
        auto placeholder = app.canvas().pixels();
        app.poll_background();
        assert(app.canvas().pixels() == placeholder && graphics::image_decode_count() == decodes);
        app.complete_frame(true);
        driver.key(Input::K3); app.complete_frame(true); app.poll_background();
        driver.key(Input::K1);
        assert(app.pending_frame()->anchor == first_anchor);
        app.complete_frame(true); app.poll_background();
        assert(graphics::image_decode_count() == decodes);
        placeholder = app.canvas().pixels();
        app.poll_background(true);
        assert(!app.pending_frame() && graphics::image_decode_count() == decodes);
        driver.key(Input::K2);
        assert(app.pending_frame()->refresh == RefreshIntent::FullClean && !app.pending_frame()->region);
        app.complete_frame(true);
        app.poll_background();
        assert(graphics::image_decode_count() == decodes);
        std::this_thread::sleep_for(std::chrono::milliseconds(275));
        app.poll_background(); app.poll_background();
        const auto decode_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (graphics::image_decode_count() == decodes) {
            app.poll_background(true);
            assert(!app.pending_frame() && app.canvas().pixels() == placeholder);
            assert(std::chrono::steady_clock::now() < decode_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        driver.key(Input::K3);
        assert(app.view() == View::Reading && app.pending_frame()->purpose == FramePurpose::Body);
        assert(app.pending_frame()->anchor != first_anchor);
        const auto second_anchor = app.pending_frame()->anchor;
        const auto second_placeholder = app.canvas().pixels();
        app.poll_background();
        assert(app.canvas().pixels() == second_placeholder);
        app.complete_frame(true);
        const auto save_visible = [&] {
            app.save_progress();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background(true);
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        save_visible();
        const auto second_record = app.saved_record();
        assert(second_record && second_record->anchor == second_anchor);
        const auto wait_patch = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!app.pending_frame()) {
                app.poll_background();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.pending_frame()->purpose == FramePurpose::Overlay && app.pending_frame()->region);
            assert(app.pending_frame()->changed_pixels_only);
            assert(app.pending_frame()->region->fits(684, 1216));
        };
        wait_patch();
        const auto region = *app.pending_frame()->region;
#ifdef CONFIG_PICO_PAGE_TRACE_EVENTS
        diagnostics::Event image_event;
        bool failed_patch = false;
        while (diagnostics::pop(image_event)) {
            if (image_event.kind == diagnostics::Kind::ImagePatch && !image_event.begin) {
                assert(image_event.outcome == diagnostics::Outcome::Failure);
                failed_patch = true;
            }
        }
        assert(failed_patch && diagnostics::snapshot().dropped == 0);
        diagnostics::start();
#endif
        assert(region.x == 37);
        assert(app.canvas().pixels() != second_placeholder);
        for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x) {
            if (x >= region.x && x < region.x + region.width && y >= region.y && y < region.y + region.height) continue;
            const auto packed = second_placeholder[std::size_t(y) * 342 + x / 2];
            assert(app.canvas().pixel(x, y) == ((packed >> ((x & 1) * 4)) & 15));
        }
        app.complete_frame(true);
        assert(app.saved_record() == second_record && !app.save_due() && !app.content_busy());
        driver.key(Input::K1);
        assert(app.pending_frame()->anchor == first_anchor && app.content_busy());
        app.complete_frame(true);
        save_visible();
        const auto first_record = app.saved_record();
        const auto first_placeholder = app.canvas().pixels();
        wait_patch();
        assert(app.canvas().pixel(120, 200) == 0 && app.canvas().pixel(120, 500) == 5);
        const auto first_region = *app.pending_frame()->region;
#ifdef CONFIG_PICO_PAGE_TRACE_EVENTS
        std::optional<diagnostics::Event> decoded;
        bool confirmed_patch = false;
        while (diagnostics::pop(image_event)) {
            if (image_event.kind == diagnostics::Kind::Content && !image_event.begin &&
                image_event.context.detail == static_cast<unsigned>(ContentJob::Kind::Image))
                decoded = image_event;
            if (image_event.kind == diagnostics::Kind::ImagePatch && !image_event.begin) {
                assert(decoded && decoded->outcome == diagnostics::Outcome::Success);
                assert(image_event.outcome == diagnostics::Outcome::Success && image_event.context.detail > 0);
                assert(image_event.context.session && image_event.context.layout);
                assert(image_event.context.session == decoded->context.session &&
                       image_event.context.layout == decoded->context.layout &&
                       image_event.context.request == decoded->context.request);
                assert(image_event.context.frame == app.pending_frame()->token.request);
                confirmed_patch = true;
            }
        }
        assert(confirmed_patch && diagnostics::snapshot().dropped == 0);
#endif
        for (int y = first_region.y; y < first_region.y + first_region.height; ++y) {
            for (int x : {first_region.x - 1, first_region.x + first_region.width}) {
                const auto packed = first_placeholder[std::size_t(y) * 342 + x / 2];
                assert(app.canvas().pixel(x, y) == ((packed >> ((x & 1) * 4)) & 15));
            }
        }
        const auto complete_pixels = app.canvas().pixels();
        app.complete_frame(true);
        assert(app.saved_record() == first_record && !app.save_due());
        driver.tap(342, 500); driver.present(); driver.close(); driver.present();
        assert(app.canvas().pixels() == complete_pixels && !app.content_busy());
        driver.key(Input::K3); app.complete_frame(true);
        driver.key(Input::K1); app.complete_frame(true);
        app.poll_background();
        driver.hold(120, 500);
        assert(app.view() == View::Loading);
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixel(400, 95) == 1);
        driver.tap(60, 50); driver.present();
        app.poll_background();
        driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixel(120, 200) == 0);
        driver.key(Input::K3); app.complete_frame(true);
        driver.tap(342, 500); app.complete_frame(true);
        const auto panel = app.canvas().pixels();
        app.poll_background();
        assert(app.view() == View::Tools && app.canvas().pixels() == panel && !app.pending_frame());
        driver.close(); app.complete_frame(true);
        wait_patch();
        const auto before_failure = app.saved_record();
        app.complete_frame(false);
        assert(app.view() == View::Error && app.saved_record() == before_failure);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean && !app.pending_frame()->region);
        driver.present();
        opened(app, "Books/images.epub"); app.complete_frame(true); app.poll_background();
#ifdef CONFIG_PICO_PAGE_TRACE_EVENTS
        diagnostics::start();
#endif
        opened(app, "Books/text.epub"); driver.present();
        const auto text_pixels = app.canvas().pixels();
        driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixels() == text_pixels);
#ifdef CONFIG_PICO_PAGE_TRACE_EVENTS
        while (diagnostics::pop(image_event)) assert(image_event.kind != diagnostics::Kind::ImagePatch);
        assert(diagnostics::snapshot().dropped == 0);
#endif
    }
    {
        const auto root = card / "FirstOpenImage";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-flow.epub", root / "Books/images.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "first-open-image", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/images.epub");
        assert(app.pending_frame()->purpose == FramePurpose::Body);
        ContentJob::fail_starts_for_test(ContentJob::Kind::Image, 1, ContentJob::StartFailure::InternalMemory);
        app.complete_frame(true);
        app.poll_background(); app.poll_background();
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.view() == View::Reading && app.pending_frame()->region);
        ContentJob::fail_starts_for_test(ContentJob::Kind::Image, 0, ContentJob::StartFailure::None);
        driver.present();
    }
    ReadingRecord image_record, after_image;
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        image_record = *app.saved_record();
        assert(image_record.anchor.node.find("/p[1]/") != std::string::npos);
        assert(app.canvas().pixel(120, 200) == 0 && app.canvas().pixel(120, 500) == 5);
        const auto image_pixels = app.canvas().pixels();
        driver.key(Input::K2);
        assert(app.pending_frame()->purpose == FramePurpose::ManualRefresh && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == image_record && app.canvas().pixels() == image_pixels);
        const auto image_decodes = graphics::image_decode_count();
        driver.hold(120, 500);
        assert(app.view() == View::Loading && *app.saved_record() == image_record);
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixels() != image_pixels);
        assert(graphics::image_decode_count() > image_decodes && app.canvas().pixel(400, 95) == 1);
        const auto viewer_pixels = app.canvas().pixels();
        assert(app.show_power_menu()); driver.present();
        driver.tap(100, 1100); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == viewer_pixels);
        const auto viewer_decodes = graphics::image_decode_count();
        int gray_x = -1, gray_y = -1;
        for (int y = 104; y < 1192 && gray_x < 0; ++y)
            for (int x = 24; x < 660; ++x)
                if (app.canvas().pixel(x, y) == 5) { gray_x = x; gray_y = y; break; }
        assert(gray_x >= 0);
        for (const int gray : {4, 3, 2}) {
            driver.tap(560, 50);
            assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
            assert(app.canvas().pixel(gray_x, gray_y) == gray &&
                   graphics::image_decode_count() == viewer_decodes && *app.saved_record() == image_record);
            driver.present(); driver.refresh();
        }
        driver.tap(560, 50);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(app.canvas().pixels() == viewer_pixels &&
               graphics::image_decode_count() == viewer_decodes && *app.saved_record() == image_record);
        driver.present();
        driver.refresh();
        driver.key(Input::K3);
        assert(!app.pending_frame() && *app.saved_record() == image_record);
        driver.tap(100, 50); driver.present();
        assert(app.canvas().pixels() == image_pixels && *app.saved_record() == image_record);
        driver.hold(120, 500); driver.present();
        driver.tap(580, 1170); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == image_pixels);
        driver.typography();
        driver.tap(628, 768); driver.present();
        assert(*app.saved_record() == image_record);
        driver.close(); driver.present(); assert(*app.saved_record() == image_record);
        driver.key(Input::K3); driver.present(); after_image = *app.saved_record();
        assert(after_image.anchor.node == "/html[1]/body[1]/img[2]");
        assert(app.canvas().pixel(36, 76) == 1);
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor.resource != after_image.anchor.resource);
        driver.key(Input::K1); driver.present(); assert(app.saved_record()->anchor == after_image.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        assert(app.saved_record()->anchor == after_image.anchor);
        driver.key(Input::K1); driver.present();
        assert(app.saved_record()->anchor == image_record.anchor && app.canvas().pixel(120, 200) == 0);
        image_record = *app.saved_record();
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        assert(*app.saved_record() == image_record && app.canvas().pixel(120, 500) == 5);
    }
    const std::string sync_config = "schema_version = 1\ndom_version = 20260812\nendpoint = \"https://example.invalid\"\nusername = \"test-user\"\nuserkey = \"test-only-placeholder\"\ndevice_id = \"app-test\"\n";
    sync_clock_format_test();
    sync_clock_panel_test(card / "SyncClock", fixtures);
    sync_panel_localization_test(card / "SyncLocalization", fixtures, sync_config);
    write(card / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    write(card / "PicoPage/sync.toml", sync_config);
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "SyncReturnAsync" : "SyncReturnSync");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        write(root / "PicoPage/sync.toml", sync_config);
        write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sync-return", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto has_return = [&] { return app.canvas().pixel(0, 102) == 1; };
        const auto jump = [&](const std::string& pointer) {
            driver.sync_view();
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, R"({"progress":")" + pointer + R"(","percentage":0.5})", "");
            driver.present(); driver.complete_content();
            driver.tap(500, 800); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && has_return());
        };
        const std::string first = "/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0";
        const std::string middle = "/body[1]/DocFragment[2]/body[1]/p[2]/text()[1].200";
        jump(middle);
        jump(first);
        const auto boundary = *app.saved_record();
        driver.key(Input::K1);
        assert(!app.pending_frame() && has_return() && *app.saved_record() == boundary);
        driver.refresh();
        driver.tap(100, 50); driver.present(); driver.complete_content();
        assert(!has_return() && app.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        jump(first);
        if (async) {
            const auto remote = *app.saved_record();
            ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(5000));
            driver.key(Input::K3); driver.present();
            assert(app.view() == View::Loading && *app.saved_record() == remote);
            ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
            driver.tap(560, 1170); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor == remote.anchor);
        }
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(!has_return() && app.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        driver.key(Input::K1); driver.present(); driver.complete_content();
        jump("/body[1]/DocFragment[2]/body[1]/h1[1]/text()[1].0");
        driver.key(Input::K1); driver.present(); driver.complete_content();
        assert(!has_return() && app.saved_record()->anchor.resource.find("chapter1") != std::string::npos);
        for (int control = 0; control < 3; ++control) {
            for (const bool forward : {false, true}) {
                jump(middle);
                const auto remote = *app.saved_record();
                driver.refresh();
                if (!control && forward) {
                    driver.key(Input::K3);
                    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
                    app.complete_frame(false); driver.present();
                    assert(app.view() == View::Error && *app.saved_record() == remote);
                    driver.close(); driver.present(); driver.complete_content();
                    assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor == remote.anchor);
                }
                if (control == 0) driver.key(forward ? Input::K3 : Input::K1);
                else if (control == 1) driver.tap(forward ? 600 : 60, 500);
                else driver.swipe(forward);
                driver.present(); driver.complete_content();
                assert(app.view() == View::Reading && !has_return() && app.saved_record()->anchor != remote.anchor);
                const auto turned = *app.saved_record();
                driver.tap(342, 50); driver.present(); driver.complete_content();
                assert(app.view() == View::Tools && *app.saved_record() == turned);
                driver.close(); driver.present(); driver.complete_content();
            }
        }
    }
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "WifiLifecycleAsync" : "WifiLifecycleSync");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        write(root / "PicoPage/sync.toml", sync_config);
        write(root / "PicoPage/network.toml", "schema_version=2\nselected_ssid=\"home\"\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n[[wifi]]\nssid=\"phone\"\npassword=\"phone-password\"\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "wifi-lifecycle", true, async); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.wifi_enabled() && !app.take_wifi_request() && !app.take_network_request());
        driver.tap(600, 50); driver.present(); driver.tap(300, 180); driver.present();
        driver.tap(300, 570); driver.present(); assert(app.view() == View::WifiSettings);
        const auto network_before_clock = read(root / "PicoPage/network.toml");
        std::uint64_t cancelled_clock = 0;
        for (const std::string result : {"", "时间未校准，请检查互联网连接后重试。", "cancel", "back"}) {
            driver.tap(580, 970); driver.present();
            auto clock = app.take_wifi_request();
            assert(clock && clock->kind == WifiOperation::Kind::Clock && !clock->targets.automatic);
            assert(clock->targets.networks.size() == 1 && clock->targets.networks[0].ssid == "home");
            if (cancelled_clock) app.complete_wifi(cancelled_clock, {}, "");
            driver.key(Input::K2); driver.present();
            assert(app.view() == View::WifiSettings && !clock->cancelled->load() && !app.take_wifi_request());
            if (result == "back") {
                driver.tap(50, 50); driver.present();
                assert(clock->cancelled->load() && app.view() == View::Settings);
            } else if (result == "cancel") {
                driver.tap(580, 970); driver.present(); assert(clock->cancelled->load());
                driver.tap(580, 970); assert(!app.pending_frame() && !app.take_wifi_request());
            }
            app.complete_wifi(clock->id, {}, result == "back" || result == "cancel" ? "" : result);
            if (result == "back") assert(!app.pending_frame() && app.view() == View::Settings);
            else driver.present();
            assert(clock->cancelled->load());
            assert(read(root / "PicoPage/network.toml") == network_before_clock);
            cancelled_clock = clock->id;
            if (result == "back") {
                driver.tap(300, 180); driver.present(); driver.tap(300, 570); driver.present();
            }
        }
        driver.tap(300, 740); driver.present();
        const auto before_sleep = app.take_wifi_request();
        assert(before_sleep && before_sleep->kind == WifiOperation::Kind::Connect);
        app.complete_wifi(before_sleep->id, {}, ""); driver.present();
        driver.tap(580, 970); driver.present();
        const auto last_clock = app.take_wifi_request();
        assert(last_clock && last_clock->kind == WifiOperation::Kind::Clock);
        app.complete_wifi(last_clock->id, {}, ""); driver.present();
        assert(app.begin_sleep());
        if (app.pending_frame()) driver.present();
        app.stop_wifi(true);
        app.cancel_sleep();
        if (app.pending_frame()) driver.present();
        const auto failed_restore = app.take_wifi_request();
        assert(failed_restore && failed_restore->kind == WifiOperation::Kind::Connect);
        app.complete_wifi(failed_restore->id, {}, "Wi-Fi connection failed"); driver.present();
        assert(!network::live(failed_restore->cancelled));
        driver.tap(300, 740); driver.present();
        auto manual = app.take_wifi_request();
        assert(manual && manual->kind == WifiOperation::Kind::Connect && !manual->targets.automatic);
        assert(manual->targets.networks.size() == 1 && manual->targets.networks[0].ssid == "home");
        app.show_wifi({1, WifiPhase::Connecting, "home", "", false}); driver.present();
        opened(app, "Books/book.epub"); driver.present();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(!manual->cancelled->load());
        app.complete_wifi(manual->id, {}, "");
        app.show_wifi({2, WifiPhase::Connected, "home", "", true});
        assert(!app.pending_frame());
        driver.sync_view(); const auto query = driver.check_remote();
        assert(query.targets.networks.size() == 1 && query.targets.networks[0].ssid == "home" && network::live(query.session));
        const auto busy_pixels = app.canvas().pixels();
        const auto busy_saved = app.saved_record();
        for (const auto phase : {WifiPhase::Connecting, WifiPhase::Clock, WifiPhase::Request}) {
            app.show_wifi({static_cast<std::uint64_t>(phase) + 10, phase, "home", "", true});
            assert(!app.pending_frame() && app.canvas().pixels() == busy_pixels);
            assert(app.saved_record() == busy_saved && network::live(query.session));
        }
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(network::live(query.session) && !query.cancelled->load());
        app.complete_network(query.id, 200, "{}", ""); driver.present();
        assert(network::live(query.session) && network::live(manual->cancelled));
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present(); driver.complete_content();
        const auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT" && upload->session == query.session);
        app.complete_network(upload->id, 200, "{}", ""); driver.present();
        assert(!network::live(query.session) && network::live(manual->cancelled));
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view(); const auto expired = driver.check_remote();
        app.complete_network(expired.id, 200, "{}", ""); driver.present();
        network::release(expired.session);
        driver.tap(180, 1164); driver.present();
        auto refreshed = app.take_network_request();
        assert(refreshed && refreshed->request.method == "GET" && refreshed->session != expired.session);
        app.complete_network(refreshed->id, 200, "{}", ""); driver.present();
        if (async) {
            const auto saved_before_upload = app.saved_record();
            driver.tap(180, 1164); driver.present();
            assert(app.view() == View::Confirmation);
            driver.tap(500, 1120);
            assert(app.view() == View::Loading && app.content_busy());
            network::release(refreshed->session);
            driver.present(); driver.complete_content();
            assert(app.view() == View::Sync && app.saved_record() == saved_before_upload);
            const auto recheck = app.take_network_request();
            assert(recheck && recheck->request.method == "GET" && recheck->session != refreshed->session);
            app.complete_network(recheck->id, 200, "{}", ""); driver.present();
        }
        driver.close(); driver.present(); driver.complete_content();
        std::string selection_error;
        enum class CancelAt { Request, CoverWait, LockFrame };
        for (const auto at : {CancelAt::Request, CancelAt::CoverWait, CancelAt::LockFrame}) {
            if (at == CancelAt::CoverWait && !async) continue;
            app.stop_wifi(true);
            assert(!network::live(manual->cancelled));
            assert(provision::save_selected_network(root.string(), "phone", selection_error));
            if (at == CancelAt::CoverWait) {
                assert(!app.prepare_sleep() && app.sleep_pending());
                assert(app.show_power_menu() && app.view() == View::Reading && !app.take_wifi_request());
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (app.view() != View::PowerMenu) {
                    app.poll_background();
                    assert(!app.take_wifi_request());
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                driver.present();
                assert(!app.take_wifi_request());
                driver.tap(100, 1100); driver.present();
                assert(app.view() == View::Reading);
            } else if (at == CancelAt::LockFrame) {
                assert(sleep_frame(app)); driver.present();
                app.wake(false); driver.present(); driver.complete_content();
                assert(app.show_power_menu()); driver.present();
                assert(app.view() == View::PowerMenu && !app.take_wifi_request());
                driver.tap(100, 1100); driver.present();
                assert(app.view() == View::Reading);
            } else app.cancel_sleep();
            auto restored = app.take_wifi_request();
            assert(restored && !restored->targets.automatic && restored->targets.networks.size() == 1 && restored->targets.networks[0].ssid == "home" && restored->cancelled != manual->cancelled);
            assert(network::live(restored->cancelled));
            app.complete_wifi(restored->id, {}, "");
            manual = restored;
            app.cancel_sleep();
            assert(!app.take_wifi_request());
        }
        assert(provision::save_selected_network(root.string(), "home", selection_error));
        app.stop_wifi(true);
        assert(sleep_frame(app)); driver.present();
        assert(!network::live(manual->cancelled) && !network::live(refreshed->session));
        app.wake(); driver.present(); driver.complete_content();
        assert(!app.take_wifi_request() && !app.take_network_request());
        write(root / "PicoPage/settings.toml", "schema_version=1\n[network]\nwifi_enabled=false\n");
        driver.sync_view();
        assert(!app.take_network_request() && !app.wifi_enabled());
        driver.tap(342, 1164); assert(!app.pending_frame() && !app.wifi_enabled());
        driver.tap(504, 1164); driver.present();
        auto allowed = app.take_network_request();
        assert(allowed && app.wifi_enabled() && allowed->request.method == "GET");
        app.complete_network(allowed->id, 0, "", "目标网络没有取得 IP 地址。"); driver.present();
        assert(!network::live(allowed->session));
        const auto draining = driver.check_remote();
        driver.tap(504, 1164); driver.present();
        assert(draining.cancelled->load() && !network::live(draining.session));
        driver.tap(342, 1120); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        const auto offline_position = app.saved_record();
        app.complete_network(draining.id, 200, "{}", "");
        assert(!app.pending_frame() && app.saved_record() == offline_position);
        driver.sync_view();
        const auto display_failed = driver.check_remote();
        const auto saved_before_failure = app.saved_record();
        driver.key(Input::K2);
        assert(app.pending_frame());
        app.complete_frame(false); driver.present();
        assert(app.view() == View::Error && app.saved_record() == saved_before_failure);
        assert(display_failed.cancelled->load() && !network::live(display_failed.session));
        assert(app.status() == "屏幕更新失败。返回将恢复已确认位置。");
        app.complete_network(display_failed.id, 200, "{}", "");
        assert(!app.pending_frame());
        assert(app.view() == View::Error && app.saved_record() == saved_before_failure);
        driver.tap(300, 1120); driver.present(); driver.complete_content();
        driver.sync_view();
        driver.tap(300, 1008); driver.present(); assert(app.view() == View::WifiSettings);
        app.show_wifi({20, WifiPhase::Offline, "", "目标网络没有取得 IP 地址。", false}); driver.present();
        const auto failed = app.canvas().pixels();
        driver.tap(680, 600); assert(!app.pending_frame() && app.canvas().pixels() == failed);
        app.show_wifi({2, WifiPhase::Connected, "old", "", true}); assert(!app.pending_frame());
        std::vector<provision::SavedWifi> networks;
        std::optional<provision::SavedWifi> target; std::string error;
        assert(provision::load_networks(root.string(), networks, error));
        const auto phone = std::find_if(networks.begin(), networks.end(), [](const auto& n) { return n.ssid == "phone"; });
        assert(phone != networks.end());
        driver.tap(300, 352 + static_cast<int>(phone - networks.begin()) * 124); driver.present();
        assert(provision::load_selected_network(root.string(), target, error) && target && target->ssid == "phone");
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
        auto pinned = driver.check_remote();
        assert(!pinned.targets.automatic && pinned.targets.networks.size() == 1 && pinned.targets.networks[0].ssid == "phone");
        app.complete_network(pinned.id, 0, "", "找不到名为「phone」的网络。", LinkFailure::NotNearby); driver.present();
        assert(app.view() == View::Sync && !network::live(pinned.session));
        driver.tap(180, 1164); driver.present();
        auto once = app.take_network_request();
        assert(once && once->request.method == "GET" && once->targets.automatic && once->targets.networks.size() == 2);
        assert(provision::load_selected_network(root.string(), target, error) && target && target->ssid == "phone");
        app.complete_network(once->id, 0, "", "附近没有已保存的网络。", LinkFailure::NotNearby); driver.present();
        driver.tap(180, 1164); driver.present(); assert(app.view() == View::WifiSettings);
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
        const auto last = driver.check_remote();
        app.stop_wifi(); assert(last.cancelled->load());
    }
    for (const auto failure : {ContentJob::StartFailure::InternalMemory, ContentJob::StartFailure::TaskCreate}) {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "mapping-start", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const auto progress_path = card / "Books/book.epub.picopage/progress.json";
        const auto progress_bytes = read(progress_path);
        assert(!progress_bytes.empty());
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view();
        auto request = driver.check_remote();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 3, failure);
        app.complete_network(request.id, 200, "{}", "");
        assert(app.view() == View::Sync && !app.content_busy()); driver.present();
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, ""); driver.present();
        app.poll_background();
        assert(app.view() == View::Loading && app.content_busy());
        driver.refresh(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(request.session && request.session->load());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 2, failure);
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        const auto recovered_pixels = app.canvas().pixels();
        assert(request.session && !request.session->load());
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.canvas().pixels() == recovered_pixels);
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 3, failure);
        app.complete_network(request.id, 200, remote, ""); driver.present(); app.poll_background();
        driver.tap(504, 1164); driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(request.session && request.session->load());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 0, failure);

        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapUpload, 3, failure);
        driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        driver.complete_content();
        auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT");
        app.complete_network(upload->id, 200, "{}", ""); driver.present();
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
    }
    {
        const auto path = card / "PicoPage/settings.toml";
        const bool existed = fs::exists(path);
        const auto original = read(path);
        const auto accounts = read(card / "PicoPage/sync.toml");
        for (bool asynchronous : {false, true}) {
            write(path, "schema_version=1\n[network]\nwifi_enabled=false # retain\n");
            use_unified_footer_layout(card);
            ReaderApp app(card.string(), "wifi-test", true, asynchronous); Driver driver{app};
            assert(app.initialize()); driver.present();
            assert(!app.wifi_enabled() && !app.prepare_portal() && !app.prepare_portal(true));
            driver.tap(600, 50); driver.present();
            driver.tap(300, 180); driver.present(); assert(app.view() == View::Import);
            driver.tap(300, 720); driver.present(); assert(app.view() == View::WifiSettings);
            driver.refresh();
            driver.tap(300, 300); driver.present(); assert(app.wifi_enabled());
            assert(read(path).find("wifi_enabled=true # retain") != std::string::npos);
            assert(read(card / "PicoPage/sync.toml") == accounts);
            const auto enabled_settings = read(path);
            const auto enabled_screen = app.canvas().pixels();
            assert(fs::create_directory(path.string() + ".tmp"));
            driver.tap(300, 300); driver.present();
            assert(app.view() == View::WifiSettings && app.wifi_enabled());
            assert(read(path) == enabled_settings && app.canvas().pixels() != enabled_screen);
            const auto failed_screen = app.canvas().pixels();
            driver.tap(680, 600);
            assert(!app.pending_frame() && app.canvas().pixels() == failed_screen);
            assert(fs::remove(path.string() + ".tmp"));
            driver.tap(300, 300); driver.present(); assert(!app.wifi_enabled());
            driver.tap(300, 300); driver.present(); assert(app.wifi_enabled());
            driver.close(); driver.present();
            driver.tap(300, 180); driver.present();
            driver.tap(300, 890); assert(app.take_portal_action() == PortalAction::Upload);
            assert(app.prepare_portal()); driver.present();
            const auto admitted = read(path);
            write(path, "schema_version=1\n[network]\nwifi_enabled='invalid'\n");
            std::string import_error;
            auto in_flight = FileStore(card.string()).begin_import("Books/wifi-inflight.epub", 1, 0, import_error);
            assert(in_flight && app.wifi_enabled() && !app.prepare_portal());
            driver.tap(520, 44); driver.present(); assert(app.view() == View::WifiSettings);
            assert(app.take_portal_action() == PortalAction::None && app.portal_visible());
            driver.tap(60, 50); driver.present(); assert(app.view() == View::Portal);
            driver.tap(520, 44); driver.present();
            driver.tap(300, 930); driver.present();
            assert(app.take_portal_action() == PortalAction::Stop && app.view() == View::Portal);
            driver.refresh();
            assert(read(path).find("'invalid'") != std::string::npos);
            assert(in_flight->cancel(import_error) == StoreStatus::Ok);
            in_flight.reset();
            write(path, admitted);
            PortalStatus old_closed{PortalPhase::Closed, "", "", "", "旧会话错误", "", 0, "", app.portal_generation()};
            app.show_portal(old_closed); driver.present();
            assert(app.view() == View::WifiSettings);
            driver.close(); driver.present();
            driver.tap(300, 180); driver.present(); assert(app.view() == View::Import);
            app.show_portal(old_closed);
            assert(app.view() == View::Import && !app.pending_frame());
            driver.close(); driver.present();
            driver.tap(300, 310); driver.present(); assert(app.view() == View::SyncSettings);
            app.show_portal(old_closed);
            assert(app.view() == View::SyncSettings && !app.pending_frame());
            driver.close(); driver.present();
            driver.tap(300, 180); driver.present();
            driver.tap(300, 890);
            assert(app.take_portal_action() == PortalAction::Upload);
            app.show_portal(old_closed); assert(!app.pending_frame());
            assert(app.prepare_portal()); driver.present();
            assert(app.portal_generation() != old_closed.generation);
            app.show_portal(old_closed);
            old_closed.phase = PortalPhase::Waiting;
            app.show_portal(old_closed);
            assert(app.view() == View::Portal && !app.pending_frame());
            driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
            assert(app.view() == View::Import);
            driver.tap(300, 570); driver.present();
            driver.tap(300, 300); driver.present(); assert(!app.wifi_enabled());
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            opened(app, "Books/book.epub"); driver.present();
            driver.sync_view();
            driver.tap(504, 1164); driver.present();
            write(path, "schema_version=1\n[network]\nwifi_enabled=false\n");
            assert(!app.take_network_request()); driver.present();
            assert(app.view() == View::Sync && !app.wifi_enabled());
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            driver.tap(60, 50); driver.present(); driver.complete_content(); driver.sync_view();
            const auto request = driver.check_remote();
            write(path, "schema_version=1\n[network]\nwifi_enabled=false\n");
            app.stop_wifi(); assert(request.cancelled->load()); driver.present();
            const auto saved = app.saved_record();
            assert(app.view() == View::NetworkClosing && !app.prepare_usb_transfer() && !app.prepare_portal());
            const auto config_while_closing = read(path);
            driver.tap(60, 50); driver.tap(520, 44); driver.tap(300, 180);
            assert(!app.pending_frame() && read(path) == config_while_closing);
            driver.refresh();
            app.complete_network(request.id + 1000, 200, "{}", "");
            assert(app.view() == View::NetworkClosing && !app.pending_frame());
            app.complete_network(request.id, 200, "{}", ""); driver.present();
            assert(app.view() == View::Sync && app.saved_record() == saved);
            write(path, "schema_version=1\n[network]\nwifi_enabled='invalid'\n");
            assert(!app.wifi_enabled() && !app.prepare_portal());
            use_unified_footer_layout(card);
            ReaderApp summary(card.string()); Driver summary_driver{summary};
            assert(summary.initialize()); summary_driver.present();
            summary_driver.tap(600, 50); summary_driver.present();
            const auto invalid_canvas = summary.canvas();
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            summary_driver.close(); summary_driver.present();
            summary_driver.tap(600, 50); summary_driver.present();
            bool summary_changed = false;
            for (int y = 190; y < 236; ++y)
                for (int x = 36; x < 590; ++x)
                    summary_changed |= invalid_canvas.pixel(x, y) != summary.canvas().pixel(x, y);
            assert(summary_changed);
        }
        if (existed) write(path, original); else fs::remove(path);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "mapping-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view(); auto request = driver.check_remote();
        app.complete_network(request.id, 200, remote, "");
        assert(app.view() == View::Loading && *app.saved_record() == saved);
        driver.present(); driver.refresh(); driver.tap(504, 1164); driver.present();
        driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request() && *app.saved_record() == saved);
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && *app.saved_record() == saved);
        driver.close(); driver.present(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        assert(app.view() == View::Loading && !app.take_network_request());
        driver.tap(504, 1164); driver.present(); driver.complete_content();
        assert(!app.take_network_request() && *app.saved_record() == saved);
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        driver.complete_content();
        auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT" && *app.saved_record() == saved);
        app.complete_network(upload->id, 200, "{}", ""); driver.present();
        assert(*app.saved_record() == saved);
    }
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "SyncOrderAsync" : "SyncOrderSync");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        fs::copy_file(fixtures / "multi-part-link.epub", root / "Books/parts.epub");
        fs::copy_file(fixtures / "nonlinear-footer.epub", root / "Books/nonlinear.epub");
        write(root / "PicoPage/sync.toml", sync_config);
        write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sync-order", true, async); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto compare = [&](const std::string& pointer, const char* percentage) {
            const auto saved = *app.saved_record();
            driver.sync_view();
            assert(std::string(app.sync_state()) == "unchecked" && !app.take_network_request());
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, R"({"progress":")" + pointer + R"(","percentage":)" + percentage + "}", "");
            driver.present(); driver.complete_content();
            assert(app.view() == View::Sync && std::string(app.sync_state()) == "different");
            const std::pair result{app.sync_order(), app.canvas().pixels()};
            driver.close(); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == saved);
            return result;
        };
        const std::string second = "/body[1]/DocFragment[2]/body[1]/";
        opened(app, "Books/book.epub"); driver.present();
        app.set_battery(75, false, false);
        assert(app.saved_record()->anchor.resource.find("chapter1") != std::string::npos);
        const auto later = compare(second + "h1[1]/text()[1].0", "0.01");
        assert(later.first == 1);
        driver.tap(342, 500);
        assert(app.view() == View::Tools && app.canvas().pixel(518, 76) == 5);
        driver.present(); driver.close(); driver.present();
        assert(compare(second + "h1[1]/text()[1].0", "0.99") == later);
        while (app.saved_record()->anchor.resource.find("chapter2") == std::string::npos) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
        }
        assert(compare(second + "p[1]/text()[1].0", "0.99").first == 0);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        const auto earlier = compare(second + "h1[1]/text()[1].0", "0.99");
        assert(earlier.first == -1 && earlier.second != later.second);
        assert(compare(second + "h1[1]/text()[1].0", "0.01") == earlier);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages());
        const auto counted = compare(second + "h1[1]/text()[1].0", "0.99");
        assert(counted.first == -1 && compare(second + "h1[1]/text()[1].0", "0.01") == counted);

        opened(app, "Books/nonlinear.epub"); driver.present();
        assert(compare(second + "h1[1]/text()[1].0", "0.99").first == 0);

        const std::string first = "/body[1]/DocFragment[1]/body[1]/";
        opened(app, "Books/parts.epub"); driver.present();
        assert(compare(first + "p[4501]/text()[1].0", "0").first == 1);
        const auto config = FileStore(root.string()).load_settings("Books/parts.epub").settings;
        driver.tap(config.margin_x_px + config.indent_chars * config.font_size_px + config.font_size_px / 2, 80);
        driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor.node.find("/p[4501]/") != std::string::npos);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(compare(first + "p[2]/text()[1].0", "0.99").first == -1);
        assert(compare(first + "p[4501]/text()[1].0", "0.99").first == -1);
        assert(compare(second + "h1[1]/text()[1].0", "0").first == 1);
    }
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "SyncUnsupportedAsync" : "SyncUnsupportedSync");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "table-chapter.epub", root / "Books/table.epub");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/cover.epub");
        write(root / "PicoPage/sync.toml", sync_config);
        write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sync-unsupported", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/table.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        assert(saved.anchor.resource.find("chapter1") != std::string::npos);
        const auto upload = [&] {
            driver.sync_view();
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, "{}", ""); driver.present();
            assert(std::string(app.sync_state()) == "no-record");
            const auto empty = app.canvas().pixels();
            driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
            driver.complete_content();
            assert(app.view() == View::Sync);
            return app.canvas().pixels() != empty;
        };
        const auto remote = [&](const std::string& pointer) {
            driver.sync_view();
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, R"({"progress":")" + pointer + R"(","percentage":0.5})", "");
            driver.present(); driver.complete_content();
            assert(app.view() == View::Sync && std::string(app.sync_state()) == "unmapped");
            const auto pixels = app.canvas().pixels();
            driver.tap(504, 1164); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && !app.take_network_request());
            return pixels;
        };
        assert(upload() && !app.take_network_request() && *app.saved_record() == saved);
        driver.close(); driver.present(); driver.complete_content();
        {
            driver.sync_view();
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, R"({"progress":"/body[1]/DocFragment[2]/body[1]/h1[1]/text()[1].0","percentage":0.5})", "");
            driver.present(); driver.complete_content();
            assert(app.view() == View::Sync && std::string(app.sync_state()) == "different" && app.sync_order() == 1);
            const auto choice = app.canvas().pixels();
            driver.tap(342, 1090); driver.present(); driver.tap(500, 1120); driver.present();
            driver.complete_content();
            assert(app.view() == View::Sync && std::string(app.sync_state()) == "different");
            assert(!app.take_network_request() && *app.saved_record() == saved && app.canvas().pixels() != choice);
            driver.close(); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading);
        }
        const auto unsupported = remote("/body[1]/DocFragment[1]/body[1]/p[1]/text()[1].0");
        const auto missing = remote("/body[1]/DocFragment[2]/body[1]/p[77]/text()[1].0");
        assert(unsupported != missing && *app.saved_record() == saved);
        assert(remote("/body[1]/DocFragment[1]/body[1]/table[1]/tr[1]/td[1]/text()[1].0") == unsupported);
        while (app.saved_record()->anchor.resource.find("chapter2") == std::string::npos) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
        }
        upload();
        auto sent = app.take_network_request();
        assert(sent && sent->request.method == "PUT");
        app.complete_network(sent->id, 200, "{}", ""); driver.present();

        const std::string image_position = "/body[1]/DocFragment[1]/body[1]/img[1].0";
        opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        const auto cover = *app.saved_record();
        assert(cover.anchor.node == "/html[1]/body[1]/img[1]" && cover.anchor.offset == 0);
        upload();
        sent = app.take_network_request();
        assert(sent && sent->request.method == "PUT" && sent->request.body.find(image_position) != std::string::npos);
        app.complete_network(sent->id, 200, "{}", ""); driver.present();
        driver.close(); driver.present(); driver.complete_content();
        driver.sync_view();
        const auto again = driver.check_remote();
        app.complete_network(again.id, 200, R"({"progress":")" + image_position + R"(","percentage":0})", "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && std::string(app.sync_state()) == "same" && *app.saved_record() == cover);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto before = *app.saved_record();
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view(); const auto cancelled = driver.check_remote();
        driver.refresh(); assert(!cancelled.cancelled->load());
        assert(!app.prepare_usb_transfer());
        assert(cancelled.request.url.find("https://example.invalid/") == 0);
        driver.close(); driver.present();
        assert(app.view() == View::NetworkClosing && cancelled.cancelled->load());
        driver.refresh();
        driver.tap(60, 50); assert(!app.pending_frame());
        app.complete_network(cancelled.id, 200, remote, ""); driver.present();
        assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == before);

        driver.sync_view(); const auto stopped = driver.check_remote();
        driver.tap(504, 1164);
        assert(app.view() == View::NetworkClosing && stopped.cancelled->load() && app.pending_frame());
        driver.present(); assert(app.status().empty() && !app.take_network_request());
        app.complete_network(stopped.id, 200, remote, ""); driver.present();
        assert(app.view() == View::Sync);
        const auto candidate = driver.check_remote();
        app.complete_network(candidate.id, 200, remote, ""); driver.present();
        auto switched_account = sync_config;
        switched_account.replace(switched_account.find("test-user"), 9, "other-user");
        write(card / "PicoPage/sync.toml", switched_account);
        driver.tap(500, 800);
        assert(app.view() == View::Sync && app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        driver.present(); assert(*app.saved_record() == before && !app.take_network_request());
        driver.close(); driver.present();
        write(card / "PicoPage/sync.toml", sync_config);

        driver.sync_view(); const auto stale = driver.check_remote();
        assert(!app.open_book("Books/cover.epub"));
        driver.close(); driver.present();
        app.complete_network(stale.id, 200, remote, ""); driver.present();
        opened(app, "Books/cover.epub"); driver.present(); const auto cover = *app.saved_record();
        driver.sync_view(); const auto current = driver.check_remote();
        assert(current.id != stale.id);
        app.complete_network(stale.id, 200, remote, "");
        assert(!app.pending_frame() && !app.take_network_request() && *app.saved_record() == cover);
        app.complete_network(current.id, 200, "{}", ""); driver.present();
        assert(*app.saved_record() == cover && !app.take_network_request());
        const auto replay = driver.check_remote();
        assert(app.view() == View::Sync && replay.request.method == "GET");
        app.complete_network(replay.id, 200, "{}", ""); driver.present();
        driver.tap(342, 1164); assert(app.view() == View::Sync && !app.pending_frame());
        driver.tap(180, 1164); assert(app.view() == View::Confirmation); driver.present();
        driver.refresh(); assert(!app.take_network_request());
        driver.close(); driver.present();
        assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == cover);
        opened(app, "Books/book.epub"); driver.present();
        const auto sync_saved = *app.saved_record();
        driver.sync_view(); const auto no_record = driver.check_remote();
        app.complete_network(no_record.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        auto upload = app.take_network_request(); assert(upload && upload->request.method == "PUT");
        const bool settings_existed = fs::exists(settings);
        const auto original_settings = read(settings);
        write(settings, "schema_version=1\n[network]\nwifi_enabled=false\n");
        app.stop_wifi(); driver.present();
        assert(upload->cancelled->load());
        driver.tap(60, 50); assert(!app.pending_frame() && app.view() == View::NetworkClosing);
        if (settings_existed) write(settings, original_settings); else fs::remove(settings);
        app.complete_network(upload->id, 200, "{}", ""); driver.present();
        assert(app.view() == View::Sync && *app.saved_record() == sync_saved);
        driver.close(); driver.present();
        driver.sync_view(); const auto recheck = driver.check_remote();
        app.complete_network(recheck.id, 401, "{}", ""); driver.present(); driver.refresh();
        assert(!app.take_network_request() && *app.saved_record() == sync_saved);
        driver.tap(504, 1164); driver.present(); assert(app.view() == View::SyncSettings);
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Sync);
        const auto retry = driver.check_remote();
        app.complete_network(retry.id, 200, "{}", ""); driver.present();
        driver.tap(180, 1164); driver.present(); driver.tap(500, 1120); driver.present();
        upload = app.take_network_request(); assert(upload && upload->request.method == "PUT");
        app.complete_network(upload->id, 200, "{}", ""); driver.present(); driver.refresh();
        assert(*app.saved_record() == sync_saved);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const std::string external = "schema_version=1\n[reader]\nfont_size_px=48\nline_height=1.6\nmargin_x_px=44\n[display]\nrefresh_preset='clear'\n";
        write(settings, external);
        driver.typography(); driver.tap(628, 768); driver.present();
        driver.close(); driver.present();
        assert(read(settings) == external && *app.saved_record() == saved);
        driver.typography(); driver.tap(628, 768); driver.present(); driver.tap(500, 1130); driver.present();
        auto actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        assert(actual.font_size_px == 50 && actual.line_height == 1.6 && actual.margin_x_px == 44 && actual.refresh_preset == "clear");
        assert(*app.saved_record() == saved);

        const auto body_before_refresh = app.canvas().pixels();
        write(settings, "schema_version=1\n[reader]\nfont_size_px=54\nline_height=1.55\nmargin_x_px=32\n[display]\nrefresh_preset='balanced'\n");
        driver.tap(342, 500); driver.present(); driver.tap(480, 1140); driver.present();
        assert(app.view() == View::Refresh);
        const auto refresh_file = read(settings);
        driver.tap(342, 930); driver.present();
        assert(app.view() == View::RefreshConfirm && read(settings) == refresh_file);
        driver.refresh();
        driver.tap(150, 1120); driver.present();
        assert(app.view() == View::Refresh && read(settings) == refresh_file);
        driver.tap(342, 930); driver.present();
        driver.tap(500, 1120); driver.present();
        actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        if (actual.refresh_preset != "fast") std::cerr << "Refresh edit failed: " << app.status() << '\n';
        assert(actual.font_size_px == 54 && actual.line_height == 1.55 && actual.margin_x_px == 32 && actual.refresh_preset == "fast");
        driver.close(); driver.present();
        assert(*app.saved_record() == saved && app.canvas().pixels() == body_before_refresh);

        driver.typography(); driver.tap(468, 492); driver.present();
        driver.tap(628, 768); driver.present(); driver.tap(500, 1130); driver.present();
        actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        const auto global = FileStore(card.string()).load_settings().settings;
        assert(actual.font_size_px == global.font_size_px + 2 && actual.line_height == global.line_height && actual.margin_x_px == global.margin_x_px);
        assert(*app.saved_record() == saved);

        const auto applied_pixels = app.canvas().pixels();
        const auto book_overrides = read(settings);
        driver.typography(); driver.tap(628, 768); driver.present(); driver.tap(180, 1164);
        assert(app.view() == View::Tools && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.status() == "阅读默认已保存，本书排版未变");
        driver.present();
        assert(FileStore(card.string()).load_settings().settings.font_size_px == actual.font_size_px + 2);
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == actual.font_size_px);
        assert(read(settings) == book_overrides && *app.saved_record() == saved);
        driver.close(); driver.present();
        assert(std::equal(applied_pixels.begin(), applied_pixels.begin() + 342 * 1128,
                          app.canvas().pixels().begin()) && *app.saved_record() == saved);

        const std::string invalid = "schema_version=1\n[reader]\nfont_size_px='invalid'\n";
        write(settings, invalid);
        driver.tap(342, 500); driver.present(); driver.tap(205, 1140);
        assert(app.view() == View::Error); driver.present();
        assert(read(settings) == invalid && *app.saved_record() == saved);
        driver.close(); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(480, 1140);
        assert(app.view() == View::Error); driver.present();
        assert(read(settings) == invalid && *app.saved_record() == saved);
    }
    {
        write(settings, "schema_version=1\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const auto before = app.canvas().pixels();
        const auto inherited = FileStore(card.string()).load_settings().settings.font_size_px;
        const auto overrides = read(settings);
        driver.typography(); driver.tap(564, 768); driver.present(); driver.tap(180, 1164);
        assert(app.view() == View::Reading && app.pending_frame()->purpose == FramePurpose::Body);
        assert(app.status() == "阅读默认已保存，当前书已应用");
        assert(*app.saved_record() == saved);
        driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == inherited - 2);
        assert(read(settings) == overrides && *app.saved_record() == saved);
        assert(!std::equal(before.begin(), before.begin() + 342 * 1128, app.canvas().pixels().begin()));
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        fs::create_directory(progress.string() + ".tmp");
        driver.key(Input::K3); driver.present();
        if (app.pending_frame()) driver.present();
        assert(!app.prepare_usb_transfer() && *app.saved_record() == saved);
        assert(!app.prepare_sleep() && *app.saved_record() == saved);
        fs::remove(progress.string() + ".tmp");
        app.save_progress();
        assert(app.saved_record()->local_revision > saved.local_revision);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize());
        assert(!app.prepare_usb_transfer());
        driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        assert(app.prepare_usb_transfer());
        assert(!app.prepare_usb_transfer());
        const auto detached = card.string() + "-detached";
        fs::rename(card, detached);
        app.show_usb_transfer(true, "");
        assert(app.pending_frame()->refresh == RefreshIntent::Content && !app.pending_frame()->region);
        app.complete_frame(false);
        assert(app.view() == View::UsbTransfer && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(!app.open_book("Books/book.epub"));
        assert(!app.prepare_sleep());
        app.complete_network(123, 200, "{}", "");
        driver.refresh();
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        driver.tap(342, 1100); driver.present();
        driver.refresh();
        driver.close(); driver.present();
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        driver.tap(342, 1100); driver.present();
        driver.tap(500, 1100);
        assert(app.take_usb_transfer_action() == UsbTransferAction::Exit);
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        assert(*app.saved_record() == saved);
        fs::rename(detached, card);
    }
    {
        const auto root = card / "TocTitles";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "toc-titles.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(68, 1150); driver.present();
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(28));
        const auto metrics = font.metrics();
        const int line_height = std::max(36, metrics.ascender + metrics.descender);
        const int title_height = metrics.ascender + metrics.descender + line_height;
        const int row_height = std::max(97, title_height + 28);
        graphics::Canvas expected;
        const auto check_title = [&](int top, int height, const std::u32string& first, const std::u32string& second) {
            expected.clear();
            const int baseline = top + (height - title_height) / 2 + metrics.ascender;
            for (const auto& line : {std::pair{first, baseline}, std::pair{second, baseline + line_height}}) {
                int x = 36;
                for (const auto scalar : line.first) {
                    assert(font.draw(expected, scalar, x, line.second));
                    x += font.advance(scalar);
                }
            }
            for (int y = top; y < top + height - 2; ++y)
                for (int x = 36; x < 492; ++x)
                    if (app.canvas().pixel(x, y) != expected.pixel(x, y)) {
                        std::cerr << "TOC title mismatch at " << x << ',' << y << " top=" << top
                                  << " row=" << height << " metrics=" << metrics.ascender << ',' << metrics.descender
                                  << " advances=" << font.advance(U'甲') << ',' << font.advance(U'）') << '\n';
                        assert(false);
                    }
            for (int y = top + height - 12; y < top + height - 2; ++y)
                for (int x = 36; x < 492; ++x) assert(app.canvas().pixel(x, y) == 15);
        };
        const int first_screen_rows = 5, spare = 582 - (2 * row_height + 3 * 97);
        assert(spare > 0 && spare < 97);
        const auto stretched = [&](int row, int height) {
            return height + spare / first_screen_rows + (row < spare % first_screen_rows ? 1 : 0);
        };
        const int first_row = stretched(0, 97), second_row = stretched(1, row_height);
        check_title(538 + first_row, second_row, std::u32string(15, U'甲'), U"甲）？");
        check_title(538 + first_row + second_row, stretched(2, row_height),
                    std::u32string(16, U'乙'), std::u32string(15, U'乙') + U"…");
        assert(app.canvas().pixel(680, 1118) == 15 && app.canvas().pixel(680, 1119) == 1 &&
               app.canvas().pixel(680, 1121) == 15);
        driver.refresh();
        assert(*app.saved_record() == saved);
        driver.key(Input::K3); driver.present();
        driver.key(Input::K1); driver.present();
        assert(app.view() == View::Contents && *app.saved_record() == saved);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/nested.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(68, 1150); driver.present();
        const auto collapsed = app.canvas().pixels();
        driver.tap(615, 568); driver.present();
        assert(app.view() == View::Contents && app.canvas().pixels() != collapsed && *app.saved_record() == saved);
        driver.refresh();
        driver.tap(615, 568); driver.present();
        assert(app.canvas().pixels() == collapsed && *app.saved_record() == saved);
        driver.tap(615, 568); driver.present();
        driver.tap(200, 660); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor != saved.anchor);
    }
    for (const std::string mode : {"balanced", "fast", "clear"}) {
        write(card / "PicoPage/settings.toml", "schema_version=1\n");
        write(settings, "schema_version=1\n[display]\nrefresh_preset=\"" + mode +
            "\"\nbalanced_full_refresh_pages=0\nfast_full_refresh_pages=0\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        unsigned body_frames = 0;
        driver.frame_observer = [&](const Frame& frame) {
            if (frame.purpose != FramePurpose::Body) return;
            ++body_frames;
            assert(frame.refresh == (mode == "clear" ? RefreshIntent::FullClean : RefreshIntent::Content));
        };
        for (unsigned turn = 0; turn < 64; ++turn) {
            driver.key(turn % 2 ? Input::K1 : Input::K3); driver.present();
        }
        assert(body_frames == 64);
        driver.frame_observer = {};
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        if (mode != "clear") {
            driver.tap(340, 500); driver.present(); driver.tap(480, 1140); driver.present();
            driver.tap(340, 1170); driver.present();
            assert(app.view() == View::RefreshInterval);
            const auto disabled_pixels = app.canvas().pixels();
            const auto book_settings_before = read(settings);
            driver.tap(90, 480); driver.present();
            const auto maximum_pixels = app.canvas().pixels();
            assert(maximum_pixels != disabled_pixels);
            driver.tap(600, 480); driver.present();
            assert(app.canvas().pixels() == disabled_pixels);
            driver.tap(90, 480); driver.present();
            assert(app.canvas().pixels() == maximum_pixels);
            driver.tap(150, 1120); driver.present();
            assert(read(settings) == book_settings_before);
            driver.tap(340, 1170); driver.present();
            assert(app.canvas().pixels() == disabled_pixels);
            driver.tap(90, 480); driver.present();
            driver.tap(500, 1120); driver.present();
            const auto saved = FileStore(card.string()).load_settings("Books/book.epub").settings;
            assert(saved.balanced_full_refresh_pages == (mode == "balanced" ? 30 : 0));
            assert(saved.fast_full_refresh_pages == (mode == "fast" ? 30 : 0));
        }
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n# preserved\n");
        write(settings, "schema_version=1\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(340, 500); driver.present(); driver.tap(480, 1140); driver.present();
        driver.tap(340, 1170); driver.present();
        assert(app.view() == View::RefreshInterval); driver.refresh();
        for (int value = 26; value <= 30; ++value) { driver.tap(600, 480); driver.present(); }
        const auto interval_pixels = app.canvas().pixels();
        driver.tap(600, 480); driver.present();
        assert(app.canvas().pixels() != interval_pixels);
        driver.refresh();
        driver.tap(90, 480); driver.present();
        assert(app.canvas().pixels() == interval_pixels);
        for (int value = 29; value >= 26; --value) { driver.tap(90, 480); driver.present(); }
        driver.tap(500, 1120); driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.balanced_full_refresh_pages == 26);
        assert(*app.saved_record() == saved);
        driver.close(); driver.present();
        driver.tap(340, 500); driver.present(); driver.tap(50, 50); driver.present();
        driver.hold(300, 480); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.refresh(); driver.close(); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
        driver.tap(610, 384); driver.present();
        driver.hold(100, 560); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.refresh(); driver.close(); driver.present();
        driver.tap(600, 50); driver.present();
        driver.tap(340, 640); driver.present();
        assert(app.view() == View::PowerSettings); driver.refresh();
        const auto global_before = read(card / "PicoPage/settings.toml");
        driver.tap(480, 240); driver.present(); driver.tap(600, 750); driver.present();
        driver.refresh(); driver.tap(150, 1120); driver.present();
        assert(read(card / "PicoPage/settings.toml") == global_before && app.auto_sleep_minutes() == 10);
        driver.tap(340, 640); driver.present(); driver.tap(480, 240); driver.present();
        driver.tap(600, 750); driver.present(); driver.tap(500, 1120); driver.present();
        assert(app.auto_sleep_minutes() == 15 && FileStore(card.string()).load_settings().settings.sleep_screen == "reading");
        assert(sleep_frame(app));
        assert(app.view() == View::Sleeping && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == saved);
        driver.key(Input::K3); assert(!app.pending_frame());
        app.wake(); driver.present(); assert(app.view() == View::Settings && *app.saved_record() == saved);
        driver.tap(340, 760); driver.present(); driver.complete_content();
        assert(app.view() == View::StorageSettings); driver.refresh();
        write(card / "PicoPage/cache/layout", "cache");
        const auto book_before = read(card / "Books/book.epub");
        const auto progress_before = read(progress);
        driver.tap(340, 1120);
        assert(app.view() == View::Loading && app.pending_frame());
        app.poll_background();
        assert(fs::exists(card / "PicoPage/cache/layout"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::StorageSettings);
        assert(!fs::exists(card / "PicoPage/cache/layout") && read(progress) == progress_before);
        assert(read(card / "Books/book.epub") == book_before && *app.saved_record() == saved);
        driver.close(); driver.present(); driver.tap(340, 640); driver.present();
        driver.tap(180, 240); driver.present();
        write(card / "PicoPage/settings.toml", global_before + "# external edit\n");
        driver.tap(500, 1120); driver.present();
        assert(app.view() == View::Error && app.auto_sleep_minutes() == 15);
        assert(read(card / "PicoPage/settings.toml") == global_before + "# external edit\n");
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='reading'\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.key(Input::K3); assert(app.pending_frame());
        app.complete_frame(false); driver.present();
        assert(app.view() == View::Error && *app.saved_record() == saved);
        assert(sleep_frame(app)); driver.present();
        app.wake(); assert(app.pending_frame()->anchor == saved.anchor); driver.present();
        assert(*app.saved_record() == saved);
    }
    {
        fs::create_directories(card / "Manage");
        fs::copy_file(fixtures / "valid.epub", card / "Manage/only.epub");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['Manage']\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Manage/only.epub"); driver.present();
        driver.key(Input::K3); driver.present();
        const auto saved = *app.saved_record();
        const auto sidecar = card / "Manage/only.epub.picopage/progress.json";
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
        driver.hold(300, 220); driver.present();
        assert(app.view() == View::BookDetails);
        driver.tap(342, 918); driver.present();
        assert(app.view() == View::BookManagement); driver.refresh();
        driver.tap(100, 1120); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.tap(342, 918); driver.present(); driver.tap(500, 1120); driver.present();
        assert(app.view() == View::BookDetails && !app.saved_record());
        FileStore store(card.string());
        assert(store.load_progress("Manage/only.epub", saved.book_id, saved.content_revision).status == StoreStatus::Cleared);
        const auto cleared = read(sidecar);
        fs::remove(sidecar);
        driver.tap(342, 670); driver.present();
        assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor != saved.anchor);
        assert(read(sidecar.string() + ".bak") == cleared);
        const auto reset_record = read(sidecar);
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present(); driver.hold(300, 220); driver.present();
        driver.tap(342, 1010); driver.present(); driver.refresh();
        driver.tap(500, 1120); driver.present();
        assert(app.view() == View::Library && !app.saved_record());
        assert(!fs::exists(card / "Manage/only.epub") && read(sidecar) == reset_record);
    }
    {
        fs::create_directories(card / "Count");
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/long.epub");
        std::uint32_t total = 0;
        std::vector<std::uint8_t> prepared_pixels;
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && !app.book_pages());
            const auto record = *app.saved_record();
            const auto pixels = app.canvas().pixels();
            app.background_step([] { return true; });
            assert(app.background_due() && !app.book_pages() && !app.pending_frame());
            assert(*app.saved_record() == record && app.canvas().pixels() == pixels);
            app.background_step();
            unsigned checks = 0;
            app.background_step([&] { return ++checks >= 3; });
            assert(checks >= 3 && app.background_due() && !app.pending_frame());
            assert(*app.saved_record() == record && app.canvas().pixels() == pixels);
            unsigned slices = 0;
            while (app.background_due()) { app.background_step(); ++slices; assert(!app.pending_frame()); }
            assert(slices > 1 && *app.saved_record() == record && app.canvas().pixels() == pixels);
            assert(app.book_pages() && app.book_pages()->page == 1 && app.book_pages()->total > 40);
            total = app.book_pages()->total;
            driver.key(Input::K3); driver.present();
            assert(app.book_pages()->page == 2 && app.book_pages()->total == total);
            assert(app.canvas().pixels() != pixels);
            prepared_pixels = app.canvas().pixels();
            driver.key(Input::K1); driver.present();
            assert(app.book_pages()->page == 1);
        }
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && app.book_pages() && app.book_pages()->total == total);
            assert(std::string(app.background_state()) == "prefetch");
            driver.key(Input::K3); driver.present();
            assert(app.canvas().pixels() == prepared_pixels);
            driver.key(Input::K1); driver.present();
            driver.tap(342, 500); driver.present(); driver.tap(205, 1150); driver.present();
            assert(app.view() == View::Typography);
            driver.tap(628, 768); driver.present(); driver.tap(500, 1136); driver.present();
            assert(app.view() == View::Reading && app.background_due() && !app.book_pages());
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->total > total);
            total = app.book_pages()->total;
        }
        {
            const auto entry = *fs::directory_iterator(card / "PicoPage/cache/pages");
            const auto bytes = read(entry.path());
            write(entry.path(), bytes.substr(0, bytes.size() - 2));
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && !app.book_pages());
            for (unsigned slice = 1; app.background_due(); ++slice) {
                app.background_step();
                if (slice % 3 == 0) driver.refresh();
            }
            assert(app.book_pages() && app.book_pages()->total == total);
        }
        {
            fs::copy_file(fixtures / "oversized-chapter.epub", card / "Count/oversized.epub");
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/oversized.epub"); driver.present();
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->page == 1 && app.book_pages()->total >= 1);
            driver.key(Input::K3);
            assert(app.view() == View::Error || app.book_pages()->page <= app.book_pages()->total);
        }
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 180); driver.present(); assert(app.view() == View::Import);
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 310); driver.present(); assert(app.view() == View::SyncSettings); driver.refresh();
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 760); driver.present(); driver.complete_content(); assert(app.view() == View::StorageSettings); driver.refresh();
        driver.tap(60, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 580); driver.present(); assert(app.view() == View::InputSettings);
        assert(FileStore(card.string()).load_settings().settings.library_view == "list");
        driver.tap(300, 150);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->changed_pixels_only);
        driver.present();
        assert(app.view() == View::InputSettings && app.status().empty());
        assert(FileStore(card.string()).load_settings().settings.library_view == "grid");
        assert(read(card / "PicoPage/settings.toml").find("roots=['Manage']") != std::string::npos);
        const auto valid = read(card / "PicoPage/settings.toml");
        write(card / "PicoPage/settings.toml", "schema_version=9\n");
        driver.tap(300, 150); driver.present();
        assert(app.view() == View::Error && read(card / "PicoPage/settings.toml") == "schema_version=9\n");
        write(card / "PicoPage/settings.toml", valid);
    }
    {
        fs::create_directories(card / "Memory");
        fs::copy_file(fixtures / "valid.epub", card / "Memory/book.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Memory/book.epub"); driver.present();
        const auto start = *app.saved_record();
        const auto pixels = app.canvas().pixels();
        static unsigned checks;
        set_chapter_memory_probe([](std::size_t) { return false; });
        for (unsigned turn = 0; turn < 20 && app.view() == View::Reading; ++turn) { driver.key(Input::K3); driver.present(); }
        assert(app.view() == View::Error && app.status().find("内存不足") != std::string::npos);
        const auto kept = *app.saved_record();
        assert(kept.anchor.resource == start.anchor.resource);
        set_chapter_memory_probe(nullptr);
        driver.close(); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == kept);
        checks = 0;
        set_chapter_memory_probe([](std::size_t) { return ++checks != 1; });
        driver.key(Input::K3); driver.present();
        set_chapter_memory_probe(nullptr);
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != start.anchor.resource);
        assert(app.canvas().pixels() != pixels);
        driver.key(Input::K1); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource == start.anchor.resource);
    }
    {
        fs::create_directories(card / "Parts");
        fs::copy_file(fixtures / "multi-part.epub", card / "Parts/long.epub");
        std::uint32_t late_page = 0;
        Anchor late;
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Parts/long.epub"); driver.present();
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->page == 1);
            const auto total = app.book_pages()->total;
            std::vector<Anchor> forward{app.saved_record()->anchor};
            for (std::uint32_t page = 2; page <= total; ++page) {
                driver.key(Input::K3); driver.present();
                assert(app.view() == View::Reading && app.book_pages()->page == page);
                forward.push_back(app.saved_record()->anchor);
            }
            assert(total > 200 && forward.back().resource != forward.front().resource);
            for (auto page = forward.size() - 1; page-- > 0;) {
                driver.key(Input::K1); driver.present();
                assert(app.view() == View::Reading && app.saved_record()->anchor == forward[page]);
                assert(app.book_pages()->page == page + 1);
            }
            driver.tap(342, 500); driver.present(); driver.tap(68, 1150); driver.present();
            assert(app.view() == View::Contents);
            driver.tap(300, 660); driver.present();
            assert(app.view() == View::Reading);
            late = app.saved_record()->anchor;
            late_page = app.book_pages()->page;
            assert(late.node.find("/p[4501]/") != std::string::npos && late_page > total / 2);
            const auto jumped_pixels = app.canvas().pixels();
            driver.key(Input::K3); driver.present();
            driver.key(Input::K1); driver.present();
            assert(app.saved_record()->anchor == late && app.canvas().pixels() == jumped_pixels);
            driver.refresh();
            assert(app.saved_record()->anchor == late);
        }
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Parts/long.epub"); driver.present();
            assert(app.saved_record()->anchor == late && app.book_pages() && app.book_pages()->page == late_page);
            driver.key(Input::K1); driver.present();
            assert(app.view() == View::Reading && app.book_pages()->page + 1 >= late_page);
            const auto restored = app.saved_record()->anchor;
            use_unified_footer_layout(card);
            ReaderApp async(card.string(), "async-restore", true, true); Driver async_driver{async};
            assert(async.initialize()); async_driver.present(); opened(async, "Parts/long.epub"); async_driver.present();
            assert(async.saved_record()->anchor == restored);
            assert(std::equal(app.canvas().pixels().begin(), app.canvas().pixels().begin() + 342 * 1128,
                              async.canvas().pixels().begin()));
        }
    }
    {
        const auto root = card / "SparseOriginalCache";
        fs::create_directories(root);
        const FileStore store(root.string());
        EpubDocument doc;
        std::string error;
        assert(doc.open((fixtures / "multi-part.epub").string(), error));
        Chapter first, late, restored;
        ContentCacheEntry first_cache, late_cache, restored_cache;
        assert(load_content(store, doc, 0, first, error, ChapterLoad::Original, 0, {}, &first_cache));
        assert(save_content_cache(store, first_cache));
        assert(load_content(store, doc, 0, late, error, ChapterLoad::Original, 2, {}, &late_cache));
        assert(save_content_cache(store, late_cache));
        const auto cache_dir = (root / "PicoPage/cache" / late_cache.name).parent_path();
        assert(!fs::exists(cache_dir / "1"));
        Anchor anchor;
        assert(late.anchor_at(0, anchor));
        const auto parsed_bytes = doc.read_stats().xml_feed_bytes;
        std::uint32_t offset = 1;
        bool read_source = false;
        const auto before_source_read = [&] {
            assert(doc.read_stats().xml_feed_bytes == parsed_bytes);
            read_source = true;
        };
        assert(load_anchored_content(store, doc, 0, restored, error, ChapterLoad::Original,
                                     anchor, offset, {}, &restored_cache, false, before_source_read));
        assert(restored_cache.from_disk && restored.part == 2 && offset == 0 && restored.text == late.text);
        assert(!read_source && doc.read_stats().xml_feed_bytes == parsed_bytes);
        bool cancel_scan = false;
        const auto cache_directory = fs::path(late_cache.name).parent_path().string();
        assert(store.visit_cache_entries(cache_directory, 64,
            [&](std::string_view) { cancel_scan = true; return true; },
            [&] { return cancel_scan; }) == StoreStatus::Cancelled);
        assert(store.save_cache(late_cache.name, "invalid") == StoreStatus::Ok);
        assert(load_anchored_content(store, doc, 0, restored, error, ChapterLoad::Original,
                                     anchor, offset, {}, &restored_cache, false, before_source_read));
        assert(!restored_cache.from_disk && restored.part == 2 && offset == 0 && restored.text == late.text);
        assert(read_source && doc.read_stats().xml_feed_bytes > parsed_bytes);
    }
    {
        FileStore store(card.string());
        EpubDocument doc;
        std::string error;
        assert(doc.open((fixtures / "multi-part.epub").string(), error));
        Chapter original, cached;
        assert(load_content(store, doc, 0, original, error, ChapterLoad::Reading, 2));
        const auto cache = card / "PicoPage/cache/content/content-reading-v6" / doc.metadata().book_id / "0/2";
        assert(fs::exists(cache));
        const auto data = read(cache);
        const auto old_cache = card / "PicoPage/cache/content/content-reading-v5" / doc.metadata().book_id / "0/2";
        auto old_data = data.substr(0, data.size() - 32);
        old_data.replace(old_data.find("content-reading-v6"), std::strlen("content-reading-v6"), "content-reading-v5");
        old_data += md5_hex(old_data);
        write(old_cache, old_data); fs::remove(cache);
        assert(!load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached));
        assert(cached.text.empty() && read(old_cache) == old_data);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && read(cache) == data);
        const std::string old_pages_header = "PPPAGES3\nepub-native-v1:pagination-v5\n";
        const std::string pages_header = "PPPAGES3\nepub-native-v1:pagination-v6\n";
        PageIndices page_indices(doc.spine().size());
        std::vector<bool> pages_counted(doc.spine().size(), true);
        for (auto& pages : page_indices) pages = {{0}};
        assert(write_page_cache(store, "pages/version-check", old_pages_header, page_indices, pages_counted));
        assert(!read_page_cache(store, "pages/version-check", pages_header, doc.spine()));
        assert(write_page_cache(store, "pages/version-check", pages_header, page_indices, pages_counted));
        assert(read_page_cache(store, "pages/version-check", pages_header, doc.spine()));
        for (std::uint32_t part = 0; part < 2; ++part) {
            assert(fs::exists(cache.parent_path() / std::to_string(part)));
            Chapter parsed, prior;
            assert(doc.load_chapter(0, parsed, error, ChapterLoad::Reading, part));
            assert(load_content(store, doc, 0, prior, error, ChapterLoad::Reading, part));
            assert(parsed.text == prior.text && parsed.part == prior.part && parsed.last_part == prior.last_part);
            for (std::uint32_t offset = 0; offset < parsed.text.size(); ++offset) {
                Anchor a, b;
                assert(parsed.anchor_at(offset, a) == prior.anchor_at(offset, b));
                assert(a == b);
            }
        }
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && cached.runs.size() == original.runs.size());
        for (std::uint32_t n = 0; n < cached.text.size(); ++n) {
            Anchor a, b;
            assert(cached.anchor_at(n, a) == original.anchor_at(n, b) && a == b);
        }
        static std::size_t cache_budget;
        cache_budget = std::max<std::size_t>(data.size() + 128, 512U * 1024);
        assert(cache_budget < 2U * 1024 * 1024);
        set_chapter_memory_probe([](std::size_t bytes) { return bytes <= cache_budget; });
        unsigned stops = 0;
        assert(load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached));
        set_chapter_memory_probe(nullptr);
        assert(cached.text == original.text);
        static unsigned allocations;
        allocations = 0;
        set_chapter_memory_probe([](std::size_t) { return ++allocations != 1; });
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        set_chapter_memory_probe(nullptr);
        assert(cached.text == original.text);
        fs::remove_all(cache.parent_path());
        ContentCacheEntry deferred;
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(cached.text == original.text && !deferred.bytes.empty() && !deferred.from_disk && !fs::exists(cache));
        assert(!save_content_cache(store, deferred, [] { return true; }) && !fs::exists(cache));
        write(card / "CacheBlocked", "not a directory");
        assert(!save_content_cache(FileStore((card / "CacheBlocked").string()), deferred));
        assert(cached.text == original.text && save_content_cache(store, deferred));
        assert(read(cache) == data);
        stops = 0;
        assert(find_content(store, doc, 0, cached, error, ChapterLoad::Reading,
            [](const Chapter& c) { return c.part == 2; }, [&] { ++stops; return false; }, &deferred));
        assert(deferred.from_disk && deferred.bytes == data && cached.text == original.text);
        fs::remove_all(cache.parent_path());
        assert(find_content(store, doc, 0, cached, error, ChapterLoad::Reading,
            [](const Chapter& c) { return c.part == 2; }, {}, &deferred));
        assert(!deferred.bytes.empty() && !fs::exists(cache));
        assert(fs::exists(cache.parent_path() / "0") && fs::exists(cache.parent_path() / "1"));
        assert(save_content_cache(store, deferred));
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(deferred.from_disk && deferred.bytes == data && cached.text == original.text);
        write(cache, data.substr(0, data.size() / 2));
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && read(cache) == data);
        assert(!load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, [] { return true; }));
        assert(error == kChapterCancelled && cached.text.empty());
        ContentJob::Request hot;
        hot.kind = ContentJob::Kind::Chapter; hot.target = ContentJob::Target::End;
        hot.path = (fixtures / "multi-part.epub").string(); hot.root = card.string(); hot.identity = doc.metadata();
        hot.chapter = 0; hot.part = 2; hot.chapter_resource = doc.spine()[0].resource;
        ContentJob last(hot); assert(last.start()); last.wait();
        assert(last.result.error.empty() && !last.result.history.empty());
        hot.known_start = last.result.offset; hot.known_end = last.result.chapter.text.size();
        hot.font = (card / "missing-font.ttf").string();
        const auto opens = epub_open_count();
        ContentJob known(hot); assert(known.start()); known.wait();
        assert(known.result.error.empty() && known.result.offset == last.result.offset && known.result.history.empty());
        assert(known.result.content_cache.from_disk && known.result.content_cache.bytes == data);
        assert(epub_open_count() == opens && known.result.chapter.text == original.text);
        hot.content_cache = std::make_shared<ContentCacheEntry>(std::move(known.result.content_cache));
        fs::remove(cache);
        ContentJob disk_retained(hot); assert(disk_retained.start()); disk_retained.wait();
        assert(disk_retained.result.error.empty() && disk_retained.result.retained_cache_hit);
        assert(disk_retained.result.chapter.text == original.text && epub_open_count() == opens);
        hot.content_cache.reset();
        assert(save_content_cache(store, *disk_retained.request.content_cache));
        hot.known_end = *hot.known_end + 1;
        ContentJob stale(hot); assert(stale.start()); stale.wait();
        assert(!stale.result.error.empty());
        hot.target = ContentJob::Target::Start;
        hot.chapter_resource = "wrong-resource";
        ContentJob mismatch(hot); assert(mismatch.start()); mismatch.wait();
        assert(mismatch.result.error.empty() && mismatch.result.chapter.text == original.text && epub_open_count() == opens + 1);
        hot.chapter_resource = doc.spine()[0].resource;
        fs::remove(cache);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        hot.content_cache = std::make_shared<ContentCacheEntry>(std::move(deferred));
        const auto retained_opens = epub_open_count();
        ContentJob retained(hot); assert(retained.start()); retained.wait();
        assert(retained.result.error.empty() && retained.result.retained_cache_hit && retained.result.chapter.text == original.text);
        assert(epub_open_count() == retained_opens && !fs::exists(cache));
        auto damaged = std::make_shared<ContentCacheEntry>(*hot.content_cache);
        damaged->bytes.back() ^= 1; hot.content_cache = damaged;
        ContentJob repaired(hot); assert(repaired.start()); repaired.wait();
        assert(repaired.result.error.empty() && !repaired.result.retained_cache_hit && repaired.result.chapter.text == original.text);
        assert(epub_open_count() == retained_opens + 1);
        assert(save_content_cache(store, repaired.result.content_cache));
        stops = 0;
        assert(!load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached,
                                   [&] { return ++stops == 10; }, nullptr, &deferred));
        assert(cached.text.empty() && deferred.bytes.empty() && !deferred.from_disk);
        const auto prefix = cache.parent_path() / "0";
        const auto timestamp = fs::file_time_type::clock::now() - std::chrono::hours(1);
        fs::last_write_time(prefix, timestamp); fs::remove(cache);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(fs::last_write_time(prefix) == timestamp && !deferred.bytes.empty());
        assert(save_content_cache(store, deferred));
        for (const auto kind : {ContentJob::Kind::Chapter, ContentJob::Kind::Pagination})
        for (bool cancel : {false, true}) {
            ContentJob::Request request;
            request.kind = kind; request.root = card.string();
            request.path = (fixtures / "multi-part.epub").string(); request.identity = doc.metadata();
            request.chapter = 0; request.part = 2; request.target = ContentJob::Target::Start;
            ContentJob::delay_starts_for_test(kind, std::chrono::milliseconds(100));
            ContentJob job(std::move(request));
            assert(!job.pause() && job.start());
            ContentJob::delay_starts_for_test(kind, std::chrono::milliseconds{});
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!job.pause()) {
                assert(!job.done() && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(!job.done());
            job.resume();
            while (!job.pause()) {
                assert(!job.done() && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (cancel) job.cancel(); else job.resume();
            while (!job.done()) {
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (kind == ContentJob::Kind::Chapter)
                assert(cancel ? job.result.chapter.text.empty() : job.result.chapter.text == original.text);
            else
                assert(cancel ? job.result.starts.empty() : !job.result.starts.empty());
        }
    }
    {
        const auto root = card / "CountWithoutCache";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "long-chapter.epub", root / "Books/book.epub");
        const auto font = read(card / "Fonts/LXGWWenKai-Regular.ttf");
        write(root / "Fonts/LXGWWenKai-Regular.ttf", font + std::string(8U * 1024 * 1024, '\0'));
        write(root / "PicoPage/cache/pages", "Blocks only the optional pagination cache directory.");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "count-without-cache", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        bool counted_before_identity = false;
        const auto opens = epub_open_count();
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.book_pages() && std::string(app.background_state()) == "font-identity")
                counted_before_identity = true;
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(app.saved_record() == saved);
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(counted_before_identity && app.book_pages() && app.book_pages()->total > 40);
        assert(epub_open_count() - opens < 5);
        const auto total = app.book_pages()->total;
        opened(app, "Books/book.epub"); driver.present();
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total == total);
        use_unified_footer_layout(root);
        ReaderApp reference(root.string()); Driver ref_driver{reference};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Books/book.epub"); ref_driver.present();
        while (reference.background_due()) {
            reference.background_step();
            assert(std::chrono::steady_clock::now() < deadline);
        }
        assert(reference.book_pages() && reference.book_pages()->total == total);
    }
    {
        const auto root = card / "CountInputReuse";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "count-input-reuse", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto initial = app.cache_usage().page_index;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.cache_usage().page_index < initial + 64 * sizeof(std::uint32_t)) {
            app.background_step(); app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        fs::remove_all(root / "PicoPage/cache/content");
        fs::resize_file(root / "Books/book.epub", 0);
        const auto counted = app.cache_usage().page_index;
        driver.key(Input::K2); driver.present();
        driver.key(Input::K3); driver.present();
        driver.key(Input::K1); driver.present();
        while (app.cache_usage().page_index == counted) {
            app.background_step(); app.poll_background();
            assert(std::string(app.background_state()) != "failed");
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.cache_usage().page_index > counted && app.view() == View::Reading);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "exclusive-storage-test", true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        const auto scans = identity_hash_count();
        const auto saved = *app.saved_record();
        opened(app, "Books/cover.epub"); driver.present();
        assert(identity_hash_count() == scans && *app.saved_record() == saved);
        app.invalidate_identity_cache();
        opened(app, "Books/cover.epub"); driver.present();
        assert(identity_hash_count() == scans + 1 && *app.saved_record() == saved);
    }
    {
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/worker.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "worker-test", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Count/worker.epub"); driver.present();
        const auto record = *app.saved_record();
        const auto pixels = app.canvas().pixels();
        const auto battery = footer_pixels(app, 540, 684);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step();
            app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(*app.saved_record() == record);
            assert(std::equal(pixels.begin(), pixels.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
            assert(footer_pixels(app, 540, 684) == battery);
            if (!app.book_pages()) assert(app.canvas().pixels() == pixels);
            assert(app.cache_usage().page_index <= 1024U * 1024);
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total > 40);
        const auto total = app.book_pages()->total;
        opened(app, "Count/worker.epub"); driver.present();
        assert(!app.book_pages());
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total == total);
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/worker-stale.epub");
        opened(app, "Count/worker-stale.epub"); driver.present();
        for (unsigned n = 0; n < 20; ++n) app.background_step();
        assert(app.open_book("Books/cover.epub")); driver.present();
        driver.complete_content();
        app.poll_background(true);
        assert(app.view() == View::Reading);
        use_unified_footer_layout(card);
        ReaderApp reference(card.string()); Driver ref_driver{reference};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Count/worker.epub"); ref_driver.present();
        while (reference.background_due()) reference.background_step();
        assert(reference.book_pages() && reference.book_pages()->total == total);
        app.invalidate_identity_cache();
        bool rejected_oversized_index = false;
        for (const auto& entry : fs::directory_iterator(card / "PicoPage/cache/pages")) {
            if (!entry.is_regular_file()) continue;
            const auto original = read(entry.path());
            if (original.find("Count/worker.epub\n") == std::string::npos) continue;
            std::size_t at = 0;
            for (unsigned n = 0; n < 9; ++n) at = original.find('\n', at) + 1;
            std::string oversized = original.substr(0, at);
            const std::uint32_t parts = 50000;
            oversized.append(reinterpret_cast<const char*>(&parts), sizeof(parts));
            oversized.append(parts * sizeof(std::uint32_t), '\0');
            oversized += md5_hex(oversized);
            write(entry.path(), oversized);
            use_unified_footer_layout(card);
            ReaderApp bounded(card.string()); Driver bounded_driver{bounded};
            assert(bounded.initialize()); bounded_driver.present();
            opened(bounded, "Count/worker.epub"); bounded_driver.present();
            assert(!bounded.book_pages() && bounded.cache_usage().page_index <= 1024U * 1024);
            rejected_oversized_index = true;
            write(entry.path(), original);
        }
        assert(rejected_oversized_index);
        const auto font_path = card / "Fonts/LXGWWenKai-Regular.ttf";
        const auto original_font = read(font_path);
        const auto font_time = fs::last_write_time(font_path);
        auto replaced_font = original_font;
        replaced_font.back() ^= 1;
        write(font_path, replaced_font); fs::last_write_time(font_path, font_time);
        {
            use_unified_footer_layout(card);
            ReaderApp replaced(card.string()); Driver replaced_driver{replaced};
            assert(replaced.initialize()); replaced_driver.present();
            opened(replaced, "Count/worker.epub"); replaced_driver.present();
            assert(!replaced.book_pages());
        }
        write(font_path, original_font); fs::last_write_time(font_path, font_time);
    }
    {
        using namespace pico_page::platform;
        using namespace pico_page::input;
        const auto root = card / "SleepInput";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-input", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        for (const auto kind : {EventKind::K1, EventKind::K3, EventKind::K2, EventKind::Touch}) {
            const auto saved = *app.saved_record();
            const auto pixels = app.canvas().pixels();
            assert(sleep_frame(app)); driver.present();
            app.wake(false);
            assert(app.view() == View::Loading);
            SleepInput input;
            input.begin();
            for (const auto phase : {EventPhase::Begin, EventPhase::End, EventPhase::Cancel}) {
                assert(SleepInput::ignores(kind));
                input.accept({kind, phase, 1, 342, 500});
                assert(input.active() && !input.menu() && !input.power());
            }
            driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && *app.saved_record() == saved);
            assert(std::equal(pixels.begin(), pixels.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
            input.clear();
            const auto restored_pixels = app.canvas().pixels();
            if (kind == EventKind::Touch) driver.tap(342, 500);
            else driver.key(kind == EventKind::K1 ? Input::K1 : kind == EventKind::K3 ? Input::K3 : Input::K2);
            if (kind == EventKind::K2)
                assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
            driver.present(); driver.complete_content();
            if (kind == EventKind::K1 || kind == EventKind::K3) {
                assert(app.saved_record()->anchor != saved.anchor);
            } else if (kind == EventKind::Touch) {
                assert(app.view() == View::Tools);
            } else assert(*app.saved_record() == saved && app.canvas().pixels() == restored_pixels);
        }
        driver.tap(50, 50); driver.present();
        assert(app.view() == View::Library && app.can_long_press_at(300, 220));
        assert(!app.can_long_press_at(50, 50));
        assert(sleep_frame(app)); driver.present(); app.wake(false); driver.present();
        SleepInput input;
        input.begin();
        input.accept({EventKind::Touch, EventPhase::Begin, 2, 300, 220, 1000});
        input.accept({EventKind::Touch, EventPhase::End, 2, 300, 220, 1000 + kLongPressUs});
        assert(app.view() == View::Library && !input.menu() && !input.power());
        input.accept({EventKind::PowerLong});
        input.accept({EventKind::InputReset});
        assert(input.menu());
        assert(app.show_power_menu()); driver.present();
        assert(app.view() == View::PowerMenu);
        input.clear();
    }
    {
        const auto root = card / "SleepWorker";
        fs::create_directories(root / "Books"); fs::create_directories(root / "PicoPage");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/cover.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app)); driver.present();
        const auto default_sleep_pixels = app.canvas().pixels();
        app.wake(); driver.present();
        opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        const auto cold_decodes = graphics::image_decode_count();
        const auto saved = *app.saved_record();
        const auto body_pixels = app.canvas().pixels();
        assert(!app.book_pages());
        ContentJob::delay_starts_for_test(ContentJob::Kind::SleepCover, std::chrono::seconds(6));
        assert(!app.prepare_sleep() && app.sleep_pending());
        ContentJob::delay_starts_for_test(ContentJob::Kind::SleepCover, std::chrono::milliseconds(0));
        assert(!app.pending_frame() && app.canvas().pixels() == body_pixels && *app.saved_record() == saved);
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == cold_decodes + 1 && app.view() == View::Sleeping);
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        assert(*app.saved_record() == saved);
        app.wake(); driver.present(); driver.complete_content();
        bool old_entry_written = false;
        for (const auto& entry : fs::directory_iterator(root / "PicoPage/cache/covers")) {
            if (entry.path().filename().string().find("-684x1040c") == std::string::npos) continue;
            auto bytes = read(entry.path());
            assert(bytes.rfind("PPCOVER4\n", 0) == 0);
            std::size_t header_end = 0;
            for (int line = 0; line < 3; ++line) header_end = bytes.find('\n', header_end) + 1;
            assert(header_end > 0 && header_end < bytes.size());
            bytes.resize(header_end); bytes.replace(0, 8, "PPCOVER3");
            write(entry.path(), bytes); old_entry_written = true;
        }
        assert(old_entry_written);
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == cold_decodes + 2);
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        app.wake(); driver.present(); driver.complete_content();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto prepared_decodes = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == prepared_decodes && app.view() == View::Sleeping);
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        app.wake(); driver.present(); driver.complete_content();
        fs::remove_all(root / "PicoPage/cache/covers");
        while (app.save_due() || app.save_busy() || app.background_due()) {
            if (app.save_due()) app.save_progress();
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::string(app.background_state()) != "sleep-cover" && !fs::exists(root / "PicoPage/cache/covers"));
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(graphics::image_decode_count() == prepared_decodes && app.book_pages());
        const auto sleep_with_default_cover = [&] {
            assert(app.begin_sleep()); driver.present();
            assert(app.prepare_sleep() && !app.sleep_pending()); driver.present();
            assert(app.view() == View::Sleeping && app.canvas().pixels() == default_sleep_pixels);
            assert(*app.saved_record() == saved);
            app.wake(); driver.present();
        };
        driver.typography();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        driver.tap(342, 500); driver.present();
        driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library);
        sleep_with_default_cover();
        assert(app.view() == View::Library);
        driver.tap(600, 50); driver.present();
        driver.tap(340, 470); driver.present();
        assert(app.view() == View::Refresh);
        driver.tap(300, 270); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        sleep_with_default_cover();
        assert(app.view() == View::Settings);
        driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library);
        driver.tap(100, 230); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == saved);
    }
    {
        const auto root = card / "SleepAdopt";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/cover.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-adopt", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub");
        const auto content_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        do {
            if (app.pending_frame()) app.complete_frame(true);
            app.poll_background();
            assert(std::chrono::steady_clock::now() < content_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (app.content_busy() || app.pending_frame());
        assert(app.save_due() && !app.background_due());
        app.background_step();
        assert(!app.background_due());
        app.save_progress();
        while (app.save_busy()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < content_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.save_due() && std::string(app.background_state()) != "sleep-cover");
        const auto pixels = app.canvas().pixels();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        assert(!app.sleep_pending() && std::string(app.background_state()) == "sleep-cover");
        ContentJob::fail_starts_for_test(ContentJob::Kind::SleepCover, 1, ContentJob::StartFailure::TaskCreate);
        assert(!app.prepare_sleep() && app.sleep_pending());
        ContentJob::fail_starts_for_test(ContentJob::Kind::SleepCover, 0, ContentJob::StartFailure::TaskCreate);
        assert(app.canvas().pixels() == pixels && !app.pending_frame());
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping);
        app.wake(); driver.present(); driver.complete_content();
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
    }
    {
        const auto root = card / "SleepHandoff";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/cover.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-handoff", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        const auto pixels = app.canvas().pixels();
        assert(app.begin_sleep() && app.pending_frame());
        app.poll_background();
        assert(*app.saved_record() == saved && app.pending_frame()->purpose == FramePurpose::Overlay);
        driver.present(); app.cancel_sleep(); driver.present();
        assert(*app.saved_record() == saved && app.canvas().pixels() == pixels);
        fs::remove_all(root / "PicoPage/cache/covers");
        write(root / "PicoPage/cache/covers", "blocked");
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        assert(!app.sleep_pending() && app.view() == View::Reading);
        assert(app.show_power_menu());
        assert(app.view() == View::Reading && !app.pending_frame());
        assert(!app.prepare_sleep());
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.view() != View::PowerMenu) {
            app.poll_background();
            assert(*app.saved_record() == saved);
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        driver.present(); driver.tap(300, 1120); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == pixels);
        assert(std::string(app.background_state()) != "sleep-cover");
        const auto retry_decodes = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == retry_decodes + 1);
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        app.wake(); driver.present(); driver.complete_content();
        ContentJob::fail_starts_for_test(ContentJob::Kind::SleepCover, 1, ContentJob::StartFailure::InternalMemory);
        assert(app.prepare_sleep() && !app.sleep_pending()); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(app.canvas().pixel(50, 900) != 5);
        app.wake(); driver.present(); driver.complete_content();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(fs::is_regular_file(root / "PicoPage/cache/covers"));
        app.wake(); driver.present(); driver.complete_content();
        fs::remove(root / "PicoPage/cache/covers");
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5);
        assert(*app.saved_record() == saved);
    }
    {
        fs::copy_file(fixtures / "image-flow.epub", card / "Books/prefetch-image.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "image-prefetch", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/prefetch-image.epub"); driver.present();
        driver.complete_content();
        const auto decodes = graphics::image_decode_count();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.cache_usage().next_layout && !app.cache_usage().next_bitmap && graphics::image_decode_count() == decodes);
        driver.key(Input::K3);
        assert(app.pending_frame()->purpose == FramePurpose::Body && app.content_busy());
        driver.present();
        assert(app.cache_usage().bitmap_hits == 0 && graphics::image_decode_count() == decodes);
        driver.complete_content();
        assert(app.canvas().pixel(36, 76) == 1);
    }
    {
        fs::copy_file(fixtures / "next-chapter-image.epub", card / "Books/next-chapter-image.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "next-chapter-image", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/next-chapter-image.epub"); driver.present();
        const auto decodes = graphics::image_decode_count();
        const auto saved = app.saved_record();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.cache_usage().next_layout && !app.cache_usage().next_bitmap && app.cache_usage().next_chapter);
        assert(graphics::image_decode_count() == decodes && app.saved_record() == saved);
        const auto opens = epub_open_count();
        driver.key(Input::K3);
        assert(app.cache_usage().chapter_prefetch_hits == 1 && epub_open_count() == opens);
        assert(app.content_busy());
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        assert(app.cache_usage().bitmap_hits == 0);
    }
    for (const bool cached_source : {false, true}) {
        const auto root = card / (cached_source ? "ChapterReturnCached" : "ChapterReturn");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        std::vector<fs::path> cached_files;
        const auto cache_timestamp = fs::file_time_type::clock::now() - std::chrono::hours(1);
        if (cached_source) {
            EpubDocument source; Chapter content; std::string detail;
            assert(source.open((root / "Books/book.epub").string(), detail));
            for (std::size_t index = 0; index < source.spine().size(); ++index)
                assert(load_content(FileStore(root.string()), source, index, content, detail, ChapterLoad::Reading, 0));
            for (const auto& entry : fs::recursive_directory_iterator(root / "PicoPage/cache/content"))
                if (entry.is_regular_file()) {
                    cached_files.push_back(entry.path());
                    fs::last_write_time(entry.path(), cache_timestamp);
                }
        }
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "chapter-return", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto first = app.saved_record()->anchor;
        const auto first_pixels = app.canvas().pixels();
        const auto opened_count = epub_open_count();
        assert(app.cache_usage().chapter_stream > 0);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor.resource != first.resource && epub_open_count() == opened_count);
        const auto opens = epub_open_count();
        for (unsigned turn = 0; turn < 3; ++turn) {
            driver.key(Input::K1); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == first && epub_open_count() == opens);
            assert(std::equal(first_pixels.begin(), first_pixels.begin() + 342 * 1128, app.canvas().pixels().begin()));
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor.resource != first.resource && epub_open_count() == opens);
        }
        if (cached_source) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.background_due()) {
                app.background_step(); app.poll_background();
                if (app.pending_frame()) driver.present_pagination_footer();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (const auto& path : cached_files) assert(fs::last_write_time(path) == cache_timestamp);
        }
        static std::uint64_t memory_retry_open;
        memory_retry_open = epub_open_count() + 1;
        set_chapter_memory_probe([](std::size_t) { return epub_open_count() >= memory_retry_open; });
        driver.key(Input::K1); driver.present(); driver.complete_content();
        set_chapter_memory_probe(nullptr);
        assert(app.view() == View::Reading && app.saved_record()->anchor == first && epub_open_count() == memory_retry_open);
    }
    {
        const auto root = card / "ChapterStream";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ContentJob::Request request;
        request.kind = ContentJob::Kind::Open; request.root = root.string();
        request.relative_path = "Books/book.epub"; request.path = (root / request.relative_path).string();
        request.chapter_session = std::make_shared<ChapterSession>();
        ContentJob opened_job(request); assert(opened_job.start()); opened_job.wait();
        assert(opened_job.result.error.empty() && opened_job.result.chapter.part == 0);
        auto& reader = request.chapter_session->document;
        assert(reader.read_stats().stream_active && opened_job.result.chapter_stream_bytes > 0);
        const auto before = reader.read_stats();
        request.kind = ContentJob::Kind::Chapter; request.part = 1; request.identity = reader.metadata();
        request.chapter_resource = reader.spine()[0].resource;
        const auto opens = epub_open_count();
        ContentJob next(request); assert(next.start()); next.wait();
        assert(next.result.error.empty() && next.result.chapter.part == 1 && epub_open_count() == opens);
        EpubDocument reference; Chapter expected; std::string detail;
        assert(reference.open(request.path, detail));
        assert(reference.load_chapter(0, expected, detail, ChapterLoad::Reading, 1));
        assert(next.result.chapter.text == expected.text && next.result.chapter.runs.size() == expected.runs.size());
        assert(reader.read_stats().xml_feed_bytes - before.xml_feed_bytes < reference.read_stats().xml_feed_bytes);
        auto reverse = request;
        reverse.target = ContentJob::Target::End; reverse.part = 0;
        reverse.known_start = 0; reverse.known_end = opened_job.result.chapter.text.size();
        const auto reused_opens = epub_open_count();
        ContentJob previous(reverse); assert(previous.start()); previous.wait();
        assert(previous.result.error.empty() && !reader.read_stats().stream_active);
        reverse.target = ContentJob::Target::Start; reverse.chapter = 1;
        reverse.chapter_resource = reader.spine()[1].resource;
        ContentJob next_chapter(reverse); assert(next_chapter.start()); next_chapter.wait();
        assert(next_chapter.result.error.empty() && next_chapter.result.chapter.resource == reverse.chapter_resource);
        assert(epub_open_count() == reused_opens);
        ContentJob resumed(request); assert(resumed.start()); resumed.wait();
        assert(resumed.result.error.empty() && reader.read_stats().stream_active);
        request.part = 2;
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::seconds(2));
        ContentJob cancelled(request); assert(cancelled.start()); cancelled.cancel(); cancelled.wait();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        assert(cancelled.result.error == kChapterCancelled && reader.metadata().book_id.empty());
        assert(!reader.read_stats().stream_active && reader.read_stats().zip_allocated_bytes == 0);
    }
    {
        const auto root = card / "ChapterPrefetchCancel";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "chapter-prefetch-cancel", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::seconds(2));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::string(app.background_state()) != "chapter-prefetch") {
            app.background_step(); app.poll_background();
            assert(!app.pending_frame() && std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        driver.refresh();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        assert(app.saved_record() == saved && !app.cache_usage().next_chapter);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != saved->anchor.resource);
        driver.key(Input::K1); driver.present(); driver.complete_content();
        set_chapter_memory_probe([](std::size_t) { return false; });
        for (unsigned i = 0; i < 10; ++i) { app.background_step(); app.poll_background(); }
        assert(!app.cache_usage().next_chapter && app.saved_record()->anchor == saved->anchor);
        set_chapter_memory_probe(nullptr);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != saved->anchor.resource);
        driver.key(Input::K1); driver.present(); driver.complete_content();
        while (!app.cache_usage().next_chapter) {
            app.background_step(); app.poll_background();
            assert(!app.pending_frame() && std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        fs::copy_file(fixtures / "long-chapter.epub", root / "Books/other.epub");
        opened(app, "Books/other.epub"); driver.present();
        assert(!app.cache_usage().next_chapter && app.saved_record()->book_id != saved->book_id);
        assert(app.cache_usage().chapter_stream > 0);
        assert(sleep_frame(app)); driver.present();
        assert(app.cache_usage().chapter_stream == 0);
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        assert(app.prepare_usb_transfer() && app.cache_usage().chapter_stream == 0);
    }
    {
        const auto root = card / "OriginalLibraryStream";
        write(root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfullscreen_reading=false\noriginal_epub=true\n");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/long.epub");
        ReaderApp app(root.string(), "original-library", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/long.epub"); driver.present(); driver.complete_content();
        driver.tap(342, 500); driver.present();
        driver.tap(40, 40); driver.present();
        assert(app.view() == View::Library && app.cache_usage().chapter_stream != 0);
        assert(app.prepare_usb_transfer() && app.cache_usage().chapter_stream == 0);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "preview-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present();
        const auto before = graphics::image_decode_count();
        driver.tap(205, 1140); driver.present();
        assert(app.view() == View::Typography && !app.content_busy() && graphics::image_decode_count() == before);
        driver.tap(628, 768);
        assert(app.view() == View::Loading && graphics::image_decode_count() == before);
        driver.present(); driver.refresh(); driver.tap(342, 400); driver.present();
        driver.complete_content();
        assert(app.view() == View::Tools && *app.saved_record() == saved);
        driver.tap(205, 1140); driver.present();
        driver.tap(628, 768); driver.present(); driver.complete_content();
        if (app.pending_frame()) driver.present();
        assert(app.view() == View::Typography && *app.saved_record() == saved);
        const auto prepared = graphics::image_decode_count();
        driver.tap(564, 768); driver.present();
        assert(app.view() == View::Typography && !app.content_busy() && graphics::image_decode_count() == prepared);
        driver.close(); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == saved);
    }
    {
        fs::remove_all(card / "PicoPage/cache/images");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "image-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.open_book("Books/cover.epub") && app.content_busy());
        assert(app.pending_frame()->purpose == FramePurpose::Overlay);
        driver.present();
        const auto saved = app.saved_record();
        driver.refresh();
        app.poll_background();
        driver.tap(580, 1170); driver.present();
        driver.complete_content();
        assert(app.view() == View::Library && app.saved_record() == saved);
        assert(app.open_book("Books/cover.epub")); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && !app.content_busy());
        const auto pixels = app.canvas().pixels();
        const auto decodes = graphics::image_decode_count();
        const auto verified_scans = identity_hash_count();
        assert(app.open_book("Books/cover.epub")); driver.present(); driver.complete_content();
        assert(graphics::image_decode_count() == decodes && app.canvas().pixels() == pixels);
        assert(identity_hash_count() == verified_scans);
        assert(app.open_book("Books/cover.epub")); driver.present(); app.poll_background();
        opened(app, "Books/book.epub"); driver.present();
        const auto switched = app.canvas().pixels();
        const auto switched_record = app.saved_record();
        driver.complete_content();
        assert(app.canvas().pixels() == switched && app.saved_record() == switched_record);
        assert(sleep_frame(app)); driver.present();
        const auto sleep_scans = identity_hash_count();
        app.wake(); driver.present();
        assert(app.view() == View::Loading && app.content_busy());
        driver.refresh(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == switched_record->anchor);
        assert(identity_hash_count() == sleep_scans + 1);
        assert(app.open_book("Books/cover.epub"));
        const auto before_failure = app.saved_record();
        app.complete_frame(false);
        if (app.pending_frame()) driver.present();
        driver.complete_content();
        assert(app.view() == View::Error && app.saved_record() == before_failure);
    }
    {
        fs::create_directories(card / "Worker");
        fs::copy_file(fixtures / "multi-part.epub", card / "Worker/reference.epub");
        fs::copy_file(fixtures / "multi-part.epub", card / "Worker/async.epub");
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((card / "Worker/reference.epub").string(), detail));
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, 1));
        Anchor first;
        std::uint32_t start = 0;
        while (start < part.text.size() && !part.anchor_at(start, first)) ++start;
        assert(start < part.text.size());
        const ReadingRecord seeded{source.metadata().book_id, "epub-native-v1", "fixture", 1, first};
        FileStore store(card.string());
        assert(store.save_progress("Worker/reference.epub", seeded).status == StoreStatus::Ok);
        assert(store.save_progress("Worker/async.epub", seeded).status == StoreStatus::Ok);
        use_unified_footer_layout(card);
        ReaderApp reference(card.string()), async(card.string(), "async-chapter", true, true);
        Driver ref_driver{reference}, driver{async};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Worker/reference.epub"); ref_driver.present();
        assert(async.initialize()); driver.present(); opened(async, "Worker/async.epub"); driver.present();
        const auto same_body = [&] {
            assert(reference.saved_record()->anchor == async.saved_record()->anchor);
            assert(std::equal(reference.canvas().pixels().begin(), reference.canvas().pixels().begin() + 342 * 1128,
                              async.canvas().pixels().begin()));
        };
        same_body();
        const auto prepare_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!async.cache_usage().next_bitmap) {
            async.background_step(); async.poll_background();
            assert(!async.pending_frame() && std::chrono::steady_clock::now() < prepare_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(async.cache_usage().next_bitmap == 684U * 1216U / 2);
        driver.refresh();
        const auto bitmap_hits = async.cache_usage().bitmap_hits;
        bool reverse = false;
        PageTurnOrigin turn_origin = PageTurnOrigin::Middle;
        auto check_direction = [&](const Frame& frame) {
            if (frame.purpose == FramePurpose::Body)
                assert(frame.reverse_page_effect == reverse && frame.page_turn_origin == turn_origin);
            else assert(!frame.reverse_page_effect && frame.page_turn_origin == PageTurnOrigin::Middle);
        };
        ref_driver.frame_observer = check_direction;
        driver.frame_observer = check_direction;
        reverse = false;
        ref_driver.key(Input::K3); ref_driver.present();
        driver.key(Input::K3); driver.present();
        assert(async.cache_usage().bitmap_hits == bitmap_hits + 1);
        same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = true;
        turn_origin = PageTurnOrigin::Bottom;
        ref_driver.swipe(false, 300, 900); ref_driver.present();
        const auto previous = async.saved_record();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(1500));
        driver.swipe(false, 300, 900);
        assert(!async.pending_frame() && async.saved_record() == previous);
        driver.present();
        assert(async.view() == View::Loading && async.saved_record() == previous);
        driver.refresh(); driver.complete_content(); same_body();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(0));
        const auto chapter_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!async.cache_usage().next_chapter) {
            async.background_step(); async.poll_background();
            assert(!async.pending_frame() && std::chrono::steady_clock::now() < chapter_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        reverse = false;
        turn_origin = PageTurnOrigin::Top;
        ref_driver.swipe(true, 300, 180); ref_driver.present();
        const auto chapter_opens = epub_open_count();
        const auto chapter_hits = async.cache_usage().chapter_prefetch_hits;
        driver.swipe(true, 300, 180);
        assert(async.view() == View::Reading && async.pending_frame());
        assert(epub_open_count() == chapter_opens && async.cache_usage().chapter_prefetch_hits == chapter_hits + 1);
        driver.present();
        driver.refresh(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor == first);
        reverse = false;
        turn_origin = PageTurnOrigin::Middle;
        for (auto* d : {&ref_driver, &driver}) {
            d->tap(342, 500); d->present(); d->tap(68, 1140); d->present();
            d->tap(300, 752); d->present(); d->complete_content();
        }
        assert(async.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = false;
        fs::copy_file(fixtures / "multi-part-link.epub", card / "Worker/link-reference.epub");
        fs::copy_file(fixtures / "multi-part-link.epub", card / "Worker/link-async.epub");
        opened(reference, "Worker/link-reference.epub"); ref_driver.present();
        opened(async, "Worker/link-async.epub"); driver.present();
        const auto origin = async.saved_record()->anchor;
        const auto config = store.load_settings("Worker/link-async.epub").settings;
        const auto link_x = config.margin_x_px + config.indent_chars * config.font_size_px + config.font_size_px / 2;
        ref_driver.tap(link_x, 80); ref_driver.present();
        driver.tap(link_x, 80); driver.present(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor.node.find("/p[4501]/") != std::string::npos);
        ref_driver.tap(150, 50); ref_driver.present();
        driver.tap(150, 50); driver.present(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor == origin);
    }
    {
        fs::remove(card / "PicoPage/network.toml");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 180); driver.present(); assert(app.view() == View::Import);
        driver.tap(342, 660);
        assert(!app.pending_frame() && app.view() == View::Import);
        assert(app.take_portal_action() == PortalAction::Upload && app.take_portal_action() == PortalAction::None);
        driver.portal({PortalPhase::Closed, "", "", "", "设备热点没有启动，请重试。", "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == "设备热点没有启动，请重试。");
        driver.tap(342, 660);
        assert(app.take_portal_action() == PortalAction::Upload);
        assert(app.prepare_portal()); driver.present(); assert(app.view() == View::Portal);
        const auto starting = app.canvas().pixels();
        PortalStatus status{PortalPhase::Waiting, "PicoPage-TEST", "abcd2345", "http://192.168.4.1", "", "", 0, ""};
        driver.portal(status);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.canvas().pixels() != starting);
        assert(app.canvas().pixel(66, 206) == 0 && app.canvas().pixel(41, 181) == 15);
        assert(app.canvas().pixel(68, 552) == 0 && app.canvas().pixel(41, 525) == 15);
        driver.refresh();
        driver.key(Input::K1); driver.key(Input::K3); driver.tap(60, 50); driver.tap(342, 500);
        assert(!app.pending_frame() && app.view() == View::Portal);
        assert(app.take_portal_action() == PortalAction::None && !app.prepare_sleep());
        const auto idle = app.canvas().pixels();
        status.phase = PortalPhase::Receiving;
        driver.portal(status);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        assert(app.pending_frame()->region && app.pending_frame()->region->y == 820 &&
               app.pending_frame()->region->height == 252 && app.pending_frame()->region->width == 684);
        driver.present();
        const auto stride = app.canvas().stride();
        assert(std::equal(idle.begin(), idle.begin() + 820 * stride, app.canvas().pixels().begin()));
        assert(std::equal(idle.begin() + 1072 * stride, idle.end(), app.canvas().pixels().begin() + 1072 * stride));
        assert(!std::equal(idle.begin() + 820 * stride, idle.begin() + 1072 * stride, app.canvas().pixels().begin() + 820 * stride));
        driver.tap(342, 1120);
        assert(app.take_portal_action() == PortalAction::Stop); driver.present();
        driver.tap(342, 1120);
        assert(app.take_portal_action() == PortalAction::None && !app.pending_frame());
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Library && app.status().empty());
        driver.portal(status);
        assert(!app.pending_frame() && app.view() == View::Library);
        opened(app, "Books/book.epub"); driver.present();
        driver.key(Input::K3); driver.present();
        assert(app.prepare_portal()); driver.present();
        assert(app.view() == View::Portal && !app.save_due());
        const auto saved = *app.saved_record();
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Import && *app.saved_record() == saved);
        driver.tap(342, 660);
        assert(app.take_portal_action() == PortalAction::Upload);
        assert(app.prepare_portal()); driver.present();
        driver.portal({PortalPhase::Waiting, "PicoPage-TEST", "abcd2345", "http://192.168.4.1", "", "", 0, ""});
        driver.present(); driver.refresh();
        assert(app.view() == View::Portal && *app.saved_record() == saved && !app.prepare_sleep());
        fs::copy_file(card / "Books/book.epub", card / "Books/wifi-import.epub");
        driver.tap(342, 1120);
        assert(app.take_portal_action() == PortalAction::Stop); driver.present();
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
        fs::remove(card / "Books/wifi-import.epub");

        fs::create_directories(card / "PicoPage");
        { std::ofstream file(card / "PicoPage/network.toml"); file << "schema_version = 2\n[[wifi]]\nssid = \"home\"\npassword = \"preview-password\"\n"; }
        driver.tap(600, 50); driver.present(); assert(app.view() == View::Settings);
        driver.tap(300, 180); driver.present(); assert(app.view() == View::Import);
        driver.tap(342, 880);
        assert(app.take_portal_action() == PortalAction::Upload);
        driver.tap(342, 760);
        assert(app.take_portal_action() == PortalAction::UploadStation);
        assert(app.prepare_portal(true)); driver.present();
        assert(app.view() == View::Portal && !app.prepare_sleep());
        const std::string refused = "无法连接「home」，密码可能不正确。可以改用设备热点传书。";
        driver.portal({PortalPhase::Closed, "", "", "", refused, "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == refused && *app.saved_record() == saved);
        driver.tap(342, 760);
        assert(app.take_portal_action() == PortalAction::UploadStation);
        assert(app.prepare_portal(true)); driver.present();
        const auto connecting = app.canvas().pixels();
        PortalStatus station{PortalPhase::Waiting, "", "", "http://192.168.1.23/abc234", "", "home", 0, ""};
        driver.portal(station);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.canvas().pixels() != connecting);
        assert(app.canvas().pixel(206, 310) == 0 && app.canvas().pixel(200, 304) == 15);
        const auto waiting = app.canvas().pixels();
        station.saved_books = 2; station.latest_book = "呼兰河传";
        driver.portal(station);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        assert(app.pending_frame()->region && app.pending_frame()->region->y == 784 && app.pending_frame()->region->height == 288);
        driver.present();
        assert(app.canvas().pixels() != waiting && app.view() == View::Portal);
        driver.refresh();
        driver.key(Input::K1); driver.key(Input::K3); driver.tap(342, 500);
        assert(!app.pending_frame() && app.take_portal_action() == PortalAction::None);
        const std::string lost = "与已保存的 Wi-Fi 连接已断开。可以改用设备热点传书。";
        driver.portal({PortalPhase::Closed, "", "", "", lost, "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == lost && *app.saved_record() == saved);
        fs::remove(card / "PicoPage/network.toml");
    }
    {
        fs::create_directories(card / "SaveWorker");
        fs::copy_file(fixtures / "multi-part.epub", card / "SaveWorker/book.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "save-worker", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "SaveWorker/book.epub");
        const auto first = app.pending_frame()->anchor;
        app.complete_frame(true);
        app.save_progress();
        assert(app.save_busy() && !app.saved_record());
        driver.key(Input::K3);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        const auto second = app.pending_frame()->anchor;
        assert(first != second);
        app.complete_frame(true);
        const auto drain = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        drain();
        assert(app.saved_record()->anchor == first && app.save_due());
        app.save_progress(); drain();
        assert(app.saved_record()->anchor == second && !app.save_due());
        const auto sidecar = card / "SaveWorker/book.epub.picopage";
        fs::rename(sidecar, sidecar.string() + ".held");
        write(sidecar, "not a directory");
        driver.key(Input::K3); app.complete_frame(true);
        app.save_progress(); drain();
        assert(app.saved_record()->anchor == second && app.view() == View::Error);
        assert(app.status().find("进度未保存") != std::string::npos);
        if (app.pending_frame()) app.complete_frame(true);
        const auto hashes = identity_hash_count();
        assert(app.open_book("Books/cover.epub"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::Error && app.saved_record()->anchor == second);
        assert(identity_hash_count() == hashes);
        fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
    }
    {
        std::string text;
        for (int i = 0; i < 300; ++i) text += "短文测试。";
        write(card / "Txt/short.txt", text);
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Txt/short.txt"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(60, 50); driver.present();
        assert(app.view() == View::Library);
        int percent = -1;
        for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/positions")) {
            const auto bytes = read(item.path());
            if (bytes.find("\nTxt/short.txt\n") != std::string::npos) percent = std::stoi(bytes.substr(bytes.rfind('\n') + 1));
        }
        assert(percent > 0 && percent < 60);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "position-worker", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "SaveWorker/book.epub");
        app.complete_frame(true);
        driver.key(Input::K3); assert(app.pending_frame()); app.complete_frame(true);
        const auto sidecar = card / "SaveWorker/book.epub.picopage";
        fs::rename(sidecar, sidecar.string() + ".held");
        write(sidecar, "not a directory");
        assert(app.open_book("Books/cover.epub"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::Error);
        if (fs::exists(card / "PicoPage/cache/positions"))
            for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/positions"))
                assert(read(item.path()).find("\nSaveWorker/book.epub\n") == std::string::npos);
        fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
    }
    for (const auto action : {PowerAction::Shutdown, PowerAction::Restart}) {
        const auto home = card / (action == PowerAction::Shutdown ? "PowerShutdown" : "PowerRestart");
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto before = app.saved_record();
        const auto pixels = app.canvas().pixels();
        assert(app.show_power_menu() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present(); driver.refresh();
        driver.key(Input::K1); driver.key(Input::K3);
        assert(!app.pending_frame() && app.take_power_request().action == PowerAction::None);
        driver.tap(100, 1100);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == pixels && app.saved_record() == before);
        driver.typography();
        const auto draft_view = app.view(); const auto draft_pixels = app.canvas().pixels();
        assert(app.show_power_menu()); driver.present(); driver.tap(100, 1100); driver.present();
        assert(app.view() == draft_view && app.canvas().pixels() == draft_pixels);
        assert(app.show_power_menu()); driver.present();
        const int y = action == PowerAction::Shutdown ? 520 : 650;
        driver.input_during_refresh(Input::TouchCenter, true, 300, y);
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(300, y, {23, y, 300, y});
        driver.drag(300, y, {300, y, 660, y});
        driver.drag(300, y, {300, y - 45, 300, y});
        driver.drag(300, y, {300, y, 300, y + 96});
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(10, y, {10, y, 300, y});
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(300, y, {298, y - 2, 303, y + 2});
        const auto request = app.take_power_request();
        assert(request.action == action && !request.without_save && !app.pending_frame());
        assert(app.take_power_request().action == PowerAction::None);
        assert(app.prepare_power(request));
        assert(app.view() == View::PowerOff && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!app.close_power_files());
        app.complete_frame(false);
        assert(app.view() == View::PowerOff && !app.pending_frame() && app.close_power_files());
        assert(!app.save_due() && !app.background_due() && !app.take_network_request());
        app.show_power_off_help(); driver.present();
        assert(app.status().find("已保存") != std::string::npos);
        assert(app.status().find("强制关机") != std::string::npos);
        driver.tap(100, 1100); driver.key(Input::K2); driver.key(Input::K3);
        app.poll_background(); app.background_step({});
        assert(app.view() == View::PowerOff && !app.pending_frame() && !app.show_power_menu());
        std::string detail;
        assert(FileStore(home.string()).load_last_book(detail) == "Books/book.epub");
        use_unified_footer_layout(home);
        ReaderApp reopened(home.string()); Driver reloaded{reopened};
        assert(reopened.initialize()); reloaded.present(); opened(reopened, "Books/book.epub"); reloaded.present();
        assert(reopened.saved_record()->anchor == before->anchor);
    }
    for (const bool force : {false, true}) {
        const auto home = card / (force ? "PowerForce" : "PowerReturn");
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto previous = app.saved_record();
        driver.key(Input::K3); app.complete_frame(true);
        const auto sidecar = home / "Books/book.epub.picopage";
        fs::rename(sidecar, sidecar.string() + ".held"); write(sidecar, "not a directory");
        assert(app.show_power_menu()); driver.present(); driver.tap(300, 520);
        assert(!app.prepare_power(app.take_power_request()));
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present();
        assert(app.view() == View::PowerMenu && app.saved_record() == previous);
        assert(app.status().find("TF 卡") != std::string::npos);
        driver.refresh();
        if (force) {
            driver.drag(500, 1100, {353, 1100, 500, 1100});
            driver.input_during_refresh(Input::TouchCenter, true, 500, 1100);
            assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
            driver.tap(500, 1100);
            const auto request = app.take_power_request();
            assert(request.action == PowerAction::Shutdown && request.without_save);
            assert(app.prepare_power(request)); app.complete_frame(false);
            assert(app.close_power_files()); app.show_power_off_help();
            app.complete_frame(false);
            assert(app.view() == View::PowerOff && !app.pending_frame());
            assert(app.status().find("没有完整保存") != std::string::npos && app.saved_record() == previous);
            assert(!app.take_network_request());
        } else {
            driver.tap(100, 1100); driver.present();
            assert(app.view() == View::Reading && app.saved_record() == previous);
            fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
            assert(app.show_power_menu()); driver.present(); driver.tap(300, 650);
            assert(app.prepare_power(app.take_power_request())); driver.present();
            assert(app.saved_record()->anchor != previous->anchor);
            assert(app.status().find("已保存") != std::string::npos);
        }
    }
    write(card / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    {
        const auto home = card / "PowerNetworkShutdown";
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        write(home / "PicoPage/sync.toml", sync_config);
        write(home / "PicoPage/network.toml", read(card / "PicoPage/network.toml"));
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        driver.sync_view(); const auto request = driver.check_remote();
        app.stop_wifi(true); driver.present(); app.cancel_sleep();
        assert(app.view() == View::NetworkClosing && request.cancelled->load() && !app.show_power_menu());
        pico_page::input::SleepInput deferred;
        deferred.begin(); deferred.accept({pico_page::platform::EventKind::PowerLong});
        const auto closing_pixels = app.canvas().pixels();
        for (const auto kind : {pico_page::platform::EventKind::Touch, pico_page::platform::EventKind::K1,
                               pico_page::platform::EventKind::K2, pico_page::platform::EventKind::K3,
                               pico_page::platform::EventKind::InputReset}) {
            deferred.accept({kind});
            assert(!deferred.ready(true, false) && deferred.menu());
            assert(app.view() == View::NetworkClosing && app.canvas().pixels() == closing_pixels && app.saved_record() == saved);
        }
        app.complete_network(request.id, 200,
            R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})", "");
        driver.present();
        assert(!deferred.ready(true, false));
        assert(deferred.ready(!app.content_busy() && !app.pending_frame(), true) && deferred.menu());
        assert(app.show_power_menu()); deferred.clear(); driver.present();
        assert(app.view() == View::PowerMenu && app.saved_record() == saved && !app.take_network_request());
        driver.tap(300, 1120); driver.present();
        assert(app.view() == View::Sync && app.saved_record() == saved);
    }
    for (const bool upload : {false, true}) {
        const auto home = card / (upload ? "PowerSyncUpload" : "PowerSyncCandidate");
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        write(home / "PicoPage/sync.toml", sync_config);
        write(home / "PicoPage/network.toml", read(card / "PicoPage/network.toml"));
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.key(Input::K3); driver.present();
        const auto before = app.saved_record();
        driver.sync_view(); auto request = driver.check_remote();
        assert(!app.show_power_menu());
        app.complete_network(request.id, 200, upload ? "{}" :
            R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})", "");
        driver.present();
        if (upload) { driver.tap(180, 1164); driver.present(); }
        const auto sync_view = app.view(); const auto pixels = app.canvas().pixels();
        const auto recent = home / "PicoPage/data/last-book.txt";
        fs::rename(recent, recent.string() + ".held"); fs::create_directory(recent);
        assert(app.show_power_menu()); driver.present(); driver.tap(300, 520);
        assert(!app.prepare_power(app.take_power_request())); driver.present();
        driver.tap(100, 1100); driver.present();
        assert(app.view() == sync_view && app.canvas().pixels() == pixels);
        fs::remove(recent); fs::rename(recent.string() + ".held", recent);
        driver.tap(500, upload ? 1120 : 800); driver.present();
        if (upload) {
            const auto sent = app.take_network_request();
            assert(sent && sent->request.method == "PUT");
        } else {
            assert(app.view() == View::Reading && app.saved_record()->anchor != before->anchor);
        }
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.show_power_menu()); app.complete_frame(false);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.view() == View::Library && app.take_power_request().action == PowerAction::None);
        app.power_unavailable("请先结束当前任务，再关机或重启。");
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present();
        assert(app.prepare_portal()); driver.present();
        assert(!app.show_power_menu() && app.view() == View::Portal);
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.prepare_usb_transfer()); app.show_usb_transfer(true, ""); driver.present();
        assert(!app.show_power_menu() && app.view() == View::UsbTransfer);
    }
    {
        const auto home = card / "PowerCoverResume";
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "image-cover.epub", home / "Books/cover.epub");
        write(home / "PicoPage/settings.toml", "schema_version = 1\n[library]\nview = 'grid'\n");
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "cover-resume", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.background_due() && std::string(app.background_state()) == "covers");
        const auto placeholders = app.canvas().pixels();
        app.poll_background();
        assert(app.show_power_menu()); driver.present();
        driver.tap(100, 1100); driver.present();
        assert(app.view() == View::Library && app.background_due());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (app.background_due()) {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.canvas().pixels() != placeholders);
    }
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "BookmarksAsync" : "BookmarksSync");
        const std::string book = "Books/long.epub";
        fs::create_directories(root / "PicoPage");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "long-chapter.epub", root / book);
        const auto marks = root / (book + ".picopage/bookmarks.json");
        const auto progress = root / (book + ".picopage/progress.json");
        FileStore store(root.string());
        const auto ribbon = [](const ReaderApp& app) { return app.canvas().pixel(634, 10) == 1; };
        const auto step = [](Driver& driver, Input key) {
            driver.key(key);
            if (driver.app.pending_frame()) driver.present();
            driver.complete_content();
        };
        const auto tools = [](Driver& driver) {
            driver.tap(342, 500); driver.present(); assert(driver.app.view() == View::Tools);
        };
        const auto bookmark_list = [&](Driver& driver) {
            tools(driver);
            driver.tap(68, 1150); driver.present(); assert(driver.app.view() == View::Contents);
            driver.tap(215, 486); driver.present(); assert(driver.app.view() == View::Contents);
        };
        Anchor marked;
        std::string id;
        {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            for (int i = 0; i < 3; ++i) step(driver, Input::K3);
            assert(!ribbon(app) && !fs::exists(marks));
            marked = app.saved_record()->anchor;
            id = app.saved_record()->book_id;
            const auto position = *app.saved_record();
            const auto saved_progress = read(progress);
            tools(driver);
            driver.refresh();
            driver.tap(634, 50); driver.present();
            assert(app.view() == View::Tools && *app.saved_record() == position && read(progress) == saved_progress);
            auto list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.status == StoreStatus::Ok && list.bookmarks.size() == 1 && list.next_sequence == 2);
            assert(list.bookmarks[0].anchor == marked && !list.bookmarks[0].excerpt.empty());
            assert(!list.bookmarks[0].chapter.empty() && list.bookmarks[0].percent >= 0 && !list.bookmarks[0].created_at);
            driver.close(); driver.present();
            assert(app.view() == View::Reading && ribbon(app));
            step(driver, Input::K3); assert(!ribbon(app));
            step(driver, Input::K1); assert(ribbon(app) && app.saved_record()->anchor == marked);
            for (int i = 0; i < 4; ++i) step(driver, Input::K3);
            assert(app.saved_record()->anchor != marked);

            bookmark_list(driver);
            driver.refresh();
            driver.tap(300, 578);
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == marked && ribbon(app));

            step(driver, Input::K3);
            tools(driver); driver.tap(634, 50); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 2 && list.bookmarks[1].sequence == 2);
            driver.close(); driver.present(); step(driver, Input::K1);
            tools(driver); driver.tap(634, 50); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 1 && list.bookmarks[0].sequence == 2 && list.next_sequence == 3);
            driver.close(); driver.present(); assert(!ribbon(app));
            tools(driver); driver.tap(634, 50); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 2 && list.bookmarks[1].sequence == 3 && list.bookmarks[1].anchor == marked);
            if (async) {
                driver.close(); driver.present();
                step(driver, Input::K3);
                driver.key(Input::K3);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_due());
                app.save_progress();
                assert(app.save_busy());
                const auto turned = app.saved_record();
                driver.tap(342, 500);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.view() == View::Tools);
                driver.tap(634, 50);
                assert(app.status() == "正在保存书签…" && app.save_busy());
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(634, 50);
                assert(!app.pending_frame() && app.save_busy());
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (app.save_busy() || app.pending_frame()) {
                    app.poll_background();
                    while (app.pending_frame()) app.complete_frame(true);
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(app.status() == "已加书签" && app.view() == View::Tools);
                list = store.load_bookmarks(book, id, "epub-native-v1");
                assert(list.bookmarks.size() == 3 && list.bookmarks[2].sequence == 4);
                const auto stored = store.load_progress(book, id, "epub-native-v1");
                assert(stored.record && app.saved_record() && stored.record->anchor == app.saved_record()->anchor);
                assert(!turned || turned->anchor != marked);
                driver.tap(634, 50); driver.present();
                assert(store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() == 2);
                driver.tap(634, 50);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_busy() && app.prepare_usb_transfer() && !app.save_busy());
                assert(store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() == 3);
            }
        }
        if (async) {
            const auto viewer_root = card / "BookmarksViewer";
            fs::create_directories(viewer_root / "PicoPage");
            fs::create_directories(viewer_root / "Books");
            fs::copy_file(fixtures / "image-flow.epub", viewer_root / "Books/images.epub");
            use_unified_footer_layout(viewer_root);
            ReaderApp app(viewer_root.string(), "bookmarks", true, true); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
            assert(!ribbon(app));
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            driver.tap(342, 500);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Reading && app.save_busy());
            const auto page_pixels = app.canvas().pixels();
            driver.hold(120, 500);
            assert(app.view() == View::Loading);
            driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.canvas().pixels() != page_pixels && !app.save_busy());
            driver.tap(100, 50); driver.present();
            assert(app.view() == View::Reading && ribbon(app));
            FileStore viewer_store(viewer_root.string());
            assert(viewer_store.load_bookmarks("Books/images.epub", app.saved_record()->book_id, "epub-native-v1").bookmarks.size() == 1);
        }
        if (async) {
            const auto image_root = card / "BookmarksProgressive";
            fs::create_directories(image_root / "Books");
            fs::copy_file(fixtures / "image-flow.epub", image_root / "Books/images.epub");
            use_unified_footer_layout(image_root);
            ReaderApp app(image_root.string(), "bookmark-image", true, true); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Books/images.epub");
            while (app.pending_frame()) app.complete_frame(true);
            app.save_progress();
            const auto save_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background(true);
                assert(std::chrono::steady_clock::now() < save_deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto saved = app.saved_record();
            assert(saved && !ribbon(app) && app.content_busy());
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            driver.close();
            while (app.pending_frame()) app.complete_frame(true);
            bool patched = false;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy() || app.content_busy() || app.pending_frame()) {
                app.poll_background();
                while (app.pending_frame()) {
                    if (app.pending_frame()->region) {
                        patched = true;
                        assert(app.pending_frame()->purpose == FramePurpose::Overlay && ribbon(app));
                    }
                    app.complete_frame(true);
                }
                assert(app.saved_record() == saved && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(patched);
            assert(ribbon(app));
            assert(!app.save_due());
            FileStore image_store(image_root.string());
            const auto list = image_store.load_bookmarks("Books/images.epub", saved->book_id, "epub-native-v1");
            assert(list.bookmarks.size() == 1 && list.bookmarks.front().anchor == saved->anchor);
            const auto rendered = app.canvas().pixels();
            const auto decodes = graphics::image_decode_count();
            for (const bool marked : {false, true}) {
                tools(driver); driver.tap(634, 50); driver.present();
                driver.close(); driver.present();
                assert(ribbon(app) == marked && app.saved_record() == saved && !app.content_busy());
                assert(graphics::image_decode_count() == decodes);
                assert(std::equal(rendered.begin() + 64 * 342, rendered.begin() + 1128 * 342,
                                  app.canvas().pixels().begin() + 64 * 342));
            }
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Open;
            request.root = image_root.string(); request.path = (image_root / "Books/images.epub").string();
            request.relative_path = "Books/images.epub"; request.content_revision = "epub-native-v1";
            ContentJob job(std::move(request));
            assert(job.start()); job.wait();
            assert(job.result.error.empty() && job.result.bookmarks.status == StoreStatus::Ok);
            assert(job.result.bookmarks.bookmarks.size() == 1 && job.result.bookmarks.bookmarks.front().anchor == saved->anchor);
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.save_busy());
            fs::remove(marks); fs::create_directory(marks);
            assert(!app.prepare_usb_transfer() && !app.save_busy());
            assert(app.status() == "书签未删除，请检查 TF 卡后重试" || app.status() == "书签未保存，请检查 TF 卡后重试" ||
                   app.status() == "书签文件已在别处修改，已重新读取，请核对当前书签");
            fs::remove(marks); write(marks, before);
            assert(app.prepare_usb_transfer());
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            fs::remove(marks); fs::create_directory(marks);
            driver.tap(205, 1140);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Error && !app.save_busy());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.view() != View::Error) {
                app.poll_background();
                while (app.pending_frame()) app.complete_frame(true);
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.status().find("书签") != std::string::npos);
            fs::remove(marks); write(marks, before);
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto count = store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size();
            const auto book_settings = root / (book + ".picopage/settings.toml");
            const bool settings_existed = fs::exists(book_settings);
            const auto settings_before = read(book_settings);
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            driver.tap(479, 1140);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Refresh && !app.save_busy());
            driver.tap(300, 660);
            assert(!app.save_busy() && store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() != count);
            while (app.pending_frame()) app.complete_frame(true);
            if (settings_existed) write(book_settings, settings_before); else fs::remove(book_settings);
        }
        if (async) {
            const auto marks_before = read(marks), backup_before = read(marks.string() + ".bak");
            const std::pair<int, View> tabs[] = {{205, View::Typography}, {479, View::Refresh}, {342, View::Sync}};
            for (const auto& tab : tabs) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-panels", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                tools(driver); driver.tap(634, 50);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_busy());
                driver.tap(tab.first, 1140);
                assert(!app.save_busy() && app.view() == tab.second);
                driver.present();
            }
            write(marks, marks_before); write(marks.string() + ".bak", backup_before);
            for (const int tab : {205, 479}) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-panel-failure", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto settings_path = root / (book + ".picopage/settings.toml");
                const auto settings_before = read(settings_path), marks_before = read(marks);
                const auto temporary = fs::path(marks.string() + ".tmp");
                fs::remove_all(temporary); fs::create_directory(temporary);
                tools(driver); driver.tap(634, 50);
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(tab, 1140);
                assert(app.view() == View::Error && !app.save_busy());
                driver.present();
                assert(app.status().find("书签未") == 0 && read(settings_path) == settings_before && read(marks) == marks_before);
                fs::remove_all(temporary);
            }
            for (const bool show_bookmarks : {false, true}) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-contents-failure", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto temporary = fs::path(marks.string() + ".tmp");
                fs::remove_all(temporary); fs::create_directory(temporary);
                tools(driver); driver.tap(634, 50);
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(68, 1140);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.view() == View::Contents);
                if (show_bookmarks) {
                    driver.tap(215, 486);
                    while (app.pending_frame()) app.complete_frame(true);
                }
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (app.view() != View::Error) {
                    app.poll_background();
                    while (app.pending_frame()) app.complete_frame(true);
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(app.status().find("书签未") == 0);
                fs::remove_all(temporary);
            }
        }
        {
            const auto external_root = card / (async ? "BookmarkExternalAsync" : "BookmarkExternalSync");
            fs::create_directories(external_root / "Books");
            fs::copy_file(fixtures / "long-chapter.epub", external_root / book);
            FileStore external(external_root.string());
            for (const bool adding : {true, false}) {
                use_unified_footer_layout(external_root);
                ReaderApp app(external_root.string(), "bookmark-external", async, async); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto identity = app.saved_record()->book_id;
                auto base = external.load_bookmarks(book, identity, "epub-native-v1");
                std::vector<Bookmark> replacement;
                auto next = base.next_sequence;
                if (adding) {
                    Bookmark bookmark; bookmark.sequence = next++; bookmark.anchor = app.saved_record()->anchor;
                    replacement.push_back(bookmark);
                }
                BookmarkList committed;
                assert(external.save_bookmarks(book, identity, "epub-native-v1", base, replacement, next, committed) == StoreStatus::Ok);
                tools(driver); driver.tap(634, 50); driver.present();
                assert(app.status() == "书签文件已在别处修改，已重新读取，请核对当前书签");
                assert(external.load_bookmarks(book, identity, "epub-native-v1").bookmarks.size() == (adding ? 1u : 0u));
                driver.close(); driver.present();
                assert(ribbon(app) == adding);
            }
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            const auto temporary = fs::path(marks.string() + ".tmp");
            fs::remove_all(temporary); fs::create_directory(temporary);
            tools(driver); driver.tap(634, 50);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.show_power_menu()); driver.present();
            driver.tap(100, 1100); driver.present();
            fs::remove_all(temporary);
            assert(read(marks) == before && app.view() == View::Tools);
            driver.tap(634, 50); driver.present();
            assert(app.status() == "已删除本页书签" || app.status() == "已加书签");
            assert(app.prepare_usb_transfer());
        }
        {
            write(root / (book + ".picopage/settings.toml"), "schema_version = 1\n[reader]\nfont_size_px = 30\n");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            for (int i = 0; i < 6; ++i) step(driver, Input::K3);
            bookmark_list(driver);
            driver.tap(300, 578 + 112);
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == marked && ribbon(app));
        }
        const auto original = read(marks);
        {
            write(marks, "{damaged");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book);
            assert(app.status() == "书签文件无法读取，已保留原文件；阅读进度不受影响");
            driver.present();
            bookmark_list(driver);
            driver.tap(300, 578); assert(!app.pending_frame() && app.view() == View::Contents);
            driver.close(); driver.present();
            tools(driver); driver.tap(634, 50); driver.present();
            assert(app.view() == View::Tools && read(marks) == "{damaged");
            driver.close(); driver.present();
            const auto before = read(progress);
            step(driver, Input::K3);
            assert(read(progress) != before && read(marks) == "{damaged");
        }
        {
            auto foreign = original;
            foreign.replace(foreign.find(id), id.size(), std::string(64, 'f'));
            write(marks, foreign);
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book);
            assert(app.status() == "书签与当前原书不符，未使用；原文件已保留");
            driver.present();
            bookmark_list(driver);
            driver.tap(300, 578); assert(!app.pending_frame() && app.view() == View::Contents);
            driver.close(); driver.present();
            assert(!ribbon(app));
            tools(driver); driver.tap(634, 50); driver.present();
            assert(read(root / (book + ".picopage/bookmarks.ffffffff.1.json")) == foreign);
            const auto list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.status == StoreStatus::Ok && list.bookmarks.size() == 1 && list.bookmarks[0].sequence == 1);
        }
    }
    fs::remove_all(card);
    std::cout << "reader app display, progress protection, typography, cover and stale network checks: passed\n";
}
