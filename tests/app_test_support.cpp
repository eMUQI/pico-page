#include "app_test_support.h"

namespace pico_page::app_test {

#ifdef PICO_PAGE_WRAP_MALLOC_TEST
std::string counted_dictionary;
std::atomic<unsigned> dictionary_preparations{0};
std::string unreadable_cover;
std::atomic<unsigned> cover_read_attempts{0};
std::atomic<unsigned> cover_read_failures{0};
std::atomic<bool> fail_wait_footer_malloc{false};
std::atomic<unsigned> failed_wait_footer_mallocs{0};
std::atomic<std::size_t> fail_next_malloc_bytes{0};
#endif

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
thread_local ino_t library_fault_inode = 0;
thread_local dev_t library_fault_device = 0;
thread_local int library_read_failure_after = -1;
thread_local int library_read_entries = 0;
thread_local bool library_dirty_errno = false;
thread_local std::string library_stat_failure_path;
thread_local int library_stat_failure = 0;
#endif

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write(const fs::path& path, const std::string& value) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << value;
    assert(output.good());
}

void use_unified_footer_layout(const fs::path& card) {
    const auto path = card / "PicoPage/settings.toml";
    auto config = fs::exists(path) ? read(path) : std::string("schema_version=1\n");
    const std::string keys = "fullscreen_reading=false\noriginal_epub=false\n";
    if (config.find(keys) != std::string::npos) return;
    const std::string header = "[reader]\n";
    const auto reader = config.find(header);
    if (reader != std::string::npos) config.insert(reader + header.size(), keys);
    else config += "\n" + header + keys;
    write(path, config);
}

void opened(ReaderApp& app, const std::string& book) {
    assert(app.open_book(book));
    if (app.view() == View::Loading && app.pending_frame()) app.complete_frame(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    unsigned spins = 0;
    while (!app.pending_frame() && app.view() == View::Loading && app.content_busy()) {
        app.poll_background();
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
}

int dictionary_panel_top(const ReaderApp& app) {
    for (int y = 0; y < 1216; ++y) if (app.canvas().pixel(0, y) == 1) return y;
    assert(false);
    return 0;
}

bool same_outside_source_row(const std::vector<std::uint8_t>& shown, const std::vector<std::uint8_t>& expected) {
    if (shown.size() != expected.size()) return false;
    for (std::size_t index = 0; index < shown.size(); ++index) {
        const auto y = index / 342;
        if ((y <= 1056 || y >= 1128) && shown[index] != expected[index]) return false;
    }
    return true;
}

bool can_hold(const ReaderApp& app, int control) {
    const auto bounds = app.control_bounds_for_test(control);
    return bounds && app.can_long_press_at(bounds->x + bounds->width / 2, bounds->y + bounds->height / 2);
}

bool choice_marked(const ReaderApp& app, int control) {
    const auto bounds = app.control_bounds_for_test(control);
    return bounds && app.canvas().pixel(52, bounds->y + bounds->height / 2) == 1;
}

bool toc_row_located(const ReaderApp& app, std::size_t index) {
    const auto row = app.control_bounds_for_test(Control::TocBase + static_cast<int>(index));
    if (!row) return false;
    const int middle = row->y + row->height / 2;
    const auto ink = [&](int y) {
        for (int x = 4; x < 30; ++x) if (app.canvas().pixel(x, y) < 8) return true;
        return false;
    };
    return ink(middle - 8) && ink(middle + 8);
}

std::uint8_t card_cover_pixel(const ReaderApp& app, int entry, int x, int y) {
    const auto bounds = app.control_bounds_for_test(Control::EntryBase + entry);
    assert(bounds);
    return app.canvas().pixel(bounds->x + 18 + x, bounds->y + 6 + y);
}

bool sleep_frame(ReaderApp& app) {
    if (!app.begin_sleep()) return false;
    if (app.pending_frame()) app.complete_frame(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    unsigned spins = 0;
    while (!app.prepare_sleep()) {
        if (!app.sleep_pending()) return false;
        app.poll_background();
        if (app.pending_frame()) {
            app.complete_frame(true);
            spins = 0;
        }
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
    assert(!app.sleep_pending());
    return true;
}

std::vector<std::uint8_t> footer_pixels(const ReaderApp& app, int left, int right) {
    std::vector<std::uint8_t> pixels;
    for (int y = 1128; y < 1216; ++y)
        for (int x = left; x < right; ++x) pixels.push_back(app.canvas().pixel(x, y));
    return pixels;
}

void shot(const char* name, const ReaderApp& shown) {
    const char* folder = std::getenv("PICO_PAGE_UI_SHOTS");
    if (!folder) return;
    fs::create_directories(folder);
    std::ofstream file(fs::path(folder) / (std::string(name) + ".pgm"), std::ios::binary);
    file << "P5\n684 1216\n255\n";
    for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x) file.put(static_cast<char>(shown.canvas().pixel(x, y) * 17));
    assert(file.good());
}

void Driver::key(Input key) {
    ++sequence;
    app.input({{sequence, Phase::Begin, key}, false, 0, 0});
    app.input({{sequence, Phase::End, key}, false, 0, 0});
}

std::pair<int, int> ControlTap::center(const ReaderApp& app) const {
    const auto bounds = app.control_bounds_for_test(id);
    if (!bounds) {
        std::cerr << "Missing control " << id << " at line " << line << " view=" << static_cast<int>(app.view()) << '\n';
        std::abort();
    }
    return {bounds->x + bounds->width / 2, bounds->y + bounds->height / 2};
}

void Driver::tap(ControlTap control) {
    const auto [x, y] = control.center(app);
    tap(x, y);
}

void Driver::hold(ControlTap control) {
    const auto [x, y] = control.center(app);
    hold(x, y);
}

std::pair<int, int> Driver::key_center(const std::string& label) const {
    const auto bounds = app.key_bounds_for_test(label);
    assert(bounds);
    return {bounds->x + bounds->width / 2, bounds->y + bounds->height / 2};
}

void Driver::type_key(const std::string& label) {
    const auto [x, y] = key_center(label);
    tap(x, y);
}

void Driver::tap(int x, int y) {
    ++sequence;
    app.input({{sequence, Phase::Begin, Input::TouchCenter}, true, x, y});
    app.input({{sequence, Phase::End, Input::TouchCenter}, true, x, y});
}

void Driver::drag(int x, int y, AppInput::TouchBounds bounds) {
    ++sequence;
    AppInput input{{sequence, Phase::Begin, Input::TouchCenter}, true, x, y};
    input.touch_bounds = bounds;
    app.input(input);
    input.event.phase = Phase::End;
    app.input(input);
}

void Driver::swipe(bool next, int x, int y, bool queued) {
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

void Driver::hold(int x, int y) {
    ++sequence;
    app.input({{sequence, Phase::Begin, Input::TouchCenter}, true, x, y, false, true});
    app.input({{sequence, Phase::End, Input::TouchCenter}, true, x, y, false, true});
}

void Driver::input_during_refresh(Input key, bool touch, int x, int y) {
    ++sequence;
    app.input({{sequence, Phase::Begin, key}, touch, x, y, true});
    app.input({{sequence, Phase::End, key}, touch, x, y, true});
}

void Driver::present_at(int line) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    unsigned spins = 0;
    while (!app.pending_frame() && ((app.view() == View::Loading && app.content_busy()) ||
                                    std::string_view(app.background_state()) == "library-scan")) {
        app.poll_background();
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
    if (!app.pending_frame()) { std::cerr << "No frame to present at line " << line << '\n'; std::abort(); }
    while (app.pending_frame()) {
        while (app.pending_frame()) {
            spins = 0;
            while (!app.prepare_frame()) {
                assert(std::chrono::steady_clock::now() < deadline);
                poll_pause(spins);
            }
            if (frame_observer) frame_observer(*app.pending_frame());
            app.complete_frame(true);
        }
        if (app.save_due()) app.save_progress();
        spins = 0;
        while (app.save_busy()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            poll_pause(spins);
        }
    }
    spins = 0;
    while (std::string_view(app.background_state()) == "library-scan") {
        app.poll_background();
        if (app.pending_frame()) {
            assert(app.prepare_frame());
            if (frame_observer) frame_observer(*app.pending_frame());
            app.complete_frame(true);
            spins = 0;
        }
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
    if (app.view() == View::Onboarding) {
        tap(app.control_bounds_for_test(Control::OnboardingNext) ? Control::OnboardingNext : Control::OnboardingFinish);
        assert(app.pending_frame());
        present_at(line);
    }
}

void Driver::complete_content() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    unsigned spins = 0;
    while (app.content_busy() || std::string_view(app.background_state()) == "library-scan") {
        app.poll_background();
        if (app.pending_frame()) {
            present();
            spins = 0;
        }
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
}

void Driver::present_pagination_footer() {
    const auto& frame = app.pending_frame();
    assert(frame && frame->purpose == FramePurpose::Overlay && frame->refresh == RefreshIntent::Content &&
           frame->changed_pixels_only && frame->preserves_input_targets && frame->region);
    const auto& region = *frame->region;
    assert(region.x == 0 && region.y == 1128 && region.width == 540 && region.height == 88);
    present();
}

void Driver::close() {
    if (app.view() == View::Tools) tap(Control::Dismiss);
    else if (app.view() == View::Typography) {
        tap(Control::Back);
    }
    else if (app.view() == View::Contents) tap(Control::Back);
    else if (app.view() == View::Refresh) tap(Control::Back);
    else if (app.view() == View::Sync) {
        tap(app.control_bounds_for_test(Control::Back) ? Control::Back : Control::SyncStay);
    }
    else if (app.view() == View::Error || app.view() == View::Confirmation || app.view() == View::UsbTransfer)
        tap(app.control_bounds_for_test(Control::UsbCancel) ? Control::UsbCancel : Control::Back);
    else tap(Control::Back);
}

void Driver::refresh() {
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

void Driver::portal(PortalStatus status) {
    status.generation = app.portal_generation();
    app.show_portal(status);
}

void Driver::sync_view_at(int line) {
    tap(342, 500);
    if (app.view() != View::Tools) std::cerr << "Missing tools at line " << line << " view=" << static_cast<int>(app.view()) << "\n";
    assert(app.view() == View::Tools);
    present();
    tap(Control::Sync);
    assert(app.view() == View::Sync);
    present();
}

NetworkOperation Driver::check_remote_at(int line) {
    tap(Control::SyncCheck);
    present();
    auto request = app.take_network_request();
    if (!request) std::cerr << "Missing sync request at line " << line << "\n";
    assert(request && request->request.method == "GET");
    return *request;
}

void Driver::confirm_upload(const NetworkOperation& upload) {
    assert(upload.request.method == "PUT");
    app.complete_network(upload.id, 200, "{}", "");
    assert(!app.pending_frame() && network::live(upload.session));
    const auto readback = app.take_network_request();
    assert(readback && readback->id != upload.id && readback->request.method == "GET");
    assert(readback->session == upload.session && readback->request.body.empty());
    app.complete_network(readback->id, 200, upload.request.body, "");
    present();
    assert(std::string_view(app.sync_state()) == "uploaded" && !network::live(upload.session));
    assert(!app.take_network_request());
}

void Driver::typography() {
    tap(342, 500);
    assert(app.view() == View::Tools);
    present();
    refresh();
    tap(Control::Typography);
    assert(app.view() == View::Typography);
    present();
}

void open_contents(Driver& driver) {
    if (driver.app.view() == View::Reading) { driver.tap(342, 500); driver.present(); }
    assert(driver.app.view() == View::Tools);
    driver.tap(Control::Contents);
    driver.present();
    assert(driver.app.view() == View::Contents);
}

void jump_digits(Driver& driver, std::string_view digits) {
    for (const auto digit : digits) {
        driver.tap(Control::ContentsJumpDigit0 + digit - '0');
        driver.present();
    }
}

}

#ifdef PICO_PAGE_WRAP_MALLOC_TEST
extern "C" FILE* __real_fopen(const char*, const char*);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
    using namespace pico_page::app_test;
    if (path == counted_dictionary) ++dictionary_preparations;
    if (path == unreadable_cover) {
        ++cover_read_attempts;
        if (cover_read_failures.load() && cover_read_failures.fetch_sub(1)) { errno = EIO; return nullptr; }
    }
    return __real_fopen(path, mode);
}

extern "C" void* __real_malloc(std::size_t size);
extern "C" void* __wrap_malloc(std::size_t size) {
    using namespace pico_page::app_test;
    auto requested_failure = fail_next_malloc_bytes.load();
    if (requested_failure != 0 && requested_failure == size &&
        fail_next_malloc_bytes.compare_exchange_strong(requested_failure, 0)) return nullptr;
    constexpr std::size_t row_bytes = 342, shortest_notice = 88 * row_bytes, tallest_notice = 256 * row_bytes;
    if (size % row_bytes == 0 && size >= shortest_notice && size <= tallest_notice && fail_wait_footer_malloc.load()) {
        ++failed_wait_footer_mallocs;
        return nullptr;
    }
    return __real_malloc(size);
}
#endif

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
extern "C" dirent* __real_readdir(DIR* directory);
extern "C" dirent* __wrap_readdir(DIR* directory) {
    using namespace pico_page::app_test;
    bool target = false;
    if (library_fault_inode) {
        const int prior_errno = errno;
        struct stat info{};
        target = fstat(dirfd(directory), &info) == 0 && info.st_ino == library_fault_inode &&
                 info.st_dev == library_fault_device;
        errno = prior_errno;
    }
    if (target && library_read_failure_after >= 0 && library_read_entries >= library_read_failure_after) {
        errno = EIO;
        return nullptr;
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
    using namespace pico_page::app_test;
    if (library_stat_failure && library_stat_failure_path == path) {
        errno = library_stat_failure;
        return -1;
    }
    return __real_lstat(path, info);
}
#endif
