#include "app_test_support.h"

#include <initializer_list>

namespace pico_page::app_test {

namespace {

static void content_font_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    const std::string folder = "歡龘abc", book = "Books/" + folder + "/book.epub";
    std::vector<std::uint8_t> header;
    const auto crop = [](const graphics::Canvas& canvas, int x, int y, int width, int height) {
        std::vector<std::uint8_t> pixels;
        for (int row = y; row < y + height; ++row)
            for (int column = x; column < x + width; ++column) pixels.push_back(canvas.pixel(column, row));
        return pixels;
    };
    const auto shows = [&](const graphics::Canvas& canvas, const std::vector<std::uint8_t>& text, int width) {
        const int height = static_cast<int>(text.size()) / width;
        const auto matches = [&](int left, int top) {
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    if (canvas.pixel(left + x, top + y) != text[static_cast<std::size_t>(y) * width + x]) return false;
            return true;
        };
        for (int y = 104; y + height <= 1216; ++y)
            for (int x = 0; x + width <= 684; ++x)
                if (matches(x, y)) return true;
        return false;
    };
    for (const std::string mode : {"valid", "missing", "corrupt"}) {
        const auto card = root / mode;
        fs::create_directories(card / "Books" / folder); fs::create_directories(card / "Fonts");
        fs::copy_file(fixtures / "valid.epub", card / book);
        fs::copy_file(fixtures / "valid.epub", card / "Books" / folder / "global.epub");
        if (mode == "valid") fs::copy_file(font, card / "Fonts/Library.ttf");
        if (mode == "corrupt") write(card / "Fonts/Library.ttf", "invalid font");
        fs::copy_file(fs::path(__FILE__).parent_path().parent_path() /
                      "firmware/components/reader_graphics/fonts/PicoPageFallback.otf", card / "Fonts/Book.otf");
        write(card / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Library.ttf'\n[library]\nview='list'\n");
        FileStore store(card.string()); std::string error;
        const auto snapshot = store.settings_snapshot(book);
        auto settings = snapshot.config.settings; settings.font = "Fonts/Book.otf";
        assert(store.apply_settings(snapshot, settings, true, error) == StoreStatus::Ok);
        const auto config = read(card / "PicoPage/settings.toml");
        ReaderApp app(card.string(), "content-font", true, async); Driver d{app};
        assert(app.initialize()); d.present();
        graphics::Font expected_font;
        const auto caches = app.cache_usage();
        assert(caches.library_glyph_bytes <= 128U * 1024 && caches.library_advances <= 1024);
        assert(!caches.library_glyph_bytes);
        if (mode == "valid") assert(caches.body_glyph_bytes > 0);
        assert(mode == "valid" ? expected_font.open(font.string()) : expected_font.open_fallback());
        assert(expected_font.set_pixel_size(28));
        graphics::Canvas expected;
        int above_baseline = 0, glyph_rows = 0;
        assert(expected_font.ink_rows(U'中', above_baseline, glyph_rows) && glyph_rows > 0);
        int x = 117;
        for (const auto c : graphics::decode_utf8(folder)) {
            assert(expected_font.draw(expected, c, x, 20 + above_baseline - glyph_rows / 2));
            x += expected_font.advance(c);
        }
        const auto label = crop(expected, 117, 0, 300, 42);
        const auto folder_label = [&] {
            const auto row = app.control_bounds_for_test(Control::EntryBase);
            assert(row);
            return crop(app.canvas(), 117, row->y + 10, 300, 42);
        };
        assert(folder_label() == label);
        const auto current_header = crop(app.canvas(), 0, 0, 684, 104);
        if (header.empty()) header = current_header;
        else assert(current_header == header);
        d.refresh();
        opened(app, book); d.present();
        assert(!app.cache_usage().library_glyph_bytes);
        const auto body = crop(app.canvas(), 0, 104, 684, 900);
        const auto saved = app.saved_record();
        d.tap(342, 500); d.present(); d.tap(Control::Contents); d.present();
        assert(app.view() == View::Contents);
        graphics::Font book_font; assert(book_font.open_fallback() && book_font.set_pixel_size(28));
        EpubDocument document; assert(document.open((card / book).string(), error));
        expected.clear();
        const auto toc_row = app.control_bounds_for_test(Control::TocBase);
        assert(toc_row);
        const auto metrics = book_font.metrics();
        const int row_middle = toc_row->y + toc_row->height / 2;
        const int baseline = toc_row->y + (toc_row->height - metrics.ascender - metrics.descender) / 2 + metrics.ascender;
        x = 36;
        for (const auto c : graphics::decode_utf8(document.toc().front().label)) {
            assert(book_font.draw(expected, c, x, baseline, 1, true)); x += book_font.advance(c);
        }
        assert(crop(app.canvas(), 36, row_middle - 30, 300, 60) == crop(expected, 36, row_middle - 30, 300, 60));
        d.close(); d.present();
        assert(app.view() == View::Reading && crop(app.canvas(), 0, 104, 684, 900) == body);
        assert(app.saved_record() == saved);
        d.tap(342, 500); d.present(); d.tap(Control::Library); d.present();
        assert(app.view() == View::Library);
        assert(folder_label() == label);
        assert((app.cache_usage().library_glyph_bytes > 0) == (mode == "valid"));
        assert(read(card / "PicoPage/settings.toml") == config);
        if (mode == "valid") {
            const auto check_sleep_chapter = [&](graphics::Font& chapter_font) {
                assert(sleep_frame(app)); d.present();
                assert(chapter_font.set_pixel_size(24));
                expected.clear();
                int chapter_width = 0;
                for (const auto scalar : graphics::decode_utf8(document.toc().front().label)) {
                    assert(chapter_font.draw(expected, scalar, chapter_width, chapter_font.metrics().ascender, 1));
                    chapter_width += chapter_font.advance(scalar);
                }
                assert(shows(app.canvas(), crop(expected, 0, 0, chapter_width, 32), chapter_width));
                app.wake(); d.present(); d.complete_content();
            };
            opened(app, book); d.present();
            check_sleep_chapter(book_font);
            opened(app, "Books/" + folder + "/global.epub"); d.present();
            assert(!app.cache_usage().library_glyph_bytes);
            check_sleep_chapter(expected_font);
            d.tap(342, 500); d.present(); d.tap(Control::Library); d.present();
            assert(sleep_frame(app)); d.present(); app.wake(); d.present();
            assert(app.view() == View::Library && folder_label() == label);
        }
        assert(app.prepare_usb_transfer());
        const auto released = app.cache_usage();
        assert(!released.library_glyph_bytes && !released.library_glyphs && !released.library_advances);
    }
}

static void original_layout_test(const fs::path& fixtures, const fs::path& font) {
    EpubDocument document;
    Chapter chapter;
    std::string error;
    assert(document.open((fixtures / "original-layout.epub").string(), error));
    assert(document.load_chapter(0, chapter, error, ChapterLoad::Original));
    graphics::Font body;
    assert(body.open(font.string()));
    graphics::LayoutSpec spec;
    spec.original_epub = true;
    const auto page = plan_content(body, chapter, 0, spec, true);
    assert(page.error.empty() && page.images.size() == 2);
    const auto& banner = page.images.front();
    assert(banner.x == 0 && banner.width == 684 && banner.y == spec.top && banner.height == 342);
    const auto line_of = [&](char32_t scalar) -> const graphics::TextLine& {
        const auto offset = chapter.text.find(scalar);
        const auto found = std::find_if(page.lines.begin(), page.lines.end(),
            [&](const auto& line) { return line.start <= offset && offset < line.end; });
        assert(found != page.lines.end());
        return *found;
    };
    const auto glyph = [&](char32_t scalar) -> const graphics::PositionedGlyph& {
        const auto found = std::find_if(page.glyphs.begin(), page.glyphs.end(),
            [&](const auto& item) { return item.scalar == scalar; });
        assert(found != page.glyphs.end());
        return *found;
    };
    assert(line_of(U'山').top == line_of(U'第').bottom);
    assert(line_of(U'丙').top == line_of(U'甲').bottom);
    assert(line_of(U'庚').top == line_of(U'戊').bottom);
    assert(line_of(U'甲').bottom - line_of(U'甲').top == spec.font_px);
    assert(glyph(U'甲').x == spec.left + 2 * spec.font_px && glyph(U'丙').x == spec.left);
    const auto& photo = page.images.back();
    assert(photo.x == spec.left && photo.width == spec.width && photo.height == spec.width / 2 &&
           photo.y == line_of(U'庚').bottom);
    spec.bleed_to_screen_top = true;
    const auto fullscreen = plan_content(body, chapter, 0, spec, true);
    assert(fullscreen.images.size() == 2 && fullscreen.images.front().y == 0 && fullscreen.images.front().height == 342);
    assert(fullscreen.images.back().y == photo.y - spec.top);
    auto small_photo = chapter;
    small_photo.images.back().width = 40; small_photo.images.back().height = 20;
    const auto natural_photo = plan_content(body, small_photo, 0, spec, true).images.back();
    assert(natural_photo.width == 40 * spec.font_px / 16 && natural_photo.height == natural_photo.width / 2);
    for (auto& style : small_photo.author_styles) style.height_px = 16;
    const auto one_em = plan_content(body, small_photo, 0, spec, true).images.back();
    assert(one_em.height == spec.font_px && one_em.width == 2 * spec.font_px);
    Chapter long_text;
    assert(document.load_chapter(1, long_text, error, ChapterLoad::Reading));
    graphics::LayoutSpec reading;
    const auto filled = plan_content(body, long_text, 0, reading, true);
    const auto natural = graphics::layout_page(body, long_text.text, 0, reading, true);
    assert(filled.error.empty() && filled.end == natural.end && filled.end < long_text.text.size());
    assert(filled.lines.front().top == natural.lines.front().top);
    assert(natural.lines.back().bottom < reading.top + reading.height &&
           filled.lines.back().bottom == reading.top + reading.height);
    assert(plan_content(body, long_text, 0, reading, false).end == filled.end);
}

static void original_epub_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "font-layout.epub", root / "Books/book.epub");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    {
        EpubDocument document;
        Chapter chapter;
        std::string error;
        assert(document.open((root / "Books/book.epub").string(), error));
        ContentCacheEntry original_entry;
        assert(load_content(store, document, 0, chapter, error, ChapterLoad::Original, 0, {}, &original_entry));
        assert(!original_entry.bytes.empty() && !original_entry.last_name.empty());
        const auto part = root / "PicoPage/cache" / original_entry.name;
        const auto last = root / "PicoPage/cache" / original_entry.last_name;
        assert(save_content_cache(store, original_entry, [&] { return fs::exists(part); }) == StoreStatus::Cancelled);
        assert(read(part) == original_entry.bytes && !fs::exists(last));
        assert(fs::create_directory(last));
        assert(save_content_cache(store, original_entry) == StoreStatus::IoError);
        assert(fs::remove(last));
        assert(save_content_cache(store, original_entry) == StoreStatus::Ok);
        assert(read(last) == original_entry.bytes);
        Chapter restored;
        ContentCacheEntry cached;
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(cached.from_disk && restored.text == chapter.text && restored.author_styles == chapter.author_styles);
        assert(restored.author_fonts.size() == chapter.author_fonts.size() &&
               restored.author_fonts.front().crc32 == chapter.author_fonts.front().crc32);
        const std::string current_revision = "content-original-v6", old_revision = "content-original-v5";
        assert(original_entry.name.find(current_revision) != std::string::npos);
        auto old_name = original_entry.name;
        old_name.replace(old_name.find(current_revision), current_revision.size(), old_revision);
        auto old_payload = original_entry.bytes.substr(0, original_entry.bytes.size() - 32);
        old_payload.replace(old_payload.find(current_revision), current_revision.size(), old_revision);
        old_payload += md5_hex(old_payload);
        assert(store.save_cache(old_name, old_payload) == StoreStatus::Ok);
        fs::remove(root / "PicoPage/cache" / original_entry.name);
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource,
                                  0, 0, restored, {}, nullptr, nullptr, true));
        assert(read(root / "PicoPage/cache" / old_name) == old_payload);
        assert(store.save_cache(original_entry.name, old_payload) == StoreStatus::Ok);
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource,
                                  0, 0, restored, {}, nullptr, nullptr, true));
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(!cached.from_disk && restored.author_styles == chapter.author_styles);
        assert(save_content_cache(store, cached) == StoreStatus::Ok);
        assert(!load_content_cache(store, document.metadata().book_id, chapter.resource, 0, 0, restored));
        write(root / "PicoPage/cache" / original_entry.name, "damaged original content");
        assert(load_content(store, document, 0, restored, error, ChapterLoad::Original, 0, {}, &cached));
        assert(!cached.from_disk && restored.author_styles == chapter.author_styles);
        bool stable = false;
        auto faces = prepare_embedded_fonts(store, document, chapter, stable);
        assert(stable && faces.faces.size() == 2 && faces.faces.front() && faces.faces.back());
        graphics::Font body;
        assert(body.open(font.string()));
        graphics::LayoutSpec spec;
        spec.original_epub = true;
        const auto page = plan_content(body, chapter, 0, spec, true, {}, &faces);
        assert(page.error.empty() && page.end == plan_content(body, chapter, 0, spec, false, {}, &faces).end);
        const auto glyph = [&](char32_t scalar) -> const graphics::PositionedGlyph& {
            const auto found = std::find_if(page.glyphs.begin(), page.glyphs.end(),
                [&](const auto& item) { return item.scalar == scalar; });
            assert(found != page.glyphs.end());
            return *found;
        };
        assert(glyph(U'一').font_slot == 1 && glyph(U'内').font_slot == 0 && glyph(U'甲').font_slot == 2);
        graphics::Canvas canvas;
        assert(graphics::render_page(canvas, body, page, 1, {}, &faces));
        assert(page.images.size() == 1);
        const auto image_key = page_image_cache_key(document.metadata().book_id, page, spec);
        auto moved_image = page;
        ++moved_image.images.front().y;
        assert(!image_key.empty() && image_key != page_image_cache_key(document.metadata().book_id, moved_image, spec));
        faces.clear();
        const auto cache = root / "PicoPage/cache/epub-fonts-v1";
        for (const auto& payload : fs::directory_iterator(cache))
            if (payload.file_size() == chapter.author_fonts.front().bytes)
                write(payload.path(), std::string(payload.file_size(), '\0'));
        faces = prepare_embedded_fonts(store, document, chapter, stable);
        assert(stable && faces.faces.size() == 2 && faces.faces.front() && faces.faces.front()->contains(U'一'));

        EpubDocument repeated;
        assert(repeated.open((fixtures / "font-reuse.epub").string(), error));
        ContentJob::Request request;
        request.root = root.string(); request.path = (fixtures / "font-reuse.epub").string();
        request.font = font.string(); request.identity = repeated.metadata(); request.layout = spec;
        request.book_index = repeated.verified_epub_index(); request.session = std::make_shared<PaginationSession>();
        request.cache_counted_chapter = true;
        request.offset = 1;
        const auto count_part = [&] {
            ContentJob job(request);
            assert(job.start()); job.wait();
            return std::move(job.result);
        };
        const auto first = count_part();
        assert(first.error.empty() && first.part_done && !first.starts.empty());
        assert(first.content_cache.bytes.empty());
        const auto name = "epub-fonts-v1/" + request.identity.book_id + "-" + md5_hex(chapter.author_fonts.front().resource);
        const auto payload_path = root / "PicoPage/cache" / name;
        const auto payload = read(payload_path);
        assert(payload.size() == chapter.author_fonts.front().bytes);
        assert(store.save_cache(name, std::string(payload.size(), '\0')) == StoreStatus::Ok);
        request.chapter = 1;
        const auto retry = count_part();
        assert(retry.error.empty() && retry.starts.empty() && retry.offset == request.offset && !retry.part_done);
        const auto repaired = count_part();
        assert(repaired.error.empty() && repaired.part_done && repaired.starts == first.starts && repaired.offset == first.offset);
        assert(read(payload_path) == payload);

        request.path = (fixtures / "sibling-styles.epub").string();
        EpubDocument siblings;
        assert(siblings.open(request.path, error));
        request.identity = siblings.metadata();
        request.book_index = siblings.verified_epub_index();
        request.chapter = request.offset = 0;
        const auto counted = count_part();
        assert(counted.error.empty() && counted.part_done && !counted.content_cache.bytes.empty());
        ContentCacheEntry rendered;
        assert(load_content(store, siblings, 0, restored, error, ChapterLoad::Original, 0, {}, &rendered));
        assert(!rendered.from_disk && rendered.bytes == counted.content_cache.bytes);
        assert(save_content_cache(store, rendered) == StoreStatus::Ok);
        request.session = std::make_shared<PaginationSession>();
        const auto reused = count_part();
        assert(reused.error.empty() && reused.starts == counted.starts && reused.content_cache.bytes.empty());
    }
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "original-epub", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    const std::string book = "Books/book.epub";
    opened(app, book); driver.present(); driver.complete_content();
    const auto saved = app.saved_record();
    assert(saved && !store.load_settings(book).settings.original_epub);
    const auto preview = [&](int style) {
        driver.tap(342, 500); driver.present();
        assert(app.view() == View::Tools);
        driver.tap(Control::Typography); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
        const auto before = app.canvas().pixels();
        driver.tap(style == Control::EpubLayoutOriginal ? Control::EpubLayoutUnified : Control::EpubLayoutOriginal);
        assert(!app.pending_frame() && app.canvas().pixels() == before);
        driver.tap(style); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
    };
    preview(Control::EpubLayoutOriginal);
    driver.close(); driver.present();
    assert(app.saved_record() == saved && !store.load_settings(book).settings.original_epub);
    preview(Control::EpubLayoutOriginal);
    driver.tap(Control::Apply); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_settings(book).settings.original_epub);
    assert(!store.load_settings().settings.original_epub && app.saved_record()->anchor == saved->anchor);
    const auto count_idle = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    count_idle();
    assert(app.book_pages());
    const auto total = app.book_pages()->total;
    EpubDocument verified;
    std::string cache_error;
    assert(verified.open((root / book).string(), cache_error));
    Chapter persisted;
    assert(load_content_cache(store, verified.metadata().book_id, verified.spine().front().resource,
                              0, 0, persisted, {}, nullptr, nullptr, true));
    const auto pages = root / "PicoPage/cache/pages-original";
    const auto cache = fs::directory_iterator(pages)->path();
    auto old_pages = read(cache);
    const std::string current_revision = ":original-pagination-v9\n";
    assert(old_pages.find(current_revision) != std::string::npos);
    old_pages.replace(old_pages.find(current_revision), current_revision.size(), ":original-pagination-v8\n");
    old_pages.resize(old_pages.size() - 32);
    old_pages += md5_hex(old_pages);
    write(cache, old_pages);
    opened(app, book); driver.present(); driver.complete_content();
    assert(app.saved_record()->anchor == saved->anchor);
    count_idle();
    assert(app.book_pages() && app.book_pages()->total == total);
    assert(read(cache).find(current_revision) != std::string::npos);
    opened(app, book); driver.present(); driver.complete_content();
    assert(app.saved_record()->anchor == saved->anchor);
    count_idle();
    assert(app.book_pages() && app.book_pages()->total == total);
    preview(Control::EpubLayoutUnified);
    driver.tap(Control::Apply); driver.present();
    assert(!store.load_settings(book).settings.original_epub && app.saved_record()->anchor == saved->anchor);

    const auto defaults = store.load_settings().settings;
    const int default_size = defaults.font_size_px == 40 ? 42 : 40;
    write(root / (book + ".picopage/settings.toml"),
          "schema_version = 1\nreader.original_epub = true\nreader.font_size_px = " + std::to_string(default_size) +
          "\nreader.line_height = 1.6\nreader.indent_chars = 0\nreader.fullscreen_reading = true\n"
          "display.refresh_preset = 'fast'\ndisplay.fast_full_refresh_pages = 20\n");
    opened(app, book); driver.present(); driver.complete_content();
    driver.tap(342, 500); driver.present();
    driver.tap(Control::Typography); driver.present(); driver.complete_content();
    assert(app.view() == View::Typography);
    driver.tap(Control::Scope); driver.present(); driver.complete_content();
    const auto updated = store.load_settings().settings;
    assert(updated.font_size_px == default_size && updated.fullscreen_reading && updated.original_epub);
    assert(updated.line_height == defaults.line_height && updated.indent_chars == defaults.indent_chars);
    assert(updated.refresh_preset == defaults.refresh_preset && updated.fast_full_refresh_pages == defaults.fast_full_refresh_pages);
    assert(store.load_settings(book).settings.original_epub);
    opened(app, book); driver.present(); driver.complete_content();
    driver.typography(); driver.complete_content();
    driver.tap(Control::Defaults); driver.present(); driver.complete_content();
    driver.tap(Control::Apply); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading);
    const auto restored = store.load_settings(book).settings;
    assert(restored.original_epub && restored.line_height == defaults.line_height && restored.indent_chars == defaults.indent_chars);
    assert(restored.refresh_preset == "fast" && restored.fast_full_refresh_pages == 20);
}

static void typography_overrides_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    const std::string epub = "Books/book.epub", txt = "Books/book.txt";
    fs::create_directories(root / "Books");
    fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "valid.epub", root / epub);
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    write(root / txt, "The morning light came over the rooftops as the ferry headed out to sea. "
        "The water was still and the wind barely stirred the sails. Walking along the quiet deck, "
        "the passengers watched the town slide away behind them.\n");
    FileStore store(root.string());
    ReaderApp app(root.string(), "typography-overrides", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    const auto apply = [&] {
        driver.tap(Control::Apply); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
    };
    const auto body = [&] {
        const auto& canvas = app.canvas();
        return std::vector(canvas.data(), canvas.data() + 392 * canvas.stride());
    };
    opened(app, epub); driver.present(); driver.complete_content();
    const auto anchor = app.saved_record()->anchor;
    const auto author = body();
    driver.typography();
    driver.tap(Control::OriginalWeightMore); driver.present(); driver.complete_content();
    assert(body() != author && store.load_settings(epub).settings.original_weight_adjustment == 0);
    apply();
    const auto heavier = body();
    assert(heavier != author && app.saved_record()->anchor == anchor);
    assert(store.load_settings(epub).settings.original_weight_adjustment == 1);

    driver.typography();
    driver.tap(Control::EpubLayoutUnified); driver.present(); driver.complete_content();
    driver.tap(Control::AlignmentToggle); driver.present(); driver.complete_content();
    apply();
    auto settings = store.load_settings(epub).settings;
    assert(!settings.original_epub && settings.justify && settings.original_weight_adjustment == 1);
    driver.typography();
    driver.tap(Control::Scope); driver.present(); driver.complete_content();
    auto defaults = store.load_settings().settings;
    assert(!defaults.original_epub && defaults.justify && defaults.original_weight_adjustment == 0);

    opened(app, epub); driver.present(); driver.complete_content();
    driver.typography();
    driver.tap(Control::EpubLayoutOriginal); driver.present(); driver.complete_content();
    apply();
    assert(body() == heavier && app.saved_record()->anchor == anchor);
    assert(store.load_settings(epub).settings.justify);
    driver.typography();
    driver.tap(Control::Scope); driver.present(); driver.complete_content();
    defaults = store.load_settings().settings;
    assert(defaults.original_epub && defaults.justify && defaults.original_weight_adjustment == 1);

    opened(app, txt); driver.present(); driver.complete_content();
    const auto justified = body();
    driver.typography();
    driver.tap(Control::Defaults); driver.present();
    assert(!app.control_bounds_for_test(Control::Apply));
    for (auto control : {Control::GapMore, Control::GapLess})
        for (int i = 0; i < 3; ++i) { driver.tap(control); driver.present(); }
    assert(!app.control_bounds_for_test(Control::Apply));
    driver.tap(Control::AlignmentToggle); driver.present(); driver.complete_content();
    apply();
    const auto left = body();
    assert(left != justified && !store.load_settings(txt).settings.justify);
    opened(app, txt); driver.present(); driver.complete_content();
    assert(body() == left);

    const auto step = [&](const std::string& initial, std::initializer_list<Control> controls, bool can_step_again) {
        write(root / (txt + ".picopage/settings.toml"), "schema_version=1\n[reader]\n" + initial);
        driver.typography();
        for (auto control : controls) {
            driver.tap(control); driver.present();
            assert(app.control_bounds_for_test(control).has_value() == can_step_again);
        }
        apply();
        return store.load_settings(txt).settings;
    };
    settings = step("font_size_px=70\nline_height=1.25\nmargin_x_px=20\n",
                    {Control::FontSizeMore, Control::LineHeightLess, Control::MarginLess}, false);
    assert(settings.font_size_px == 72 && settings.line_height == 1.20 && settings.margin_x_px == 16);
    settings = step("font_size_px=30\nline_height=1.60\nmargin_x_px=48\n",
                    {Control::FontSizeLess, Control::LineHeightMore, Control::MarginMore}, false);
    assert(settings.font_size_px == 28 && settings.line_height == 1.65 && settings.margin_x_px == 52);
    settings = step("font_size_px=80\nline_height=1.05\nmargin_x_px=8\n",
                    {Control::FontSizeLess, Control::LineHeightMore, Control::MarginMore}, true);
    assert(settings.font_size_px == 78 && settings.line_height == 1.10 && settings.margin_x_px == 12);
}

static void fullscreen_reading_test(const fs::path& root, const fs::path& font) {
    const std::string book = "Books/sample.txt";
    std::string text;
    for (int i = 0; i < 100; ++i)
        text += "The morning light came over the rooftops. Along the river, the streets were beginning to stir.\n";
    write(root / book, text);
    fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    Anchor position;
    const auto contains_ink = [](const ReaderApp& app, int top, int bottom) {
        for (int y = top; y < bottom; ++y)
            for (int x = 36; x < 648; ++x)
                if (app.canvas().pixel(x, y) < 15) return true;
        return false;
    };
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "fullscreen", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        driver.key(Input::K3); driver.present();
        position = app.saved_record()->anchor;
        const auto ordinary = app.canvas().pixels();
        assert(!contains_ink(app, 24, 64) && !contains_ink(app, 1128, 1156));
        driver.typography(); driver.tap(Control::FullscreenToggle); driver.present();
        driver.close(); driver.present();
        assert(app.canvas().pixels() == ordinary && app.saved_record()->anchor == position);
        assert(!store.load_settings(book).settings.fullscreen_reading);
        driver.typography(); driver.tap(Control::FullscreenToggle); driver.present();
        driver.tap(Control::Apply); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == position);
        assert(store.load_settings(book).settings.fullscreen_reading && !store.load_settings().settings.fullscreen_reading);
        assert(contains_ink(app, 24, 64) && contains_ink(app, 1128, 1156));
        const auto fullscreen = app.canvas().pixels();
        app.set_battery(75, true);
        assert(!app.pending_frame() && app.canvas().pixels() == fullscreen);
        assert(app.begin_sleep()); driver.present();
        assert(app.canvas().pixels() != fullscreen);
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == fullscreen && app.saved_record()->anchor == position);
        driver.tap(650, 1168); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor != position);
        driver.tap(34, 1168); driver.present();
        assert(app.saved_record()->anchor == position && app.canvas().pixels() == fullscreen);
    }
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "fullscreen", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor == position && contains_ink(app, 1128, 1156));
        driver.typography(); driver.tap(Control::FullscreenToggle); driver.present();
        driver.tap(Control::Apply); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == position);
        assert(!store.load_settings(book).settings.fullscreen_reading);
        assert(!contains_ink(app, 24, 64) && !contains_ink(app, 1128, 1156));
    }
}

static void fine_text_edges_test(const fs::path& root, const fs::path& font) {
    const std::string book = "Books/sample.txt";
    const auto config = root / "PicoPage/settings.toml";
    std::string text;
    for (int i = 0; i < 100; ++i) text += "清晨的光越过屋顶，沿河的街道渐渐醒来。\n";
    write(root / book, text);
    fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    const auto light_pixels = [](const ReaderApp& app) {
        int count = 0;
        for (int y = 64; y < 1128; ++y)
            for (int x = 0; x < 684; ++x) count += app.canvas().pixel(x, y) > 9 && app.canvas().pixel(x, y) < 15;
        return count;
    };
    const auto open_settings = [](Driver& driver) {
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Library); driver.present(); driver.complete_content();
        driver.tap(Control::Settings); driver.present();
        driver.tap(Control::Refresh); driver.present();
    };
    {
        ReaderApp app(root.string(), "edges", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        const auto position = app.saved_record()->anchor;
        const auto reduced = app.canvas().pixels();
        assert(!light_pixels(app));
        open_settings(driver);
        const auto page = app.canvas().pixels();
        const auto source = read(config);
        fs::create_directory(config.string() + ".tmp");
        driver.tap(Control::FineTextEdges); driver.present();
        assert(read(config) == source);
        fs::remove(config.string() + ".tmp");
        driver.close(); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        assert(app.canvas().pixels() == reduced);
        open_settings(driver);
        driver.tap(Control::FineTextEdges); driver.present();
        assert(app.view() == View::Refresh && app.canvas().pixels() != page);
        assert(read(config).find("fine_text_edges = true") != std::string::npos);
        opened(app, book); driver.present(); driver.complete_content();
        assert(light_pixels(app) && app.saved_record()->anchor == position);
    }
    {
        ReaderApp app(root.string(), "edges", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, book); driver.present(); driver.complete_content();
        assert(light_pixels(app));
        open_settings(driver);
        driver.tap(Control::FineTextEdges); driver.present();
        assert(read(config).find("fine_text_edges") == std::string::npos);
        opened(app, book); driver.present(); driver.complete_content();
        assert(!light_pixels(app));
    }
}

static void reading_defaults_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    const std::string epub = "Books/book.epub", txt = "Books/sample.txt";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "multi-part.epub", root / epub);
    std::string text;
    for (int i = 0; i < 100; ++i) text += "The morning light came over the rooftops.\n";
    write(root / txt, text);
    fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    FileStore store(root.string());
    const auto epub_settings = store.load_settings(epub).settings;
    const auto txt_settings = store.load_settings(txt).settings;
    assert(epub_settings.original_epub && epub_settings.fullscreen_reading);
    assert(!txt_settings.original_epub && txt_settings.fullscreen_reading);

    ReaderApp app(root.string(), "reading-defaults", true, true);
    Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, txt); driver.present(); driver.complete_content();
    const auto marker_shown = [&] { return app.canvas().pixel(634, 4) < 15; };
    assert(app.view() == View::Reading && !marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(Control::BookmarkToggle); driver.present();
    driver.close(); driver.present();
    assert(app.view() == View::Reading && marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(Control::BookmarkToggle); driver.present();
    driver.close(); driver.present();
    assert(app.view() == View::Reading && !marker_shown());

    const int size = store.load_settings().settings.font_size_px;
    driver.typography(); driver.tap(Control::FontSizeMore); driver.present();
    driver.tap(Control::Scope); driver.present(); driver.complete_content();
    const auto defaults = store.load_settings().settings;
    assert(defaults.font_size_px > size && defaults.original_epub && defaults.fullscreen_reading);
    assert(read(root / "PicoPage/settings.toml").find("original_epub = false") == std::string::npos);

    fs::copy_file(fixtures / "image-flow.epub", root / "Books/image.epub");
    opened(app, "Books/image.epub"); driver.present(); driver.complete_content();
    const auto image_ink = [&] { return app.canvas().pixel(44, 88) < 15; };
    assert(app.view() == View::Reading && image_ink());
    driver.tap(342, 500); driver.present();
    driver.tap(Control::Typography); driver.present();
    assert(app.view() == View::Typography && image_ink() && !app.content_busy() && !app.pending_frame());
    driver.tap(Control::FontSizeMore); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Typography && image_ink());
    driver.close(); driver.present();

    fs::copy_file(fixtures / "original-layout.epub", root / "Books/bleed.epub");
    opened(app, "Books/bleed.epub"); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Reading && !marker_shown());
    driver.tap(342, 500); driver.present(); driver.refresh();
    driver.tap(Control::BookmarkToggle); driver.present();
    driver.close(); driver.present(); driver.complete_content();
    if (app.pending_frame()) driver.present();
    assert(app.view() == View::Reading && marker_shown());
}

static void font_picker_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    const auto local_font = root / "Fonts/LXGWWenKai-Regular.ttf";
    for (int i = 0; i < 14; ++i) {
        const auto name = (i < 10 ? "0" : "") + std::to_string(i) +
            (i == 13 ? "-a-very-long-font-name-that-wraps-onto-two-lines.ttf" : ".ttf");
        fs::create_hard_link(local_font, root / "Fonts" / name);
    }
    write(root / "Fonts/z-broken.ttf", "not a font");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont_weight='bold'\n");
    const auto library_header = [&] {
        ReaderApp reference(root.string(), "font-picker", true, async); Driver driver{reference};
        assert(reference.initialize()); driver.present();
        assert(reference.view() == View::Library);
        const auto& canvas = reference.canvas();
        return std::vector(canvas.data(), canvas.data() + 104 * canvas.stride());
    }();
    fs::create_hard_link(local_font, root / "Fonts/NotoSansSC-Regular.otf");
    FileStore store(root.string());
    ReaderApp app(root.string(), "font-picker", true, async); Driver d{app};
    assert(app.initialize()); d.present();
    assert(app.view() == View::Library);
    assert(std::equal(library_header.begin(), library_header.end(), app.canvas().pixels().begin()));
    opened(app, "Books/book.epub"); d.present();
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    const auto config = read(root / "PicoPage/settings.toml");
    const auto original_size = store.load_settings("Books/book.epub").settings.font_size_px;
    d.typography();
    d.tap(Control::FontSizeMore); d.present();
    const auto typography = app.canvas().pixels();
    d.tap(Control::FontChoice); d.present();
    assert(app.view() == View::Typography && choice_marked(app, Control::FontEntryBase + 14));
    const auto initial = app.canvas().pixels();
    d.refresh();
    d.tap(Control::Prev); d.present();
    assert(std::equal(initial.begin(), initial.begin() + 400 * 342, app.canvas().pixels().begin()));
    d.tap(Control::Next); d.present();
    assert(app.canvas().pixels() == initial && !app.control_bounds_for_test(Control::Next));
    d.tap(Control::FontEntryBase + 16); d.present();
    assert(!app.control_bounds_for_test(Control::FontAccept));
    assert(read(root / "PicoPage/settings.toml") == config);
    d.tap(Control::FontCancel); d.present();
    assert(app.canvas().pixels() == typography);
    d.tap(Control::FontChoice); d.present();
    assert(app.canvas().pixels() == initial);
    d.tap(Control::FontEntryBase + 12); d.present();
    assert(choice_marked(app, Control::FontEntryBase + 12) && !choice_marked(app, Control::FontEntryBase + 14));
    d.tap(Control::Prev); d.present();
    d.refresh();
    d.tap(Control::Next); d.present();
    assert(choice_marked(app, Control::FontEntryBase + 12));
    d.tap(Control::FontCancel); d.present();
    assert(app.canvas().pixels() == typography);
    d.tap(Control::FontChoice); d.present();
    d.tap(Control::FontEntryBase + 12); d.present();
    d.tap(Control::Prev); d.present();
    d.tap(Control::FontAccept); d.present();
    assert(store.load_settings("Books/book.epub").settings.font == "Fonts/LXGWWenKai-Regular.ttf");
    assert(read(root / "PicoPage/settings.toml") == config);
    const auto confirmed = app.canvas().pixels();
    d.tap(Control::FontChoice); d.present();
    assert(choice_marked(app, Control::FontEntryBase + 12));
    for (int i = 0; i < 2; ++i) { d.tap(Control::Prev); d.present(); }
    assert(!app.control_bounds_for_test(Control::Prev));
    d.tap(Control::FontEntryBase); d.present();
    d.tap(Control::FontCancel); d.present();
    assert(app.canvas().pixels() == confirmed);
    assert(app.saved_record() == saved && read(root / "Books/book.epub.picopage/progress.json") == progress);
    d.tap(Control::Apply); d.present(); d.complete_content();
    const auto settings = store.load_settings("Books/book.epub").settings;
    assert(settings.font == "Fonts/12.ttf" && settings.font_weight == "regular" && settings.font_size_px == original_size + 2);
    assert(app.saved_record()->anchor == saved->anchor);
    assert(read(root / "PicoPage/settings.toml") == config);
    d.typography(); d.tap(Control::FontChoice); d.present();
    d.tap(Control::FontCancel); d.present();
    d.close(); d.present();
    assert(app.view() == View::Reading);
}

static void font_picker_image_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(fixtures / "image-cover.epub", root / "Books/book.epub");
    const auto local_font = root / "Fonts/LXGWWenKai-Regular.ttf";
    fs::copy_file(font, local_font);
    for (int i = 0; i < 6; ++i)
        fs::create_hard_link(local_font, root / ("Fonts/Picker" + std::to_string(i) + ".ttf"));
    write(root / "PicoPage/settings.toml", "schema_version=1\n[keys]\nk1='next_page'\nk3='prev_page'\n");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "font-picker-image", true, true); Driver d{app};
    assert(app.initialize()); d.present(); opened(app, "Books/book.epub"); d.present(); d.complete_content();
    const auto global_before = read(root / "PicoPage/settings.toml");
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/book.epub.picopage/progress.json");
    d.tap(342, 500); d.present();
    d.tap(Control::Typography); d.present(); d.complete_content();
    assert(app.view() == View::Typography);
    d.tap(Control::FontChoice); d.present(); d.complete_content();
    assert(app.view() == View::Typography && !app.content_busy());
    const auto pixels = app.canvas().pixels();
    const auto decodes = graphics::image_decode_count();
    const auto present_list = [&] {
        assert(app.view() == View::Typography && !app.content_busy());
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        d.present();
        assert(graphics::image_decode_count() == decodes);
        assert(std::equal(pixels.begin(), pixels.begin() + 400 * app.canvas().stride(), app.canvas().pixels().begin()));
        assert(app.saved_record() == saved && read(root / "Books/book.epub.picopage/progress.json") == progress);
    };
    d.tap(Control::Next); present_list();
    const auto last = app.canvas().pixels();
    d.refresh();
    d.tap(Control::Prev); present_list();
    assert(app.canvas().pixels() == pixels);
    d.swipe(false, 10);
    assert(!app.pending_frame());
    d.swipe(true, 670); present_list();
    assert(app.canvas().pixels() == last);
    d.key(Input::K1);
    assert(!app.pending_frame());
    d.key(Input::K3); present_list();
    assert(app.canvas().pixels() == pixels);
    d.key(Input::K1); present_list();
    assert(app.canvas().pixels() == last);
    d.swipe(false, 10); present_list();
    assert(app.canvas().pixels() == pixels);
    d.tap(Control::Next); present_list();
    d.tap(Control::FontEntryBase + 6);
    assert(app.view() == View::Loading && app.content_busy());
    shot("typography-image-fonts", app);
    assert(!app.control_bounds_for_test(Control::Dismiss) && app.control_bounds_for_test(Control::FontCancel));
    d.present(); d.complete_content();
    const auto selected = app.canvas().pixels();
    const auto selected_decodes = graphics::image_decode_count();
    d.tap(Control::Prev);
    assert(app.view() == View::Typography && !app.content_busy());
    d.present();
    assert(graphics::image_decode_count() == selected_decodes);
    assert(std::equal(selected.begin(), selected.begin() + 400 * app.canvas().stride(), app.canvas().pixels().begin()));
    d.tap(Control::FontCancel); d.present(); d.complete_content();
    assert(app.view() == View::Typography);
    d.tap(Control::FontSizeMore);
    assert(app.view() == View::Loading && app.content_busy());
    shot("typography-image-panel", app);
    const auto cancel = *app.control_bounds_for_test(Control::Dismiss);
    const int cancel_bottom = cancel.y + cancel.height;
    assert(cancel_bottom <= 400 && app.canvas().pixel(cancel.x + cancel.width / 2, cancel_bottom - 1) < 15);
    d.present(); d.complete_content();
    d.tap(Control::FontWeightMore); d.present(); d.complete_content();
    const auto draft_pixels = app.canvas().pixels();
    auto assert_draft = [&] {
        assert(app.view() == View::Typography);
        assert(std::equal(draft_pixels.begin() + 400 * app.canvas().stride(), draft_pixels.end(),
                          app.canvas().pixels().begin() + 400 * app.canvas().stride()));
        assert(app.saved_record() == saved);
        assert(read(root / "Books/book.epub.picopage/progress.json") == progress);
        assert(read(root / "PicoPage/settings.toml") == global_before);
    };
    for (int mode = 0; mode < 4; ++mode) {
        d.tap(Control::FontChoice); d.present(); d.complete_content();
        if (mode == 1) ContentJob::delay_starts_for_test(ContentJob::Kind::Image, std::chrono::seconds(30));
        if (mode == 3) ContentJob::fail_starts_for_test(ContentJob::Kind::Image, 1, ContentJob::StartFailure::InternalMemory);
        d.tap(Control::FontEntryBase + 1); d.present();
        if (mode == 1) app.poll_background();
        if (mode >= 2) d.complete_content();
        d.tap(app.control_bounds_for_test(Control::FontCancel) ? Control::FontCancel : Control::Dismiss); d.present();
        assert_draft();
        d.complete_content();
        assert_draft();
        assert(!app.pending_frame());
        ContentJob::delay_starts_for_test(ContentJob::Kind::Image, std::chrono::milliseconds{});
        const auto cancelled = app.canvas().pixels();
        d.refresh();
        assert(app.canvas().pixels() == cancelled && !app.content_busy());
    }
    d.close(); d.present(); d.complete_content();
    assert(app.view() == View::Reading && app.saved_record() == saved);
    assert(read(root / "PicoPage/settings.toml") == global_before);
}

static void layout_review_test(const fs::path& root, const fs::path& fixtures, const fs::path& font, bool async) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    if (async) fs::copy_file(font, root / "Fonts/LXGWWenKai-Medium.ttf");
    for (const auto name : {"a", "b", "c"}) fs::copy_file(fixtures / "valid.epub", root / (std::string("Books/") + name + ".epub"));
    FileStore store(root.string()); std::string detail;
    assert(store.save_last_book("Books/b.epub", detail, 0) == StoreStatus::Ok);
    assert(store.save_last_book("Books/a.epub", detail, 1704067200) == StoreStatus::Ok);
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "layout-review", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    assert(can_hold(app, Control::EntryBase));
    driver.tap(Control::EntryBase); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && store.load_last_book(detail) == std::optional<std::string>("Books/b.epub"));
    const auto saved = app.saved_record();
    const auto progress = read(root / "Books/b.epub.picopage/progress.json");
    driver.typography();
    const auto regular = app.canvas().pixels();
    assert(!app.control_bounds_for_test(Control::FontWeightLess));
    driver.tap(Control::FontWeightMore); driver.present(); assert(app.canvas().pixels() != regular);
    driver.refresh(); driver.close(); driver.present();
    assert(app.saved_record() == saved && read(root / "Books/b.epub.picopage/progress.json") == progress);
    assert(store.load_settings("Books/b.epub").settings.font_weight == "regular");
    driver.typography(); driver.tap(Control::FontWeightMore); driver.present();
    driver.tap(Control::Apply); driver.present(); driver.complete_content();
    assert(store.load_settings("Books/b.epub").settings.font_weight == "medium" && app.saved_record()->anchor == saved->anchor);
    if (async) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.poll_background(); app.background_step();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool native_cache = false;
        for (const auto& item : fs::directory_iterator(root / "PicoPage/cache/pages"))
            native_cache = native_cache || read(item.path()).find("Fonts/LXGWWenKai-Medium.ttf") != std::string::npos;
        assert(native_cache);
    }
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
    driver.tap(Control::LibrarySort); driver.present();
    assert(store.load_settings().settings.library_sort == "name");
    driver.tap(Control::LibrarySort); driver.present(); assert(store.load_settings().settings.library_sort == "name_desc");
    write(root / "PicoPage/settings.toml", "schema_version=9\n");
    driver.tap(Control::LibrarySort); driver.present();
    assert(app.status() == "排序未保存，请检查 TF 卡或设置文件" && read(root / "PicoPage/settings.toml") == "schema_version=9\n");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='recent'\n");
    const auto library_root = root / "LibraryReview";
    fs::create_directories(library_root / "Books/z-folder");
    for (const auto name : {"a", "b", "c"})
        fs::copy_file(fixtures / "valid.epub", library_root / (std::string("Books/") + name + ".epub"));
    FileStore library_store(library_root.string());
    assert(library_store.save_last_book("Books/b.epub", detail, 0) == StoreStatus::Ok);
    assert(library_store.save_last_book("Books/a.epub", detail, 0) == StoreStatus::Ok);
    {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, async); Driver d{library};
        assert(library.initialize()); d.present();
        assert(!can_hold(library, Control::EntryBase));
        d.tap(Control::Settings); d.present(); d.tap(Control::InputSettings); d.present();
        assert(library.view() == View::InputSettings);
        d.tap(Control::LibraryFoldersRecent); d.present();
        assert(library_store.load_settings().settings.library_folders == "recent");
        d.tap(Control::Back); d.present(); d.tap(Control::Back); d.present();
        assert(library.view() == View::Library && can_hold(library, Control::EntryBase));
    }
    write(library_root / "PicoPage/data/recent-books.txt", "invalid");
    write(library_root / "PicoPage/data/recent-books.txt.bak", "invalid");
    write(library_root / "Books/c.epub.picopage/progress.json", progress);
    {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, async); Driver d{library};
        assert(library.initialize()); d.present();
        assert(!can_hold(library, Control::EntryBase));
        d.tap(Control::Settings); d.present(); d.tap(Control::InputSettings); d.present();
        d.tap(Control::LibraryFoldersFirst); d.present();
        assert(library.status() == "最近阅读记录无法读取，暂按书名排序");
        d.tap(Control::Back); d.present(); d.tap(Control::Back); d.present();
        d.tap(Control::EntryBase + 1); d.present(); d.complete_content();
        assert(library_store.load_last_book(detail) == std::optional<std::string>("Books/a.epub"));
        const auto last = library_root / "PicoPage/data/last-book.txt";
        const auto stamp = fs::file_time_type::clock::now() - std::chrono::hours(24);
        fs::last_write_time(last, stamp);
        const auto recorded_stamp = fs::last_write_time(last);
        const auto saved = library.saved_record();
        for (int i = 0; i < 2; ++i) { d.key(Input::K3); d.present(); d.complete_content(); }
        assert(fs::last_write_time(last) == recorded_stamp);
        assert(library.saved_record() && !(library.saved_record() == saved));
    }
    const auto canvas = [&] {
        use_unified_footer_layout(library_root);
        ReaderApp library(library_root.string(), "library-review", true, false); Driver d{library};
        assert(library.initialize()); d.present();
        return library.canvas().pixels();
    };
    const auto with_primary = canvas();
    fs::rename(library_root / "Books/c.epub.picopage/progress.json", library_root / "Books/c.epub.picopage/progress.json.bak");
    assert(canvas() == with_primary);
    fs::create_directory(library_root / "Books/c.epub.picopage/progress.json");
    assert(canvas() != with_primary);
    fs::remove(library_root / "Books/c.epub.picopage/progress.json");
    assert(canvas() == with_primary);
    fs::remove(library_root / "Books/c.epub.picopage/progress.json.bak");
    assert(canvas() != with_primary);
    if (async) {
        fs::create_directories(library_root / "Fonts");
        write(library_root / "PicoPage/data/recent-books.txt", "PPRECENT1\n");
        write(library_root / "PicoPage/data/recent-books.txt.bak", "PPRECENT1\n");
        fs::copy_file(font, library_root / "Fonts/Legacy-Regular.ttf");
        fs::copy_file(font, library_root / "Fonts/Legacy-Bold.ttf");
        write(library_root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Legacy-Bold.ttf'\n");
        use_unified_footer_layout(library_root);
        ReaderApp legacy(library_root.string(), "legacy-weight", true, true); Driver d{legacy};
        assert(legacy.initialize()); d.present(); opened(legacy, "Books/b.epub"); d.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (legacy.background_due()) {
            legacy.poll_background(); legacy.background_step();
            if (legacy.pending_frame()) d.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool bold_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            bold_cache = bold_cache || read(item.path()).find("Fonts/Legacy-Bold.ttf") != std::string::npos;
        assert(bold_cache);
        d.typography(); d.tap(Control::FontWeightMore); d.present();
        d.tap(Control::Apply); d.present(); d.complete_content();
        const auto medium_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (legacy.background_due()) {
            legacy.poll_background(); legacy.background_step();
            if (legacy.pending_frame()) d.present();
            assert(std::chrono::steady_clock::now() < medium_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool regular_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            regular_cache = regular_cache || read(item.path()).find("Fonts/Legacy-Regular.ttf") != std::string::npos;
        assert(regular_cache);
        fs::remove(library_root / "Books/b.epub.picopage/settings.toml");
        fs::remove(library_root / "Fonts/Legacy-Regular.ttf");
        write(library_root / "Books/weight.txt", "A plain text page for the unavailable weight notice.\n");
        for (const auto weight : {"medium", "light"}) {
            write(library_root / "PicoPage/settings.toml", std::string("schema_version=1\n[reader]\nfont='Fonts/Legacy-Bold.ttf'\nfont_weight='") + weight + "'\n");
            use_unified_footer_layout(library_root);
            ReaderApp unavailable(library_root.string(), "weight-unavailable", true, false); Driver check{unavailable};
            assert(unavailable.initialize()); check.present(); opened(unavailable, "Books/weight.txt"); check.present();
            assert(unavailable.status() == "所选字重不可用，保留字体原有字重");
        }
        fs::remove(library_root / "Fonts/Legacy-Bold.ttf");
        fs::copy_file(font, library_root / "Fonts/Legacy-Regular.ttf");
        fs::remove_all(library_root / "PicoPage/cache/pages");
        write(library_root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfont='Fonts/Legacy-Regular.ttf'\nfont_weight='bold'\n");
        use_unified_footer_layout(library_root);
        ReaderApp receiver(library_root.string(), "font-upload", true, true); Driver r{receiver};
        assert(receiver.initialize()); r.present();
        assert(receiver.prepare_portal()); r.present();
        r.portal({PortalPhase::Waiting, "PicoPage-0000", "12345678", "http://192.168.4.1", "", "", 0, ""}); r.present();
        fs::copy_file(font, library_root / "Fonts/Legacy-Bold.ttf");
        fs::copy_file(font, library_root / "Fonts/._Legacy-Bold.ttf");
        r.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); r.present();
        assert(receiver.view() == View::Library);
        opened(receiver, "Books/b.epub"); r.present();
        const auto upload_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (receiver.background_due()) {
            receiver.poll_background(); receiver.background_step();
            if (receiver.pending_frame()) r.present();
            assert(std::chrono::steady_clock::now() < upload_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool uploaded_cache = false;
        for (const auto& item : fs::directory_iterator(library_root / "PicoPage/cache/pages"))
            uploaded_cache = uploaded_cache || read(item.path()).find("Fonts/Legacy-Bold.ttf") != std::string::npos;
        assert(uploaded_cache);
    }
}



static void apply_after_cancelled_open_test(const fs::path& root, const fs::path& fixtures, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
    fs::copy_file(fixtures / "multi-part.epub", root / "Books/other.epub");
    use_unified_footer_layout(root);
    ReaderApp app(root.string(), "apply-cancelled", true, true); Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/book.epub"); driver.present(); driver.complete_content();
    const auto shown = *app.saved_record();
    const auto leave_page_unloaded = [&] {
        app.open_book("Books/other.epub"); app.complete_frame(true);
        assert(app.view() == View::Loading);
        driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
        assert(app.view() == View::Library);
        driver.tap(Control::Settings); driver.present();
        driver.tap(Control::Refresh); driver.present();
        driver.tap(Control::Typography); driver.present(); driver.complete_content();
        assert(app.view() == View::Typography);
    };
    ContentJob::fail_starts_for_test(ContentJob::Kind::Chapter, 1, ContentJob::StartFailure::InternalMemory);
    leave_page_unloaded();
    driver.tap(Control::FontSizeMore); driver.present(); driver.complete_content();
    assert(!app.control_bounds_for_test(Control::Apply) && !app.control_bounds_for_test(Control::Scope));
    driver.tap(Control::Back); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.saved_record()->anchor == shown.anchor);
    leave_page_unloaded();
    for (const int tab : {Control::Sync, Control::Refresh, Control::Contents, Control::Back}) {
        driver.tap(tab); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == shown.anchor);
        leave_page_unloaded();
    }
    const int size = app.font_size_px();
    driver.tap(Control::FontSizeMore); driver.present(); driver.complete_content();
    driver.tap(Control::Apply); driver.present(); driver.complete_content();
    assert(app.view() == View::Reading && app.font_size_px() != size);
    assert(app.saved_record()->anchor.resource == shown.anchor.resource);
}
}

void run_app_typography_suite(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    apply_after_cancelled_open_test(card / "ApplyAfterCancelledOpen", fixtures, ctx.font);
    layout_review_test(card / "LayoutSync", fixtures, ctx.font, false);
    layout_review_test(card / "LayoutAsync", fixtures, ctx.font, true);
    content_font_test(card / "ContentFontSync", fixtures, ctx.font, false);
    content_font_test(card / "ContentFontAsync", fixtures, ctx.font, true);
    original_layout_test(fixtures, ctx.font);
    original_epub_test(card / "OriginalEpub", fixtures, ctx.font);
    typography_overrides_test(card / "TypographyOverrides", fixtures, ctx.font);
    fullscreen_reading_test(card / "FullscreenReading", ctx.font);
    fine_text_edges_test(card / "FineTextEdges", ctx.font);
    reading_defaults_test(card / "ReadingDefaults", fixtures, ctx.font);
    font_picker_test(card / "FontPickerSync", fixtures, ctx.font, false);
    font_picker_test(card / "FontPickerAsync", fixtures, ctx.font, true);
    font_picker_image_test(card / "FontPickerImage", fixtures, ctx.font);
}

}
