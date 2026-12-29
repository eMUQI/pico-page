#include "app_test_support.h"

namespace pico_page::app_test {
namespace {

void hold_key(Driver& driver, Input key) {
    AppInput input{{++driver.sequence, Phase::Begin, key}, false, 0, 0, false, true};
    driver.app.input(input);
    input.event.phase = Phase::End;
    input.long_press = false;
    driver.app.input(input);
}

void key_settings_test(const fs::path& root) {
    const auto path = root / "PicoPage/settings.toml";
    const std::string source = "schema_version=1\n[keys]\nk1='invalid'\nk2='none'\n";
    write(path, source);
    fs::create_directories(root / "Books");
    ReaderApp app(root.string());
    Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.tap(Control::Settings); driver.present();
    driver.tap(Control::Refresh); driver.present();
    driver.tap(Control::KeysOpen); driver.present();
    assert(app.view() == View::KeySettings && read(path) == source);
    assert(!app.has_key_hold(Input::K1) && app.has_key_hold(Input::K2));
    AppInput middle{{1, Phase::Begin, Input::K2}};
    assert(!app.is_force_refresh(middle));
    middle.long_press = true;
    assert(app.is_force_refresh(middle));
    driver.tap(300, 646);
    assert(!app.pending_frame());
    driver.tap(Control::KeyBindingBase + static_cast<int>(KeyBinding::K1Hold)); driver.present();
    assert(app.view() == View::KeyChoice);
    const auto item = [](KeyAction action) { return Control::KeyActionBase + static_cast<int>(action); };
    assert(!app.control_bounds_for_test(item(KeyAction::Next)) && choice_marked(app, item(KeyAction::None)));
    fs::create_directory(path.string() + ".tmp");
    driver.tap(item(KeyAction::Sleep)); driver.present();
    assert(!app.has_key_hold(Input::K1) && read(path) == source && choice_marked(app, item(KeyAction::None)));
    fs::remove(path.string() + ".tmp");
    driver.tap(item(KeyAction::Sleep)); driver.present();
    assert(app.has_key_hold(Input::K1) && choice_marked(app, item(KeyAction::Sleep)));
    assert(read(path).find("k1='invalid'") != std::string::npos);
    hold_key(driver, Input::K1);
    assert(app.take_sleep_request() && !app.take_sleep_request() && !app.pending_frame());
    driver.tap(Control::Back); driver.present();
    driver.tap(Control::KeyBindingBase + static_cast<int>(KeyBinding::K2)); driver.present();
    assert(!app.control_bounds_for_test(item(KeyAction::Sleep)) && choice_marked(app, item(KeyAction::None)));
    driver.key(Input::K2); assert(!app.pending_frame());
    driver.tap(item(KeyAction::Back)); driver.present();
    assert(FileStore(root.string()).load_settings().settings.keys[KeyBinding::K2] == KeyAction::Back);
    driver.key(Input::K2); driver.present();
    assert(app.view() == View::KeySettings);
    driver.tap(Control::KeysReset); driver.present();
    assert(!app.control_bounds_for_test(Control::KeysReset) && !app.has_key_hold(Input::K1));
    middle.long_press = false;
    assert(app.is_force_refresh(middle));
    assert(read(path).find("[keys]") == std::string::npos);
    driver.refresh();
}

void reading_keys_test(const fs::path& root, const fs::path& fixtures, bool async) {
    const std::string book = "Books/sub/book.epub";
    fs::create_directories(root / "Books/sub");
    fs::copy_file(fixtures / "swipe.epub", root / book);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[keys]\nk1='back'\nk2='next_page'\nk3='toolbar'\nk1_hold='home'\n");
    ReaderApp app(root.string(), "keys", true, async);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.key(Input::K1); driver.key(Input::K3);
    assert(!app.pending_frame() && app.view() == View::Library);
    driver.tap(Control::EntryBase); driver.present();
    assert(app.control_bounds_for_test(Control::Back));
    driver.key(Input::K1); driver.present();
    assert(!app.control_bounds_for_test(Control::Back));
    driver.tap(Control::EntryBase); driver.present();
    opened(app, book); driver.present();
    const auto first = app.saved_record();
    driver.key(Input::K2); app.complete_frame(true);
    assert(app.save_due() && app.saved_record() == first);
    assert(app.accepts_queued_page_turn({{0, Phase::Begin, Input::K2}}));
    for (auto key : {Input::K1, Input::K3}) {
        assert(!app.accepts_queued_page_turn({{0, Phase::Begin, key}}));
        driver.input_during_refresh(key);
    }
    driver.input_during_refresh(Input::K2);
    assert(app.pending_frame() && app.pending_frame()->page_turn_origin == PageTurnOrigin::Middle);
    app.complete_frame(true);
    driver.key(Input::K1);
    assert(app.view() == View::Library && app.saved_record()->anchor != first->anchor);
    driver.present();
    assert(app.control_bounds_for_test(Control::Back));
    driver.key(Input::K1); driver.present();
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);
    const auto resumed = app.saved_record();
    hold_key(driver, Input::K2);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
    driver.present();
    assert(app.saved_record() == resumed);
    driver.key(Input::K3); driver.present(); assert(app.view() == View::Tools);
    driver.key(Input::K2); assert(!app.pending_frame());
    driver.key(Input::K3); driver.present(); assert(app.view() == View::Reading);
    driver.key(Input::K3); driver.present();
    driver.tap(Control::Contents); driver.present();
    const auto toc = app.canvas().pixels();
    driver.key(Input::K2); driver.present();
    assert(app.view() == View::Contents && app.canvas().pixels() != toc && app.saved_record() == resumed);
    driver.key(Input::K1); driver.present(); assert(app.view() == View::Reading);
    driver.key(Input::K3); driver.present();
    driver.tap(Control::Typography); driver.present();
    hold_key(driver, Input::K1); driver.present();
    assert(app.view() == View::Library && !app.control_bounds_for_test(Control::Back));
    driver.tap(Control::EntryBase); driver.present();
    opened(app, book); driver.present();
    driver.key(Input::K2); app.complete_frame(true);
    const auto before = app.saved_record();
    const auto failed = root / (book + ".picopage/progress.json.tmp");
    fs::create_directory(failed);
    hold_key(driver, Input::K1);
    assert(app.view() == View::Error && app.saved_record() == before);
    fs::remove(failed);
    driver.present();
}

void refresh_hint_test(const fs::path& root) {
    const auto confirmation = [&](const char* name, const std::string& keys) {
        write(root / name / "PicoPage/settings.toml", "schema_version=1\n" + keys);
        ReaderApp app((root / name).string());
        Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Settings); driver.present();
        driver.tap(Control::Refresh); driver.present();
        driver.tap(Control::RefreshFast); driver.present();
        assert(app.view() == View::RefreshConfirm);
        return app.canvas().pixels();
    };
    const auto unchanged = confirmation("default", "");
    assert(confirmation("other-key", "[keys]\nk1='home'\n") == unchanged);
    assert(confirmation("middle-key", "[keys]\nk2='toolbar'\n") != unchanged);
}

void edge_swipe_test(const fs::path& root, const fs::path& fixtures) {
    fs::create_directories(root / "Books");
    for (int i = 0; i < 12; ++i)
        fs::copy_file(fixtures / "swipe.epub", root / ("Books/" + std::to_string(i) + ".epub"));
    write(root / "PicoPage/settings.toml", "schema_version=1\n[keys]\nk1='none'\nk3='none'\n");
    ReaderApp app(root.string());
    Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto library = app.canvas().pixels();
    driver.swipe(true, 683); driver.present();
    assert(app.view() == View::Library && app.canvas().pixels() != library);
    driver.swipe(false, 0); driver.present();
    assert(app.canvas().pixels() == library);
    driver.tap(Control::Settings); driver.present();
    driver.tap(Control::Refresh); driver.present();
    driver.swipe(false, 85); driver.swipe(true, 598);
    driver.swipe(true, 40); driver.swipe(false, 630);
    driver.swipe(false, 0, 480, true);
    assert(!app.pending_frame() && app.view() == View::Refresh);
    driver.swipe(false, 84); driver.present();
    assert(app.view() == View::Settings);
    driver.swipe(true, 599); driver.present();
    assert(app.view() == View::Library);
    opened(app, "Books/0.epub"); driver.present();
    const auto anchor = app.saved_record()->anchor;
    driver.swipe(true, 683); driver.present();
    assert(app.view() == View::Reading && app.saved_record()->anchor != anchor);
    driver.swipe(false, 0); driver.present();
    assert(app.view() == View::Reading && app.saved_record()->anchor == anchor);
    open_contents(driver);
    driver.swipe(true, 683); driver.present();
    assert(app.view() == View::Contents);
    driver.swipe(false, 0); driver.present();
    assert(app.view() == View::Contents);
    driver.tap(Control::Back); driver.present();
    driver.tap(342, 500); driver.present();
    driver.swipe(true, 683); driver.present();
    assert(app.view() == View::Reading && app.saved_record()->anchor == anchor);
}

void protected_keys_test(const fs::path& root, const fs::path& fixtures) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[keys]\nk1='back'\nk2='home'\nk3='toolbar'\n");
    write(root / "PicoPage/sync.toml", kSyncConfig);
    write(root / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid='home'\npassword='password'\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string());
    Driver driver{app};
    const auto protected_page = [&](View expected) {
        const auto pixels = app.canvas().pixels();
        const auto saved = app.saved_record();
        for (const auto key : {Input::K1, Input::K2, Input::K3}) driver.key(key);
        driver.swipe(false, 0);
        driver.swipe(true, 683);
        assert(app.view() == expected && !app.pending_frame() && app.canvas().pixels() == pixels);
        hold_key(driver, Input::K2);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
        driver.present();
        assert(app.view() == expected && app.saved_record() == saved && app.canvas().pixels() == pixels);
    };
    assert(app.initialize()); driver.present();
    driver.tap(Control::Settings); driver.present();
    driver.tap(Control::UpdateOpen); driver.present(); protected_page(View::Update);
    driver.tap(Control::Back); driver.present();
    driver.tap(Control::Refresh); driver.present();
    driver.tap(Control::RefreshFast); driver.present(); protected_page(View::RefreshConfirm);
    driver.tap(Control::Back); driver.present();
    driver.key(Input::K1); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::WifiSettings); driver.present();
    driver.tap(Control::WifiAdd); driver.present();
    auto scan = app.take_wifi_request(); assert(scan);
    protected_page(View::WifiSettings);
    app.complete_wifi(scan->id, {{"test", -40, false}}, ""); driver.present();
    driver.tap(Control::WifiNearbyBase); driver.present();
    driver.type_key("q"); app.poll_background(); driver.present();
    protected_page(View::TextEntry);
    driver.tap(Control::Back); driver.present();
    driver.key(Input::K2); driver.present(); assert(app.view() == View::Library);
    opened(app, "Books/book.epub"); driver.present();
    driver.sync_view();
    const auto check = driver.check_remote();
    protected_page(View::Sync);
    assert(!check.cancelled->load());
    app.complete_network(check.id, 200, "{}", ""); driver.present();
    driver.tap(Control::SyncUpload); driver.present(); protected_page(View::Confirmation);
    assert(!app.take_network_request());
    driver.close(); driver.present();
    const auto origin = app.saved_record()->anchor;
    driver.sync_view();
    const auto candidate = driver.check_remote();
    app.complete_network(candidate.id, 200, R"({"progress":"/body[1]/DocFragment[2]/body[1]/p[2]/text()[1].200","percentage":0.5})", "");
    driver.present(); driver.complete_content();
    assert(std::string_view(app.sync_state()) == "different");
    protected_page(View::Sync);
    driver.tap(Control::SyncJump); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor != origin);
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);
    driver.key(Input::K2); driver.present();
    assert(app.show_power_menu()); driver.present(); protected_page(View::PowerMenu);
    driver.tap(Control::PowerCancel); driver.present();
    driver.tap(Control::Import); driver.present();
    driver.tap(Control::WifiUpload);
    assert(app.take_portal_action() == PortalAction::Upload && app.prepare_portal());
    driver.present(); protected_page(View::Portal);
    driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
    assert(app.prepare_usb_transfer());
    app.show_usb_transfer(true, ""); driver.present(); protected_page(View::UsbTransfer);
    driver.tap(Control::UsbExit); driver.present(); protected_page(View::UsbTransfer);
    assert(app.control_bounds_for_test(Control::UsbExitConfirm));
}

}

void run_app_keys_suite(const Context& ctx) {
    key_settings_test(ctx.card / "settings");
    for (bool async : {false, true})
        reading_keys_test(ctx.card / (async ? "async" : "sync"), ctx.fixtures, async);
    protected_keys_test(ctx.card / "protected", ctx.fixtures);
    refresh_hint_test(ctx.card / "hint");
    edge_swipe_test(ctx.card / "swipe", ctx.fixtures);
}

}
