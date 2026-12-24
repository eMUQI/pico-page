#include "pico_page/app.h"
#include "../firmware/components/reader_app/controls.h"
#include "pico_page/clock_time.h"
#include "pico_page/store.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <utility>
#include <unistd.h>

using namespace pico_page;
using app_detail::Control;
namespace fs = std::filesystem;
namespace {
struct Translation { const char* source; const char* translated; };
constexpr Translation translations[] = {
#include "../firmware/components/reader_core/translations.inc"
};
constexpr Translation english_translations[] = {
#include "../firmware/components/reader_core/translations_en.inc"
};
constexpr Translation vietnamese_translations[] = {
#include "../firmware/components/reader_core/translations_vi.inc"
};
void put(const fs::path& path, const std::string& value) {
    fs::create_directories(path.parent_path()); std::ofstream(path) << value;
}
std::string get(const fs::path& path) {
    std::ifstream input(path); return {std::istreambuf_iterator<char>(input), {}};
}
struct Driver {
    ReaderApp& app;
    std::uint64_t sequence = 0;
    void present() {
        assert(app.pending_frame());
        while (app.pending_frame()) {
            while (!app.prepare_frame()) app.poll_background();
            app.complete_frame(true);
        }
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
    void tap(int x, int y) { input(Input::TouchCenter, true, x, y); present(); }
    void refresh() {
        input(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        present();
    }
    void settle() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.content_busy() || app.pending_frame()) {
            app.poll_background();
            if (app.pending_frame()) present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void language_timezone() {
        assert(app.view() == View::Library);
        tap(Control::Settings);
        assert(app.view() == View::Settings);
        tap(Control::LanguageTimezoneSettings);
        assert(app.view() == View::LanguageTimezoneSettings);
    }
    void language_from_overview() {
        assert(app.view() == View::LanguageTimezoneSettings);
        tap(Control::LanguageSettings);
        assert(app.view() == View::LanguageSettings);
    }
    void timezone_from_overview() {
        assert(app.view() == View::LanguageTimezoneSettings);
        tap(Control::TimezoneSettings);
        assert(app.view() == View::TimezoneSettings);
    }
};

void expect_text(const graphics::Canvas& canvas, graphics::Font& font, std::string_view text,
                 int x, int middle, bool right_aligned = false) {
    constexpr int size = 24, height = size + 8;
    assert(font.set_pixel_size(size));
    auto scalars = graphics::decode_utf8(text);
    int width = 0;
    for (const auto scalar : scalars) width += font.advance(scalar);
    if (right_aligned) x -= width;
    int above_baseline = 0, rows = 0;
    assert(font.ink_rows(U'中', above_baseline, rows) && rows);
    const int y = middle + above_baseline - rows / 2 - font.metrics().ascender;
    graphics::Canvas expected(width + 4, height);
    expected.clear();
    int column = 0;
    for (const auto scalar : scalars) {
        assert(font.draw(expected, scalar, column, font.metrics().ascender, 4));
        column += font.advance(scalar);
    }
    int ink = 0;
    for (int row = 0; row < height; ++row) {
        for (int dx = 0; dx < expected.width(); ++dx) {
            const auto pixel = expected.pixel(dx, row);
            if (pixel == 15) continue;
            ++ink;
            assert(canvas.pixel(x + dx, y + row) == pixel);
        }
    }
    assert(ink > 0);
}

void capture_timezone(const fs::path& shots, i18n::Language language, const char* name, const graphics::Canvas& canvas) {
    if (shots.empty()) return;
    std::ofstream output(shots / (std::string(i18n::language_code(language)) + "-" + name + ".pgm"), std::ios::binary);
    output << "P5\n684 1216\n255\n";
    for (int y = 0; y < 1216; ++y)
        for (int x = 0; x < 684; ++x) output.put(static_cast<char>(canvas.pixel(x, y) * 17));
    assert(output);
}

void timezone_settings(const fs::path& root, const fs::path& shots, i18n::Language language, bool async, graphics::Font& font) {
    const auto config = root / "PicoPage/settings.toml";
    put(config, std::string("schema_version=1\nonboarding.done=true\n[system]\nlanguage=\"") +
        i18n::language_code(language) + "\"\ntimezone=\"UTC+12:45\" # keep this comment\n");
    const auto original = get(config);
    const auto format = [&](const char* key, std::initializer_list<i18n::Argument> values) {
        return i18n::format(language, key, values);
    };
    FileStore store(root.string());
    StatisticsClock clock{1000, std::nullopt};
    ReaderApp app(root.string(), "timezone-settings", true, async);
    Driver driver{app};
    app.set_statistics_clock_for_test([&] { return clock; });
    assert(app.initialize());
    driver.present();
    driver.tap(Control::Settings);
    const auto row_middle = [&](int control) {
        const auto bounds = app.control_bounds_for_test(control);
        assert(bounds);
        return bounds->y + bounds->height / 2;
    };
    expect_text(app.canvas(), font, std::string(i18n::language_name(language)) + " · UTC+12:45", 620,
                row_middle(Control::LanguageTimezoneSettings), true);
    driver.tap(Control::LanguageTimezoneSettings);
    assert(app.view() == View::LanguageTimezoneSettings);
    const auto city = i18n::text(language, "查塔姆群岛");
    expect_text(app.canvas(), font, format("{city} · 时间尚未校准", {{"city", city}}), 36, row_middle(Control::TimezoneSettings) + 18);
    if (!async) capture_timezone(shots, language, "overview-uncalibrated", app.canvas());

    clock.unix_seconds = clock_time::floor + 23 * 3600 + 55 * 60;
    driver.refresh();
    expect_text(app.canvas(), font, format("{city} · 现在 {time}", {{"city", city}, {"time", "01-02 12:40"}}), 36, row_middle(Control::TimezoneSettings) + 18);
    if (!async) capture_timezone(shots, language, "overview", app.canvas());

    driver.timezone_from_overview();
    const int original_choice = Control::TimezoneChoiceBase +
        static_cast<int>(clock_time::timezone(765) - clock_time::timezones.data());
    const auto marked = [&](int control) { return app.canvas().pixel(52, row_middle(control)) == 1; };
    const auto check_time = [&](int control, std::string_view time) {
        expect_text(app.canvas(), font, time, 648, row_middle(control), true);
    };
    assert(marked(original_choice) && !marked(original_choice - 1));
    check_time(original_choice, "12:40");
    const auto page_with_selection = app.canvas().pixels();
    if (!async) capture_timezone(shots, language, "selection", app.canvas());

    const auto turn = [&](Input key) {
        driver.input(key);
        driver.present();
        assert(app.view() == View::TimezoneSettings);
    };
    turn(Input::K3);
    assert(app.canvas().pixels() != page_with_selection);
    driver.input(Input::K3);
    assert(!app.pending_frame());
    turn(Input::K1);
    assert(app.canvas().pixels() == page_with_selection);
    turn(Input::Previous);
    assert(app.canvas().pixels() != page_with_selection);
    turn(Input::Next);
    assert(app.canvas().pixels() == page_with_selection);
    driver.tap(Control::Next);
    driver.tap(Control::Prev);
    assert(app.canvas().pixels() == page_with_selection);

    clock.unix_seconds.reset();
    driver.refresh();
    assert(marked(original_choice));
    for (int y = row_middle(original_choice) - 16; y < row_middle(original_choice) + 16; ++y)
        for (int x = 488; x < 648; ++x) assert(app.canvas().pixel(x, y) == 15);
    driver.input(Input::TouchCenter, true, 300, row_middle(original_choice));
    assert(!app.pending_frame() && get(config) == original);
    driver.input(Input::TouchCenter, true, 300, 160, true);
    assert(!app.pending_frame() && get(config) == original);

    turn(Input::K1);
    fs::create_directory(config.string() + ".tmp");
    driver.tap(Control::TimezoneChoiceBase + 26);
    assert(app.view() == View::TimezoneSettings && get(config) == original);
    assert(app.status() == i18n::text(language, "时区未保存，请检查 TF 卡后重试。"));
    assert(!marked(Control::TimezoneChoiceBase + 26));
    if (!async) capture_timezone(shots, language, "save-failed", app.canvas());
    fs::remove(config.string() + ".tmp");

    driver.tap(Control::TimezoneChoiceBase + 26);
    assert(marked(Control::TimezoneChoiceBase + 26));
    assert(app.status().empty() && store.load_settings().settings.timezone_offset_minutes == 420);
    assert(get(config).find("# keep this comment") != std::string::npos);
    clock.unix_seconds = clock_time::floor + 23 * 3600 + 55 * 60;
    driver.tap(Control::Back);
    assert(app.view() == View::LanguageTimezoneSettings);
    expect_text(app.canvas(), font, format("{city} · 现在 {time}", {{"city", i18n::text(language, "曼谷 · 河内")},
        {"time", "01-02 06:55"}}), 36, row_middle(Control::TimezoneSettings) + 18);
    driver.timezone_from_overview();
    assert(marked(Control::TimezoneChoiceBase + 26));
    check_time(Control::TimezoneChoiceBase + 26, "06:55");
}
}
int main(int argc, char** argv) {
    using i18n::Language;
    constexpr auto simplified = Language::SimplifiedChinese, traditional = Language::TraditionalChinese, english = Language::English;
    constexpr auto vietnamese = Language::Vietnamese;
    constexpr Language languages[] = {simplified, traditional, english, vietnamese};
    Language parsed = traditional;
    assert(i18n::parse_language("zh-Hans", parsed) && parsed == simplified);
    assert(i18n::parse_language("zh-Hant", parsed) && parsed == traditional);
    assert(i18n::parse_language("en", parsed) && parsed == english);
    assert(!i18n::parse_language("bogus", parsed) && parsed == english);
    assert(i18n::parse_language("vi", parsed) && parsed == vietnamese);
    assert(std::strcmp(i18n::language_code(english), "en") == 0);
    assert(std::strcmp(i18n::language_name(english), "English") == 0);
    assert(std::strcmp(i18n::language_code(vietnamese), "vi") == 0);
    assert(std::strcmp(i18n::language_name(vietnamese), "Tiếng Việt") == 0);
    graphics::Font font; assert(font.open_fallback());
    for (std::size_t i = 0; i < std::size(translations); ++i) {
        const auto& item = translations[i];
        if (i) assert(std::strcmp(translations[i - 1].source, item.source) < 0);
        assert(i18n::text(simplified, item.source) == item.source);
        assert(std::strcmp(i18n::text(traditional, item.source), item.translated) == 0);
        for (const auto* value : {item.source, item.translated})
            for (const auto scalar : graphics::decode_utf8(value)) assert(!font.missing(scalar));
    }
    const auto verify_catalog = [&](Language language, const auto& catalog) {
        for (std::size_t i = 0; i < std::size(catalog); ++i) {
            const auto& item = catalog[i];
            if (i) assert(std::strcmp(catalog[i - 1].source, item.source) < 0);
            assert(std::strcmp(i18n::text(language, item.source), item.translated) == 0);
            for (const auto scalar : graphics::decode_utf8(item.translated)) assert(!font.missing(scalar));
        }
    };
    verify_catalog(english, english_translations);
    verify_catalog(vietnamese, vietnamese_translations);
    for (auto language : languages) {
        for (const auto scalar : graphics::decode_utf8(i18n::language_name(language))) assert(!font.missing(scalar));
        assert(std::strcmp(i18n::text(language, "not a message"), "not a message") == 0);
    }
    assert(i18n::format(english, "{first}: {second}", {{"second", "{first}"}, {"first", "book"}}) == "book: {first}");
    assert(i18n::format(english, "{first}: {second}", {{"first", "book"}}) == "{first}: {second}");
    assert(i18n::format(english, "{first}", {{"first", "book"}, {"first", "other"}}) == "{first}");
    assert(i18n::format(english, "{first}", {{"first", "book"}, {"second", "extra"}}) == "{first}");
    assert(i18n::format(simplified, "可用 {size}", {{"size", "2 MiB"}}) == "可用 2 MiB");
    assert(i18n::format(traditional, "可用 {size}", {{"size", "2 MiB"}}) == "可用 2 MiB");
    assert(i18n::format(english, "可用 {size}", {{"size", "2 MiB"}}) == "2 MiB available");
    const std::string limit(i18n::max_formatted_bytes, 'x');
    assert(i18n::format(english, "{value}", {{"value", limit}}) == limit);
    assert(i18n::format(english, "x{value}", {{"value", limit}}) == "x{value}");
    assert(i18n::format(english, (limit + "x").c_str(), {}).empty());
    char directory[] = "/tmp/pico-language-XXXXXX"; assert(mkdtemp(directory)); const fs::path base(directory);
    const fs::path timezone_shots = argc > 1 ? fs::path(argv[1]) : fs::path{};
    if (!timezone_shots.empty()) fs::create_directories(timezone_shots);
    for (auto language : languages)
        for (bool async : {false, true})
            timezone_settings(base / (std::string(i18n::language_code(language)) +
                (async ? "-timezone-async" : "-timezone-sync")), timezone_shots, language, async, font);
    struct TxtFailure {
        const char* name;
        std::string bytes;
        const char* simplified;
        const char* translated;
    };
    const TxtFailure failures[] = {
        {"empty", "", "TXT 文件为空或超过 64 MiB", "TXT 檔案為空或超過 64 MiB"},
        {"blank", "\r\n \t", "TXT 没有可阅读的文字", "TXT 沒有可閱讀的文字"},
        {"nul", std::string("a\0b", 3), "TXT 文件包含 NUL 字节", "TXT 檔案包含 NUL 位元組"},
        {"encoding", "valid\xffinvalid", "TXT 编码不受支持（支持 UTF-8、GB18030、带 BOM 的 UTF-16）",
         "TXT 編碼不受支持（支持 UTF-8、GB18030、帶 BOM 的 UTF-16）"},
        {"utf16-odd", std::string("\xff\xfe", 2) + "x", "TXT UTF-16 长度无效或没有可阅读的文字",
         "TXT UTF-16 長度無效或沒有可閱讀的文字"},
        {"utf16-surrogate", std::string("\xff\xfe\x00\xd8\x61\x00", 6), "TXT UTF-16 包含无效代理对或 NUL 字符",
         "TXT UTF-16 包含無效代理對或 NUL 字符"},
    };
    for (auto language : languages) for (bool async : {false, true}) {
        const auto root = base / (std::string(i18n::language_code(language)) + (async ? "-async" : "-sync"));
        put(root / "PicoPage/settings.toml", std::string("schema_version=1\nonboarding.done=true\nsystem.language=\"") +
            i18n::language_code(language) + "\"\n");
        for (const auto& failure : failures) {
            const auto relative = std::string("Books/") + failure.name + ".txt";
            put(root / relative, failure.bytes);
            ReaderApp app(root.string(), "txt-language-test", true, async); Driver driver{app};
            assert(app.initialize()); driver.present();
            assert(app.open_book(relative) == async); driver.settle();
            assert(app.view() == View::Error && !app.saved_record());
            const std::string expected = language == traditional ? failure.translated : i18n::text(language, failure.simplified);
            const std::string suffix = i18n::text(language, "。原书没有被修改。");
            if (app.status() != expected + suffix)
                std::fprintf(stderr, "%s %s %s: %s\n", i18n::language_code(language), async ? "async" : "sync",
                             failure.name, app.status().c_str());
            assert(app.status() == expected + suffix);
            assert(get(root / relative) == failure.bytes);
        }
    }
    const auto config = base / "PicoPage/settings.toml";
    const auto book = base / "Books/简体书名.txt";
    const std::string original = "第一章 简体正文\n这段正文不应因界面语言变化而改变。\n";
    put(book, original);
    put(config, "schema_version=1\n# keep this comment\nonboarding.done=true\nreader.fullscreen_reading=false\n"
                "system.timezone=\"UTC-3:30\"\n");
    FileStore store(base.string()); assert(store.load_settings().settings.language == simplified);
    const std::pair<Language, int> language_choices[] = {
        {traditional, Control::LanguageTraditional}, {english, Control::LanguageEnglish}, {vietnamese, Control::LanguageVietnamese}};
    for (const auto& [target, choice] : language_choices) for (bool async : {false, true}) {
        ReaderApp app(base.string(), "language-test", true, async); Driver driver{app};
        assert(app.initialize() && app.language() == simplified); driver.present();
        if (!async) {
            assert(app.open_book("Books/简体书名.txt")); driver.present();
            app.save_progress(); assert(app.saved_record());
            driver.tap(300, 500); assert(app.view() == View::Tools);
            driver.tap(Control::Library); assert(app.view() == View::Library);
        }
        const auto position = app.saved_record();
        driver.language_timezone();
        driver.language_from_overview();
        const auto before = app.canvas().pixels();
        fs::create_directory(config.string() + ".tmp");
        driver.tap(choice);
        assert(app.language() == simplified && app.view() == View::LanguageSettings);
        assert(!app.status().empty() && store.load_settings().settings.language == simplified);
        fs::remove(config.string() + ".tmp");
        driver.tap(Control::Back); driver.language_from_overview();
        driver.tap(choice);
        assert(app.language() == target && app.canvas().pixels() != before);
        const auto after = app.canvas().pixels();
        driver.input(Input::K2); assert(app.pending_frame()->refresh == RefreshIntent::FullClean); driver.present();
        assert(app.canvas().pixels() == after);
        assert(store.load_settings().settings.language == target && get(book) == original);
        assert(store.load_settings().settings.timezone_offset_minutes == -210);
        assert(app.saved_record() == position);
        assert(get(config).find("# keep this comment") != std::string::npos);
        {
            ReaderApp reboot(base.string()); assert(reboot.initialize() && reboot.language() == target);
        }
        auto snapshot = store.settings_snapshot("Books/简体书名.txt");
        auto values = snapshot.config.settings; values.language = simplified;
        std::string error;
        assert(store.apply_settings(snapshot, values, true, error) == StoreStatus::Invalid);
        assert(!fs::exists(book.string() + ".picopage/settings.toml"));
        values = snapshot.config.settings; values.onboarding_in_progress = true;
        assert(store.apply_settings(snapshot, values, true, error) == StoreStatus::Invalid);
        snapshot = store.settings_snapshot(); values = snapshot.config.settings; values.language = simplified;
        put(config, get(config) + "# external change\n");
        assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::ExternalChange);
        driver.tap(Control::LanguageSimplified);
        assert(app.language() == target && !app.status().empty());
        driver.tap(Control::Back); driver.language_from_overview(); driver.tap(Control::LanguageSimplified);
        assert(app.language() == simplified && store.load_settings().settings.language == simplified);
        auto external = get(config);
        const auto language = external.find("zh-Hans"); assert(language != std::string::npos);
        external.replace(language, 7, i18n::language_code(target)); put(config, external);
        driver.tap(Control::Back); driver.language_from_overview(); driver.tap(Control::LanguageSimplified);
        assert(app.language() == simplified && store.load_settings().settings.language == simplified);
    }
    for (const auto* invalid : {"\"bogus\"", "42", "\"\""}) {
        const auto source = std::string("schema_version=1\nsystem.language=") + invalid + "\n";
        put(config, source);
        const auto result = store.load_settings();
        assert(!result.diagnostics.empty() && result.settings.language == simplified);
        assert(get(config) == source);
    }
    fs::remove_all(base);
}
