#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

static void empty_chapter_test(const fs::path& root, const fs::path& fixtures, bool async, bool original) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "linear-empty.epub", root / "Books/book.epub");
    if (!original) use_unified_footer_layout(root);
    ReaderApp app(root.string(), "empty-test", true, async);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/book.epub"); driver.present();
    assert(app.saved_record());
    const auto start = *app.saved_record();
    assert(start.anchor.resource == "EPUB/chapter1.xhtml");
    driver.key(Input::K1); driver.present();
    assert(app.view() == View::Reading && app.saved_record() == start);
    driver.tap(342, 500); driver.present();
    driver.tap(Control::Contents); driver.present();
    driver.tap(Control::TocBase); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record());
    const auto first = *app.saved_record();
    assert(first.anchor.node == "/html[1]/body[1]/p[2]/text()[1]");
    driver.frame_observer = [&](const Frame&) { assert(app.saved_record() == first); };
    driver.key(Input::K3); driver.present();
    driver.frame_observer = {};
    assert(app.view() == View::Reading && app.saved_record());
    const auto second = *app.saved_record();
    assert(second.anchor.resource == "EPUB/chapter2.xhtml");
    driver.key(Input::K3); driver.present();
    assert(app.view() == View::Reading && app.saved_record() == second);
    driver.key(Input::K1); driver.present();
    assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor == first.anchor);
    driver.tap(342, 500); driver.present();
    driver.tap(Control::Contents); driver.present();
    driver.tap(Control::TocBase + 2); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor.resource == "EPUB/chapter2.xhtml");

    driver.tap(342, 500); driver.present();
    driver.tap(Control::Library); driver.present();
    const auto resume_progress = [&] {
        assert(app.view() == View::Library && app.control_bounds_for_test(Control::Tools));
        std::vector<std::uint8_t> pixels;
        for (int y = 298; y < 346; ++y)
            for (int x = 216; x < 648; ++x) pixels.push_back(app.canvas().pixel(x, y));
        return pixels;
    };
    const auto progress = resume_progress();
    const auto resume_anchor = app.saved_record()->anchor;
    assert(app.canvas().pixel(216, 342) == 1);
    fs::copy_file(fixtures / "all-empty.epub", root / "Books/empty.epub");
    app.open_book("Books/empty.epub");
    driver.present(); driver.complete_content();
    assert(app.view() == View::Error && !fs::exists(root / "Books/empty.epub.picopage/progress.json"));
    driver.tap(Control::Back); driver.present();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    unsigned spins = 0;
    while (std::string_view(app.background_state()) == "covers") {
        app.poll_background();
        if (app.pending_frame()) driver.present();
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
    assert(resume_progress() == progress);
    driver.tap(Control::Tools); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor == resume_anchor);
}

static void network_setup_test(const fs::path& root, const fs::path& fixtures, bool async) {
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    const auto network_file = root / "PicoPage/network.toml", account_file = root / "PicoPage/sync.toml";
    ReaderApp app(root.string(), "setup-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto letter = [&](char c) { driver.type_key(std::string(1, c)); };
    const auto type = [&](const std::string& text) {
        for (const char c : text) letter(c);
        app.poll_background(); driver.present();
    };
    std::vector<provision::SavedWifi> saved; std::optional<provision::SavedWifi> pinned; std::string error;

    driver.tap(Control::Import); driver.present();
    driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
    assert(!app.control_bounds_for_test(Control::WifiConnect));
    driver.tap(300, 1136); assert(!app.pending_frame() && !app.take_wifi_request());
    driver.tap(Control::WifiAdd); driver.present();
    auto scan = app.take_wifi_request();
    assert(scan && scan->kind == WifiOperation::Kind::Scan);
    app.complete_wifi(scan->id, {{"Office-2.4", -40, false}, {"Guest", -60, true}}, ""); driver.present();
    driver.tap(Control::WifiNearbyBase); driver.present(); assert(app.view() == View::TextEntry && app.keyboard_visible());
    driver.type_key("\n"); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());

    const auto empty = app.canvas().pixels();
    driver.type_key("q");
    assert(!app.pending_frame() && app.canvas().pixels() == empty);
    {
        const auto [x, y] = driver.key_center("w");
        driver.input_during_refresh(Input::TouchCenter, true, x, y);
    }
    driver.key(Input::K1); driver.key(Input::K3);
    app.poll_background(true);
    assert(!app.pending_frame() && app.view() == View::TextEntry);
    app.poll_background();
    assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->region);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present(); assert(app.canvas().pixels() != empty);
    driver.type_key("e"); app.poll_background();
    assert(app.pending_frame() && app.pending_frame()->region->y == 104 && app.pending_frame()->region->height == 416);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present();
    driver.type_key("\n"); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());
    {
        const auto [x, y] = driver.key_center("r");
        driver.drag(x, y, {x, y, x + 90, y});
    }
    app.poll_background(); assert(!app.pending_frame());
    driver.type_key("123");
    assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 758);
    assert(app.pending_frame()->changed_pixels_only);
    driver.present();
    for (const auto* digit : {"1", "2", "3", "4", "5"}) driver.type_key(digit);
    app.poll_background(); driver.present();
    driver.type_key("abc"); driver.present();
    driver.type_key("大写");
    assert(app.pending_frame() && app.pending_frame()->changed_pixels_only);
    driver.present();
    driver.type_key("Q"); driver.present();
    driver.type_key("大写"); driver.present();
    letter('W'); driver.present();
    letter('q'); letter('z'); driver.type_key("\b");
    app.poll_background(); driver.present();
    driver.refresh();
    driver.type_key("\n"); driver.present(); assert(app.view() == View::WifiSettings);
    auto join = app.take_wifi_request();
    assert(join && join->kind == WifiOperation::Kind::Join && !join->targets.automatic && join->targets.networks.size() == 1);
    assert(join->targets.networks[0].ssid == "Office-2.4" && join->targets.networks[0].password == "qwe12345QWq");
    assert(!fs::exists(network_file));
    driver.tap(Control::WifiJoinCancel); driver.present();
    assert(app.view() == View::TextEntry && join->cancelled->load());
    app.complete_wifi(join->id, {}, ""); assert(!app.pending_frame() && !fs::exists(network_file));
    for (int i = 0; i < 4; ++i) driver.type_key("\b");
    app.poll_background(); driver.present();
    driver.type_key("\n"); assert(!app.pending_frame() && app.view() == View::TextEntry);
    driver.type_key("123"); driver.present();
    driver.type_key("5"); assert(!app.pending_frame());
    {
        const auto [x, y] = driver.key_center("\n");
        driver.input_during_refresh(Input::TouchCenter, true, x, y);
    }
    driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].password == "qwe12345");
    app.complete_wifi(join->id, {}, "无法连接「Office-2.4」，密码可能不正确。", LinkFailure::Password);
    driver.present(); assert(app.view() == View::WifiSettings && !fs::exists(network_file));
    driver.tap(Control::WifiJoinEdit); driver.present(); assert(app.view() == View::TextEntry);
    driver.type_key("\n"); driver.present();
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].password == "qwe12345");
    fs::create_directories(network_file.string() + ".tmp");
    app.complete_wifi(join->id, {}, ""); driver.present();
    assert(!network::live(join->cancelled) && !app.take_wifi_request() && !fs::exists(network_file));
    fs::remove(network_file.string() + ".tmp");
    driver.tap(Control::WifiJoinRetry); driver.present();
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].password == "qwe12345");
    app.show_wifi({1, WifiPhase::Connected, "Office-2.4", "", false}); app.poll_background();
    assert(!app.pending_frame() && !fs::exists(network_file));
    const AppInput::TouchBounds done_tap{290, 1130, 310, 1150};
    const AppInput::TouchBounds cancel_tap{290, 1030, 310, 1050};
    assert(!app.accepts_tap_during_refresh(done_tap));
    app.complete_wifi(join->id, {}, "");
    assert(!app.accepts_tap_during_refresh(done_tap));
    driver.present();
    assert(app.accepts_tap_during_refresh(done_tap) && !app.accepts_tap_during_refresh(cancel_tap));
    const auto done = app.control_bounds_for_test(Control::WifiJoinDone);
    assert(done && !app.accepts_tap_during_refresh({290, done->y - 5, 310, done->y + 50}));
    shot("wifi-joined-calibrating-zh-Hans", app);
    auto clock = app.take_wifi_request();
    assert(clock && clock->kind == WifiOperation::Kind::Clock && clock->cancelled == join->cancelled &&
           network::live(clock->cancelled) && !clock->targets.automatic && clock->targets.networks.size() == 1 &&
           clock->targets.networks[0].ssid == "Office-2.4" && clock->targets.networks[0].password == "qwe12345");
    app.show_wifi({2, WifiPhase::Clock, "Office-2.4", "", false}); app.poll_background();
    assert(!app.pending_frame());
    const auto calibrating = app.canvas().pixels();
    app.show_wifi({3, WifiPhase::Offline, "", "", false}); app.poll_background();
    assert(!app.pending_frame());
    app.record_clock_sync(std::time(nullptr));
    app.complete_wifi(clock->id, {}, "", LinkFailure::None, true); driver.present();
    assert(!network::live(clock->cancelled) && app.canvas().pixels() != calibrating &&
           app.control_bounds_for_test(Control::WifiJoinDone));
    const auto calibrated = app.canvas().pixels();
    shot("wifi-joined-calibrated-zh-Hans", app);
    assert(!app.control_bounds_for_test(Control::WifiClock) && !app.control_bounds_for_test(Control::WifiClockCancel));

    driver.tap(Control::WifiJoinDone); driver.present();
    driver.tap(Control::WifiManage); driver.present(); driver.tap(Control::WifiSavedBase); driver.present();
    driver.tap(Control::WifiUpdatePassword); driver.present(); type("qwe");
    driver.type_key("123"); driver.present(); type("12345");
    driver.type_key("\n"); driver.present();
    join = app.take_wifi_request(); assert(join && join->kind == WifiOperation::Kind::Join);
    app.complete_wifi(join->id, {}, ""); driver.present();
    clock = app.take_wifi_request();
    assert(clock && clock->kind == WifiOperation::Kind::Clock && clock->cancelled == join->cancelled);
    driver.tap(Control::WifiClockCancel); driver.present(); assert(!network::live(clock->cancelled));
    app.complete_wifi(clock->id, {}, ""); driver.present();
    driver.tap(Control::WifiClock); driver.present();
    clock = app.take_wifi_request(); assert(clock);
    app.complete_wifi(clock->id, {}, "时间未校准，请检查互联网连接后重试。"); driver.present();
    assert(app.control_bounds_for_test(Control::WifiJoinDone) && app.control_bounds_for_test(Control::WifiClock));
    assert(app.canvas().pixels() != calibrated);
    for (int y = 540; y < 1080; ++y)
        for (int x = 36; x < 648; ++x) assert(app.canvas().pixel(x, y) == 15);
    shot("wifi-joined-clock-failed-zh-Hans", app);
    driver.tap(Control::WifiClock); driver.present();
    clock = app.take_wifi_request(); assert(clock);
    assert(provision::load_networks(root.string(), saved, error) && saved.size() == 1 &&
           saved[0].ssid == "Office-2.4" && saved[0].password == "qwe12345" && saved[0].last_connected > 0);
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);

    driver.tap(Control::WifiJoinDone); driver.present(); assert(app.view() == View::WifiSettings);
    assert(app.control_bounds_for_test(Control::WifiClockCancel) && network::live(clock->cancelled));
    app.complete_wifi(clock->id, {}, "", LinkFailure::None, true); driver.present();
    const auto connect = app.control_bounds_for_test(Control::WifiConnect);
    assert(connect && !app.control_bounds_for_test(Control::WifiJoinDone));
    const AppInput::TouchBounds connect_tap{connect->x + 10, connect->y + 10, connect->x + 30, connect->y + 30};
    assert(app.accepts_tap_during_refresh(connect_tap));
    for (int y = 1000; y < connect->y; ++y)
        for (int x = 36; x < 648; ++x) assert(app.canvas().pixel(x, y) == 15);
    driver.tap(Control::WifiAdd); driver.present();
    scan = app.take_wifi_request(); assert(scan);
    app.complete_wifi(scan->id, {}, ""); driver.present();
    driver.tap(Control::WifiManualName); driver.present(); assert(app.view() == View::TextEntry);
    type("cafe");
    driver.type_key("\n"); driver.present(); assert(app.view() == View::TextEntry);
    driver.type_key("\n"); driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].ssid == "cafe" && join->targets.networks[0].password.empty());
    driver.tap(Control::WifiJoinCancel); driver.present(); assert(app.view() == View::TextEntry && join->cancelled->load());
    for (int i = 0; i < 64; ++i) letter('a');
    letter('a');
    app.poll_background(); driver.present();
    driver.type_key("\n"); driver.present(); assert(app.view() == View::WifiSettings);
    join = app.take_wifi_request();
    assert(join && join->targets.networks[0].ssid == "cafe" && join->targets.networks[0].password == std::string(64, 'a'));
    app.complete_wifi(join->id, {}, "找不到名为「cafe」的网络。", LinkFailure::NotNearby); driver.present();
    assert(provision::load_networks(root.string(), saved, error) && saved.size() == 1);
    driver.tap(Control::WifiJoinList); driver.present(); driver.tap(Control::WifiManualName); driver.present(); type("cafe");
    driver.type_key("\n"); driver.present(); driver.type_key("\n"); driver.present();
    join = app.take_wifi_request(); assert(join && join->targets.networks[0].password.empty());
    app.complete_wifi(join->id, {}, "无法连接「cafe」，密码可能不正确。", LinkFailure::Password); driver.present();
    driver.tap(Control::WifiJoinEdit); driver.present(); assert(app.view() == View::TextEntry && !app.take_wifi_request());
    driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(Control::WifiManualName); driver.present(); type("cafe");
    driver.type_key("\n"); driver.present();
    for (int i = 0; i < 64; ++i) letter('z');
    app.poll_background(); driver.present();
    driver.type_key("\n"); assert(!app.pending_frame() && app.view() == View::TextEntry && !app.take_wifi_request());
    driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present();
    assert(app.view() == View::Import);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Library);
    driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings);

    assert(!app.control_bounds_for_test(Control::AccountVerify));
    driver.tap(300, 1136); assert(!app.pending_frame() && !app.take_network_request());
    driver.tap(Control::AccountUser); driver.present(); assert(app.view() == View::TextEntry);
    type("reader");
    driver.type_key("\n"); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(Control::AccountPassword); driver.present();
    type("secret");
    driver.type_key("\n"); driver.present();
    driver.tap(Control::AccountVerify); driver.present();
    auto check = app.take_network_request();
    assert(check && check->request.method == "GET" && check->request.url == std::string(provision::default_endpoint) + "/users/auth");
    assert(check->targets.automatic && check->targets.networks.size() == 1 && check->targets.networks[0].ssid == "Office-2.4");
    const auto has_header = [&](const std::string& name, const std::string& value) {
        const auto& headers = check->request.headers;
        return std::find(headers.begin(), headers.end(), std::make_pair(name, value)) != headers.end();
    };
    assert(has_header("x-auth-key", "5ebe2294ecd0e0f08eab7690d2a6ee69") && !fs::exists(account_file));
    app.complete_network(check->id, 401, "{}", ""); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file) && !network::live(check->session));
    driver.tap(Control::AccountVerify); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 0, "", "附近没有已保存的网络。", LinkFailure::NotNearby); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file));
    driver.tap(Control::AccountVerify); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    sync::Config account;
    assert(sync::load_config(root.string(), account, error) && account.endpoint == provision::default_endpoint &&
           account.username == "reader" && account.userkey == "5ebe2294ecd0e0f08eab7690d2a6ee69" &&
           account.device_id == "setup-test");
    const auto account_bytes = read(account_file);
    const auto append_slashes = [&] {
        driver.tap(Control::AccountEndpoint); driver.present();
        driver.type_key("/"); driver.type_key("/");
        app.poll_background(); driver.present();
        driver.type_key("\n"); driver.present();
    };
    append_slashes();
    driver.tap(Control::AccountVerify); driver.present();
    check = app.take_network_request(); assert(check);
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    assert(read(account_file) == account_bytes);

    for (const int field : {Control::AccountEndpoint, Control::AccountUser}) {
        const auto require_password_after_change = [&] {
            driver.tap(field); driver.present();
            type("x");
            driver.type_key("\n"); driver.present();
            assert(app.view() == View::SyncSettings);
            assert(!app.control_bounds_for_test(Control::AccountVerify));
            driver.tap(300, 1136);
            assert(!app.pending_frame() && !app.take_network_request());
            assert(read(account_file) == account_bytes);
        };
        require_password_after_change();
        driver.tap(Control::AccountPassword); driver.present();
        type("newpassword");
        driver.type_key("\n"); driver.present();
        append_slashes();
        driver.tap(Control::AccountVerify); driver.present();
        check = app.take_network_request();
        const auto endpoint = account.endpoint + (field == Control::AccountEndpoint ? "x" : "");
        assert(check && check->request.url == endpoint + "/users/auth");
        assert(has_header("x-auth-user", field == Control::AccountUser ? "readerx" : "reader"));
        assert(has_header("x-auth-key", "5e9d11a14ad1c8dd77e98ef9b53fd1ba"));
        driver.tap(Control::AccountCancel); driver.present();
        assert(check->cancelled->load() && app.view() == View::NetworkClosing);
        app.complete_network(check->id, 200, "{}", ""); driver.present();
        assert(app.view() == View::SyncSettings && read(account_file) == account_bytes);
        driver.tap(Control::AccountVerify); driver.present();
        check = app.take_network_request(); assert(check);
        app.complete_network(check->id, 401, "", ""); driver.present();
        assert(read(account_file) == account_bytes);
        require_password_after_change();
        driver.tap(Control::Back); driver.present();
        driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings);
    }

    opened(app, "Books/book.epub"); driver.present();
    const auto reading = *app.saved_record();
    driver.sync_view();
    auto query = driver.check_remote();
    assert(query.targets.automatic);
    app.complete_network(query.id, 200, R"({"progress":"/body[1]/DocFragment[9]/body[1]/p[77]/text()[1].0","percentage":0.42,"device":"Kindle"})", "");
    driver.present(); driver.complete_content();
    assert(app.view() == View::Sync && *app.saved_record() == reading);
    driver.tap(Control::Back); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == reading);

    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); driver.complete_content();
    assert(app.view() == View::Library);
    driver.tap(Control::Import); driver.present(); driver.tap(Control::WifiSettings); driver.present();
    assert(app.view() == View::WifiSettings);
    driver.tap(Control::WifiModeOpen); driver.present(); driver.tap(Control::WifiModeBase); driver.present();
    assert(provision::load_selected_network(root.string(), pinned, error) && pinned && pinned->ssid == "Office-2.4");
    driver.tap(Control::WifiModeAuto); driver.present();
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);
    driver.tap(Control::WifiModeBase); driver.present();
    driver.tap(Control::Back); driver.present(); driver.tap(Control::WifiManage); driver.present();
    driver.tap(Control::WifiSavedBase); driver.present(); driver.tap(Control::WifiForget); driver.present();
    driver.refresh();
    const auto saved_networks = read(network_file);
    driver.drag(358, 1120, {320, 1120, 358, 1120});
    assert(!app.pending_frame() && read(network_file) == saved_networks);
    driver.tap(Control::WifiForgetConfirm); driver.present();
    assert(provision::load_networks(root.string(), saved, error) && saved.empty());
    assert(provision::load_selected_network(root.string(), pinned, error) && !pinned);

    for (const auto expected : {View::WifiSettings, View::Import, View::Library}) {
        driver.tap(Control::Back); driver.present(); assert(app.view() == expected);
    }
    driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(Control::AccountRemove); driver.present(); assert(fs::exists(account_file));
    driver.drag(358, 1120, {320, 1120, 358, 1120});
    assert(!app.pending_frame() && read(account_file) == account_bytes);
    driver.tap(Control::AccountRemoveConfirm); driver.present();
    assert(app.view() == View::SyncSettings && !fs::exists(account_file));

    write(account_file, "schema_version = 1\ndom_version = 20260812\nendpoint = \"https://example.invalid\"\n"
                        "username = \"读者ab\"\nuserkey = \"test-only-placeholder\"\ndevice_id = \"setup-test\"\n");
    write(network_file, "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    driver.tap(Control::Back); driver.present(); driver.tap(Control::SyncSettings); driver.present();
    driver.tap(Control::AccountUser); driver.present(); assert(app.view() == View::TextEntry);
    for (int i = 0; i < 3; ++i) driver.type_key("\b");
    app.poll_background(); driver.present();
    driver.type_key("\n"); driver.present(); assert(app.view() == View::SyncSettings);
    driver.tap(Control::AccountPassword); driver.present();
    type("secret");
    driver.type_key("\n"); driver.present();
    driver.tap(Control::AccountVerify); driver.present();
    check = app.take_network_request();
    bool named = false;
    for (const auto& header : check->request.headers) named |= header.first == "x-auth-user" && header.second == "读";
    assert(check && named);
    driver.tap(Control::AccountCancel); driver.present();
    assert(app.view() == View::NetworkClosing && check->cancelled->load());
    app.complete_network(check->id, 200, "{}", ""); driver.present();
    assert(app.view() == View::SyncSettings && read(account_file).find("读者ab") != std::string::npos);

    driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present(); driver.tap(Control::Import); driver.present();
    driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
    driver.tap(Control::WifiConnect); driver.present();
    const auto kept = app.take_wifi_request();
    assert(kept && kept->kind == WifiOperation::Kind::Connect && kept->targets.automatic);
    app.complete_wifi(kept->id, {}, ""); driver.present();
    app.show_wifi({101, WifiPhase::Connected, "home", "", true}); driver.present();
    app.show_wifi({102, WifiPhase::Offline, "", "手动连接已暂停，点「立即连接」可恢复。", false}); driver.present();
    assert(!app.accepts_tap_during_refresh(connect_tap));
    driver.refresh();
    assert(app.accepts_tap_during_refresh(connect_tap));
    assert(network::live(kept->cancelled));
    driver.tap(Control::WifiConnect); driver.present();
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
    driver.tap(Control::Settings); driver.present();
    driver.tap(Control::StorageSettings);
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
    driver.tap(Control::ClearCache); app.poll_background();
    assert(app.view() == View::Loading && fs::exists(root / "PicoPage/cache/entry"));
    driver.present();
    driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "已取消清理，部分缓存可能已删除");
    keep();
    ContentJob::delay_starts_for_test(ContentJob::Kind::ClearCache, std::chrono::seconds(1));
    driver.tap(Control::ClearCache); driver.present(); app.poll_background();
    assert(app.content_busy()); driver.refresh();
    driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    ContentJob::delay_starts_for_test(ContentJob::Kind::ClearCache, std::chrono::milliseconds(0));
    keep();
    ContentJob::fail_starts_for_test(ContentJob::Kind::ClearCache, 1, ContentJob::StartFailure::TaskCreate);
    driver.tap(Control::ClearCache); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "暂时无法开始，请稍后重试");
    keep();
    driver.tap(Control::ClearCache); driver.present(); driver.complete_content();
    assert(app.view() == View::StorageSettings && !fs::exists(root / "PicoPage/cache/entry"));
    assert(app.status() == "缓存已清理，书籍、设置和阅读进度保留");
    keep();
    write(root / "PicoPage/cache/entry", "derived data");
    driver.tap(Control::ClearCache); assert(app.pending_frame()); app.complete_frame(false); driver.present();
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
        driver.tap(Control::Library); driver.present(); assert(app.view() == View::Library);
    }
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    const auto recent = read(root / "PicoPage/data/last-book.txt");
    driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::Help); driver.present(); assert(app.view() == View::Help);
    const auto contents = app.canvas().pixels();
    driver.key(Input::K1); driver.key(Input::K3); driver.tap(60, 1200); assert(!app.pending_frame());
    for (std::size_t index = 0; index < kHelpPages.size(); ++index) {
        driver.tap(Control::HelpPageBase + static_cast<int>(index)); driver.present();
        assert(app.view() == View::Help && app.canvas().pixels() != contents);
        if (index == 3) driver.key(Input::K1); else driver.tap(Control::Back);
        driver.present();
        if (index == 3) { driver.tap(Control::Back); driver.present(); }
        assert(app.view() == View::Help && app.canvas().pixels() == contents);
    }
    driver.tap(Control::HelpPageBase); driver.present();
    const auto first = app.canvas().pixels();
    driver.key(Input::K1); driver.tap(60, 1160); assert(!app.pending_frame());
    graphics::Font fallback; assert(fallback.open_fallback());
    for (std::size_t index = 0; index < kHelpPages.size(); ++index) {
        const auto& page = kHelpPages[index];
        for (const auto text : {page.title, page.sections[0].title, page.sections[0].body,
                              page.sections[1].title, page.sections[1].body, page.sections[2].title, page.sections[2].body})
            for (const auto scalar : graphics::decode_utf8(text)) assert(fallback.contains(scalar));
        for (int y = 1132; index != 3 && y < 1144; ++y)
            for (int x = 24; x < 660; ++x)
                if (app.canvas().pixel(x, y) != 15) {
                    std::cerr << "Help page " << index + 1 << " overlaps the pager at " << x << ',' << y << '\n';
                    std::abort();
                }
        if (index == 2 || index == 3) {
            const auto original = app.canvas().pixels();
            driver.tap(index == 2 ? Control::HelpPrevious : Control::HelpNext); driver.present();
            assert(app.canvas().pixels() != original && app.view() == View::Help);
            if (index == 2) {
                for (const int key : {Control::HelpKey1, Control::HelpKey2, Control::HelpKey3}) {
                    driver.tap(key); driver.present();
                    const int selected = key - Control::HelpKey1;
                    for (int cell = 0; cell < 3; ++cell)
                        assert(app.canvas().pixel(38 + cell * 96, 798) == (cell == selected ? 1 : 12));
                }
            }
            if (index == 3) {
                for (const auto& cycle : {std::pair<int, int>{100, 5}, {600, 3}}) {
                    driver.tap(cycle.first == 100 ? Control::HelpPosition : Control::HelpDevice); driver.present();
                    const auto selected = app.canvas().pixels();
                    for (int step = 0; step < cycle.second; ++step) {
                        driver.tap(cycle.first == 100 ? Control::HelpPosition : Control::HelpDevice); driver.present();
                    }
                    assert(app.canvas().pixels() == selected);
                    for (int step = 0; step < cycle.second - 2; ++step) {
                        driver.tap(cycle.first == 100 ? Control::HelpPosition : Control::HelpDevice); driver.present();
                    }
                    assert(app.canvas().pixel(cycle.first, 1140) == 15);
                    driver.refresh();
                    assert(app.canvas().pixel(cycle.first, 1140) == 15);
                    driver.tap(cycle.first == 100 ? Control::HelpPosition : Control::HelpDevice); driver.present();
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
            else if (index % 2) driver.tap(Control::Next); else driver.swipe(true);
            assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
            driver.present(); assert(app.canvas().pixels() != pixels);
        }
    }
    driver.key(Input::K3); driver.tap(600, 1160); assert(!app.pending_frame());
    for (std::size_t index = 1; index < kHelpPages.size(); ++index) {
        if (kHelpPages.size() - index == 3) driver.key(Input::K1);
        else if (index % 2) driver.tap(Control::Prev); else driver.swipe(false);
        driver.present(); assert(app.view() == View::Help);
    }
    assert(app.canvas().pixels() == first && app.saved_record() == saved);
    assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
    assert(read(root / "PicoPage/data/last-book.txt") == recent);
    driver.key(Input::K3); driver.present();
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Help && app.canvas().pixels() == contents);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::Help); driver.present(); assert(app.canvas().pixels() == contents);
    assert(app.show_power_menu()); driver.present(); driver.tap(Control::PowerCancel); driver.present();
    assert(app.view() == View::Help && app.canvas().pixels() == contents && app.saved_record() == saved);
    if (!with_book) assert(!fs::exists(root));
}

static void release_review_test(const fs::path& root, const fs::path& fixtures, bool async) {
    fs::create_directories(root / "Books");
    ReaderApp app(root.string(), "release-review", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    {
        const auto wifi_row = app.control_bounds_for_test(Control::WifiUpload);
        assert(wifi_row);
        driver.tap(300, wifi_row->y + wifi_row->height * 3 / 2);
        assert(!app.pending_frame() && app.view() == View::Library);
    }
    driver.tap(Control::UsbStart);
    driver.key(Input::K2);
    assert(app.pending_frame() && app.take_usb_transfer_action() == UsbTransferAction::None);
    driver.present();
    assert(app.take_usb_transfer_action() == UsbTransferAction::Start);
    driver.tap(Control::UsbStart);
    driver.tap(Control::Help); driver.present(); assert(app.view() == View::Help);
    assert(app.take_usb_transfer_action() == UsbTransferAction::None);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Library);
    driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::About); driver.present(); assert(app.view() == View::About);
    driver.refresh();
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Library);
    driver.tap(Control::WifiUpload); assert(app.take_portal_action() == PortalAction::Upload);
    driver.portal({PortalPhase::Closed, "", "", "", "设备热点没有启动，请重试。", "", 0, ""}); driver.present();
    assert(app.view() == View::Import && app.status() == "设备热点没有启动，请重试。");
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Library);

    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    opened(app, "Books/book.epub"); driver.present();
    driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
    driver.tap(Control::Dismiss); driver.present(); driver.complete_content(); assert(app.view() == View::Reading);
    driver.tap(342, 500); driver.present(); assert(app.view() == View::Tools);
    driver.tap(Control::Refresh); driver.present(); assert(app.view() == View::Refresh);
    driver.tap(Control::FullRefresh);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh);
    driver.present(); driver.close(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);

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
    driver.tap(Control::Back); assert(app.view() == View::Reading); app.complete_frame(true);
    app.show_error("进度未保存。请重试。"); driver.present();
    driver.tap(Control::SaveRetry); driver.present(); assert(app.view() == View::Error && app.saved_record() == saved);
    fs::remove(sidecar);
    driver.tap(Control::SaveRetry); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !(app.saved_record() == saved));

    const fs::path offline = root.string() + "Offline";
    fs::create_directories(offline / "Books");
    write(offline / "PicoPage/settings.toml", "schema_version=1\n[network]\nwifi_enabled=false\n");
    ReaderApp disabled(offline.string(), "release-review-offline", true, async); Driver offline_driver{disabled};
    assert(disabled.initialize()); offline_driver.present();
    offline_driver.tap(Control::WifiUpload); offline_driver.present();
    assert(disabled.view() == View::Import && disabled.take_portal_action() == PortalAction::None);
    offline_driver.tap(Control::WifiSettings); offline_driver.present(); assert(disabled.view() == View::WifiSettings);
    offline_driver.tap(Control::WifiToggle); offline_driver.present(); assert(disabled.wifi_enabled());
    offline_driver.tap(Control::Back); offline_driver.present(); assert(disabled.view() == View::Import);
    offline_driver.tap(Control::Back); offline_driver.present(); assert(disabled.view() == View::Library);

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
        driver.tap(Control::PowerMenu); driver.present();
        assert(app->view() == View::PowerMenu);
    }

    if (geteuid() != 0) {
        const auto shared = base / "SharedLocked"; write(shared / "Shelf/b.txt", "book");
        write(shared / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['Books','Shelf']\n[onboarding]\ndone=true\n");
        fs::permissions(shared, fs::perms::owner_read | fs::perms::owner_exec);
        {
            auto app = open(shared, "library-roots-read-only");
            Driver driver{*app};
            driver.tap(Control::EntryBase); driver.present();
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
        driver.tap(Control::PowerMenu); driver.present();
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
            d.tap(Control::LibraryRetry); d.present();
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

static void library_first_frame_test(const fs::path& card) {
    write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='recent'\nview='list'\n[onboarding]\ndone=true\n");
    write(card / "Books/Series/inside.txt", "Inside.\n");
    for (const auto* name : {"a.txt", "b.txt", "c.txt"}) write(card / "Books" / name, "First page.\n");
    ReaderApp app(card.string(), "library-first-frame", true, true); Driver driver{app};
    const auto filling = [&] {
        const std::string_view state = app.background_state();
        return app.pending_frame() || state == "library-scan" || state == "covers";
    };
    const auto settle = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (filling()) {
            app.poll_background();
            if (app.pending_frame()) app.complete_frame(true);
            assert(std::chrono::steady_clock::now() < deadline);
        }
    };
    const auto next_frame = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app.pending_frame()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
        }
        return app.pending_frame()->refresh;
    };
    const auto lists_books = [&] { return app.control_bounds_for_test(Control::EntryBase).has_value(); };
    const auto inked = [&](int top, int bottom) {
        for (int y = top; y < bottom; ++y) for (int x = 0; x < 684; ++x) if (app.canvas().pixel(x, y) < 15) return true;
        return false;
    };
    assert(app.initialize()); driver.present();
    opened(app, "Books/a.txt"); driver.present();
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();

    assert(sleep_frame(app)); driver.present();
    const auto locked = app.canvas().pixels();
    app.wake();
    assert(app.view() == View::Library && !app.pending_frame() && app.canvas().pixels() == locked);
    assert(next_frame() == RefreshIntent::FullClean && lists_books());
    app.complete_frame(true);
    while (filling()) {
        app.poll_background();
        if (!app.pending_frame()) continue;
        assert(app.pending_frame()->refresh == RefreshIntent::Content && lists_books());
        app.complete_frame(true);
    }

    const auto home = app.canvas().pixels();
    driver.tap(Control::EntryBase);
    assert(!app.pending_frame() && !lists_books() && app.canvas().pixels() == home);
    driver.key(Input::K2);
    assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh && app.canvas().pixels() == home);
    app.complete_frame(true);
    assert(next_frame() == RefreshIntent::Content && lists_books());
    app.complete_frame(true); settle();
    driver.tap(Control::Back);
    assert(!app.pending_frame() && next_frame() == RefreshIntent::Content && lists_books());
    app.complete_frame(true); settle();
    for (int i = 0; i < 3; ++i) {
        driver.tap(Control::LibrarySort);
        assert(!app.pending_frame() && next_frame() == RefreshIntent::Content && lists_books());
        app.complete_frame(true); settle();
    }

    ContentJob::delay_starts_for_test(ContentJob::Kind::LibraryScan, std::chrono::milliseconds(900));
    assert(sleep_frame(app)); driver.present(); app.wake();
    assert(next_frame() == RefreshIntent::FullClean && !lists_books());
    shot("library-outline", app);
    assert(app.control_bounds_for_test(Control::Tools) && app.control_bounds_for_test(Control::LibrarySort));
    assert(inked(140, 348) && inked(464, 540) && inked(1144, 1216));
    app.complete_frame(true);
    assert(next_frame() == RefreshIntent::Content && lists_books());
    app.complete_frame(true); settle();
    driver.tap(Control::EntryBase);
    assert(next_frame() == RefreshIntent::Content && !lists_books());
    shot("library-folder-outline", app);
    app.complete_frame(true);
    driver.tap(Control::Back);
    ContentJob::delay_starts_for_test(ContentJob::Kind::LibraryScan, {});
    settle();
    assert(app.view() == View::Library && app.control_bounds_for_test(Control::Tools) && lists_books());
}

static void bottom_bar_alignment_test(const fs::path& card) {
    write(card / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
    ReaderApp app(card.string(), "bottom-bars"); Driver driver{app};
    app.set_battery(75);
    assert(app.initialize()); driver.present();
    app.show_error("测试错误。请返回"); driver.present();
    driver.close(); driver.present();
    shot("notice-first-use", app);
    const auto help = *app.control_bounds_for_test(Control::Help);
    assert(app.view() == View::Library && !app.status().empty() && help.y + help.height < 1144);

    for (int i = 10; i < 32; ++i) write(card / ("Books/" + std::to_string(i) + ".txt"), "First page.\n");
    ReaderApp library(card.string(), "bottom-bars"); Driver books{library};
    library.set_battery(75);
    assert(library.initialize()); books.present();
    shot("library-footer-first", library);
    books.key(Input::K3); books.present();
    shot("library-footer-middle", library);
    const auto ink_at = [&](int x) {
        for (int y = 1150; y < 1212; ++y) if (library.canvas().pixel(x, y) < 8) return true;
        return false;
    };
    const auto centered_in_bar = [&](int left, int right, int bar_top) {
        constexpr int bezel_top = 1212;
        const auto inked = [&](int y) {
            for (int x = left; x < right; ++x) if (library.canvas().pixel(x, y) < 8) return true;
            return false;
        };
        int first = bar_top + 2, last = bezel_top - 1;
        while (first < bezel_top && !inked(first)) ++first;
        while (last > first && !inked(last)) --last;
        const int above = first - bar_top - 2, below = bezel_top - 1 - last;
        return first < last && above <= below && below - above <= 4;
    };
    assert(centered_in_bar(36, 130, 1144) && centered_in_bar(590, 650, 1144));
    int previous = 200, next = 483;
    while (!ink_at(previous)) ++previous;
    while (!ink_at(next)) --next;
    assert(previous < 342 && next > 342 && std::abs((342 - previous) - (next - 341)) <= 1);
    const auto back = *library.control_bounds_for_test(Control::Prev), forward = *library.control_bounds_for_test(Control::Next);
    assert(back.x + back.width == forward.x && forward.x == 342);

    opened(library, "Books/10.txt"); books.present();
    books.tap(342, 500); books.present();
    assert(library.view() == View::Tools);
    int left = 0, right = 683;
    const auto label_at = [&](int x) {
        for (int y = 1156; y < 1200; ++y) if (library.canvas().pixel(x, y) < 8) return true;
        return false;
    };
    while (!label_at(left)) ++left;
    while (!label_at(right)) --right;
    assert(left >= 36 && left <= 40 && right <= 648 && right >= 643);
    assert(centered_in_bar(0, 684, 1080));

    std::string paragraphs;
    for (int i = 0; i < 200; ++i) paragraphs += "这一段正文填满整屏，用来检查休眠提示不会切断最后一行。\n";
    write(card / "Books/full.txt", paragraphs);
    write(card / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfullscreen_reading=true\n[onboarding]\ndone=true\n");
    ReaderApp reading(card.string(), "bottom-bars"); Driver reader{reading};
    assert(reading.initialize()); reader.present(); opened(reading, "Books/full.txt"); reader.present();
    const auto page = reading.canvas().pixels();
    assert(reading.begin_sleep() && reading.pending_frame() && reading.pending_frame()->region);
    const int notice_top = reading.pending_frame()->region->y;
    shot("sleep-notice-fullscreen", reading);
    assert(notice_top < 1128 && notice_top > 1060);
    for (int y = notice_top - 2; y < notice_top; ++y)
        for (int x = 0; x < 684; ++x) assert(reading.canvas().pixel(x, y) == 15);
    reader.present(); reading.cancel_sleep(); reader.present();
    assert(reading.view() == View::Reading && reading.canvas().pixels() == page);
}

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

static void library_saved_heading_test(const fs::path& root, const fs::path& fixtures, bool async,
                                       const std::string& fixture, const std::string& title) {
    const auto path = "Books/" + fixture;
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / fixture, root / path);
    {
        ReaderApp app(root.string(), "heading", true, async);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, path); driver.present();
        open_contents(driver);
        driver.tap(Control::TocBase + 1); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record());
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Library); driver.present(); driver.complete_content();
        assert(app.view() == View::Library);
    }
    FileStore store(root.string());
    assert(store.recalled_position(path, i18n::Language::SimplifiedChinese).first == title);
    assert(store.clear_cache() == StoreStatus::Ok);
    ReaderApp app(root.string(), "heading", true, async);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.hold(Control::Tools); driver.present(); driver.complete_content();
    assert(app.view() == View::BookDetails);
    graphics::Canvas expected;
    graphics::Font font;
    assert(font.open_fallback() && font.set_pixel_size(24));
    int above = 0, rows = 0;
    assert(font.ink_rows(U'中', above, rows));
    int x = 216;
    for (const auto scalar : graphics::decode_utf8(title)) {
        font.draw(expected, scalar, x, 314 + above - rows / 2, 1);
        x += font.advance(scalar);
    }
    for (int y = 298; y < 330; ++y)
        for (int column = 216; column < 560; ++column)
            assert(app.canvas().pixel(column, y) == expected.pixel(column, y));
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
    driver.tap(Control::EntryBase); driver.present();
    const auto entry_pixels = [&](int left, int right, int height = 76) {
        const auto row = app.control_bounds_for_test(Control::EntryBase);
        assert(row);
        std::vector<std::uint8_t> pixels;
        for (int y = row->y + 10; y < row->y + 10 + height; ++y)
            for (int x = left; x < right; ++x) pixels.push_back(app.canvas().pixel(x, y));
        return pixels;
    };
    const auto cover_pixels = [&] { return entry_pixels(36, 93); };
    const auto title_pixels = [&] { return entry_pixels(117, 550, 40); };
    assert(!app.cache_usage().cover_pixels);
    const auto pending_cover = cover_pixels();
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
    const auto cover = cover_pixels();
    assert(cached_bytes && pending_cover.front() == cover.front() && cover.front() == 1);
    assert(cover != pending_cover && std::count(cover.begin(), cover.end(), 5) > 100);
    const auto title_after_cover = title_pixels();
    assert(std::any_of(title_after_cover.begin(), title_after_cover.end(), [](auto pixel) { return pixel != 15; }));
    driver.tap(Control::Back); driver.present();
    assert(app.cache_usage().cover_pixels == cached_bytes);
    driver.tap(Control::EntryBase); driver.present();
    assert(can_hold(app, Control::EntryBase) && cover_pixels() == cover && title_pixels() == title_after_cover);

    driver.tap(Control::Back);
    assert(!app.pending_frame() && app.cache_usage().cover_pixels == cached_bytes);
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
    driver.tap(Control::EntryBase); driver.present();
    assert(can_hold(app, Control::EntryBase));
    settle();
    assert(app.cache_usage().cover_pixels == cached_bytes);

    const auto progress_pixels = [&] { return entry_pixels(580, 648); };
    const auto has_progress = [](const auto& pixels) {
        return std::any_of(pixels.begin(), pixels.end(), [](auto pixel) { return pixel != 15; });
    };
    const auto old_progress = progress_pixels();
    assert(has_progress(old_progress));
    driver.tap(Control::EntryBase); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);
    driver.tap(342, 500); driver.present();
    assert(app.view() == View::Tools);
    driver.tap(Control::Library);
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
    constexpr int home_entries = 6, page_entries = 9, books = home_entries + page_entries + 1;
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
        assert(can_hold(app, Control::Tools));
        for (int page = 0; page < target; ++page) {
            if (page == 0) driver.key(Input::K3); else driver.swipe(true);
            assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
            assert(app.pending_frame()->refresh == RefreshIntent::Content && !app.pending_frame()->region);
            assert(app.pending_frame()->changed_pixels_only);
            driver.present();
            assert(!app.control_bounds_for_test(Control::Tools));
        }
        if (target == 2) {
            driver.refresh();
            const auto last = app.canvas().pixels();
            driver.tap(600, 1160); assert(!app.pending_frame() && app.canvas().pixels() == last);
            driver.key(Input::K1); driver.present();
            driver.tap(Control::Next); driver.present(); assert(app.canvas().pixels() == last);
            assert(!app.control_bounds_for_test(Control::EntryBase + books));
        }
        const int last_entry = target == 0 ? home_entries - 1 : target == 1 ? home_entries + page_entries - 1 : books - 1;
        const auto entry = app.control_bounds_for_test(Control::EntryBase + last_entry);
        assert(entry);
        const int x = entry->x + entry->width / 2, y = entry->y + entry->height / 2;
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
                driver.tap(Control::Back); driver.present();
                assert(app.view() == View::Library);
            }
        }
        driver.tap(x, y); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        assert(store.load_last_book(detail) == std::optional<std::string>(book_path(last_entry)));
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library && can_hold(app, Control::Tools));
    }
    assert(store.save_last_book("Archive/resume.epub", detail, 0) == StoreStatus::Ok);
    ReaderApp app(root.string(), "library-resume-open", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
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
        const auto entry = app.control_bounds_for_test(Control::EntryBase);
        assert(entry);
        const int left = grid ? entry->x + 18 : 117, width = grid ? 100 : 188;
        const int top = grid ? entry->y + 240 : entry->y + 12, bottom = top + (grid ? 28 : 36);
        std::vector<std::uint8_t> title;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < left + width; ++x) title.push_back(app.canvas().pixel(x, y));
        return title;
    };
    const auto expected_title = title_pixels();
    driver.tap(Control::Tools); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Archive/resume.epub"));
    if (!async) return;

    driver.tap(342, 500); driver.present();
    assert(app.view() == View::Tools);
    driver.tap(Control::Library);
    assert(app.view() == View::Library && app.pending_frame() &&
           app.pending_frame()->refresh == RefreshIntent::FullClean);
    assert(std::any_of(expected_title.begin(), expected_title.end(), [](auto pixel) { return pixel != 15; }));
    assert(title_pixels() == expected_title);
    assert(std::equal(page_footer.begin(), page_footer.end(), pixels.begin() + footer_offset));
    assert(app.prepare_frame()); app.complete_frame(true);
    app.poll_background();
    assert(!app.pending_frame() && can_hold(app, Control::EntryBase));
    driver.tap(Control::EntryBase + home_entries - 1); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>(book_path(home_entries - 1)));
}

static void library_folder_return_test(const fs::path& root, bool recent, bool async) {
    write(root / "PicoPage/settings.toml", std::string("schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='") +
          (recent ? "recent" : "name") + "'\nview='list'\n");
    constexpr int page_entries = 9;
    for (int i = 0; i <= page_entries; ++i) write(root / ("Books/Series/book" + std::to_string(i) + ".txt"), "Body.\n");
    ReaderApp app(root.string(), "library-folder-return", true, async); Driver driver{app};
    const auto settle = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        unsigned spins = 0;
        do {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            poll_pause(spins);
        } while (std::string_view(app.background_state()) == "library-scan");
    };
    assert(app.initialize()); driver.present(); settle();
    driver.tap(Control::EntryBase); driver.present(); settle();
    driver.key(Input::K3); driver.present(); settle();
    assert(can_hold(app, Control::EntryBase + page_entries) && !can_hold(app, Control::EntryBase));
    driver.tap(Control::EntryBase + page_entries); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();
    assert(app.view() == View::Library && !can_hold(app, Control::Tools));
    assert(can_hold(app, Control::EntryBase) == recent && can_hold(app, Control::EntryBase + page_entries) == !recent);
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
    driver.tap(Control::EntryBase); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/b.txt"));
    driver.tap(342, 500); driver.present();
#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    struct stat info{};
    assert(stat((root / "Books").c_str(), &info) == 0);
    library_fault_inode = info.st_ino;
    library_fault_device = info.st_dev;
    library_read_entries = 0;
#endif
    driver.tap(Control::Library);
    assert(app.view() == View::Library && app.pending_frame() &&
           app.pending_frame()->refresh == RefreshIntent::FullClean);
    assert(can_hold(app, Control::EntryBase));
    assert(can_hold(app, Control::EntryBase + 1));
    assert(!can_hold(app, Control::EntryBase + 2));
    assert(app.prepare_frame()); app.complete_frame(true);
    ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryScan, 1, ContentJob::StartFailure::TaskCreate);
    app.poll_background();
    assert(std::string_view(app.background_state()) == "library-scan");
    assert(can_hold(app, Control::EntryBase));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    unsigned spins = 0;
    while (std::string_view(app.background_state()) == "library-scan") {
        app.poll_background();
        if (app.pending_frame()) driver.present();
        assert(std::chrono::steady_clock::now() < deadline);
        poll_pause(spins);
    }
#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    assert(library_read_entries == 0);
    library_fault_inode = 0;
    library_fault_device = 0;
#endif
    assert(!app.pending_frame());
    driver.tap(Control::EntryBase); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/a.txt"));
}

static void swipe_test(const fs::path& root, const fs::path& fixtures, bool grid) {
    fs::create_directories(root / "Books");
    for (int i = 0; i < 20; ++i)
        fs::copy_file(fixtures / "swipe.epub", root / ("Books/book" + std::to_string(i) + ".epub"));
    write(root / "PicoPage/settings.toml", std::string("schema_version = 1\n[library]\nview = '") + (grid ? "grid" : "list") + "'\n");
    ReaderApp app(root.string(), "swipe-test", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto first = app.canvas().pixels();
    if (!grid) {
        assert(can_hold(app, Control::EntryBase + 8) && !app.control_bounds_for_test(Control::EntryBase + 9));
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
    driver.tap(Control::Typography); driver.present(); assert(app.view() == View::Typography);
    const auto preview = app.canvas().pixels();
    for (bool next : {false, true}) driver.swipe(next);
    assert(!app.pending_frame() && app.canvas().pixels() == preview && app.saved_record() == after_turn);
    driver.close(); driver.present();
    if (app.view() == View::Reading) { driver.tap(342, 500); driver.present(); }
    driver.tap(Control::Contents); driver.present(); assert(app.view() == View::Contents);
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
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(28));
        int above_baseline = 0, glyph_rows = 0;
        assert(font.ink_rows(U'中', above_baseline, glyph_rows, true));
        const int baseline = 34 + above_baseline - glyph_rows / 2;
        int x = 152;
        for (auto scalar : graphics::decode_utf8(title)) {
            font.draw(expected, scalar, x, baseline, 1, true);
            x += font.advance(scalar);
        }
        for (int y = 16; y < 52; ++y)
            for (int column = 152; column < 400; ++column)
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
        graphics::Font font; assert(font.open_fallback() && font.set_pixel_size(20));
        int above = 0, rows = 0;
        assert(font.ink_rows(U'中', above, rows) && rows > 0);
        const int baseline = 1168 + above - rows / 2;
        int x = 36, width = 0;
        const auto scalars = graphics::decode_utf8(value);
        for (auto scalar : scalars) width += font.advance(scalar);
        const int available = width > 504 ? 504 - font.advance(U'…') : 504;
        for (const auto scalar : scalars) {
            if (x - 36 + font.advance(scalar) > available) {
                font.draw(expected, U'…', x, baseline, 4);
                break;
            }
            font.draw(expected, scalar, x, baseline, 4);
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
    const auto charging_margin = footer_pixels(app, 540, 598);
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
                    const bool edge = x >= 598 && x < 644 && y >= 1157 && y < 1179 &&
                        (x < 600 || x >= 642 || y < 1159 || y >= 1177);
                    const bool terminal = x >= 644 && x < 648 && y >= 1164 && y < 1172;
                    int expected = edge || terminal ? 4 : 15;
                    for (int cell = 0; cell < 5; ++cell)
                        if (x >= 602 + cell * 8 && x < 608 + cell * 8 && y >= 1161 && y < 1175) expected = cell < cells ? 4 : 12;
                    assert(app.canvas().pixel(x, y) == expected);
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

        const auto tools_battery_ink = [&](int percent) {
            app.set_battery(percent);
            driver.tap(342, 500); driver.present();
            assert(app.view() == View::Tools);
            int ink = 0;
            for (int y = 59; y < 81; ++y)
                for (int x = 400; x < 560; ++x) ink += app.canvas().pixel(x, y) == 4;
            driver.close(); driver.present(); unchanged();
            return ink;
        };
        assert(tools_battery_ink(100) - tools_battery_ink(0) == 5 * 6 * 14);
        app.set_battery(75);
    }

    if (fixture == "nonlinear-footer.epub") {
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Contents); driver.present();
        assert(app.view() == View::Contents);
        driver.tap(Control::TocBase + 1); driver.present(); driver.complete_content();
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
        assert(sleep_frame(app)); driver.present();
        app.wake(); driver.present(); assert(app.view() == View::Library);
        return;
    }
    driver.present();
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto saved = *app.saved_record();
    const auto body = app.canvas().pixels();
    const auto library = [&] {
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library);
    };
    const auto settings = [&] {
        library(); driver.tap(Control::Settings); driver.present();
        assert(app.view() == View::Settings);
    };
    View expected = View::Library;
    std::vector<std::uint8_t> library_pixels;
    if (scenario == "reading" || scenario == "sleep-reading" || scenario == "offline-reading") expected = View::Reading;
    else if (scenario == "settings" || scenario == "invalid-settings" || scenario == "typography-settings" ||
             scenario == "sleep-settings" || scenario == "sleep-settings-custom" || scenario == "sleep-power" || scenario == "offline-settings" || scenario == "card-settings" || scenario == "local-settings") {
        settings(); expected = View::Settings;
        if (scenario == "settings" || scenario == "sleep-power") {
            driver.tap(Control::PowerSettings); driver.present(); assert(app.view() == View::PowerSettings);
            driver.tap(Control::SleepMore); driver.present();
        } else if (scenario == "typography-settings") {
            driver.tap(Control::Refresh); driver.present(); assert(app.view() == View::Refresh);
            driver.tap(Control::Typography); driver.present(); driver.complete_content();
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
            driver.tap(Control::Dismiss); assert(app.view() == View::Library);
            app.complete_frame(true);
            if (scenario == "retry-settings") { driver.tap(Control::Settings); app.complete_frame(true); }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background(); assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.view() == View::Error && *app.saved_record() == saved);
            driver.present();
            if (scenario == "retry-settings") {
                driver.close(); driver.present(); assert(app.view() == View::Settings);
                driver.tap(Control::SaveRetry); driver.present(); assert(app.view() == View::Error);
            } else {
                driver.tap(Control::SaveRetry); driver.present(); assert(app.view() == View::Error);
            }
            fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
            driver.tap(Control::SaveRetry); driver.present(); driver.complete_content();
            assert(app.view() == (scenario == "retry-settings" ? View::Settings : View::Library) &&
                   app.saved_record()->local_revision == saved.local_revision + 1);
            return;
        }
        driver.tap(Control::EntryBase); driver.present(); assert(app.view() == View::Library);
        driver.key(Input::K3); driver.present();
        library_pixels = app.canvas().pixels();
        if (scenario == "details" || scenario == "management") {
            driver.hold(Control::EntryBase + 9); driver.present(); driver.complete_content();
            assert(app.view() == View::BookDetails);
            if (scenario == "management") {
                driver.tap(Control::DetailDelete); driver.present();
                assert(app.view() == View::Loading);
                driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
                assert(app.view() == View::BookDetails);
                driver.tap(Control::DetailDelete); driver.present(); driver.complete_content();
                assert(app.view() == View::BookManagement);
                ContentJob::delay_starts_for_test(ContentJob::Kind::ManageBook, std::chrono::seconds(1));
                driver.tap(Control::ManageConfirm); driver.present(); app.poll_background();
                assert(app.view() == View::Loading);
                driver.refresh();
                driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
                ContentJob::delay_starts_for_test(ContentJob::Kind::ManageBook, std::chrono::milliseconds(0));
                assert(app.view() == View::BookDetails && app.saved_record() == saved);
                for (int i = 0; i < 10; ++i)
                    assert(fs::exists(root / ("Books/Sub/a" + std::to_string(i) + ".epub")));
                driver.tap(Control::DetailDelete);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                unsigned spins = 0;
                while (!app.pending_frame()) {
                    app.poll_background();
                    assert(std::chrono::steady_clock::now() < deadline);
                    poll_pause(spins);
                }
                driver.present(); driver.complete_content();
                assert(app.view() == View::BookManagement);
                for (int i = 0; i < 10; ++i)
                    write(root / ("Books/Sub/a" + std::to_string(i) + ".epub"), "changed");
                driver.tap(Control::ManageConfirm); driver.present();
                driver.complete_content();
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
            driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings);
            driver.tap(Control::AccountVerify); driver.present(); request = app.take_network_request();
            driver.tap(Control::AccountCancel);
        } else {
            driver.sync_view(); request = driver.check_remote(); driver.close();
        }
        assert(request && request->cancelled->load() && app.view() == View::NetworkClosing);
        driver.present(); driver.tap(Control::ContinueOffline); driver.present();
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
            driver.tap(Control::SleepMore); assert(app.view() == View::Error);
        } else if (scenario == "invalid-settings") {
            write(config, "schema_version=9\n");
            driver.tap(Control::Refresh); assert(app.view() == View::Error);
        } else if (scenario == "local-settings") {
            driver.tap(Control::SyncSettings); driver.present();
            driver.tap(Control::AccountEndpoint); driver.present(); assert(app.view() == View::TextEntry);
            driver.type_key("q"); app.poll_background();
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
        if (scenario != "management") driver.present();
        assert(app.view() == View::Error); driver.refresh();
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
    const auto located_row = [&] {
        for (std::size_t index = 0; index < 600; ++index)
            if (toc_row_located(app, index)) return static_cast<int>(index);
        return -1;
    };
    const auto enter_jump = [&] {
        driver.tap(Control::ContentsJumpOpen); driver.present();
        assert(app.view() == View::Contents && app.control_bounds_for_test(Control::ContentsJumpBack));
    };

    open_contents(driver);
    driver.tap(Control::ContentsBookmarks); driver.present();
    assert(!app.control_bounds_for_test(Control::ContentsJumpOpen));
    driver.tap(Control::ContentsToc); driver.present();
    enter_jump();
    const auto empty = app.canvas().pixels();
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.input_during_refresh(Input::TouchCenter, true, 342, 858);
    driver.tap(138, 1026); driver.tap(546, 1026); driver.tap(507, 1136);
    driver.key(Input::K1); driver.key(Input::K3);
    driver.swipe(false, 300, 829); driver.swipe(true, 300, 829);
    assert(!app.pending_frame() && app.canvas().pixels() == empty && app.saved_record() == origin);
    driver.refresh();

    jump_digits(driver, "0");
    assert(!app.control_bounds_for_test(Control::ContentsJumpLocate) && !app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(177, 1136); driver.tap(507, 1136);
    assert(!app.pending_frame() && app.saved_record() == origin);
    driver.tap(Control::ContentsJumpPlus); driver.present();
    assert(app.control_bounds_for_test(Control::ContentsJumpLocate));
    driver.tap(Control::ContentsJumpClear); driver.present();
    driver.tap(Control::ContentsJumpMinus); driver.present();
    const auto decremented = app.canvas().pixels();
    driver.tap(Control::ContentsJumpClear); driver.present(); jump_digits(driver, "1");
    assert(app.canvas().pixels() == decremented);
    driver.tap(Control::ContentsJumpClear); driver.present(); jump_digits(driver, "2");
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(Control::ContentsJumpClear); driver.present();
    driver.tap(Control::ContentsJumpPlus); driver.present();
    assert(app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(Control::ContentsJumpBack); driver.present();
    if (!async) {
        driver.tap(Control::Typography); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        driver.close(); driver.present(); driver.complete_content();
        open_contents(driver);
    }
    enter_jump();
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));

    jump_digits(driver, "499");
    const auto before_step = app.canvas().pixels();
    driver.tap(Control::ContentsJumpPlus); driver.present();
    driver.tap(Control::ContentsJumpMinus); driver.present();
    assert(app.canvas().pixels() == before_step);
    driver.tap(Control::ContentsJumpPlus); driver.present();
    driver.tap(Control::ContentsJumpLocate); driver.present();
    assert(app.view() == View::Contents && located_row() == 499);
    assert(app.saved_record() == origin && read(progress) == saved);
    driver.key(Input::K3); driver.present();
    driver.key(Input::K1); driver.present();
    assert(located_row() < 0);

    if (async) {
        enter_jump(); jump_digits(driver, "5");
        for (int zero = 0; zero < 2; ++zero) {
            driver.input_during_refresh(Input::TouchCenter, true, 342, 1026);
            driver.present();
        }
        const auto entered_while_refreshing = app.canvas().pixels();
        driver.input_during_refresh(Input::TouchCenter, true, 507, 1136);
        driver.input_during_refresh(Input::TouchCenter, true, 65, 440);
        assert(!app.pending_frame() && app.canvas().pixels() == entered_while_refreshing);
        driver.tap(Control::ContentsJumpClear); driver.present(); jump_digits(driver, "500");
        assert(app.canvas().pixels() == entered_while_refreshing);
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(5000));
        driver.tap(Control::ContentsJumpGo); driver.present();
        assert(app.view() == View::Loading && app.saved_record() == origin && read(progress) == saved);
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && !has_return() && app.saved_record()->anchor == origin.anchor);
        open_contents(driver);
    }

    enter_jump(); jump_digits(driver, "500");
    driver.frame_observer = [&](const Frame& frame) {
        if (frame.purpose == FramePurpose::Body) assert(app.saved_record() == origin && read(progress) == saved);
    };
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    driver.frame_observer = {};
    const auto jumped = *app.saved_record();
    assert(app.view() == View::Reading && has_return() && jumped.anchor.resource == "EPUB/chapter494.xhtml");
    const auto jumped_file = read(progress);
    open_contents(driver); enter_jump(); jump_digits(driver, "502");
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    assert(app.view() == View::Error && app.saved_record() == jumped && read(progress) == jumped_file);
    driver.close(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor == jumped.anchor);
    driver.refresh();
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !has_return() && app.saved_record()->anchor == origin.anchor);

    open_contents(driver); enter_jump(); jump_digits(driver, "500");
    driver.tap(Control::ContentsJumpLocate); driver.present();
    assert(located_row() == 499);
    driver.tap(Control::TocBase + 499); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == jumped.anchor);

    open_contents(driver); enter_jump(); jump_digits(driver, "20");
    driver.tap(Control::ContentsJumpPercent); driver.present();
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    jump_digits(driver, "100");
    assert(!app.control_bounds_for_test(Control::ContentsJumpPlus));
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && has_return() && app.saved_record()->anchor.resource == "EPUB/chapter2999.xhtml");
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && !has_return());
}

static void link_return_test(const fs::path& root, const fs::path& fixtures, bool async) {
    const std::string book = "Books/return-links.epub";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "return-links.epub", root / book);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[keys]\nk2='back'\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "link-return", true, async); Driver driver{app};
    assert(app.initialize()); driver.present(); opened(app, book); driver.present();
    const auto has_return = [&] { return app.canvas().pixel(0, 102) == 1; };
    const auto anchor = [&] { return app.saved_record()->anchor; };
    const auto settle = [&] {
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
    };
    const auto follow = [&](int link) { driver.tap(Control::LinkBase + link); settle(); };
    const auto go_back = [&] { driver.tap(Control::LinkReturn); settle(); };
    const auto turn = [&](bool forward) { driver.key(forward ? Input::K3 : Input::K1); settle(); };
    const auto prepare_next_page = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app.cache_usage().next_bitmap) {
            assert(std::chrono::steady_clock::now() < deadline);
            app.poll_background(); app.reading_prefetch_step({}, false);
        }
    };
    const auto last_visible_link = [&] {
        int last = -1;
        for (int link = 0; link < 30; ++link)
            if (app.control_bounds_for_test(Control::LinkBase + link)) last = link;
        assert(last > 0);
        return last;
    };
    const auto back_link = [](int note) { return 2 * note; };
    const auto next_note_link = [](int note) { return 2 * note + 1; };
    const auto contents_page = anchor();
    assert(contents_page.resource == "EPUB/contents.xhtml" && !has_return());

    driver.tap(342, 500); driver.present();
    driver.tap(Control::BookmarkToggle); driver.present(); driver.complete_content();
    driver.close(); settle();

    follow(0);
    const auto chapter_start = anchor();
    assert(has_return() && chapter_start.resource == "EPUB/chapter1.xhtml");
    follow(0);
    assert(has_return() && anchor().resource == "EPUB/notes.xhtml");
    turn(true);
    assert(has_return() && anchor().resource == "EPUB/notes.xhtml");
    go_back();
    assert(has_return() && anchor() == chapter_start);
    go_back();
    assert(!has_return() && anchor() == contents_page);

    follow(0);
    prepare_next_page();
    const auto prepared_turns = app.cache_usage().bitmap_hits;
    turn(true);
    assert(app.cache_usage().bitmap_hits == prepared_turns + 1);
    const auto reading_page = anchor();
    assert(!has_return() && reading_page != chapter_start);
    const int note = last_visible_link();
    follow(note);
    const auto note_page = anchor();
    assert(has_return() && note_page.resource == "EPUB/notes.xhtml");
    follow(back_link(note));
    assert(!has_return() && anchor() == reading_page);
    follow(note);
    follow(next_note_link(note));
    assert(has_return() && anchor().resource == "EPUB/notes.xhtml" && anchor() != note_page);
    go_back();
    assert(has_return() && anchor() == note_page);
    go_back();
    assert(!has_return() && anchor() == reading_page);

    follow(note);
    open_contents(driver);
    driver.tap(Control::TocBase); settle();
    assert(!has_return() && anchor() == chapter_start);
    follow(0);
    open_contents(driver);
    driver.tap(Control::ContentsBookmarks); driver.present();
    driver.tap(Control::BookmarkBase); settle();
    assert(!has_return() && anchor() == contents_page);
    follow(0);
    follow(0);
    assert(has_return());
    turn(false);
    assert(has_return() && anchor().resource == "EPUB/notes.xhtml");
    turn(false);
    assert(!has_return() && anchor().resource == "EPUB/chapter2.xhtml");

    open_contents(driver);
    driver.tap(Control::ContentsToc); driver.present();
    driver.tap(Control::TocBase); settle();
    turn(false);
    assert(!has_return() && anchor() == contents_page);
    for (const int contents_link : {1, 3, 4}) {
        follow(contents_link);
        assert(has_return() && anchor().resource != contents_page.resource);
        turn(true);
        assert(!has_return());
        open_contents(driver);
        driver.tap(Control::TocBase); settle();
        turn(false);
        assert(!has_return() && anchor() == contents_page);
    }
    open_contents(driver);
    driver.tap(Control::TocBase + 3); settle();
    const auto listed_heading = anchor();
    follow(10);
    assert(has_return() && anchor().resource == "EPUB/notes.xhtml");
    follow(back_link(30));
    assert(!has_return() && anchor() == listed_heading);
    open_contents(driver);
    driver.tap(Control::TocBase); settle();
    turn(false);
    assert(anchor() == contents_page);

    follow(5);
    turn(true);
    const auto second_chapter_page = anchor();
    assert(has_return() && second_chapter_page.resource == "EPUB/chapter2.xhtml");
    follow(last_visible_link());
    assert(anchor().resource == "EPUB/notes.xhtml");
    go_back();
    assert(has_return() && anchor() == second_chapter_page);
    for (int pages = 0; anchor().resource == "EPUB/chapter2.xhtml"; ++pages) {
        assert(has_return() && pages < 30);
        turn(true);
    }
    assert(!has_return() && anchor().resource == "EPUB/notes.xhtml");

    open_contents(driver);
    driver.tap(Control::TocBase); settle();
    follow(0);
    const auto before_cancel = anchor();
    if (async) {
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(5000));
        driver.tap(Control::LinkBase + next_note_link(0)); driver.present();
        assert(app.view() == View::Loading && anchor() == before_cancel);
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        driver.tap(Control::Dismiss); settle();
        assert(has_return() && anchor() == before_cancel);
    }
    go_back();
    assert(!has_return() && anchor() == chapter_start);
    turn(false);
    driver.tap(Control::LinkBase + 2); driver.present(); driver.complete_content();
    assert(app.view() == View::Error && anchor() == contents_page);
    driver.close(); settle();
    assert(!has_return() && anchor() == contents_page);

    follow(0);
    driver.key(Input::K2); settle();
    assert(!has_return() && anchor() == contents_page);
    follow(0);
    turn(true);
    driver.key(Input::K2); driver.present(); driver.complete_content();
    assert(app.view() == View::Library);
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
        driver.tap(Control::ContentsJumpOpen); driver.present();
        if (percent) { driver.tap(Control::ContentsJumpPercent); driver.present(); }
    };

    enter_jump(true);
    jump_digits(driver, "41");
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    const auto target = app.saved_record()->anchor;
    assert(app.view() == View::Reading && target.resource == origin.resource && target != origin);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);

    enter_jump(false);
    jump_digits(driver, "2");
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    const auto before = app.saved_record()->anchor;
    assert(app.view() == View::Reading && before.resource == target.resource && before != target && before != origin);

    enter_jump(true);
    driver.tap(Control::ContentsJumpMinus); driver.present();
    const auto decremented = app.canvas().pixels();
    driver.tap(Control::ContentsJumpClear); driver.present(); jump_digits(driver, "40");
    assert(app.canvas().pixels() == decremented);
    driver.tap(Control::ContentsJumpClear); driver.present(); jump_digits(driver, "41");
    driver.tap(Control::ContentsJumpGo);
    assert(app.pending_frame());
    driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == target);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == before);

    enter_jump(false);
    jump_digits(driver, "2");
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.close(); driver.present(); driver.complete_content();
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto interior = app.saved_record()->anchor;
    assert(app.view() == View::Reading && interior.resource == before.resource && interior != before);

    enter_jump(false);
    jump_digits(driver, "2");
    assert(app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == before && app.canvas().pixel(0, 102) == 1);
    driver.tap(100, 50); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == interior);

    enter_jump(false);
    jump_digits(driver, "2");
    driver.tap(Control::ContentsJumpLocate); driver.present();
    assert(app.view() == View::Contents && app.control_bounds_for_test(Control::TocBase + 1));
    driver.tap(Control::TocBase + 1); driver.present(); driver.complete_content();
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
    driver.tap(Control::ContentsJumpGo);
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
        int previous_right = 0;
        for (const int entrance : {Control::ContentsToc, Control::ContentsBookmarks, Control::ContentsJumpOpen}) {
            const auto bounds = app.control_bounds_for_test(entrance);
            assert(bounds && bounds->x >= previous_right);
            previous_right = bounds->x + bounds->width;
            bool dark_ink = false;
            for (int y = bounds->y + 10; y < bounds->y + bounds->height - 10; ++y)
                for (int x = bounds->x; x < previous_right; ++x) dark_ink = dark_ink || app.canvas().pixel(x, y) < 5;
            assert(dark_ink);
        }
        shot(("quick-jump-entrance-" + language).c_str(), app);
        driver.tap(Control::ContentsBookmarks); driver.present();
        assert(!app.control_bounds_for_test(Control::ContentsJumpOpen));
        driver.tap(Control::ContentsToc); driver.present();
        driver.tap(Control::ContentsJumpOpen); driver.present(); jump_digits(driver, "2");
        assert(app.control_bounds_for_test(Control::ContentsJumpGo));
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
    driver.tap(Control::ContentsJumpOpen); driver.present();
    assert(app.view() == View::Contents && !app.control_bounds_for_test(Control::ContentsJumpChapter) &&
           !app.control_bounds_for_test(Control::ContentsJumpPercent));
    driver.tap(140, 528); driver.tap(160, 1136);
    assert(!app.pending_frame());
    jump_digits(driver, "0");
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(Control::ContentsJumpClear); driver.present();
    jump_digits(driver, "101");
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    driver.tap(Control::ContentsJumpBackspace); driver.present();
    assert(app.control_bounds_for_test(Control::ContentsJumpGo));
    assert(sleep_frame(app)); driver.present();
    app.wake(); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == origin);
    open_contents(driver); driver.tap(Control::ContentsJumpOpen); driver.present();
    assert(!app.control_bounds_for_test(Control::ContentsJumpGo));
    jump_digits(driver, txt ? "75" : "100");
    driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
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
    driver.tap(Control::Back); driver.present();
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


void run_effects_and_library_roots(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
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
        driver.tap(Control::Refresh); driver.present(); assert(app.view() == View::Refresh);
        driver.tap(Control::PageEffects); driver.present(); assert(app.view() == View::PageEffects);
        const auto initial_effect_pixels = app.canvas().pixels();
        driver.tap(Control::EffectOff);
        assert(!app.pending_frame() && app.canvas().pixels() == initial_effect_pixels);
        for (const auto& [effect, control] : {std::pair{PageEffect::Ripple, Control::EffectRipple},
                                              std::pair{PageEffect::Diagonal, Control::EffectDiagonal},
                                              std::pair{PageEffect::TouchPosition, Control::EffectTouchPosition},
                                              std::pair{PageEffect::Off, Control::EffectOff}}) {
            driver.tap(control); driver.present();
            assert(app.page_effect() == effect);
            const auto pixels = app.canvas().pixels();
            driver.tap(control);
            assert(!app.pending_frame() && app.canvas().pixels() == pixels);
            driver.refresh();
            assert(app.view() == View::PageEffects && app.page_effect() == effect);
            assert(app.saved_record() == record && read(config) == before);
        }
        app.set_page_effect(PageEffect::Diagonal);
        assert(app.pending_frame() && app.page_effect() == PageEffect::Diagonal);
        driver.present(); driver.refresh();
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Refresh);
        use_unified_footer_layout(root);
        ReaderApp restarted(root.string()); assert(restarted.page_effect() == PageEffect::Off);
    }
    {
        const auto home = card / "LibraryHome";
        fs::create_directories(home / "Books/Articles");
        fs::copy_file(fixtures / "valid.epub", home / "Books/book.epub");
        fs::copy_file(fixtures / "nested-toc.epub", home / "Books/Articles/article.epub");
        use_unified_footer_layout(home);
        ReaderApp app(home.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::EntryBase); driver.present();
        driver.tap(Control::Back); driver.present();
        driver.tap(Control::EntryBase + 1); driver.present();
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
            driver.tap(Control::Settings); driver.present();
            driver.tap(Control::StorageSettings); driver.present(); driver.complete_content();
            assert(app.view() == View::StorageSettings);
            return std::pair{library, app.canvas().pixels()};
        };
        const auto custom = screens("Manage");
        const auto defaults = screens("Books");
        assert(custom.first != defaults.first && custom.second != defaults.second);
    }
}

}

void run_app_navigation_suite(const Context& ctx, std::string_view filter) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    if (filter.empty()) {
        EpubDocument linear;
        Chapter chapter;
        std::string error;
        assert(linear.open((fixtures / "linear-empty.epub").string(), error));
        assert(linear.load_chapter(0, chapter, error, ChapterLoad::OriginalLayout));
        assert(chapter.runs.empty() && prepare_counted_chapter_cache(linear, 0, chapter, {}).bytes.empty());
        std::size_t index = 2;
        assert(!load_reading_content(FileStore(card.string()), linear, index, chapter, error, ChapterLoad::Reading,
                                     0, ChapterNavigation::Turn, [&] { return index == 3; }));
        assert(error == kChapterCancelled && chapter.text.empty());
        for (bool async : {false, true})
            for (bool original : {false, true})
                empty_chapter_test(card / (std::string("Empty") + (async ? "Async" : "Sync") +
                                            (original ? "Original" : "Unified")), fixtures, async, original);
    }
    const bool card_removal_only = filter == "card-removal-during-refresh";
    if (filter.empty() || card_removal_only) card_removal_during_refresh_test(card / "CardRemoval", fixtures);
    if (card_removal_only) return;
    const bool quick_jump_only = filter == "quick-chapter-jump";
    if (filter.empty() || quick_jump_only) {
        quick_chapter_jump_test(card / "QuickJumpSync", fixtures, false);
        quick_chapter_jump_test(card / "QuickJumpAsync", fixtures, true);
        quick_jump_estimated_percent_test(card / "QuickJumpEstimatedPercent", fixtures);
        quick_jump_without_contents_test(card / "QuickJumpNoEpubToc", fixtures, false);
        quick_jump_without_contents_test(card / "QuickJumpNoTxtToc", fixtures, true);
        quick_jump_localization_test(card / "QuickJumpLocalization", fixtures);
    }
    if (quick_jump_only) return;
    const bool link_return_only = filter == "link-return";
    if (filter.empty() || link_return_only)
        for (bool async : {false, true})
            link_return_test(card / (async ? "LinkReturnAsync" : "LinkReturnSync"), fixtures, async);
    if (link_return_only) return;
    bool tested_origin = false;
    for (bool async : {false, true})
        for (const std::string scenario : {"first-frame", "management", "details", "settings", "invalid-settings", "screen", "reading",
                                            "typography-settings", "sleep-settings", "sleep-settings-custom", "sleep-power", "sleep-library", "sleep-reading", "retry-save", "retry-settings", "offline-settings", "offline-reading", "card-library", "card-settings", "local-settings"}) {
            if (scenario.rfind("retry-", 0) == 0 && !async) continue;
            if (!filter.empty() && scenario != filter) continue;
            tested_origin = true;
            return_origin_test(card / (scenario + (async ? "Async" : "Sync")), fixtures, async, scenario);
        }
    assert(tested_origin);
    if (!filter.empty()) return;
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

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
    library_scan_failure_test(card / "LibraryScanFailure");
#endif
    library_recent_ranking_test(card / "LibraryRecentRanking");
    library_first_frame_test(card / "LibraryFirstFrame");
    bottom_bar_alignment_test(card / "BottomBars");
    for (bool async : {false, true}) library_root_state_test(card / (async ? "RootStateAsync" : "RootStateSync"), async);
    for (bool async : {false, true}) {
        library_saved_heading_test(card / (async ? "TxtDetailsAsync" : "TxtDetailsSync"), fixtures, async,
                                   "toc-utf-8.txt", "第一章 边界😀");
        library_saved_heading_test(card / (async ? "EpubDetailsAsync" : "EpubDetailsSync"), fixtures, async,
                                   "multi-part.epub", "后段");
    }
    library_navigation_cover_cache_test(card / "LibraryNavigationCoverCache", fixtures);
    for (bool async : {false, true})
        for (bool grid : {false, true})
            library_resume_pagination_test(card / (std::string("ResumePages") + (grid ? "Grid" : "List") +
                                           (async ? "Async" : "Sync")), fixtures, grid, async);
    library_recent_return_test(card / "LibraryRecentReturn");
    for (bool async : {false, true})
        for (bool recent : {false, true})
            library_folder_return_test(card / (std::string("FolderReturn") + (recent ? "Recent" : "Name") +
                                       (async ? "Async" : "Sync")), recent, async);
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
    run_effects_and_library_roots(ctx);
}

}
