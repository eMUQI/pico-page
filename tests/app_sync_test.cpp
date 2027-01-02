#include "app_test_support.h"
#include "pico_page/sync.h"

namespace pico_page::app_test {

namespace {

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
    driver.tap(Control::SyncClockEnable); driver.present();
    assert(app.view() == View::Sync && !app.wifi_enabled() && !app.take_wifi_request());
    assert(app.canvas().pixels() != disabled && read(config).find("wifi_enabled=false # retain") != std::string::npos);
    fs::remove(config.string() + ".tmp");

    const auto start = [&] {
        driver.tap(app.control_bounds_for_test(Control::SyncClockEnable) ? Control::SyncClockEnable : Control::WifiClock);
        driver.present();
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
    driver.tap(300, 900);
    assert(!app.pending_frame() && app.canvas().pixels() == busy && network::live(request.cancelled));
    driver.refresh();
    assert(network::live(request.cancelled) && !app.take_wifi_request());
    driver.tap(Control::WifiClockCancel); driver.present();
    assert(!network::live(request.cancelled) && app.canvas().pixels() != busy);
    driver.tap(504, 1008);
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
    const auto first_write = std::chrono::steady_clock::now();
    app.save_clock_sync(ReaderApp::ClockSave::Idle, first_write);
    assert(!fs::exists(history) && app.canvas().pixels() == successful);
    fs::remove(history.string() + ".tmp");
    app.save_clock_sync(ReaderApp::ClockSave::Idle, first_write + std::chrono::seconds(1));
    assert(!fs::exists(history));
    app.save_clock_sync(ReaderApp::ClockSave::Idle, first_write + std::chrono::seconds(30));
    assert(store.last_clock_sync() == last);
    app.record_clock_sync(last + 1);
    fs::create_directory(history.string() + ".tmp");
    app.save_clock_sync(ReaderApp::ClockSave::Idle, first_write + std::chrono::seconds(31));
    assert(store.last_clock_sync() == last);
    fs::remove(history.string() + ".tmp");

    driver.tap(Control::WifiModeOpen); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
    request = start();
    for (int close = 0; close < 3; ++close) {
        driver.tap(Control::Back); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record() == position && !network::live(request.cancelled));
        app.complete_wifi(request.id, {}, "");
        assert(!app.pending_frame());
        driver.sync_view();
        request = start();
    }
    driver.tap(Control::Typography); driver.present();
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
    assert(sleep_frame(app) && store.last_clock_sync() == last + 1); driver.present();
    app.wake(); driver.present(); driver.complete_content();

    opened(app, "Books/note.txt"); driver.present();
    fs::remove(network);
    driver.sync_view();
    assert(!app.control_bounds_for_test(Control::SyncCheck) && !app.control_bounds_for_test(Control::WifiClock));
    assert(!app.pending_frame() && !app.take_wifi_request() && !app.take_network_request());
    driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
    driver.tap(Control::SyncSubProgress); driver.present();
    driver.tap(Control::Back); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.last_clock_sync() == last + 1);
}

static void sync_upload_readback_test(const fs::path& root, const fs::path& fixtures) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/first.epub");
    fs::copy_file(fixtures / "image-cover.epub", root / "Books/second.epub");
    write(root / "PicoPage/sync.toml", kSyncConfig);
    write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "sync-book-scope", true, true);
    Driver driver{app};
    assert(app.initialize());
    driver.present();

    const auto open_sync = [&](const char* book) {
        opened(app, book);
        driver.present();
        driver.complete_content();
        driver.sync_view();
    };
    const auto hint_pixels = [&] {
        const auto& canvas = app.canvas();
        const auto* row = canvas.data() + 800 * canvas.stride();
        return std::vector<std::uint8_t>(row, row + 140 * canvas.stride());
    };
    const auto close_sync = [&] {
        driver.close();
        driver.present();
        driver.complete_content();
    };
    const auto check = [&](const char* response) {
        const auto request = driver.check_remote();
        app.complete_network(request.id, 200, response, "");
        driver.present();
        driver.complete_content();
        return request.request.url;
    };

    open_sync("Books/first.epub");
    const auto ordinary_hint = hint_pixels();
    const auto send = [&] {
        driver.tap(Control::SyncUpload);
        driver.present();
        driver.drag(358, 1120, {320, 1120, 358, 1120});
        assert(app.view() == View::Confirmation && !app.pending_frame() && !app.take_network_request());
        driver.tap(Control::SyncConfirm);
        driver.present();
        driver.complete_content();
        auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT");
        return std::move(*upload);
    };
    const auto first_url = check("{}");
    const auto saved = app.saved_record();
    const auto offline = send();
    app.complete_network(offline.id, 0, "", "offline", LinkFailure::Other);
    driver.present();
    assert(std::string_view(app.sync_state()) == "link-failed" && !app.take_network_request());
    assert(check("{}") == first_url);
    const auto rejected = send();
    app.complete_network(rejected.id, 401, "{}", "");
    driver.present();
    assert(std::string_view(app.sync_state()) == "unauthorized" && !app.take_network_request());
    close_sync();
    driver.sync_view();
    assert(hint_pixels() == ordinary_hint && check("{}") == first_url);
    const auto upload = send();
    app.complete_network(upload.id, 202, "{}", "");
    const auto confirmation = app.take_network_request();
    assert(confirmation && confirmation->request.method == "GET" && confirmation->request.url == first_url);
    app.complete_network(confirmation->id, 0, "", "timeout");
    driver.present();
    assert(std::string_view(app.sync_state()) == "uncertain" && !app.take_network_request());
    shot("sync-retry", app);
    const auto retry = driver.check_remote();
    assert(retry.request.url == first_url);
    driver.tap(Control::SyncCancel);
    driver.present();
    assert(retry.cancelled->load());
    app.complete_network(retry.id, 200, upload.request.body, "");
    driver.present();
    assert(std::string_view(app.sync_state()) == "unchecked");
    assert(app.saved_record() == saved && !app.take_network_request());
    close_sync();
    driver.sync_view();
    const auto readback_hint = hint_pixels();
    assert(readback_hint != ordinary_hint);

    for (const char* response : {"{}", R"({"progress":"/body[1]/DocFragment[1]/body[1]/img[1].0","percentage":0})"}) {
        close_sync();
        open_sync("Books/second.epub");
        assert(check(response) != first_url);
        close_sync();
        open_sync("Books/first.epub");
        assert(hint_pixels() == readback_hint);
    }
    assert(check("{}") == first_url);
    assert(std::string_view(app.sync_state()) == "missing-upload" && !app.take_network_request());
    shot("sync-missing", app);
    close_sync();
    driver.sync_view();
    assert(hint_pixels() == ordinary_hint);

    assert(check("{}") == first_url);
    const auto replacement = send();
    app.complete_network(replacement.id, 200, "{}", "");
    const auto retained = app.take_network_request();
    assert(retained && retained->request.method == "GET" && retained->request.url == first_url);
    app.complete_network(retained->id, 200, R"({"progress":"/body[1]/DocFragment[2]/body[1]/h1[1]/text()[1].0","percentage":0})", "");
    driver.present();
    driver.complete_content();
    assert(std::string_view(app.sync_state()) == "different" && app.sync_order() == 1);
    assert(app.saved_record() == saved && !app.take_network_request());
    shot("sync-retained", app);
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
            assert(font.draw(expected, scalar, right, baseline, 4));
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
        driver.tap(Control::SyncSubClock); driver.present();
        const auto& clock = app.canvas();
        assert(app.control_bounds_for_test(Control::SyncSubProgress) && app.control_bounds_for_test(Control::WifiClock) &&
               app.control_bounds_for_test(Control::WifiSettings));
        const auto network_row = app.control_bounds_for_test(Control::WifiModeOpen);
        assert(network_row);
        assert(std::equal(progress.begin() + network_row->y * clock.stride(),
                          progress.begin() + (network_row->y + network_row->height) * clock.stride(),
                          clock.pixels().begin() + network_row->y * clock.stride()));
        const auto timezone = "UTC+12:45";
        const auto now = std::time(nullptr);
        expect_clock_text(app, clock_panel::local_date(now, 765) + " · " + timezone, 634 + above_baseline - glyph_rows / 2);
        const auto calibration = clock_panel::last_calibration(now, FileStore(root.string()).last_clock_sync(), app.language(),
                                                               *clock_time::timezone(765));
        assert((calibration.detail.find("mismatch") != std::string::npos) == (language == "en"));
        expect_clock_text(app, std::string(i18n::text(app.language(), "上次校准")) + " " + calibration.value + " · " + calibration.detail,
                          671 + above_baseline - glyph_rows / 2);
        shot(("sync-clock-" + language).c_str(), app);
        driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
        const auto last = FileStore(root.string()).last_clock_sync();
        const auto time_row = app.control_bounds_for_test(Control::WifiClock);
        assert(time_row);
        const auto local_record = clock_panel::local_date(last, 765) + " " + reading_footer::clock(last, 765);
        expect_clock_text(app, i18n::format(app.language(), "{tz} · 上次 {time}", {{"tz", timezone}, {"time", local_record}}),
                          time_row->y + time_row->height / 2 + 18 + above_baseline - glyph_rows / 2);
        shot(("wifi-timezone-" + language).c_str(), app);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
        if (language == "en") {
            const auto config = root / "PicoPage/settings.toml";
            write(config, read(config) + "\n[network]\nwifi_enabled=false\n");
            driver.close(); driver.present(); driver.sync_view();
            shot("sync-progress-disabled-en", app);
            driver.tap(Control::SyncSubClock); driver.present();
            shot("sync-clock-disabled-en", app);
            fs::remove(root / "PicoPage/network.toml");
            driver.close(); driver.present(); driver.sync_view();
            assert(!app.control_bounds_for_test(Control::SyncCheck));
            assert(app.view() == View::Sync && !app.pending_frame() && !app.take_network_request());
            driver.tap(Control::WifiSettings); driver.present();
            assert(app.view() == View::WifiSettings);
        }
    }
}

static void sync_clock_format_test() {
    constexpr std::int64_t last = 1704074400;
    const auto summary = [](std::int64_t now, std::int64_t recorded, int offset_minutes = clock_time::default_offset_minutes) {
        return clock_panel::last_calibration(now, recorded, i18n::Language::SimplifiedChinese,
                                             *clock_time::timezone(offset_minutes));
    };
    assert(summary(last, 0).value == "无记录" && summary(last, 0).detail.empty());
    assert(summary(0, last).value == "01-01 10:00" && summary(0, last).detail == "断电后需重新校准");
    assert(summary(last - 1, last, -570).value == "12-31 16:30" && summary(last - 1, last, -570).detail == "时间异常");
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


void run_font_and_image_checks(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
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
    {
        const auto root = card / "SettingsWriteFailure";
        const auto config = root / "PicoPage/settings.toml";
        write(config, "schema_version=1\n");
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings);
        fs::create_directory(config.string() + ".tmp");
        driver.tap(Control::SleepMore); driver.present();
        assert(app.view() == View::Error && app.status() == "休眠设置未保存。操作失败。");
        assert(read(config) == "schema_version=1\n");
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
        assert(app.view() == View::Reading && app.canvas().pixel(400, 102) == 1);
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
}

}

static void mapped_chapter_test(const fs::path& book) {
    EpubDocument document;
    Chapter chapter;
    Anchor anchor;
    std::string error;
    ContentJob::Request request;
    assert(document.open(book.string(), error) && document.toc().size() == 3 && document.toc()[1].fragment == "late");
    assert(document.load_chapter(0, chapter, error, ChapterLoad::Mapping, 2) && chapter.anchor_at(chapter.text.size() - 2, anchor));
    assert(sync::to_xpointer(document, chapter, anchor, 20260812, request.xpointer, error));
    request.kind = ContentJob::Kind::MapDownload; request.path = book.string();
    request.identity = document.metadata(); request.dom_version = 20260812;
    ContentJob job(std::move(request));
    assert(job.start()); job.wait();
    assert(job.result.error.empty() && job.result.mapped_anchor == anchor && job.result.mapped_toc_entry == std::optional<std::size_t>(1));
}

static void sync_displayed_position_test(const fs::path& root, const fs::path& fixtures) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
    write(root / "PicoPage/sync.toml", kSyncConfig);
    write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "sync-displayed", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/book.epub");
    const auto first = app.pending_frame()->anchor;
    app.complete_frame(true);
    const auto show = [&] {
        unsigned spins = 0;
        while (app.pending_frame()) if (app.prepare_frame()) app.complete_frame(true); else poll_pause(spins);
    };
    const auto finish_save = [&] {
        unsigned spins = 0;
        while (app.save_busy()) { app.poll_background(); show(); poll_pause(spins); }
    };
    EpubDocument document;
    std::string pointer, error;
    double fraction = 0;
    assert(document.open((root / "Books/book.epub").string(), error) &&
           sync::map_upload_position(document, first, 20260812, pointer, fraction, error));
    const auto answer = [&](const NetworkOperation& request) {
        app.complete_network(request.id, 200, "{\"progress\":\"" + pointer + "\",\"percentage\":0}", "");
        unsigned spins = 0;
        while (app.pending_frame() || app.content_busy()) { show(); app.poll_background(); poll_pause(spins); }
    };

    ContentJob::delay_starts_for_test(ContentJob::Kind::SaveProgress, std::chrono::milliseconds(300));
    app.save_progress(); assert(app.save_busy());
    ContentJob::delay_starts_for_test(ContentJob::Kind::SaveProgress, std::chrono::milliseconds{});
    driver.key(Input::K3);
    const auto second = app.pending_frame()->anchor;
    show();
    driver.tap(342, 500); show();
    driver.tap(Control::Sync); show();
    driver.tap(Control::SyncCheck); show();
    const auto unsaved = app.take_network_request();
    assert(unsaved && app.save_busy());
    finish_save();
    assert(app.saved_record()->anchor == first && second != first && app.save_due());
    answer(*unsaved);
    assert(std::string(app.sync_state()) == "different" && app.control_bounds_for_test(Control::SyncJump) &&
           app.control_bounds_for_test(Control::SyncUpload));

    driver.close(); driver.present(); driver.complete_content();
    driver.key(Input::K1); driver.present(); driver.complete_content();
    app.save_progress(); finish_save();
    assert(app.saved_record()->anchor == first && !app.save_due());
    driver.sync_view();
    answer(driver.check_remote());
    assert(std::string(app.sync_state()) == "same");
}

void run_app_sync_suite(const Context& ctx) {
    mapped_chapter_test(ctx.fixtures / "multi-part.epub");
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    const std::string& sync_config = kSyncConfig;
    run_font_and_image_checks(ctx);
    sync_clock_format_test();
    sync_clock_panel_test(card / "SyncClock", fixtures);
    sync_upload_readback_test(card / "SyncBookScope", fixtures);
    sync_displayed_position_test(card / "SyncDisplayed", fixtures);
    sync_panel_localization_test(card / "SyncLocalization", fixtures, sync_config);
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
            driver.tap(Control::SyncJump); driver.present(); driver.complete_content();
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
            driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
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
        driver.tap(Control::Import); driver.present();
        driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
        const auto network_before_clock = read(root / "PicoPage/network.toml");
        std::uint64_t cancelled_clock = 0;
        for (const std::string result : {"", "时间未校准，请检查互联网连接后重试。", "cancel", "back"}) {
            driver.tap(Control::WifiClock); driver.present();
            auto clock = app.take_wifi_request();
            assert(clock && clock->kind == WifiOperation::Kind::Clock && !clock->targets.automatic);
            assert(clock->targets.networks.size() == 1 && clock->targets.networks[0].ssid == "home");
            if (cancelled_clock) app.complete_wifi(cancelled_clock, {}, "");
            driver.key(Input::K2); driver.present();
            assert(app.view() == View::WifiSettings && !clock->cancelled->load() && !app.take_wifi_request());
            if (result == "back") {
                driver.tap(Control::Back); driver.present();
                assert(clock->cancelled->load() && app.view() == View::Import);
            } else if (result == "cancel") {
                driver.tap(Control::WifiClockCancel); driver.present(); assert(clock->cancelled->load());
                driver.tap(580, 970); assert(!app.pending_frame() && !app.take_wifi_request());
            }
            app.complete_wifi(clock->id, {}, result == "back" || result == "cancel" ? "" : result);
            if (result == "back") assert(!app.pending_frame() && app.view() == View::Import);
            else driver.present();
            assert(clock->cancelled->load());
            assert(read(root / "PicoPage/network.toml") == network_before_clock);
            cancelled_clock = clock->id;
            if (result == "back") {
                driver.tap(Control::WifiSettings); driver.present();
            }
        }
        driver.tap(Control::WifiConnect); driver.present();
        const auto before_sleep = app.take_wifi_request();
        assert(before_sleep && before_sleep->kind == WifiOperation::Kind::Connect);
        app.complete_wifi(before_sleep->id, {}, ""); driver.present();
        driver.tap(Control::WifiClock); driver.present();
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
        driver.tap(Control::WifiConnect); driver.present();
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
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present(); driver.complete_content();
        const auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT" && upload->session == query.session);
        driver.confirm_upload(*upload);
        shot("sync-confirmed", app);
        assert(!network::live(query.session) && network::live(manual->cancelled));
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view(); const auto expired = driver.check_remote();
        app.complete_network(expired.id, 200, "{}", ""); driver.present();
        network::release(expired.session);
        driver.tap(Control::SyncUpload); driver.present();
        auto refreshed = app.take_network_request();
        assert(refreshed && refreshed->request.method == "GET" && refreshed->session != expired.session);
        app.complete_network(refreshed->id, 200, "{}", ""); driver.present();
        if (async) {
            const auto saved_before_upload = app.saved_record();
            driver.tap(Control::SyncUpload); driver.present();
            assert(app.view() == View::Confirmation);
            driver.tap(Control::SyncConfirm);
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
                driver.tap(Control::PowerCancel); driver.present();
                assert(app.view() == View::Reading);
            } else if (at == CancelAt::LockFrame) {
                assert(sleep_frame(app)); driver.present();
                app.wake(false); driver.present(); driver.complete_content();
                assert(app.show_power_menu()); driver.present();
                assert(app.view() == View::PowerMenu && !app.take_wifi_request());
                driver.tap(Control::PowerCancel); driver.present();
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
        assert(!app.control_bounds_for_test(Control::SyncCheck) && !app.pending_frame());
        driver.tap(Control::SyncEnable); driver.present();
        auto allowed = app.take_network_request();
        assert(allowed && app.wifi_enabled() && allowed->request.method == "GET");
        app.complete_network(allowed->id, 0, "", "目标网络没有取得 IP 地址。"); driver.present();
        assert(!network::live(allowed->session));
        const auto draining = driver.check_remote();
        driver.tap(Control::SyncCancel); driver.present();
        assert(draining.cancelled->load() && !network::live(draining.session));
        driver.tap(Control::ContinueOffline); driver.present(); driver.complete_content();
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
        driver.tap(Control::Back); driver.present(); driver.complete_content();
        driver.sync_view();
        driver.tap(Control::WifiModeOpen); driver.present(); assert(app.view() == View::WifiSettings);
        app.show_wifi({20, WifiPhase::Offline, "", "目标网络没有取得 IP 地址。", false}); driver.present();
        const auto failed = app.canvas().pixels();
        driver.tap(680, 600); assert(!app.pending_frame() && app.canvas().pixels() == failed);
        app.show_wifi({2, WifiPhase::Connected, "old", "", true}); assert(!app.pending_frame());
        std::vector<provision::SavedWifi> networks;
        std::optional<provision::SavedWifi> target; std::string error;
        assert(provision::load_networks(root.string(), networks, error));
        const auto phone = std::find_if(networks.begin(), networks.end(), [](const auto& n) { return n.ssid == "phone"; });
        assert(phone != networks.end());
        driver.tap(Control::WifiModeBase + static_cast<int>(phone - networks.begin())); driver.present();
        assert(provision::load_selected_network(root.string(), target, error) && target && target->ssid == "phone");
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
        auto pinned = driver.check_remote();
        assert(!pinned.targets.automatic && pinned.targets.networks.size() == 1 && pinned.targets.networks[0].ssid == "phone");
        app.complete_network(pinned.id, 0, "", "找不到名为「phone」的网络。", LinkFailure::NotNearby); driver.present();
        assert(app.view() == View::Sync && !network::live(pinned.session));
        driver.tap(Control::SyncOnceAuto); driver.present();
        auto once = app.take_network_request();
        assert(once && once->request.method == "GET" && once->targets.automatic && once->targets.networks.size() == 2);
        assert(provision::load_selected_network(root.string(), target, error) && target && target->ssid == "phone");
        app.complete_network(once->id, 0, "", "附近没有已保存的网络。", LinkFailure::NotNearby); driver.present();
        driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
        const auto last = driver.check_remote();
        app.stop_wifi(); assert(last.cancelled->load());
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
        assert(app.view() == View::Tools);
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
        const auto pages = app.book_pages();
        assert(pages && pages->total > 0);
        const auto counted = compare(second + "h1[1]/text()[1].0", "0.99");
        assert(counted.first == -1 && compare(second + "h1[1]/text()[1].0", "0.01") == counted);

        driver.sync_view();
        const auto initial = driver.check_remote();
        app.complete_network(initial.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present();
        driver.tap(Control::SyncConfirm); driver.present(); driver.complete_content();
        const auto upload = app.take_network_request();
        assert(upload);
        const auto& url = initial.request.url;
        const auto sent = sync::parse_remote(200, upload->request.body, url.substr(url.rfind('/') + 1));
        assert(sent.status == sync::RemoteStatus::Found);
        assert(sent.progress_fraction == (pages->page * 10000ULL / pages->total) / 10000.0);
        driver.confirm_upload(*upload);
        const auto baseline = *app.saved_record();
        driver.close(); driver.present(); driver.complete_content();
        driver.key(Input::K1); driver.present(); driver.complete_content();
        const auto local = *app.saved_record();
        assert(local.anchor.resource == baseline.anchor.resource && !(local.anchor == baseline.anchor));
        const auto keep_local = [&] {
            assert(app.view() == View::Reading && !app.take_network_request());
            driver.sync_view();
            assert(std::string_view(app.sync_state()) == "unchecked" && !app.take_network_request());
            const auto request = driver.check_remote();
            app.complete_network(request.id, 200, R"({"progress":"/body/DocFragment[1]/body/h1/text().0","percentage":0.99})", "");
            driver.present(); driver.complete_content();
            assert(std::string_view(app.sync_state()) == "different" && app.sync_order() == -1);
            driver.tap(Control::SyncStay); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && *app.saved_record() == local && !app.take_network_request());
        };
        keep_local();
        assert(sleep_frame(app)); driver.present();
        app.wake(); driver.present(); driver.complete_content();
        assert(*app.saved_record() == local && !app.take_wifi_request() && !app.take_network_request());
        keep_local();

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
        auto account = sync_config;
        if (async) account.replace(account.find("example.invalid"), std::string_view("example.invalid").size(),
                                   "sync.crosspointreader.com");
        write(root / "PicoPage/sync.toml", account);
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
            driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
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
            driver.tap(Control::Back); driver.present(); driver.complete_content();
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
            driver.tap(Control::SyncUpload); driver.present();
            driver.drag(358, 1120, {320, 1120, 358, 1120});
            assert(app.view() == View::Confirmation && !app.pending_frame() && !app.take_network_request());
            driver.tap(Control::SyncConfirm); driver.present();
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
        if (async) {
            assert(sent->request.body.find(R"("title":"Pico Page 合成位置样本")") != std::string::npos);
            assert(sent->request.body.find(R"("language":"zh-CN")") != std::string::npos);
            assert(sent->request.body.find("table.epub") == std::string::npos);
        } else {
            assert(sent->request.body.find("metadata") == std::string::npos);
        }
        driver.confirm_upload(*sent);

        const std::string image_position = "/body[1]/DocFragment[1]/body[1]/img[1].0";
        opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        const auto cover = *app.saved_record();
        assert(cover.anchor.node == "/html[1]/body[1]/img[1]" && cover.anchor.offset == 0);
        upload();
        sent = app.take_network_request();
        assert(sent && sent->request.method == "PUT" && sent->request.body.find(image_position) != std::string::npos);
        network::release(sent->session);
        app.complete_network(sent->id, 0, "", "timeout");
        const auto readback = app.take_network_request();
        assert(readback && readback->request.method == "GET" && network::live(readback->session));
        app.complete_network(readback->id, 200, R"({"progress":"/body/DocFragment[1]/body/img.0","percentage":0.5})", "");
        driver.present(); driver.complete_content();
        assert(std::string_view(app.sync_state()) == "uploaded" && !network::live(readback->session));
        driver.tap(Control::Back); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && !app.take_network_request());
        driver.sync_view();
        const auto again = driver.check_remote();
        app.complete_network(again.id, 200, R"({"progress":")" + image_position + R"(","percentage":0})", "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && std::string(app.sync_state()) == "same" && *app.saved_record() == cover);
    }
    {
        const auto root = card / "TocTitles";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "toc-titles.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Contents); driver.present();
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(28));
        const auto metrics = font.metrics();
        const int line_height = std::max(36, metrics.ascender + metrics.descender);
        const int title_height = metrics.ascender + metrics.descender + line_height;
        graphics::Canvas expected;
        const auto check_title = [&](int control, const std::u32string& first, const std::u32string& second) {
            const auto row = app.control_bounds_for_test(control);
            assert(row && row->height >= title_height + 28);
            const int top = row->y, height = row->height;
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
                for (int x = 36; x < 552; ++x)
                    if (app.canvas().pixel(x, y) != expected.pixel(x, y)) {
                        std::cerr << "TOC title mismatch at " << x << ',' << y << " top=" << top
                                  << " row=" << height << " metrics=" << metrics.ascender << ',' << metrics.descender
                                  << " advances=" << font.advance(U'甲') << ',' << font.advance(U'）') << '\n';
                        assert(false);
                    }
            for (int y = top + height - 12; y < top + height - 2; ++y)
                for (int x = 36; x < 552; ++x) assert(app.canvas().pixel(x, y) == 15);
        };
        check_title(Control::TocBase + 1, std::u32string(17, U'甲'), U"甲）？");
        check_title(Control::TocBase + 2, std::u32string(18, U'乙'), std::u32string(17, U'乙') + U"…");
        driver.refresh();
        assert(*app.saved_record() == saved);
        driver.key(Input::K3); driver.present();
        driver.key(Input::K1); driver.present();
        assert(app.view() == View::Contents && *app.saved_record() == saved);
    }
}

}
