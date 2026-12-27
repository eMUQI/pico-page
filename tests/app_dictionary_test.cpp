#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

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
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::DictionarySources); driver.present(); driver.complete_content(); shot("dictionary-sources", app);
    driver.refresh(); driver.tap(Control::Back); driver.present();
    assert(app.canvas().pixels() == first && app.saved_record() == saved);
    driver.tap(Control::DictionarySources); driver.present(); driver.complete_content();
    driver.tap(Control::DictionarySourceBase + 1); driver.present();
    assert(app.canvas().pixels() == first && !app.content_busy());
    driver.tap(Control::DictionarySources); driver.present(); driver.complete_content();
    driver.tap(Control::DictionaryManage); driver.present(); driver.complete_content();
    assert(app.view() == View::DictionarySettings);
    driver.tap(Control::DictionaryScan); driver.present(); driver.complete_content();
    driver.tap(Control::Back); driver.present();
    assert(app.view() == View::Dictionary && app.canvas().pixels() == first);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryList, std::chrono::milliseconds(200));
    driver.tap(Control::DictionarySources); driver.present(); app.poll_background();
    driver.tap(Control::Back); driver.present();
    assert(app.canvas().pixels() == first);
    std::this_thread::sleep_for(std::chrono::milliseconds(220)); app.poll_background();
    assert(app.canvas().pixels() == first && !app.pending_frame());
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryList, std::chrono::milliseconds(0));
    driver.tap(Control::DictionarySources); driver.present(); driver.complete_content();
    driver.tap(Control::DictionarySourceBase); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() != first && app.saved_record() == saved);
    shot("dictionary-source-error", app);
    const auto unavailable_source = app.canvas().pixels();
    driver.tap(Control::DictionaryRetry); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == unavailable_source);
    driver.tap(Control::DictionarySources); driver.present(); driver.complete_content();
    driver.tap(Control::DictionarySourceBase + 1); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    const auto chosen_source = app.canvas().pixels();
    const auto chosen_canvas = app.canvas();
    assert(chosen_source == first);
    driver.tap(300, 750);
    driver.tap(300, 750);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == chosen_source);
    driver.tap(598, 1092);
    assert(!app.content_busy() && !app.pending_frame() && app.canvas().pixels() == chosen_source);
    driver.tap(Control::DictionaryPreviousSource); driver.present(); driver.complete_content();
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
    driver.tap(Control::DictionaryClose); driver.present(); driver.hold(hit_x, hit_y); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    driver.key(Input::K3); driver.present(); driver.complete_content();
    const auto second_page = app.canvas().pixels();
    const auto second_canvas = app.canvas();
    const int second_definition_top = dictionary_panel_top(app) + 108;
    fs::rename(root / "Fonts/LXGWWenKai-Regular.ttf", root / "Fonts/held.ttf");
    driver.tap(Control::DictionaryExpand); driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    fs::rename(root / "Fonts/held.ttf", root / "Fonts/LXGWWenKai-Regular.ttf");
    driver.tap(Control::DictionaryRetry); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == second_page);
    driver.tap(Control::DictionaryExpand); driver.present(); driver.complete_content(); shot("dictionary-expanded", app);
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    for (int y = 0; y < 42; ++y)
        for (int x = 36; x < 648; ++x)
            assert(app.canvas().pixel(x, 108 + y) == second_canvas.pixel(x, second_definition_top + y));
    driver.tap(Control::DictionaryExpand); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == second_page);
    driver.key(Input::K1); driver.present(); driver.complete_content();
    assert(app.canvas().pixels() == first);
    driver.tap(Control::DictionaryClose); driver.present();
    assert(app.view() == View::Reading && app.saved_record() == saved && app.canvas().pixels() == body);
    ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::PowerCancel); driver.present(); assert(app.view() == View::Dictionary);
    driver.tap(Control::DictionaryClose); driver.present();
    driver.hold(hit_x, hit_y); driver.present(); app.poll_background();
    assert(app.begin_sleep()); driver.present();
    assert(!app.prepare_sleep() && app.sleep_pending());
    app.cancel_sleep(); if (app.pending_frame()) driver.present(); driver.complete_content();
    assert(app.view() == View::Dictionary && app.saved_record() == saved);
    driver.tap(Control::DictionaryClose); driver.present();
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
    driver.tap(Control::Library); driver.present(); assert(app.view() == View::Library);
    driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
    driver.tap(Control::Refresh); driver.present(); assert(app.view() == View::Refresh);
    driver.tap(Control::DictionaryOpen); driver.present(); driver.complete_content();
    assert(app.view() == View::DictionarySettings); shot("dictionary-settings", app);
    driver.refresh();
    FileStore store(root.string());
    driver.tap(Control::DictionaryToggleBase); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"English/main.ifo"}));
    driver.tap(Control::DictionaryToggleBase + 1); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"English/main.ifo", "Missing/main.ifo"}));
    driver.tap(Control::DictionaryUpBase + 1); driver.present();
    assert((store.load_settings().settings.dictionary_enabled == std::vector<std::string>{"Missing/main.ifo", "English/main.ifo"}));
    const auto management_frame = app.canvas().pixels();
    driver.tap(540, 480);
    assert(app.view() == View::DictionarySettings && !app.content_busy() && !app.pending_frame());
    assert(app.canvas().pixels() == management_frame);
    const auto prior = read(root / "PicoPage/settings.toml");
    write(root / "PicoPage/settings.toml", prior + "\n# external modification\n");
    driver.tap(Control::DictionaryToggleBase); driver.present();
    assert(read(root / "PicoPage/settings.toml") == prior + "\n# external modification\n");
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Refresh);
    driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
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
                graphics::Font expected_font; assert(expected_font.open(font) && expected_font.set_pixel_size(40));
                assert(!expected_font.missing(U'發'));
                graphics::Canvas expected;
                expected.clear();
                int above = 0, rows = 0; assert(expected_font.ink_rows(U'中', above, rows, true));
                const int heading_top = dictionary_panel_top(reader) + 40 + above - rows / 2 - expected_font.metrics().ascender;
                assert(expected_font.draw(expected, U'發', 36, heading_top + expected_font.metrics().ascender, 1, true));
                for (int row = heading_top; row < heading_top + 44; ++row)
                    for (int col = 36; col < 76; ++col)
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
            d.refresh(); d.tap(Control::DictionaryClose); d.present();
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
            assert(reader.view() == View::Dictionary && reader.saved_record() == position);
            const auto close = reader.control_bounds_for_test(Control::DictionaryClose);
            assert(close && (downward ? close->y == 0 : close->y > 500));
            for (const int unavailable : {Control::DictionaryPreviousSource, Control::DictionarySources, Control::DictionaryExpand})
                assert(!reader.control_bounds_for_test(unavailable));
            shot(downward ? "dictionary-panel-top" : "dictionary-panel-bottom", reader);
            const auto empty_result = reader.canvas().pixels();
            d.tap(Control::DictionaryManage); d.present(); d.complete_content();
            assert(reader.view() == View::DictionarySettings);
            d.tap(Control::Back); d.present();
            assert(reader.view() == View::Dictionary && reader.canvas().pixels() == empty_result);
            d.refresh();
            d.tap(Control::DictionaryClose); d.present();
            assert(reader.view() == View::Reading && reader.canvas().pixels() == original);
        }
    }
    {
        const auto card = root / "Sources";
        fs::create_directories(card / "Fonts"); fs::copy_file(font, card / "Fonts/LXGWWenKai-Regular.ttf");
        write(card / "Books/sample.txt", "apple\n");
        std::string enabled;
        for (int i = 0; i < 8; ++i) {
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
        d.tap(Control::DictionarySources); d.present(); d.complete_content();
        const auto first_list = reader.canvas().pixels();
        d.key(Input::K3); d.present(); assert(reader.canvas().pixels() != first_list);
        d.key(Input::K1); d.present(); assert(reader.canvas().pixels() == first_list);
        d.key(Input::K3); d.present(); d.tap(Control::DictionarySourceBase + 7); d.present(); d.complete_content();
        d.tap(Control::DictionarySources); d.present(); d.complete_content(); shot("dictionary-sources-page-2", reader);
        d.tap(Control::DictionaryManage); d.present(); d.complete_content();
        assert(reader.view() == View::DictionarySettings);
        d.tap(Control::DictionaryToggleBase); d.present();
        d.tap(Control::Back); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary && reader.saved_record() == saved_position);
        d.tap(Control::DictionaryClose); d.present(); assert(reader.canvas().pixels() == original);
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
        d.tap(Control::DictionaryNextSource); d.present(); d.complete_content();
        assert(reader.saved_record() == position);
        const auto failed_navigation = reader.canvas().pixels(); assert(failed_navigation != first_result);
        d.tap(Control::DictionaryRetry); d.present(); d.complete_content();
        assert(reader.view() == View::Dictionary && reader.saved_record() == position);
        const auto last_result = reader.canvas().pixels(); assert(last_result != first_result);
        d.tap(598, 1092); assert(!reader.content_busy() && !reader.pending_frame());
        shot("dictionary-navigation-skipped", reader);
        d.tap(Control::DictionaryPreviousSource); d.present(); d.complete_content();
        assert(reader.canvas().pixels() != first_result);
        assert(same_outside_source_row(reader.canvas().pixels(), first_result) && reader.saved_record() == position);
        d.tap(85, 1092); assert(!reader.content_busy() && !reader.pending_frame());
        ContentJob::fail_starts_for_test(ContentJob::Kind::DictionaryPage, 1, ContentJob::StartFailure::TaskCreate);
        d.tap(Control::DictionaryNextSource); d.present(); d.complete_content();
        const auto failed_first_page = reader.canvas().pixels();
        d.tap(570, 1172); d.key(Input::K3);
        assert(!reader.content_busy() && !reader.pending_frame() && reader.canvas().pixels() == failed_first_page);
        d.tap(Control::DictionaryRetry); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == last_result && reader.saved_record() == position);
        d.tap(Control::DictionaryPreviousSource); d.present(); d.complete_content();
        assert(same_outside_source_row(reader.canvas().pixels(), first_result));
        d.tap(Control::DictionarySources); d.present(); d.complete_content();
        d.tap(Control::DictionaryManage); d.present(); d.complete_content();
        assert(reader.view() == View::DictionarySettings); shot("dictionary-known-source-error", reader);
        d.tap(Control::Back); d.present();
        assert(same_outside_source_row(reader.canvas().pixels(), first_result));
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
        d.tap(Control::DictionaryNextSource); d.present(); reader.poll_background();
        d.tap(Control::DictionaryClose); d.present();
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
        d.tap(Control::DictionaryNextSource); d.present(); d.complete_content();
        for (int y = 730; y < 984; ++y)
            for (int x = 0; x < 684; ++x) assert(reader.canvas().pixel(x, y) == empty_result.pixel(x, y));
        d.tap(Control::DictionarySources); d.present(); d.complete_content();
        d.tap(Control::DictionarySourceBase + 2); d.present(); d.complete_content();
        d.tap(Control::DictionaryPreviousSource); d.present(); d.complete_content();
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
        for (int index = 0; index < 33; ++index) {
            d.tap(Control::DictionaryNextEntry); d.present(); d.complete_content();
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
        constexpr int range_y = 1020, start_previous = 85;
        d.tap(start_previous, range_y);
        assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == whole);
        d.tap(Control::DictionaryEndPrevious);
        assert(reader.content_busy() && reader.pending_frame());
        d.present(); d.complete_content();
        const auto shorter = reader.canvas().pixels();
        assert(shorter != whole && reader.view() == View::Dictionary && reader.saved_record() == position);
        shot("dictionary-range-shorter", reader);
        d.tap(Control::DictionaryEndNext); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == whole);
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(200));
        d.tap(Control::DictionaryEndPrevious); d.present();
        assert(reader.content_busy());
        d.tap(Control::DictionaryEndNext); d.present();
        assert(reader.content_busy());
        ContentJob::delay_starts_for_test(ContentJob::Kind::DictionaryLookup, std::chrono::milliseconds(0));
        d.complete_content();
        assert(reader.canvas().pixels() == whole && reader.saved_record() == position);
        d.hold(Control::DictionaryEndPrevious); d.present(); d.complete_content();
        assert(reader.canvas().pixels() == shorter);
        d.tap(Control::DictionaryEndNext); d.present(); d.complete_content();
        d.tap(Control::DictionaryExpand); d.present(); d.complete_content();
        assert(reader.canvas().pixel(0, 656) != 1);
        d.tap(Control::DictionaryEndPrevious); d.present(); d.complete_content();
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
        constexpr int range_y = 1020, start_previous = 85, end_next = 598;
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
                d.tap(Control::DictionaryEndNext);
                assert(!reader.pending_frame() && !reader.content_busy() && reader.canvas().pixels() == prefix);
                d.hold(Control::DictionaryEndNext);
                assert(reader.pending_frame() && reader.content_busy());
                d.present(); d.complete_content();
                assert(reader.canvas().pixels() != prefix);
                d.hold(Control::DictionaryEndPrevious); d.present(); d.complete_content();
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
                d.tap(trailing ? Control::DictionaryEndPrevious : Control::DictionaryStartNext);
                assert(reader.pending_frame() && reader.content_busy());
                d.present(); d.complete_content();
                assert(reader.canvas().pixels() != whole);
            }
            assert(reader.view() == View::Dictionary && reader.saved_record() == position);
            d.tap(Control::DictionaryClose); d.present();
        }
    }
}


}

void run_app_dictionary_suite(const Context& ctx) {
    dictionary_query_failure_test(ctx.card / "DictionaryQuery", ctx.fixtures, ctx.font);
    dictionary_ui_test(ctx.card / "Dictionary", ctx.fixtures, ctx.font);
}

}
