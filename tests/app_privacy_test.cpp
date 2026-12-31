#include "app_test_support.h"
#include "pico_page/passcode.h"

namespace pico_page::app_test {
namespace {

constexpr int sleep_hint_top = 1100;
constexpr auto kSettings = "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\n[keys]\nk1='home'\nk3='next_page'\n[power]\nsleep_screen='simple'\n";

struct Reader {
    ReaderApp app;
    Driver driver{app};
    Reader(const fs::path& root, bool async) : app(root.string(), "privacy-test", true, async) { assert(app.initialize()); driver.present(); settle(); }
    void settle() {
        for (int i = 0; i < 3; ++i) { app.poll_background(); if (app.pending_frame()) driver.present(); driver.complete_content(); }
    }
    void tap(ControlTap control) { driver.tap(control); settle(); }
    void enter(std::string_view digits) {
        for (const char digit : digits) driver.tap(Control::PasscodeDigitBase + (digit - '0'));
        settle();
    }
    bool shows(int control) const { return app.control_bounds_for_test(control).has_value(); }
    std::vector<std::uint8_t> sleep() {
        assert(sleep_frame(app) && app.view() == View::Sleeping);
        const auto pixels = app.canvas().pixels();
        driver.present();
        return {pixels.begin(), pixels.begin() + 342 * sleep_hint_top};
    }
    void wake() { app.wake(); settle(); }
    void open_privacy() { tap(Control::Settings); tap(Control::PrivacySettings); assert(app.view() == View::PrivacySettings); }
    void leave_settings() { tap(Control::Back); tap(Control::Back); assert(app.view() == View::Library); }
    void show_library() {
        driver.tap(342, 500); settle(); assert(app.view() == View::Tools);
        tap(Control::Library); assert(app.view() == View::Library);
    }
};

fs::path make_card(const fs::path& root) {
    write(root / "PicoPage/settings.toml", kSettings);
    write(root / "Books/a.txt", std::string(40000, 'a') + "\n");
    write(root / "Books/b.txt", std::string(40000, 'b') + "\n");
    return root;
}

void save_passcode(const fs::path& root, bool lock_screen) {
    passcode::Record record;
    std::string error;
    assert(passcode::create("1234", lock_screen, record) && passcode::save(root.string(), record, error));
}

void hidden_book_test(const fs::path& root, bool async) {
    make_card(root);
    Reader reader(root, async);
    const auto unopened = reader.sleep(); reader.wake();
    reader.open_privacy();
    shot("privacy", reader.app);
    assert(!reader.shows(Control::PrivacyChange));
    reader.tap(Control::PrivacyHideBook);
    assert(reader.app.view() == View::PrivacySettings && read(root / "PicoPage/settings.toml").find("sleep_hide_book = true") != std::string::npos);
    reader.leave_settings();
    for (const char* style : {"simple", "reading"}) {
        auto config = read(root / "PicoPage/settings.toml");
        const auto at = config.find("sleep_screen=") + std::strlen("sleep_screen=");
        config.replace(at, config.find('\n', at) - at, std::string("'") + style + "'");
        write(root / "PicoPage/settings.toml", config);
        Reader hidden(root, async);
        opened(hidden.app, "Books/a.txt"); hidden.settle();
        assert(hidden.sleep() == unopened);
        hidden.wake();
        assert(hidden.app.view() == View::Reading);
    }
    Reader shown(root, async);
    shown.open_privacy(); shown.tap(Control::PrivacyHideBook);
    assert(read(root / "PicoPage/settings.toml").find("sleep_hide_book") == std::string::npos);
    shown.leave_settings();
    opened(shown.app, "Books/a.txt"); shown.settle();
    assert(shown.sleep() != unopened);
}

void choose_passcode_test(const fs::path& root, bool async) {
    make_card(root);
    const auto path = root / "PicoPage/lock.toml";
    Reader reader(root, async);
    reader.open_privacy();
    reader.tap(Control::PrivacyLock);
    assert(reader.app.view() == View::Passcode && !fs::exists(path));
    reader.enter("12");
    reader.tap(Control::PasscodeBackspace);
    reader.enter("234"); reader.enter("1235");
    assert(reader.app.view() == View::Passcode && !fs::exists(path));
    reader.tap(Control::Back);
    assert(reader.app.view() == View::PrivacySettings);
    reader.tap(Control::PrivacyLock); reader.enter("1234"); reader.enter("1234");
    assert(reader.app.view() == View::PrivacySettings && fs::exists(path) && reader.shows(Control::PrivacyChange));
    shot("privacy-on", reader.app);

    reader.tap(Control::PrivacyChange); reader.enter("1234"); reader.enter("0000"); reader.enter("0000");
    passcode::Record record;
    assert(reader.app.view() == View::PrivacySettings && passcode::load(root.string(), record) == passcode::State::Ready &&
           record.lock_screen && passcode::matches(record, "0000"));
    reader.tap(Control::PrivacyLock); reader.enter("1234");
    assert(reader.app.view() == View::Passcode && passcode::load(root.string(), record) == passcode::State::Ready && record.lock_screen);
    reader.enter("0000");
    assert(reader.app.view() == View::PrivacySettings && passcode::load(root.string(), record) == passcode::State::Ready && !record.lock_screen);

    const auto stored = read(path);
    fs::create_directories(path.string() + ".swap");
    reader.tap(Control::PrivacyLock); reader.enter("0000");
    assert(reader.app.view() == View::PrivacySettings && read(path) == stored);
    reader.leave_settings();
    reader.sleep(); reader.wake();
    assert(reader.app.view() == View::Library);
}

void lock_test(const fs::path& root, bool async) {
    make_card(root);
    save_passcode(root, true);
    Reader reader(root, async);
    auto& app = reader.app;
    const auto locked = [&] { return app.view() == View::Passcode && !reader.shows(Control::EntryBase) && !reader.shows(Control::Back); };
    assert(locked());
    shot("lock", app);
    for (const auto key : {Input::K1, Input::K3, Input::SwipeBack}) { reader.driver.key(key); reader.settle(); assert(locked()); }
    reader.driver.refresh(); assert(locked());
    assert(app.show_power_menu()); reader.settle(); assert(app.view() == View::PowerMenu);
    reader.tap(Control::PowerCancel); assert(locked());
    reader.sleep(); reader.wake(); assert(locked());
    reader.enter("1234");
    assert(app.view() == View::Library);

    opened(app, "Books/a.txt"); reader.settle();
    reader.driver.key(Input::K3); reader.settle(); app.save_progress(); reader.settle();
    const auto position = app.saved_record();
    assert(position);
    reader.sleep(); reader.wake(); assert(locked());
    reader.sleep(); reader.wake(); assert(locked());

    reader.driver.tap(Control::PasscodeDigitBase + 9); app.poll_background();
    assert(app.pending_frame()); app.complete_frame(false);
    for (int i = 0; i < 4 && app.view() != View::Error; ++i) { app.poll_background(); if (app.pending_frame()) app.complete_frame(true); }
    if (app.pending_frame()) reader.driver.present();
    assert(app.view() == View::Error);
    for (const auto key : {Input::K1, Input::SwipeBack}) { reader.driver.key(key); reader.settle(); assert(app.view() == View::Error); }
    reader.tap(Control::Back); assert(locked());

    for (int i = 0; i < passcode::Attempts::limit; ++i) { assert(reader.shows(Control::PasscodeDigitBase)); reader.enter("9999"); assert(locked()); }
    shot("lock-wait", app);
    assert(!reader.shows(Control::PasscodeDigitBase) && !reader.shows(Control::PasscodeBackspace));
    reader.sleep(); reader.wake(); assert(locked() && !reader.shows(Control::PasscodeDigitBase));
    app.end_passcode_wait_for_test(); reader.settle();
    assert(reader.shows(Control::PasscodeDigitBase));
    reader.enter("1234");
    assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor == position->anchor);

    reader.sleep(); reader.wake(); assert(locked());
    const auto without_card = [&](ReaderApp& shown) {
        shown.card_unavailable(CardIssue::Removed);
        assert(shown.view() == View::Library && shown.pending_frame());
        shown.complete_frame(true);
        shown.input({{100000, Phase::Begin, Input::SwipeBack}, false, 0, 0});
        assert(shown.view() == View::Library && !shown.control_bounds_for_test(Control::Tools));
    };
    without_card(app);
    Reader asleep(root, async);
    asleep.enter("1234"); opened(asleep.app, "Books/a.txt"); asleep.settle();
    asleep.sleep(); without_card(asleep.app);
}

void unreadable_passcode_test(const fs::path& root, bool async) {
    make_card(root);
    write(root / "PicoPage/lock.toml", "schema_version = 1\n");
    Reader reader(root, async);
    assert(reader.app.view() == View::Passcode && !reader.shows(Control::PasscodeDigitBase) && reader.shows(Control::PowerMenu));
    shot("lock-unreadable", reader.app);
    reader.sleep(); reader.wake();
    assert(reader.app.view() == View::Passcode && !reader.shows(Control::PasscodeDigitBase));
    reader.tap(Control::PowerMenu); assert(reader.app.view() == View::PowerMenu);
    reader.tap(Control::PowerCancel); assert(reader.app.view() == View::Passcode);
}

void kept_page_test(const fs::path& root, bool async) {
    make_card(root);
    auto config = read(root / "PicoPage/settings.toml");
    config.replace(config.find("'simple'"), 8, "'reading'");
    write(root / "PicoPage/settings.toml", config);
    std::vector<std::uint8_t> frames[2];
    for (const bool lock : {false, true}) {
        if (lock) save_passcode(root, true);
        Reader reader(root, async);
        if (lock) reader.enter("1234");
        opened(reader.app, "Books/a.txt"); reader.settle();
        frames[lock] = reader.sleep();
    }
    const auto ink = [](const std::vector<std::uint8_t>& pixels) {
        return std::count_if(pixels.begin(), pixels.end(), [](std::uint8_t byte) { return byte != 0xff; });
    };
    assert(ink(frames[1]) * 4 < ink(frames[0]));
}

void private_shelf_test(const fs::path& root, bool async) {
    make_card(root);
    const auto recent = root / "PicoPage/data/recent-books.txt", last = root / "PicoPage/data/last-book.txt";
    Reader reader(root, async);
    auto& app = reader.app;
    opened(app, "Books/b.txt"); reader.settle(); app.save_progress(); reader.settle();
    opened(app, "Books/a.txt"); reader.settle();
    reader.driver.key(Input::K3); reader.settle(); app.save_progress(); reader.settle();
    reader.show_library();
    assert(read(last) == "Books/a.txt\n");

    reader.tap(Control::OrganizeOpen); reader.tap(Control::EntryBase); reader.tap(Control::OrganizeMove);
    assert(app.view() == View::OrganizeMove && !reader.shows(Control::OrganizeFolderBase + 1));
    reader.tap(Control::Back); reader.tap(Control::Back);
    reader.open_privacy();
    reader.tap(Control::PrivacyShelf); reader.enter("1234"); reader.enter("1234");
    assert(app.view() == View::Library && fs::is_directory(root / "Private") && !reader.shows(Control::EntryBase) && !reader.shows(Control::Tools));
    shot("shelf-empty", app);
    reader.tap(Control::Back); assert(app.view() == View::PrivacySettings);
    reader.leave_settings();
    assert(reader.shows(Control::EntryBase + 1));

    reader.tap(Control::OrganizeOpen); reader.tap(Control::EntryBase); reader.tap(Control::OrganizeMove);
    shot("shelf-move", app);
    reader.tap(Control::OrganizeFolderBase + 1);
    assert(app.view() == View::Library && fs::exists(root / "Private/a.txt") && fs::exists(root / "Private/a.txt.picopage/progress.json"));
    assert(read(last) == "Books/b.txt\n" && read(recent).find("a.txt") == std::string::npos);
    assert(reader.shows(Control::Tools) && !reader.shows(Control::EntryBase + 1));

    const auto reopen_shelf = [&] {
        reader.open_privacy(); reader.tap(Control::PrivacyShelf);
        assert(app.view() == View::Passcode);
        reader.enter("4321"); assert(app.view() == View::Passcode);
        reader.enter("1234"); assert(app.view() == View::Library && reader.shows(Control::EntryBase) && !reader.shows(Control::Tools));
    };
    reopen_shelf();
    assert(!reader.shows(Control::LibrarySort) && reader.shows(Control::OrganizeOpen));
    shot("shelf", app);
    reader.tap(Control::EntryBase); assert(app.view() == View::Reading);
    const auto moved_position = app.saved_record();
    assert(moved_position && moved_position->anchor.offset);
    reader.driver.key(Input::K3); reader.settle();
    if (app.save_due()) { app.save_progress(); reader.settle(); }
    assert(app.saved_record()->anchor.offset > moved_position->anchor.offset);
    assert(!app.save_due() && read(last) == "Books/b.txt\n" && read(recent).find("a.txt") == std::string::npos);
    const auto position = app.saved_record();
    reader.show_library();
    assert(reader.shows(Control::EntryBase) && !reader.shows(Control::Tools));

    reader.tap(Control::EntryBase); assert(app.view() == View::Reading);
    reader.driver.key(Input::K1); reader.settle();
    assert(app.view() == View::Library && reader.shows(Control::Tools) && !reader.shows(Control::EntryBase + 1));
    assert(app.status().empty());
    const auto library_above_footer = [&] {
        const auto pixels = app.canvas().pixels();
        return std::vector<std::uint8_t>(pixels.begin(), pixels.begin() + 342 * sleep_hint_top);
    };
    const auto home = library_above_footer();

    reopen_shelf();
    reader.tap(Control::EntryBase); assert(app.view() == View::Reading && app.saved_record()->anchor == position->anchor);
    const auto asleep = reader.sleep();
    reader.wake();
    assert(app.view() == View::Library && reader.shows(Control::Tools) && app.status().empty() && library_above_footer() == home);
    reader.sleep(); reader.wake();
    reopen_shelf();
    reader.sleep(); reader.wake();
    assert(app.view() == View::Library && app.status().empty() && library_above_footer() == home);

    save_passcode(root, true);
    Reader locked(root, async);
    locked.enter("1234"); locked.open_privacy(); locked.tap(Control::PrivacyShelf); locked.enter("1234");
    locked.tap(Control::EntryBase); assert(locked.app.view() == View::Reading);
    assert(locked.sleep() == asleep);
    locked.wake(); assert(locked.app.view() == View::Passcode);
    locked.enter("1234");
    assert(locked.app.view() == View::Reading && locked.app.saved_record()->anchor == position->anchor);
    locked.show_library();
    locked.driver.hold(Control::EntryBase); locked.settle(); assert(locked.app.view() == View::BookDetails);
    locked.tap(Control::DetailMove); locked.tap(Control::OrganizeFolderBase);
    assert(fs::exists(root / "Books/a.txt") && locked.app.view() == View::Library && !locked.shows(Control::Tools));

    write(root / "Private/folder/c.txt", "c");
    locked.tap(Control::Back); locked.tap(Control::PrivacyShelf); locked.enter("1234");
    locked.tap(Control::EntryBase); assert(locked.app.view() == View::Library && locked.shows(Control::EntryBase));
    locked.tap(Control::Back); assert(locked.app.view() == View::Library && !locked.shows(Control::Tools));
    locked.tap(Control::Back); locked.leave_settings();
    locked.driver.hold(Control::EntryBase); locked.settle(); assert(locked.app.view() == View::BookDetails);
    locked.tap(Control::DetailMove);
    int target = 0;
    while (locked.shows(Control::OrganizeFolderBase + target + 1)) ++target;
    assert(target == 2);
    locked.tap(Control::OrganizeFolderBase + 1);
    assert(fs::exists(root / "Private/a.txt") && locked.app.view() == View::Library && locked.shows(Control::Tools));
}

void shelf_shortcut_test(const fs::path& root, bool async) {
    constexpr int title_x = 60, title_y = 50;
    make_card(root);
    write(root / "Books/folder/c.txt", "c");
    {
        Reader reader(root, async);
        assert(!reader.app.can_long_press_at(title_x, title_y));
        reader.driver.hold(title_x, title_y); reader.settle();
        assert(reader.app.view() == View::Library);
    }
    save_passcode(root, false);
    write(root / "Private/a.txt", "a");
    Reader reader(root, async);
    auto& app = reader.app;
    const auto hold_title = [&](Reader& target) { target.driver.hold(title_x, title_y); target.settle(); };
    const auto at_home = [&] { return app.view() == View::Library && reader.shows(Control::Settings) && !app.pending_frame(); };
    assert(app.can_long_press_at(title_x, title_y));
    reader.driver.tap(title_x, title_y); assert(at_home());
    for (const char* language : {"zh-Hans", "zh-Hant", "en", "vi"}) {
        const auto card = root / language;
        make_card(card);
        write(card / "PicoPage/settings.toml", std::string(kSettings) + "[system]\nlanguage='" + language + "'\n");
        save_passcode(card, false);
        Reader translated(card, async);
        const auto statistics = translated.app.control_bounds_for_test(Control::StatisticsOpen);
        assert(statistics && translated.app.can_long_press_at(title_x, title_y) && !translated.app.can_long_press_at(statistics->x, title_y));
    }

    hold_title(reader); assert(app.view() == View::Passcode);
    shot("shelf-shortcut", app);
    reader.tap(Control::Back); assert(at_home());
    hold_title(reader); reader.enter("4321"); assert(app.view() == View::Passcode);
    reader.enter("1234"); assert(app.view() == View::Library && !reader.shows(Control::Settings) && reader.shows(Control::EntryBase));
    assert(!app.can_long_press_at(title_x, title_y));
    reader.tap(Control::EntryBase); assert(app.view() == View::Reading);
    reader.show_library(); assert(!reader.shows(Control::Settings));
    reader.tap(Control::Back); assert(at_home());
    hold_title(reader); assert(app.view() == View::Passcode);
    reader.sleep(); reader.wake(); assert(at_home());

    hold_title(reader); reader.driver.tap(Control::PasscodeDigitBase + 1); app.poll_background();
    assert(app.pending_frame()); app.complete_frame(false);
    for (int i = 0; i < 4 && app.view() != View::Error; ++i) { app.poll_background(); if (app.pending_frame()) app.complete_frame(true); }
    if (app.pending_frame()) reader.driver.present();
    assert(app.view() == View::Error);
    reader.tap(Control::Back); assert(at_home());

    reader.open_privacy(); reader.tap(Control::PrivacyShelf); reader.enter("1234");
    reader.tap(Control::Back); assert(app.view() == View::PrivacySettings);
    reader.leave_settings();
    reader.tap(Control::OrganizeOpen); assert(!app.can_long_press_at(title_x, title_y));
    reader.tap(Control::Back); assert(at_home());
    reader.tap(Control::EntryBase); assert(app.view() == View::Library && reader.shows(Control::Back) && !app.can_long_press_at(title_x, title_y));

    save_passcode(root, true);
    Reader locked(root, async);
    locked.enter("1234"); hold_title(locked); locked.enter("1234");
    locked.tap(Control::EntryBase); assert(locked.app.view() == View::Reading);
    locked.sleep(); locked.wake(); locked.enter("1234"); assert(locked.app.view() == View::Reading);
    locked.show_library(); locked.tap(Control::Back);
    assert(locked.app.view() == View::Library && locked.shows(Control::Settings));
    locked.app.card_unavailable(CardIssue::Removed);
    assert(!locked.app.can_long_press_at(title_x, title_y));
}
}

void run_app_privacy_suite(const Context& ctx) {
    for (const bool async : {false, true}) {
        const auto card = [&](const char* name) { return ctx.card / (std::string(name) + (async ? "Async" : "Sync")); };
        hidden_book_test(card("HiddenBook"), async);
        choose_passcode_test(card("ChoosePasscode"), async);
        lock_test(card("Lock"), async);
        unreadable_passcode_test(card("UnreadablePasscode"), async);
        kept_page_test(card("KeptPage"), async);
        private_shelf_test(card("PrivateShelf"), async);
        shelf_shortcut_test(card("ShelfShortcut"), async);
    }
}

}
