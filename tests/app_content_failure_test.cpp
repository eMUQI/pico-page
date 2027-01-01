#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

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
    const auto step = [](ReaderApp& app, Driver& driver, int control) {
        driver.tap(control);
        if (app.pending_frame()) driver.present();
    };
    const auto step_if_enabled = [&](ReaderApp& app, Driver& driver, int control) {
        if (app.control_bounds_for_test(control)) step(app, driver, control);
    };
    const auto slide_below_button = [](Driver& driver, int control, bool return_inside) {
        using namespace platform;
        const auto bounds = driver.app.control_bounds_for_test(control);
        assert(bounds);
        const int x = bounds->x + bounds->width / 2, bottom = bounds->y + bounds->height;
        const int pressed_y = bottom - 12, outside_y = bottom + 12;
        input::ReleasedTap contact;
        const auto sequence = driver.sequence + 1;
        const Event begin{EventKind::Touch, EventPhase::Begin, sequence, x, pressed_y, 1000};
        const Event move{EventKind::Touch, EventPhase::Move, sequence, x, outside_y, 51000, x, pressed_y, x, outside_y};
        auto end = move;
        end.phase = EventPhase::End;
        end.time_us = 101000;
        if (return_inside) end.y = begin.y;
        assert(!contact.accept(begin, 1) && !contact.accept(move, 1));
        const auto tap = contact.accept(end, 1);
        assert(tap && input::released_gesture(*tap, end) == input::ReleasedGesture::Tap);
        driver.drag(tap->x, tap->y, {end.min_x, end.min_y, end.max_x, end.max_y});
    };
    const auto open_page = [&](ReaderApp& app, Driver& driver) {
        assert(app.initialize()); driver.present(); assert(app.view() == View::Library);
        driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::UpdateOpen); driver.present(); assert(app.view() == View::Update);
    };
    const auto check = [&](ReaderApp& app, Driver& driver, const std::string& body, int status = 200,
                           UpdateFailure failure = UpdateFailure::None, const std::string& detail = "") {
        driver.tap(Control::UpdateCheck); driver.present();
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
        const auto choose_language = [&](ReaderApp& app, Driver& driver, int choice, i18n::Language language) {
            step(app, driver, Control::Back);
            step(app, driver, Control::Back);
            assert(app.view() == View::Settings);
            step(app, driver, Control::LanguageTimezoneSettings);
            assert(app.view() == View::LanguageTimezoneSettings);
            step(app, driver, Control::LanguageSettings);
            assert(app.view() == View::LanguageSettings);
            step(app, driver, choice);
            assert(app.language() == language);
            step(app, driver, Control::Back);
            step(app, driver, Control::Back);
            step(app, driver, Control::UpdateOpen);
            assert(app.view() == View::Update && !app.take_update_request());
        };
        {
            ReaderApp app(card.string()); Driver driver{app};
            app.set_firmware_version("0.2.0-beta.1");
            open_page(app, driver);
            check(app, driver, manifest);
            step(app, driver, Control::UpdateNotes);
            const auto first_page = app.canvas().pixels();
            driver.key(Input::K3); driver.present();
            assert(app.canvas().pixels() != first_page);
            choose_language(app, driver, Control::LanguageEnglish, i18n::Language::English);
            step(app, driver, Control::UpdateNotes);
            driver.key(Input::K3);
            assert(!app.pending_frame());
            choose_language(app, driver, Control::LanguageVietnamese, i18n::Language::Vietnamese);
        }
        ReaderApp reboot(card.string()); Driver driver{reboot};
        reboot.set_firmware_version("0.2.0-beta.1");
        open_page(reboot, driver);
        assert(reboot.language() == i18n::Language::Vietnamese && !reboot.take_update_request());
        step(reboot, driver, Control::UpdateNotes);
        const auto cached_first_page = reboot.canvas().pixels();
        driver.key(Input::K3); driver.present();
        assert(reboot.canvas().pixels() != cached_first_page);
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_layout_supported(false);
        open_page(app, driver);
        step_if_enabled(app, driver, Control::UpdateCheck);
        assert(!app.update_busy() && !app.take_update_request());
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.1");
        open_page(app, driver);
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache));
        check(app, driver, "", 0, UpdateFailure::Link, "找不到网络「home」。");
        check(app, driver, "not found", 404);
        check(app, driver, "{\"manifest\":2,\"board\":\"other\"}", 200, UpdateFailure::None);
        check(app, driver, update_manifest("0.2"), 200, UpdateFailure::None);
        check(app, driver, "", 0, UpdateFailure::Internet, "无法解析更新服务器的地址");
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache));
        driver.tap(Control::UpdateCheck); driver.present(); assert(app.update_busy());
        driver.tap(Control::UpdateCancel); driver.present(); assert(!app.update_busy() && !app.take_update_request());
        driver.tap(Control::UpdateCheck); driver.present();
        auto held = app.take_update_request(); assert(held);
        driver.tap(Control::UpdateCancel); driver.present();
        assert(app.update_busy() && !network::live(held->cancelled));
        step_if_enabled(app, driver, Control::UpdateCancel); assert(app.update_busy());
        app.complete_update(held->id + 1, UpdateFailure::None, 200, update_manifest("0.2.0-beta.2"), "");
        assert(app.update_busy() && !app.pending_frame());
        app.complete_update(held->id, UpdateFailure::None, 200, update_manifest("0.2.0-beta.2"), "");
        driver.present(); assert(!app.update_busy() && !fs::exists(root / "PicoPage/cache" / update::state_cache));

        check(app, driver, update_manifest("0.2.0-beta.2", update::progress_schema,
              "## 新增\\n" + [] { std::string items; for (int i = 0; i < 60; ++i) items += "- 第 " + std::to_string(i) + " 项改动，说明文字较长以便换行和分屏。\\n"; return items; }()), 200, UpdateFailure::None);
        auto cached = state();
        assert(cached.manifest && cached.manifest->version == "0.2.0-beta.2" && cached.pending_to.empty());
        driver.tap(Control::UpdateNotes); driver.present();
        const auto first = app.canvas().pixels();
        driver.key(Input::K3); driver.present(); assert(app.canvas().pixels() != first);
        driver.key(Input::K1); driver.present(); assert(app.canvas().pixels() == first);
        driver.key(Input::K1); assert(!app.pending_frame());
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Update);

        const auto install_disabled = [&] {
            const auto bounds = app.control_bounds_for_test(Control::UpdateStart);
            return bounds && app.canvas().pixel(bounds->x + 20, bounds->y + 12) == 15;
        };
        step_if_enabled(app, driver, Control::UpdateStart); assert(!app.update_busy());
        assert(install_disabled());
        app.set_battery(19); step_if_enabled(app, driver, Control::UpdateStart); assert(!app.update_busy());
        assert(install_disabled());
        app.set_battery(std::nullopt, true);
        slide_below_button(driver, Control::UpdateStart, false);
        assert(!app.take_update_request() && !app.update_busy() && !app.pending_frame());
        driver.tap(Control::UpdateStart); driver.present();
        assert(app.update_busy() && !app.open_book("Books/none.epub"));
        auto download = app.take_update_request();
        assert(download && download->kind == UpdateOperation::Kind::Download && download->size == 2936012 &&
               download->url == cached.manifest->url && download->sha256 == std::string(64, 'a') &&
               download->version == "0.2.0-beta.2");
        app.update_progress(download->id, 2936012 / 2);
        assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 168);
        driver.present();
        app.update_progress(download->id, 2936012 / 2 + 4096); assert(!app.pending_frame());
        app.update_progress(download->id + 1, 2936012); assert(!app.pending_frame());
        app.update_progress(download->id, 2936012); assert(app.pending_frame() && !app.pending_frame()->region);
        driver.present();
        app.complete_update(download->id, UpdateFailure::Mismatch, 0, "", ""); driver.present();
        assert(!app.update_busy() && app.take_power_request().action == PowerAction::None);
        slide_below_button(driver, Control::UpdateRetry, true);
        assert(!app.take_update_request() && !app.update_busy() && !app.pending_frame());
        driver.tap(Control::UpdateRetry); driver.present(); assert(app.update_busy());
        download = app.take_update_request(); assert(download && download->kind == UpdateOperation::Kind::Download);
        app.stop_wifi(); if (app.pending_frame()) driver.present();
        assert(!network::live(download->cancelled) && app.update_busy());
        app.complete_update(download->id, UpdateFailure::Cancelled, 0, "", ""); driver.present();
        assert(!app.update_busy() && app.view() == View::Update);
        driver.tap(Control::UpdateStart); driver.present();
        download = app.take_update_request(); assert(download);
        app.complete_update(download->id, UpdateFailure::None, 0, "", ""); driver.present();
        driver.tap(Control::UpdateLater); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::UpdateOpen); driver.present(); assert(app.view() == View::Update);
        app.set_battery(19);
        step(app, driver, Control::UpdateRestart); assert(app.take_power_request().action == PowerAction::None);
        app.set_battery(40);
        slide_below_button(driver, Control::UpdateRestart, false);
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        slide_below_button(driver, Control::UpdateRestart, true);
        assert(app.take_power_request().action == PowerAction::None && !app.pending_frame());
        {
            const auto restart = app.control_bounds_for_test(Control::UpdateRestart);
            assert(restart);
            const int x = restart->x + restart->width / 2, y = restart->y + restart->height / 2;
            driver.drag(x, y, {x - 2, y - 2, x + 2, y + 3});
        }
        auto drained = app.take_power_request(); assert(drained.install);
        app.set_battery(std::nullopt);
        assert(!app.prepare_power(drained) && app.view() == View::Update); driver.present();
        assert(!fs::exists(root / "PicoPage/cache" / update::state_cache) || state().pending_to.empty());
        app.set_battery(std::nullopt, true);
        driver.tap(Control::UpdateRestart);
        const auto failed_install = app.take_power_request();
        assert(failed_install.install && app.prepare_power(failed_install)); driver.present();
        assert(app.complete_install_activation(false) == InstallResult::ActivationFailed); driver.present();
        assert(app.view() == View::Update && state().pending_to.empty());
        assert(app.take_power_request().action == PowerAction::None);
        step(app, driver, Control::UpdateRetry);
        const auto retry = app.take_update_request();
        assert(retry && retry->kind == UpdateOperation::Kind::Download);
        app.complete_update(retry->id, UpdateFailure::None, 0, "", ""); driver.present();

        driver.tap(Control::UpdateRestart);
        const auto power = app.take_power_request();
        assert(power.action == PowerAction::Restart && power.install && !power.without_save);
        assert(app.prepare_power(power) && app.view() == View::PowerOff); driver.present();
        assert(state().pending_to.empty() && state().pending_from.empty());
        assert(app.complete_install_activation(true) == InstallResult::Recorded);
        assert(app.close_power_files());
        cached = state();
        assert(cached.pending_from == "0.2.0-beta.1" && cached.pending_to == "0.2.0-beta.2" &&
               cached.manifest && cached.manifest->version == "0.2.0-beta.2");

    }
    const auto original = state();
    const auto record = root / "PicoPage/cache" / update::state_cache;
    const auto temporary = record.string() + ".tmp";
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.3");
        open_page(app, driver);
        check(app, driver, update_manifest("0.2.0-beta.4"));
        assert(state().pending_to.empty() && state().skipped.empty());
        app.set_battery(80);
        step(app, driver, Control::UpdateStart);
        const auto download = app.take_update_request();
        assert(download && download->kind == UpdateOperation::Kind::Download);
        app.complete_update(download->id, UpdateFailure::None, 0, "", ""); driver.present();
        driver.tap(Control::UpdateRestart);
        const auto install = app.take_power_request();
        assert(install.install && app.prepare_power(install)); driver.present();
        assert(fs::create_directory(temporary));
        assert(app.complete_install_activation(true) == InstallResult::RecordFailed);
        assert(app.view() == View::PowerOff && app.close_power_files() && state().pending_to.empty());
        assert(fs::remove(temporary));
        write(record, update::encode_state(original));
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.2");
        assert(app.initialize() && app.view() == View::Update); driver.present();
        const auto summary = app.canvas().pixels();
        driver.key(Input::K3); driver.present(); assert(app.canvas().pixels() != summary);
        assert(fs::create_directory(temporary));
        step(app, driver, Control::UpdateDismiss);
        assert(app.view() == View::Update && state().pending_to == original.pending_to);
        assert(fs::remove(temporary));
        step(app, driver, Control::UpdateDismiss);
        assert(app.view() == View::Library && state().pending_to.empty() && state().skipped.empty());
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.2");
        assert(app.initialize() && app.view() == View::Library); driver.present();
    }
    for (const auto* target : {"invalid", "0.2.0-beta.1", "0.2.0-beta.4"}) {
        auto stale = original;
        stale.pending_to = target;
        if (stale.pending_to != "0.2.0-beta.4") stale.manifest.reset();
        write(record, update::encode_state(stale));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version(stale.pending_from);
        assert(app.initialize() && app.view() == View::Library); driver.present();
        assert(state().skipped.empty());
    }
    {
        write(record, update::encode_state(original));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version(original.pending_from);
        assert(app.initialize() && app.view() == View::Update); driver.present();
        step(app, driver, Control::UpdateDismiss);
        assert(app.view() == View::Library && state().pending_to.empty() && state().skipped.empty());
        step(app, driver, Control::Settings);
        step(app, driver, Control::UpdateOpen);
        check(app, driver, update_manifest(original.pending_to));
        step(app, driver, Control::Back);
        step(app, driver, Control::StorageSettings); driver.complete_content();
        step(app, driver, Control::ClearCache); driver.complete_content();
        assert(!fs::exists(record));
        step(app, driver, Control::Back);
        step(app, driver, Control::UpdateOpen);
        check(app, driver, update_manifest(original.pending_to));
        assert(state().manifest && state().manifest->version == original.pending_to);
    }
    {
        write(record, update::encode_state(original));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version(original.pending_from);
        assert(app.initialize() && app.view() == View::Update); driver.present();
        update::State replacement;
        replacement.skipped = "0.2.0-beta.7";
        write(record, update::encode_state(replacement));
        step(app, driver, Control::UpdateSkip);
        assert(app.view() == View::Update && state().skipped == replacement.skipped);
        step(app, driver, Control::UpdateSkip);
        assert(app.view() == View::Update && state().skipped == replacement.skipped);
        step(app, driver, Control::UpdateLater);
        assert(app.view() == View::Library && state().skipped == replacement.skipped);
    }
    {
        update::State pending;
        pending.pending_from = "0.2.0-beta.1"; pending.pending_to = "0.2.0-beta.2";
        write(root / "PicoPage/cache" / update::state_cache, update::encode_state(pending));
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.1"); app.set_battery(80);
        assert(app.initialize() && app.view() == View::Update); driver.present();
        driver.tap(300, 300); driver.tap(600, 50); assert(!app.pending_frame());
        driver.key(Input::K3); assert(!app.pending_frame() && app.view() == View::Update);
        driver.drag(300, 1130, {300, 1060, 300, 1130});
        assert(!app.pending_frame() && state().skipped.empty());
        assert(fs::create_directory(temporary));
        step(app, driver, Control::UpdateSkip);
        assert(app.view() == View::Update && state().pending_to == pending.pending_to && state().skipped.empty());
        assert(fs::remove(temporary));
        step(app, driver, Control::UpdateSkip);
        assert(app.view() == View::Library && state().pending_to.empty() && state().skipped == "0.2.0-beta.2");
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::UpdateOpen); driver.present(); assert(app.view() == View::Update);
        check(app, driver, update_manifest("0.2.0-beta.2"));
        step_if_enabled(app, driver, Control::UpdateStart); assert(!app.update_busy() && state().skipped == "0.2.0-beta.2");
        check(app, driver, update_manifest("0.2.0-beta.3", update::progress_schema + 1));
        assert(state().skipped.empty());
        driver.tap(Control::UpdateStart); driver.present(); assert(!app.update_busy());
        driver.tap(Control::UpdateCancel); driver.present(); assert(!app.update_busy());
        driver.tap(Control::UpdateStart); driver.present();
        slide_below_button(driver, Control::UpdateConfirm, true);
        assert(!app.take_update_request() && !app.update_busy() && !app.pending_frame());
        driver.tap(Control::UpdateConfirm); driver.present();
        const auto download = app.take_update_request();
        assert(download && download->version == "0.2.0-beta.3");
        app.complete_update(download->id, UpdateFailure::Network, 0, "", ""); driver.present();
        driver.tap(Control::UpdateLater); driver.present(); assert(!app.update_busy() && app.view() == View::Update);
    }
    {
        ReaderApp app(root.string()); Driver driver{app};
        app.set_firmware_version("0.2.0-beta.9+g1234567.dirty"); app.set_battery(80);
        open_page(app, driver);
        const auto shown = *state().manifest;
        const auto unchanged = update_manifest(shown.version, shown.progress_schema);
        driver.tap(Control::UpdateStart); driver.present();
        auto confirm = app.take_update_request();
        assert(confirm && confirm->kind == UpdateOperation::Kind::Check);
        app.complete_update(confirm->id, UpdateFailure::None, 200, unchanged, ""); driver.present();
        assert(!app.update_busy() && !app.take_update_request());
        driver.tap(Control::UpdateConfirm); driver.present();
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
            if (!cached) check(app, driver, body);
            driver.tap(Control::UpdateStart); driver.present();
            if (cached) {
                const auto request = app.take_update_request();
                assert(request && request->kind == UpdateOperation::Kind::Check);
                app.complete_update(request->id, UpdateFailure::None, 200, body, ""); driver.present();
            }
            if (formats) {
                assert(!app.update_busy() && !app.take_update_request());
                driver.key(Input::K2); assert(app.pending_frame()); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(Control::UpdateCancel); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(Control::UpdateStart); driver.present();
                assert(!app.update_busy() && !app.take_update_request());
                driver.tap(Control::UpdateConfirm); driver.present();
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
        driver.tap(Control::UpdateStart); driver.present();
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
        driver.tap(Control::UpdateStart); driver.present();
        const auto confirm = app.take_update_request();
        assert(confirm && confirm->kind == UpdateOperation::Kind::Check);
        app.complete_update(confirm->id, UpdateFailure::Network, 0, "", ""); driver.present();
        assert(!app.update_busy() && !app.take_update_request());
        const auto failed = app.canvas().pixels();
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::UpdateOpen); driver.present(); assert(app.view() == View::Update && app.canvas().pixels() == failed);
        driver.tap(Control::UpdateStart); driver.present();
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
            driver.tap(Control::WifiSettings); driver.present();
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
                if (notes) { driver.tap(Control::UpdateNotes); driver.present(); assert(app.view() == View::Update); }
                driver.tap(Control::UpdateStart); driver.present();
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
        step_if_enabled(app, driver, Control::UpdateStart); assert(!app.update_busy());
        check(app, driver, update_manifest("0.3.0", update::progress_schema - 1));
        assert(state().manifest->version == "0.3.0");
        step_if_enabled(app, driver, Control::UpdateStart); assert(!app.update_busy());
    }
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
    request.path = (fixtures / "split-idat.epub").string();
    EpubDocument document; std::string error;
    assert(document.open(request.path, error)); request.identity = document.metadata();
    request.layout.width = 684; request.layout.height = 1216;
    request.page.images.push_back({0, 0, 0, 684, 1216, "EPUB/cover.png"});
    fs::remove(path);
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    const auto before_decoding = graphics::image_decode_count();
    fail_next_malloc_bytes = 684 * sizeof(std::uint16_t);
    ContentJob low_memory(request); assert(low_memory.start()); low_memory.wait();
    assert(fail_next_malloc_bytes == 0 && graphics::image_decode_count() == before_decoding + 1);
    assert(low_memory.result.failed_images == std::vector<std::size_t>{0} && !fs::exists(path));
#endif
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

static void body_font_recovery_test(const fs::path& root, const fs::path& font, bool reopenable) {
    const auto path = root / "Fonts/LXGWWenKai-Regular.ttf";
    fs::create_directories(path.parent_path());
    fs::copy_file(font, path);
    std::string text;
    for (int i = 0; i < 25; ++i) text += "正文\n";
    write(root / "Books/test.txt", text + "摧\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "font-recovery", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/test.txt"); driver.present();
    const auto first = app.saved_record();
    const auto first_page = app.canvas().pixels();
    assert(first);
    fs::resize_file(path, 0);
    fs::rename(path, root / "expired.ttf");
    if (reopenable) fs::copy_file(font, path);
    driver.key(Input::K3);
    if (!reopenable) {
        driver.present();
        assert(app.view() == View::Error && app.saved_record() == first);
        assert(app.status().find("F06") != std::string::npos);
        fs::copy_file(font, path);
        driver.tap(Control::Back); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == first_page);
        driver.key(Input::K3);
    }
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
    assert(app.saved_record() == first);
    driver.present();
    assert(app.view() == View::Reading && app.canvas().pixels() != first_page);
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
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    const auto original_canvas = canvas.pixels();
    for (const auto allocation_bytes : {6 * sizeof(std::uint16_t), 684 * sizeof(std::uint16_t)}) {
        fail_next_malloc_bytes = allocation_bytes;
        assert(!graphics::render_image(canvas, bytes, 0, 0, 684, 1216, error, false, {}, &failure));
        assert(fail_next_malloc_bytes == 0 && failure == Failure::OutOfMemory && content_failure_is_retryable(failure));
        assert(canvas.pixels() == original_canvas);
    }
#endif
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


}

void run_app_content_failure_suite(const Context& ctx) {
    body_font_recovery_test(ctx.card / "FontRecovery", ctx.font, true);
    body_font_recovery_test(ctx.card / "FontUnavailable", ctx.font, false);
    body_image_cache_checks(ctx.card / "body-image-cache", ctx.fixtures);
    content_failure_test(ctx.card / "ContentFailure", ctx.fixtures);
    update_test(ctx.card / "Update");
}

}
