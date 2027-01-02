#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

bool shows_sleep_cover(const ReaderApp& app) {
    return app.canvas().pixel(150, 300) == 0 && app.canvas().pixel(150, 600) == 5 && app.canvas().pixel(50, 100) == 15;
}

bool shows_filled_sleep_cover(const ReaderApp& app) {
    return app.canvas().pixel(50, 100) == 0 && app.canvas().pixel(50, 900) == 5 && app.canvas().pixel(20, 1100) == 1;
}

bool shows_library_illustration(const ReaderApp& app) {
    return app.canvas().pixel(276, 334) == 1 && app.canvas().pixel(260, 483) == 1 && app.canvas().pixel(300, 700) == 15;
}

void turn_until_loading(ReaderApp& app, Driver& driver) {
    for (int turns = 0; turns < 20; ++turns) {
        driver.key(Input::K3);
        if (!app.pending_frame() && app.content_busy()) return;
        driver.present(); driver.complete_content();
    }
    assert(!"no chapter load started");
}

void run_sleep_worker_checks(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    {
        const auto root = card / "WakeCard";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "wake-card", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        assert(sleep_frame(app)); driver.present();
        const auto config = root / "PicoPage/settings.toml";
        const auto original = read(config);
        fs::rename(root, card / "OldCard");
        write(config, "schema_version=1\n[onboarding]\ndone=true\n");
        const auto replacement = read(config);
        app.card_unavailable(CardIssue::Unreadable); driver.present();
        assert(app.view() == View::Library && !app.content_busy());
        driver.tap(Control::Settings); driver.present();
        assert(app.view() == View::Settings);
        shot("wake-card-settings", app);
        driver.tap(340, 640); driver.tap(600, 750); driver.tap(500, 1120);
        assert(!app.pending_frame() && app.auto_sleep_minutes() == 10);
        driver.tap(Control::Help); driver.present(); assert(app.view() == View::Help);
        driver.tap(Control::HelpPageBase); driver.present(); driver.tap(Control::OnboardingReplay); assert(app.view() == View::Onboarding && app.prepare_frame());
        app.complete_frame(true);
        driver.tap(Control::LanguageEnglish); assert(app.pending_frame() && app.prepare_frame()); app.complete_frame(true);
        assert(app.language() == i18n::Language::SimplifiedChinese);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Help);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
        assert(sleep_frame(app)); driver.present(); app.wake(); driver.present();
        assert(app.view() == View::Settings && !app.open_book("Books/book.epub") && !app.prepare_usb_transfer());
        driver.tap(Control::PowerMenu); driver.present(); assert(app.view() == View::PowerMenu);
        driver.tap(Control::PowerRestart);
        const auto request = app.take_power_request();
        assert(request.action == PowerAction::Restart && app.prepare_power(request));
        driver.present();
        assert(read(config) == replacement && read(card / "OldCard/PicoPage/settings.toml") == original);
    }
    for (const std::string screen : {"cover", "reading", "simple"}) {
        const auto root = card / ("SleepWhileLoading-" + screen);
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        write(root / "PicoPage/settings.toml", read(root / "PicoPage/settings.toml") + "[power]\nsleep_screen = \"" + screen + "\"\n");
        ReaderApp app(root.string(), "sleep-loading", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        turn_until_loading(app, driver);
        auto shown = *app.saved_record();
        assert(app.begin_sleep());
        if (app.pending_frame()) app.complete_frame(true);
        while (!app.prepare_sleep()) assert(app.sleep_pending());
        app.complete_frame(true);
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && *app.saved_record() == shown);
        turn_until_loading(app, driver); app.poll_background();
        assert(app.begin_sleep());
        if (app.pending_frame()) app.complete_frame(true);
        const bool prepared = app.prepare_sleep();
        const bool load_kept = app.content_busy();
        if (prepared) { app.complete_frame(true); app.wake(false); } else app.cancel_sleep();
        if (app.pending_frame()) driver.present();
        app.poll_background(); driver.complete_content();
        assert(app.view() == View::Reading && (app.saved_record()->anchor != shown.anchor) == load_kept);
        if (load_kept) { driver.key(Input::K1); driver.present(); driver.complete_content(); }
        turn_until_loading(app, driver); app.poll_background();
        shown = *app.saved_record();
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        shot(("sleep-loading-" + screen).c_str(), app);
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && *app.saved_record() == shown);
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        app.wake(); driver.present();
        assert(app.view() == View::Library);
    }
    {
        const auto root = card / "CancelSleepWhileLoading";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-cancel-loading", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto step = [&] {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        const auto cancel_while_preparing_cover = [&] {
            turn_until_loading(app, driver); app.poll_background();
            assert(app.begin_sleep()); driver.present();
            while (std::string(app.background_state()) != "sleep-cover") { assert(!app.prepare_sleep()); step(); }
            app.cancel_sleep();
        };
        const auto finish_load = [&] {
            if (app.pending_frame()) driver.present();
            app.poll_background();
            driver.complete_content();
        };
        const auto shown = *app.saved_record();
        cancel_while_preparing_cover();
        finish_load();
        assert(app.view() == View::Reading && *app.saved_record() == shown);

        cancel_while_preparing_cover();
        assert(app.show_power_menu());
        while (app.view() != View::PowerMenu) {
            if (app.pending_frame()) driver.present();
            app.poll_background(); step();
        }
        driver.present(); app.poll_background(); driver.tap(Control::PowerCancel); driver.present();
        finish_load();
        assert(app.view() == View::Reading && *app.saved_record() == shown);

        turn_until_loading(app, driver); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor != shown.anchor);
    }
    {
        const auto root = card / "CancelSleepFromImage";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-flow.epub", root / "Books/book.epub");
        write(root / "PicoPage/settings.toml", "schema_version = 1\n[power]\nsleep_screen = \"cover\"\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-cancel-image", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        const auto shown = *app.saved_record();
        const auto body = app.canvas().pixels();
        driver.hold(120, 500); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixels() != body);
        assert(app.begin_sleep()); driver.present();
        unsigned spins = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::string(app.background_state()) != "sleep-cover") {
            assert(std::chrono::steady_clock::now() < deadline && !app.prepare_sleep());
            poll_pause(spins);
        }
        app.cancel_sleep();
        if (app.pending_frame()) driver.present();
        app.poll_background(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixels() == body && *app.saved_record() == shown);
    }
    {
        const auto root = card / "CancelSleepFromSync";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        write(root / "PicoPage/sync.toml", kSyncConfig);
        write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-cancel-sync", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        driver.sync_view();
        const auto query = driver.check_remote();
        app.complete_network(query.id, 200, R"({"progress":"/body[1]/DocFragment[2]/body[1]/h1[1]/text()[1].0","percentage":0.5})", "");
        driver.present(); driver.complete_content();
        assert(std::string(app.sync_state()) == "different" && app.control_bounds_for_test(Control::SyncJump));
        assert(app.begin_sleep()); driver.present();
        app.stop_wifi(true); app.cancel_sleep(); driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && std::string(app.sync_state()) == "unchecked");
        assert(!app.control_bounds_for_test(Control::SyncJump) && app.control_bounds_for_test(Control::SyncCheck));
    }
    {
        const auto root = card / "SleepSaveFailure";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-save", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        driver.key(Input::K3);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        const auto next = app.pending_frame()->anchor;
        assert(next != saved.anchor);
        app.complete_frame(true);
        assert(app.view() == View::Reading && app.save_due());
        const auto temporary = root / "Books/book.epub.picopage/progress.json.tmp";
        fs::create_directory(temporary);
        assert(!sleep_frame(app) && *app.saved_record() == saved);
        app.cancel_sleep();
        assert(app.view() == View::Error && app.pending_frame());
        driver.present();
        driver.tap(Control::SaveRetry); driver.present();
        assert(app.view() == View::Error && app.status().find("进度未保存") != std::string::npos);
        FileStore store(root.string());
        assert(store.load_progress("Books/book.epub", saved.book_id, saved.content_revision).record == saved);
        fs::remove(temporary);
        driver.tap(Control::SaveRetry); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == next);
        assert(store.load_progress("Books/book.epub", saved.book_id, saved.content_revision).record == app.saved_record());
        assert(sleep_frame(app));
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
        driver.tap(Control::Library); driver.present();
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
        assert(shows_sleep_cover(app));
        assert(*app.saved_record() == saved);
        app.wake(); driver.present(); driver.complete_content();
        bool old_entry_written = false;
        for (const auto& entry : fs::directory_iterator(root / "PicoPage/cache/covers")) {
            if (entry.path().filename().string().find("-480x640") == std::string::npos) continue;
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
        assert(shows_sleep_cover(app));
        app.wake(); driver.present(); driver.complete_content();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto prepared_decodes = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == prepared_decodes && app.view() == View::Sleeping);
        assert(shows_sleep_cover(app));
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
        const auto sleep_without_book = [&] {
            assert(app.begin_sleep()); driver.present();
            assert(app.prepare_sleep() && !app.sleep_pending()); driver.present();
            assert(app.view() == View::Sleeping);
            assert(std::equal(default_sleep_pixels.begin(), default_sleep_pixels.begin() + 1120 * app.canvas().stride(),
                              app.canvas().pixels().begin()));
            assert(*app.saved_record() == saved);
            app.wake(); driver.present();
        };
        driver.typography();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(shows_sleep_cover(app));
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library);
        sleep_without_book();
        assert(app.view() == View::Library);
        driver.tap(Control::Settings); driver.present();
        driver.tap(Control::Refresh); driver.present();
        assert(app.view() == View::Refresh);
        driver.tap(Control::Typography); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        sleep_without_book();
        assert(app.view() == View::Settings);
        driver.tap(Control::Back); driver.present();
        assert(app.view() == View::Library);
        driver.tap(Control::Tools); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == saved);
    }
    {
        const auto root = card / "SleepCoverStyles";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/cover.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "sleep-cover-styles", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto saved_style = [&] { return FileStore(root.string()).load_settings().settings.sleep_screen; };
        const auto sleep_from_book = [&] {
            opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
            assert(sleep_frame(app)); driver.present();
            assert(app.view() == View::Sleeping);
        };
        const auto choose_style = [&](int control) {
            app.wake(); driver.present(); driver.complete_content();
            driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
            driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
            driver.tap(control); driver.present();
        };
        const auto sleep_from_settings = [&] {
            assert(sleep_frame(app)); driver.present();
            assert(app.view() == View::Sleeping && shows_library_illustration(app));
            app.wake(); driver.present();
        };
        assert(sleep_frame(app)); driver.present();
        assert(shows_library_illustration(app));
        shot("sleep-no-book", app);
        app.wake(); driver.present();
        sleep_from_book();
        assert(shows_sleep_cover(app));
        shot("sleep-cover-framed", app);
        choose_style(Control::SleepCover);
        assert(saved_style() == "cover");
        constexpr int thumbnail_x = 102, thumbnail_y = 300;
        driver.tap(thumbnail_x, thumbnail_y);
        assert(!app.pending_frame() && saved_style() == "cover");
        shot("power-settings-filled-cover", app);
        sleep_from_settings();
        sleep_from_book();
        assert(shows_filled_sleep_cover(app));
        shot("sleep-cover-fill", app);
        choose_style(Control::SleepFramedCover);
        assert(saved_style() == "framed_cover");
        sleep_from_settings();
        sleep_from_book();
        assert(shows_sleep_cover(app));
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
        assert(shows_sleep_cover(app));
    }
    {
        const auto root = card / "CancelledSleepPageCount";
        fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        fs::copy_file(ctx.font, root / "Fonts/LXGWWenKai-Regular.ttf");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "cancelled-sleep-count", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto state = [&] { return std::string(app.background_state()); };
        const auto step = [&] {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        assert(app.begin_sleep() && state() != "idle"); driver.present();
        while (state() != "sleep-cover") { assert(!app.prepare_sleep()); step(); }
        app.cancel_sleep(); driver.present();
        while (state() != "idle") {
            assert(state() != "failed");
            app.poll_background();
            if (app.pending_frame()) driver.present();
            if (app.background_due()) app.background_step();
            step();
        }
        assert(app.view() == View::Reading);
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
        driver.present(); driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == pixels);
        assert(std::string(app.background_state()) != "sleep-cover");
        const auto retry_decodes = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(graphics::image_decode_count() == retry_decodes + 1);
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(shows_sleep_cover(app));
        app.wake(); driver.present(); driver.complete_content();
        ContentJob::fail_starts_for_test(ContentJob::Kind::SleepCover, 1, ContentJob::StartFailure::InternalMemory);
        assert(app.prepare_sleep() && !app.sleep_pending()); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(!shows_sleep_cover(app));
        app.wake(); driver.present(); driver.complete_content();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(fs::is_regular_file(root / "PicoPage/cache/covers"));
        app.wake(); driver.present(); driver.complete_content();
        fs::remove(root / "PicoPage/cache/covers");
        assert(sleep_frame(app)); driver.present();
        assert(shows_sleep_cover(app));
        assert(*app.saved_record() == saved);
    }
}

void run_power_checks(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    const std::string& sync_config = kSyncConfig;
    {
        const auto home = card / "PowerMemory";
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(Control::SleepMore); driver.present();
        const auto draft = app.canvas().pixels();
        host_work::power_canvas_block_limit = 3;
        driver.tap(Control::PowerMenu);
        assert(app.view() == View::PowerSettings && app.pending_frame() && !host_work::power_canvas_live_blocks);
        assert(std::equal(draft.begin(), draft.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
        shot("power-memory-settings", app);
        driver.present();
        assert(app.canvas().pixels() == draft);
        host_work::power_canvas_block_limit = 8;
        driver.tap(Control::PowerMenu); driver.present();
        assert(app.view() == View::PowerMenu && host_work::power_canvas_live_blocks == 8);
        driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == View::PowerSettings && app.canvas().pixels() == draft && !host_work::power_canvas_live_blocks);
        driver.tap(Control::Back); driver.present();
        opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        driver.key(Input::K3);
        const auto next = app.pending_frame()->anchor;
        app.complete_frame(true);
        assert(app.save_due() && next != saved->anchor);
        const auto pixels = app.canvas().pixels();
        for (const bool delayed : {false, true}) {
            host_work::power_canvas_block_limit = 3;
            if (delayed) {
                assert(app.begin_sleep()); app.complete_frame(true);
                assert(app.show_power_menu() && app.power_menu_pending());
                app.complete_frame(true); app.poll_background();
            } else {
                assert(app.show_power_menu());
            }
            assert(!app.power_menu_pending() && app.view() == View::Reading && !host_work::power_canvas_live_blocks);
            assert(app.pending_frame() && app.pending_frame()->region && app.canvas().pixels() != pixels);
            shot("power-memory-reading", app);
            app.complete_frame(true);
            assert(app.pending_frame() && app.pending_frame()->region);
            app.complete_frame(true);
            assert(!app.pending_frame() && app.canvas().pixels() == pixels && app.save_due() && app.saved_record() == saved);
            assert(app.take_power_request().action == PowerAction::None);
            host_work::power_canvas_block_limit = 8;
            assert(app.show_power_menu() && app.view() == View::PowerMenu && host_work::power_canvas_live_blocks == 8);
            app.complete_frame(true); driver.tap(Control::PowerCancel); app.complete_frame(true);
            assert(!host_work::power_canvas_live_blocks && app.view() == View::Reading && app.canvas().pixels() == pixels);
            assert(app.save_due() && app.saved_record() == saved);
        }
        host_work::power_canvas_block_limit = -1;
        assert(app.show_power_menu() && host_work::power_canvas_live_blocks == 1);
        app.complete_frame(false);
        assert(!host_work::power_canvas_live_blocks && app.view() == View::Reading && app.canvas().pixels() == pixels);
        driver.present();
        assert(app.saved_record()->anchor == next);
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
        driver.tap(Control::PowerCancel);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == pixels && app.saved_record() == before);
        driver.typography();
        const auto draft_view = app.view(); const auto draft_pixels = app.canvas().pixels();
        assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == draft_view && app.canvas().pixels() == draft_pixels);
        assert(app.show_power_menu()); driver.present();
        const auto button = app.control_bounds_for_test(action == PowerAction::Shutdown ? Control::PowerShutdown : Control::PowerRestart);
        assert(button);
        const int left = button->x, right = left + button->width, top = button->y, bottom = top + button->height;
        const int x = left + button->width / 2, y = top + button->height / 2;
        driver.input_during_refresh(Input::TouchCenter, true, x, y);
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(x, y, {left - 1, y, x, y});
        driver.drag(x, y, {x, y, right, y});
        driver.drag(x, y, {x, top - 1, x, y});
        driver.drag(x, y, {x, y, x, bottom});
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(left - 10, y, {left - 10, y, x, y});
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        driver.drag(x, y, {x - 2, y - 2, x + 3, y + 2});
        const auto request = app.take_power_request();
        assert(request.action == action && !request.without_save && !app.pending_frame());
        assert(app.take_power_request().action == PowerAction::None);
        assert(app.prepare_power(request));
        assert(app.view() == View::PowerOff && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!host_work::power_canvas_live_blocks);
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
        assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerShutdown);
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
            driver.tap(Control::PowerForce);
            const auto request = app.take_power_request();
            assert(request.action == PowerAction::Shutdown && request.without_save);
            assert(app.prepare_power(request)); app.complete_frame(false);
            assert(app.close_power_files()); app.show_power_off_help();
            app.complete_frame(false);
            assert(app.view() == View::PowerOff && !app.pending_frame());
            assert(app.status().find("没有完整保存") != std::string::npos && app.saved_record() == previous);
            assert(!app.take_network_request());
        } else {
            driver.tap(Control::PowerCancel); driver.present();
            assert(app.view() == View::Reading && app.saved_record() == previous);
            fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
            assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerRestart);
            assert(app.prepare_power(app.take_power_request())); driver.present();
            assert(app.saved_record()->anchor != previous->anchor);
            assert(app.status().find("已保存") != std::string::npos);
        }
    }
    {
        const auto home = card / "PowerNetworkShutdown";
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        write(home / "PicoPage/sync.toml", sync_config);
        write(home / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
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
        driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == View::Sync && app.saved_record() == saved);
    }
    for (const bool upload : {false, true}) {
        const auto home = card / (upload ? "PowerSyncUpload" : "PowerSyncCandidate");
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        write(home / "PicoPage/sync.toml", sync_config);
        write(home / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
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
        if (upload) { driver.tap(Control::SyncUpload); driver.present(); }
        const auto sync_view = app.view(); const auto pixels = app.canvas().pixels();
        const auto recent = home / "PicoPage/data/last-book.txt";
        fs::rename(recent, recent.string() + ".held"); fs::create_directory(recent);
        assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerShutdown);
        assert(!app.prepare_power(app.take_power_request())); driver.present();
        driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == sync_view && app.canvas().pixels() == pixels);
        fs::remove(recent); fs::rename(recent.string() + ".held", recent);
        driver.tap(upload ? Control::SyncConfirm : Control::SyncJump); driver.present();
        if (upload) {
            const auto sent = app.take_network_request();
            assert(sent && sent->request.method == "PUT");
        } else {
            assert(app.view() == View::Reading && app.saved_record()->anchor != before->anchor);
        }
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
        driver.tap(Control::PowerCancel); driver.present();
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
}

void run_battery_checks(const Context& ctx) {
    const auto prepare = [&](const std::string& name, const char* book = "multi-part.epub") {
        const auto root = ctx.card / ("Battery-" + name);
        fs::create_directories(root / "Books");
        fs::copy_file(ctx.fixtures / book, root / "Books/book.epub");
        fs::last_write_time(root / "Books/book.epub", fs::last_write_time(ctx.fixtures / book));
        use_unified_footer_layout(root);
        return root;
    };
    {
        const auto root = prepare("Notice");
        ReaderApp app(root.string(), "battery-notice", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        app.set_battery(21); app.poll_background();
        assert(!app.pending_frame() && app.status().empty());
        app.set_battery(20); app.poll_background();
        assert(app.pending_frame() && app.status() == "电量 20%，请充电");
        driver.present(); shot("battery-notice-library", app);
        opened(app, "Books/book.epub"); driver.present(); driver.complete_content();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.status().empty());
        const auto notify = [&](int percent) {
            const auto anchor = app.saved_record()->anchor;
            const auto text = app.canvas().pixels();
            app.set_battery(percent); app.poll_background();
            assert(app.status() == "电量 " + std::to_string(percent) + "%，请充电");
            const auto& frame = app.pending_frame();
            assert(frame && frame->purpose == FramePurpose::Overlay && frame->region && frame->region->y == 1128 &&
                   frame->changed_pixels_only && frame->preserves_input_targets);
            assert(std::equal(text.begin(), text.begin() + 342 * 1128, app.canvas().pixels().begin()));
            driver.present();
            assert(app.saved_record()->anchor == anchor);
        };
        const auto silent = [&](std::optional<int> percent) {
            app.set_battery(percent); app.poll_background();
            assert(!app.pending_frame() && app.status().empty());
        };
        silent(20); silent(11); silent(std::nullopt); silent(11);
        app.set_battery(10, false, false); app.poll_background(true);
        assert(!app.pending_frame() && app.status().empty());
        notify(10); shot("battery-notice-reading", app);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        silent(10); silent(6);
        notify(5);
        const auto plugged_in = [&] {
            app.set_battery(5, true); assert(!app.pending_frame());
            app.poll_background(); assert(app.pending_frame() && app.status().empty()); driver.present();
            app.set_battery(5, true); app.poll_background(); assert(!app.pending_frame() && app.status().empty());
        };
        plugged_in();
        app.set_battery(18, false); driver.present(); app.poll_background();
        assert(app.status() == "电量 18%，请充电"); driver.present();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
        app.set_battery(9); app.poll_background();
        assert(!app.pending_frame() && app.status().empty());
        driver.key(Input::K3); driver.tap(342, 500);
        if (app.pending_frame()) driver.present();
        app.poll_background();
        assert(app.view() == View::Reading && app.status() == "电量 9%，请充电");
        driver.present();
        notify(4);
        plugged_in();
    }
    {
        const auto root = prepare("NoticeFullscreen");
        fs::remove(root / "PicoPage/settings.toml");
        write(root / "PicoPage/settings.toml", "schema_version = 1\n[onboarding]\ndone = true\n");
        ReaderApp app(root.string(), "battery-fullscreen", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content(); driver.key(Input::K3); driver.present(); driver.complete_content();
        const auto clean = app.canvas().pixels();
        for (const int percent : {20, 10}) {
            app.set_battery(percent); app.poll_background(); driver.present();
            assert(app.status() == "电量 " + std::to_string(percent) + "%，请充电" && app.canvas().pixels() != clean);
        }
        app.set_battery(10, true); app.poll_background(); driver.present();
        assert(app.status().empty() && app.canvas().pixels() == clean);
    }
    {
        const auto root = prepare("NoticeSettings");
        ReaderApp app(root.string(), "battery-settings", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
        const auto plain = footer_pixels(app, 0, 684);
        app.set_battery(20); app.poll_background();
        assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 1144);
        driver.present(); assert(footer_pixels(app, 0, 684) != plain);
        app.set_battery(20, true); app.poll_background(); driver.present();
        assert(footer_pixels(app, 0, 684) == plain);
        driver.tap(Control::Back); driver.present();
        write(root / "PicoPage/settings.toml", read(root / "PicoPage/settings.toml") + "[power]\nauto_sleep_minutes = \"soon\"\n");
        driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
        const auto problem = footer_pixels(app, 0, 684);
        assert(problem != plain);
        app.set_battery(10, false); app.poll_background();
        if (app.pending_frame()) driver.present();
        assert(footer_pixels(app, 0, 684) == problem);
    }
    const PowerRequest depleted{PowerAction::Shutdown, false, false, true};
    const auto shut_down = [&](ReaderApp& app, bool may_refresh = true) {
        unsigned spins = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app.prepare_power(depleted)) {
            assert(std::chrono::steady_clock::now() < deadline);
            if (app.pending_frame() && app.prepare_frame()) app.complete_frame(true);
            app.poll_background();
            assert(may_refresh || !app.pending_frame());
            poll_pause(spins);
        }
        assert(app.view() == View::PowerOff && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!app.prepare_power(depleted));
        app.complete_frame(true);
        assert(app.close_power_files() && !app.content_busy() && !app.save_due() && !app.take_network_request());
        assert(app.status().find("充电后开机 长按电源键") != std::string::npos);
    };
    {
        const auto root = prepare("SlowSave");
        ReaderApp app(root.string(), "battery-slow-save", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        driver.key(Input::K3);
        const auto anchor = app.pending_frame()->anchor;
        app.complete_frame(true);
        ContentJob::delay_starts_for_test(ContentJob::Kind::SaveProgress, std::chrono::milliseconds(1500));
        app.save_progress(); assert(app.save_busy());
        ContentJob::delay_starts_for_test(ContentJob::Kind::SaveProgress, std::chrono::milliseconds{});
        const auto asked = std::chrono::steady_clock::now();
        assert(!app.prepare_power(depleted));
        assert(std::chrono::steady_clock::now() - asked < std::chrono::milliseconds(700));
        assert(app.view() == View::Reading);
        shut_down(app);
        assert(app.saved_record()->anchor == anchor && app.status().find("阅读位置 已保存") != std::string::npos);
    }
    const auto position_cache = [](const fs::path& root) {
        return read(root / "PicoPage/cache" / FileStore::position_cache_name("Books/book.epub"));
    };
    std::string ordinary_position;
    for (const std::string from : {"Menu", "Reading", "Loading", "OpenMenu", "Settings", "Preparing", "Sleeping"}) {
        const auto root = prepare(from, from == "Loading" ? "valid.epub" : "multi-part.epub");
        ReaderApp app(root.string(), "battery-shutdown", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        auto anchor = app.saved_record()->anchor;
        if (from == "Loading") {
            ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(2000));
            turn_until_loading(app, driver);
            ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
            unsigned spins = 0;
            while (app.view() != View::Loading) { app.poll_background(); assert(app.content_busy()); poll_pause(spins); }
            app.complete_frame(true); app.poll_background();
            anchor = app.saved_record()->anchor;
        } else {
            driver.key(Input::K3);
            assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
            anchor = app.pending_frame()->anchor;
            app.complete_frame(true);
            assert(app.save_due() && app.saved_record()->anchor != anchor);
        }
        if (from == "Menu") {
            assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerShutdown);
            assert(app.prepare_power(app.take_power_request())); driver.present();
            ordinary_position = position_cache(root);
            continue;
        }
        if (from == "OpenMenu") { assert(app.show_power_menu()); driver.present(); }
        if (from == "Settings") {
            driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
            driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
        }
        if (from == "Preparing") {
            assert(app.begin_sleep()); app.complete_frame(true);
            app.prepare_sleep();
            app.cancel_sleep();
        }
        if (from == "Sleeping") { assert(sleep_frame(app)); driver.present(); assert(app.view() == View::Sleeping); }
        shut_down(app, from != "Loading");
        assert(app.status().find("阅读位置 已保存") != std::string::npos);
        if (from == "Reading") shot("battery-shutdown", app);
        if (from == "Reading" || from == "OpenMenu") assert(!ordinary_position.empty() && position_cache(root) == ordinary_position);
        std::string detail;
        assert(FileStore(root.string()).load_last_book(detail) == "Books/book.epub");
        ReaderApp reopened(root.string()); Driver reloaded{reopened};
        assert(reopened.initialize()); reloaded.present(); opened(reopened, "Books/book.epub"); reloaded.present();
        assert(reopened.saved_record()->anchor == anchor);
    }
    {
        const auto root = prepare("SaveFailure");
        ReaderApp app(root.string(), "battery-save", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        driver.key(Input::K3); app.complete_frame(true);
        fs::create_directory(root / "Books/book.epub.picopage/progress.json.tmp");
        shut_down(app);
        assert(app.status().find("阅读位置 没有完整保存") != std::string::npos && *app.saved_record() == saved);
    }
    {
        const auto root = prepare("NoCard");
        ReaderApp app(root.string(), "battery-card", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        app.card_unavailable(CardIssue::Removed); driver.present();
        shut_down(app);
        assert(app.status().find("阅读位置") == std::string::npos);
        shot("battery-shutdown-no-book", app);
    }
}

}

void run_app_sleep_suite(const Context& ctx) {
    run_sleep_worker_checks(ctx);
    run_power_checks(ctx);
    run_battery_checks(ctx);
}

}
