#include "pico_page/app.h"
#include "../firmware/components/reader_app/controls.h"
#include "pico_page/clock_time.h"
#include "pico_page/store.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <unistd.h>
using namespace pico_page;
using app_detail::Control;
namespace fs = std::filesystem;
static void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path()); std::ofstream(path) << text;
}
struct Driver {
    ReaderApp& app;
    std::uint64_t sequence = 0;
    void present() {
        while (!app.pending_frame() && std::string_view(app.background_state()) == "library-scan") app.poll_background();
        assert(app.pending_frame()); app.complete_frame(true); assert(!app.pending_frame());
    }
    void input(Input key, bool touch = false, int x = 0, int y = 0, bool queued = false) {
        ++sequence;
        app.input({{sequence, Phase::Begin, key}, touch, x, y, queued});
        app.input({{sequence, Phase::End, key}, touch, x, y, queued});
    }
    void tap(int control) {
        const auto bounds = app.control_bounds_for_test(control);
        assert(bounds);
        tap(bounds->x + bounds->width / 2, bounds->y + bounds->height / 2);
    }
    void tap(int x, int y) { input(Input::TouchCenter, true, x, y); }
    void swipe(bool next) { input(next ? Input::Next : Input::Previous, false, 300, 500); }
    void capture(const std::string& path) {
        std::ofstream out(path, std::ios::binary);
        out << "P5\n684 1216\n255\n";
        for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x) out.put(app.canvas().pixel(x, y) * 17);
    }
    void refresh() {
        const auto pixels = app.canvas().pixels(); input(Input::K2);
        assert(app.view() == View::Onboarding && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(app.canvas().pixels() == pixels); present();
    }
    void sleep() {
        const auto pixels = app.canvas().pixels();
        assert(app.begin_sleep()); if (app.pending_frame()) present();
        assert(app.prepare_sleep()); present(); assert(app.view() == View::Sleeping);
        app.wake(); assert(app.view() == View::Onboarding); present();
        assert(app.canvas().pixels() == pixels);
    }
};
int main(int argc, char** argv) {
    char temp[] = "/tmp/pico-onboarding-XXXXXX"; assert(mkdtemp(temp)); const fs::path base(temp);
    const fs::path shots = argc > 1 ? argv[1] : temp;
    fs::create_directories(shots);
    {
        const auto root = base / "mapped";
        put(root / "PicoPage/settings.toml", "schema_version=1\nonboarding.in_progress=true\n[keys]\nk1='back'\nk2='home'\nk3='toolbar'\n");
        ReaderApp app(root.string()); Driver d{app};
        assert(app.initialize() && app.view() == View::Onboarding); d.present();
        for (const auto key : {Input::K1, Input::K2, Input::K3}) d.input(key);
        d.input(Input::Next, false, 683, 500); d.input(Input::Previous, false, 0, 500);
        assert(!app.pending_frame() && app.view() == View::Onboarding);
    }
    for (bool async : {false, true}) {
        const auto root = base / (async ? "async" : "sync"); fs::create_directories(root / "Books");
        FileStore store(root.string()); assert(store.needs_onboarding());
        {
            ReaderApp app(root.string(), "onboarding", true, async); Driver d{app};
            assert(app.initialize() && app.view() == View::Onboarding);
            assert(app.pending_frame()->refresh == RefreshIntent::FullClean); d.present();
            d.capture((shots / "language.pgm").string()); d.refresh(); d.sleep();
            assert(!fs::exists(root / "PicoPage/settings.toml"));
            d.input(Input::K1); d.tap(300, 700); assert(!app.pending_frame());
            d.tap(Control::OnboardingNext); d.present();
            d.capture((shots / "welcome.pgm").string()); d.refresh(); d.sleep();
            const auto welcome = app.canvas().pixels();
            d.input(Input::K1); d.present(); d.input(Input::K3); d.present();
            assert(app.canvas().pixels() == welcome && !fs::exists(root / "PicoPage/settings.toml"));
            d.tap(300, 700); assert(!app.pending_frame());
            d.tap(Control::OnboardingStart); d.present(); d.capture((shots / "practice.pgm").string());
            const auto practice = app.canvas().pixels(); d.refresh(); d.sleep();
            d.tap(100, 500); d.input(Input::K1); d.input(Input::Previous); assert(!app.pending_frame());
            d.tap(300, 500); d.present(); d.capture((shots / "practice-toolbar.pgm").string());
            const auto toolbar = app.canvas().pixels(); assert(toolbar != practice);
            d.input(Input::K1); d.input(Input::K3); d.input(Input::Next); assert(!app.pending_frame());
            d.tap(Control::Contents); d.present(); d.capture((shots / "practice-tool.pgm").string());
            assert(app.canvas().pixels() != toolbar);
            d.tap(Control::Contents); d.tap(300, 50); assert(!app.pending_frame());
            d.tap(600, 700); d.present(); assert(app.canvas().pixels() == practice);
            d.input(Input::K3, false, 0, 0, true); assert(!app.pending_frame());
            d.tap(600, 500); const auto turned = app.canvas().pixels(); assert(turned != practice);
            app.input({{d.sequence, Phase::End, Input::TouchCenter}, true, 600, 500});
            assert(app.canvas().pixels() == turned); d.present();
            d.capture((shots / "practice-previous.pgm").string()); d.sleep();
            d.input(Input::K1); d.present(); d.capture((shots / "practice-open.pgm").string());
            d.tap(300, 500); d.present(); d.tap(300, 900); d.present();
            d.capture((shots / "practice-done.pgm").string()); d.refresh();
            const auto done = app.canvas().pixels();
            d.tap(300, 500); d.present(); d.tap(Control::Sync); d.present();
            assert(app.view() == View::Onboarding && app.canvas().pixels() != done);
            d.tap(300, 700); d.present(); assert(app.canvas().pixels() == done);
            d.swipe(true); d.present(); d.swipe(false); d.present(); assert(app.canvas().pixels() == done);
            d.tap(Control::OnboardingNext); d.present(); d.capture((shots / "tools.pgm").string()); d.refresh(); d.sleep();
            d.tap(300, 420); assert(!app.pending_frame());
            const auto tools = app.canvas().pixels();
            d.tap(Control::OnboardingNext); d.present(); d.capture((shots / "daily.pgm").string()); d.refresh(); d.sleep();
            assert(app.canvas().pixels() != tools && !app.control_bounds_for_test(Control::OnboardingNext));
            d.input(Input::K1); d.tap(600, 50); d.tap(300, 420); assert(!app.pending_frame());
            d.tap(Control::OnboardingFinish); d.present(); assert(app.view() == View::Library);
            assert(store.load_settings().settings.onboarding_done && !store.needs_onboarding());
        }
        ReaderApp upgraded(root.string()); Driver d{upgraded}; assert(upgraded.initialize()); d.present();
        assert(upgraded.view() == View::Library);
        d.tap(Control::Settings); d.present(); d.tap(Control::Help); d.present(); d.tap(Control::HelpPageBase); d.present(); assert(upgraded.view() == View::Help);
        const auto before = store.settings_snapshot().global_source;
        d.capture((shots / "help.pgm").string());
        d.tap(Control::OnboardingReplay); d.present(); assert(upgraded.view() == View::Onboarding);
        d.tap(Control::Back); d.present(); assert(upgraded.view() == View::Help);
        d.tap(Control::HelpPageBase); d.present(); d.tap(Control::OnboardingReplay); d.present(); d.input(Input::K3); d.present();
        for (int i = 0; i < 5; ++i) { d.input(Input::Next); d.present(); }
        d.input(Input::K3); d.present(); assert(upgraded.view() == View::Help);
        assert(store.settings_snapshot().global_source == before);
        d.tap(Control::HelpPageBase); d.present(); d.tap(Control::OnboardingReplay); d.present(); upgraded.show_error("测试错误"); d.present();
        d.tap(Control::Back); d.present(); assert(upgraded.view() == View::Help && !upgraded.status().empty());
        const auto contents = upgraded.canvas().pixels();
        d.input(Input::TouchCenter, true, 342, 1160);
        assert(upgraded.view() == View::Help && !upgraded.pending_frame() && upgraded.canvas().pixels() == contents);
    }
    const std::pair<const char*, int> skip_points[] = {{"skip-welcome", 1}, {"skip-practice", 2}, {"skip-tools", 5}};
    for (const auto& [name, page_turns] : skip_points) {
        const auto root = base / name; fs::create_directories(root);
        ReaderApp app(root.string()); Driver d{app}; assert(app.initialize()); d.present();
        for (int i = 0; i < page_turns; ++i) { d.input(Input::K3); d.present(); }
        d.tap(Control::OnboardingFinish); d.present();
        assert(app.view() == View::Library && FileStore(root.string()).load_settings().settings.onboarding_done);
    }
    struct LanguageChoice {
        i18n::Language language;
        std::string tag;
        int control;
        int offset_minutes;
    };
    const LanguageChoice language_choices[] = {
        {i18n::Language::TraditionalChinese, "traditional", Control::LanguageTraditional, clock_time::default_offset_minutes},
        {i18n::Language::English, "english", Control::LanguageEnglish, 0},
        {i18n::Language::Vietnamese, "vietnamese", Control::LanguageVietnamese, 420},
    };
    for (const auto& [language, tag, choice, offset_minutes] : language_choices) for (bool async : {false, true}) {
        const auto root = base / (tag + (async ? "-async" : "-sync")); fs::create_directories(root);
        FileStore store(root.string());
        {
            ReaderApp app(root.string(), "onboarding-language", true, async); Driver d{app};
            assert(app.initialize() && app.view() == View::Onboarding); d.present();
            d.tap(Control::LanguageSimplified); assert(!app.pending_frame());
            assert(!fs::exists(root / "PicoPage/settings.toml"));
            assert(store.load_settings().settings.timezone_offset_minutes == clock_time::default_offset_minutes);
            fs::create_directories(root / "PicoPage/settings.toml.tmp");
            d.tap(choice); d.present();
            assert(app.language() == i18n::Language::SimplifiedChinese && !app.status().empty());
            assert(!fs::exists(root / "PicoPage/settings.toml"));
            fs::remove(root / "PicoPage/settings.toml.tmp");
            d.tap(choice); d.present();
            assert(app.language() == language);
            const auto saved = store.load_settings();
            assert(saved.diagnostics.empty() && saved.settings.language == language &&
                   saved.settings.onboarding_in_progress && !saved.settings.onboarding_done &&
                   saved.settings.timezone_offset_minutes == offset_minutes);
            assert(store.needs_onboarding());
            d.capture((shots / ("language-" + tag + ".pgm")).string()); d.refresh(); d.sleep();
            d.input(Input::TouchCenter, true, 300, 200, true); assert(!app.pending_frame());
            assert(app.language() == language);
            fs::create_directory(root / "PicoPage/settings.toml.tmp");
            d.tap(Control::LanguageSimplified); d.present();
            assert(app.language() == language && !app.status().empty());
            assert(store.load_settings().settings.language == language &&
                   store.load_settings().settings.timezone_offset_minutes == offset_minutes);
            d.capture((shots / ("language-save-failed-" + tag + ".pgm")).string());
            fs::remove(root / "PicoPage/settings.toml.tmp");
            d.tap(Control::LanguageSimplified); d.present(); assert(app.language() == i18n::Language::SimplifiedChinese);
            assert(store.load_settings().settings.timezone_offset_minutes == clock_time::default_offset_minutes);
            d.tap(choice); d.present(); assert(store.needs_onboarding());
            d.tap(Control::OnboardingNext); d.present(); d.capture((shots / ("welcome-" + tag + ".pgm")).string());
            d.tap(300, 200); assert(!app.pending_frame() && !app.control_bounds_for_test(choice));
            assert(app.language() == language);
            d.tap(Control::Back); d.present();
            d.capture((shots / ("language-return-" + tag + ".pgm")).string());
        }
        {
            ReaderApp reboot(root.string(), "onboarding-language", true, async); Driver d{reboot};
            assert(reboot.initialize() && reboot.view() == View::Onboarding);
            assert(reboot.language() == language); d.present();
            assert(store.load_settings().settings.timezone_offset_minutes == offset_minutes);
            d.input(Input::K3); d.present(); d.sleep();
            d.input(Input::K3); d.present(); d.sleep();
            if (language == i18n::Language::Vietnamese) d.capture((shots / "practice-vietnamese.pgm").string());
            for (int i = 0; i < 3; ++i) { d.input(Input::K3); d.present(); }
            d.capture((shots / ("tools-" + tag + ".pgm")).string());
            d.input(Input::K3); d.present(); d.capture((shots / ("daily-" + tag + ".pgm")).string());
            d.tap(Control::OnboardingFinish); d.present(); assert(reboot.view() == View::Library);
            assert(store.load_settings().settings.onboarding_done && !store.load_settings().settings.onboarding_in_progress);
            assert(!store.needs_onboarding());
        }
        {
            ReaderApp replay(root.string()); Driver d{replay}; assert(replay.initialize()); d.present();
            d.tap(Control::Settings); d.present(); d.tap(Control::Help); d.present(); d.tap(Control::HelpPageBase); d.present(); d.tap(Control::OnboardingReplay); d.present();
            assert(replay.view() == View::Onboarding);
            d.tap(Control::LanguageSimplified); d.present(); assert(replay.language() == i18n::Language::SimplifiedChinese);
            assert(store.load_settings().settings.onboarding_done && !store.load_settings().settings.onboarding_in_progress);
            assert(store.load_settings().settings.timezone_offset_minutes == offset_minutes);
            assert(!store.needs_onboarding()); d.sleep();
            d.tap(Control::OnboardingNext); d.present(); d.tap(Control::Back); d.present();
            d.capture((shots / ("language-replay-" + tag + ".pgm")).string());
            d.tap(Control::Back); d.present(); assert(replay.view() == View::Help);
        }
    }
    for (bool async : {false, true}) {
        const auto root = base / (async ? "choose-twice-async" : "choose-twice-sync");
        const auto config = root / "PicoPage/settings.toml";
        put(config, "schema_version=1\nonboarding.in_progress=true\nsystem.timezone=\"UTC-9:30\"\n");
        FileStore store(root.string());
        ReaderApp app(root.string(), "onboarding-timezone", true, async); Driver d{app};
        assert(app.initialize() && app.view() == View::Onboarding); d.present();
        d.tap(Control::LanguageSimplified);
        assert(!app.pending_frame() && store.load_settings().settings.timezone_offset_minutes == -570);
        d.tap(Control::LanguageVietnamese); d.present();
        assert(store.load_settings().settings.timezone_offset_minutes == 420);
        d.tap(Control::OnboardingNext); d.present(); d.tap(Control::Back); d.present();
        d.tap(Control::LanguageEnglish); d.present();
        assert(app.language() == i18n::Language::English && store.load_settings().settings.timezone_offset_minutes == 0);
    }
    const auto interrupted = base / "interrupted"; fs::create_directories(interrupted);
    std::vector<std::uint8_t> language_pixels;
    { ReaderApp app(interrupted.string()); Driver d{app}; assert(app.initialize()); d.present(); language_pixels = app.canvas().pixels(); d.input(Input::K3); d.present(); }
    { ReaderApp app(interrupted.string()); Driver d{app}; assert(app.initialize()); d.present(); assert(app.view() == View::Onboarding && app.canvas().pixels() == language_pixels); d.tap(Control::OnboardingNext); d.present(); }
    for (bool absent : {false, true}) {
        const auto root = base / (absent ? "absent" : "blocked");
        if (!absent) fs::create_directories(root / "PicoPage/settings.toml.tmp");
        for (int boot = 0; boot < 2; ++boot) {
            ReaderApp app(root.string()); Driver d{app}; assert(app.initialize()); d.present();
            assert(app.view() == View::Onboarding);
            if (absent) { app.card_unavailable(CardIssue::Removed); d.present(); assert(app.view() == View::Onboarding); }
            for (int i = 0; i < (absent ? 8 : 7); ++i) { assert(app.view() == View::Onboarding); d.input(Input::K3); d.present(); }
            assert(app.view() == View::Library && !FileStore(root.string()).load_settings().settings.onboarding_done);
        }
    }
    const std::pair<CardIssue, std::string> card_issues[] = {{CardIssue::NotInserted, "absent"}, {CardIssue::NoFilesystem, "format"},
        {CardIssue::Unreadable, "unreadable"}, {CardIssue::Removed, "removed"}};
    const std::tuple<i18n::Language, std::string, int> card_languages[] = {
        {i18n::Language::SimplifiedChinese, "simplified", Control::LanguageSimplified},
        {i18n::Language::TraditionalChinese, "traditional", Control::LanguageTraditional},
        {i18n::Language::English, "english", Control::LanguageEnglish},
        {i18n::Language::Vietnamese, "vietnamese", Control::LanguageVietnamese}};
    for (const auto& [issue, name] : card_issues) for (const auto& [language, tag, choice] : card_languages) {
        const auto root = base / "no-card";
        ReaderApp app(root.string()); Driver d{app}; assert(app.initialize()); d.present();
        app.card_unavailable(issue); d.present();
        d.tap(choice);
        if (language == i18n::Language::SimplifiedChinese) assert(!app.pending_frame());
        else d.present();
        assert(app.language() == language && app.status().empty());
        const auto language_page = app.canvas().pixels();
        d.tap(Control::OnboardingNext); d.present();
        d.capture((shots / ("card-" + name + "-" + tag + ".pgm")).string());
        const auto card_page = app.canvas().pixels(); d.refresh(); d.sleep();
        assert(app.language() == language);
        d.tap(300, 900); assert(!app.pending_frame());
        d.tap(Control::PowerMenu); d.present(); assert(app.view() == View::PowerMenu);
        d.tap(Control::PowerCancel); d.present();
        assert(app.view() == View::Onboarding && app.canvas().pixels() == card_page);
        d.tap(Control::Back); d.present(); assert(app.canvas().pixels() == language_page);
        d.input(Input::K3); d.present(); assert(app.canvas().pixels() == card_page);
        d.tap(Control::OnboardingNext); d.present(); d.tap(Control::OnboardingFinish); d.present();
        assert(app.view() == View::Library && app.language() == language && !fs::exists(root));
        d.capture((shots / ("library-card-" + name + "-" + tag + ".pgm")).string());
    }
    for (const auto* evidence : {"PicoPage/settings.toml", "PicoPage/settings.toml.bak", "PicoPage/network.toml", "PicoPage/sync.toml",
            "PicoPage/data/last-book.txt", "PicoPage/data/recent-books.txt.bak", "Books/deep/book.epub.picopage/progress.json",
            "Books/deep/book.epub.picopage/progress.json.bak", "Books/deep/book.epub.picopage/settings.toml"}) {
        const auto root = base / "legacy"; fs::remove_all(root); put(root / evidence, "legacy or damaged content");
        assert(!FileStore(root.string()).needs_onboarding());
        ReaderApp app(root.string()); assert(app.initialize() && app.view() != View::Onboarding); app.complete_frame(true);
    }
    const auto limits = base / "limits";
    fs::create_directories(limits / "Books/a/b/c/d/e/f");
    assert(!FileStore(limits.string()).needs_onboarding());
    fs::remove_all(limits);
    fs::create_directories(limits / "Books");
    for (int i = 0; i < 2001; ++i) put(limits / "Books" / std::to_string(i), "");
    assert(!FileStore(limits.string()).needs_onboarding());
    fs::remove_all(limits);
    fs::create_directories(limits);
    fs::create_directory_symlink(base, limits / "Books");
    assert(!FileStore(limits.string()).needs_onboarding());
    const auto config = base / "config";
    put(config / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone='yes'\n");
    assert(!FileStore(config.string()).load_settings().diagnostics.empty());
    for (const auto* invalid : {"1", "'yes'"}) {
        put(config / "PicoPage/settings.toml", std::string("schema_version=1\nonboarding.in_progress=") + invalid + "\n");
        assert(!FileStore(config.string()).load_settings().diagnostics.empty());
        assert(!FileStore(config.string()).needs_onboarding());
    }
    put(config / "PicoPage/settings.toml", "schema_version=1\nonboarding.in_progress=true\nonboarding.done=true\n");
    assert(!FileStore(config.string()).needs_onboarding());
    const auto failed = base / "display-failure"; fs::create_directories(failed);
    ReaderApp app(failed.string()); Driver d{app}; assert(app.initialize());
    app.complete_frame(false); assert(app.view() == View::Error); d.present();
    d.tap(Control::Back); d.present(); assert(app.view() == View::Library);
    assert(FileStore(failed.string()).needs_onboarding());
    fs::remove_all(base);
}
