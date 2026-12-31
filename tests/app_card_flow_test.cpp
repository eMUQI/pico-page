#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

void card_reading_base(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    fs::create_directories(card / "Books");
    fs::create_directories(card / "PicoPage");
    fs::copy_file(fixtures / "valid.epub", card / "Books/book.epub");
    fs::copy_file(fixtures / "nested-toc.epub", card / "Books/nested.epub");
    fs::copy_file(fixtures / "image-cover.epub", card / "Books/cover.epub");
    fs::copy_file(fixtures / "image-flow.epub", card / "Books/images.epub");
    fs::create_directories(card / "Txt");
    fs::copy_file(fixtures / "sample.txt", card / "Txt/sample.txt");
    write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='name'\n");
    const auto progress = card / "Books/book.epub.picopage/progress.json";
    const auto settings = card / "Books/book.epub.picopage/settings.toml";
    ReadingRecord confirmed;
    ReadingRecord txt_saved;
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Txt/sample.txt"); driver.present();
        assert(app.saved_record() && app.saved_record()->content_revision == "txt-utf8-v1");
        driver.key(Input::K3); driver.complete_content(); driver.present();
        txt_saved = *app.saved_record();
        driver.sync_view();
        assert(!app.take_network_request());
        assert(sleep_frame(app)); driver.present();
        const auto progress = FileStore(card.string()).load_progress("Txt/sample.txt", txt_saved.book_id, txt_saved.content_revision);
        assert(progress.record && progress.record->anchor == txt_saved.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Txt/sample.txt");
        assert(app.pending_frame()->anchor == txt_saved.anchor);
        driver.present();
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::LibraryGrid); driver.present();
        assert(card_cover_pixel(app, 1, 40, 56) == 0 && card_cover_pixel(app, 1, 40, 168) == 5);
        driver.refresh();
        const auto original_cover = read(card / "Books/cover.epub");
        write(card / "Books/cover.epub", "broken");
        driver.tap(Control::LibraryList); driver.present(); driver.tap(Control::LibraryGrid); driver.present();
        assert(card_cover_pixel(app, 1, 40, 56) == 15);
        write(card / "Books/cover.epub", original_cover);
        driver.tap(Control::LibraryList); driver.present(); driver.tap(Control::LibraryGrid); driver.present();
        assert(card_cover_pixel(app, 1, 40, 56) == 0 && card_cover_pixel(app, 1, 40, 168) == 5);
        driver.tap(Control::LibraryList); driver.present();
        assert(app.view() == View::Library);
        opened(app, "Books/cover.epub");
        assert(app.canvas().pixel(150, 300) == 0 && app.canvas().pixel(150, 600) == 5);
        driver.present(); const auto cover = *app.saved_record();
        driver.key(Input::K3);
        assert(app.view() == View::Reading && app.pending_frame() && *app.saved_record() == cover);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library && app.canvas().pixel(37, 141) == 1);
        assert(app.canvas().pixel(60, 200) < 15);
    }
    {
        constexpr std::size_t thumbnail_bytes = 84 * 224;
        fs::path cached;
        for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/covers")) {
            const auto bytes = read(item.path());
            if (bytes.find("\nBooks/cover.epub\n") != std::string::npos && bytes.size() > thumbnail_bytes) cached = item.path();
        }
        assert(!cached.empty());
        auto bytes = read(cached);
        std::fill(bytes.end() - thumbnail_bytes, bytes.end(), '\xff');
        write(cached, bytes);
        const auto grid_pixel = [&](int y) {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
            driver.tap(Control::LibraryGrid); driver.present();
            return card_cover_pixel(app, 1, 40, y);
        };
        assert(grid_pixel(56) == 15 && grid_pixel(239) == 1);
        write(cached, "stale");
        assert(grid_pixel(56) == 0 && grid_pixel(168) == 5);
        assert(read(cached).size() > thumbnail_bytes);
        auto obsolete = read(cached);
        assert(obsolete.find("PPCOVER4\n") == 0);
        obsolete[7] = '3';
        obsolete.resize(obsolete.size() - thumbnail_bytes);
        write(cached, obsolete);
        const auto decodes = graphics::image_decode_count();
        assert(grid_pixel(56) == 0 && grid_pixel(168) == 5);
        assert(graphics::image_decode_count() == decodes + 1);
        assert(read(cached).find("PPCOVER4\n") == 0 && read(cached).size() > thumbnail_bytes);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "sleep-library", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library);
        const auto saved = *app.saved_record();
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping);
        app.wake(); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
    }
    fs::create_directories(card / "Fonts");
    fs::copy_file(ctx.font, card / "Fonts/LXGWWenKai-Regular.ttf");
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); driver.refresh();
        opened(app, "Books/book.epub"); assert(!app.saved_record()); driver.present();
        assert(app.saved_record()); const auto first = *app.saved_record();
        driver.key(Input::K3); assert(app.pending_frame());
        assert(app.pending_frame()->purpose == FramePurpose::Body && !app.pending_frame()->changed_pixels_only);
        const auto failed_anchor = app.pending_frame()->anchor;
        assert(failed_anchor != first.anchor);
        app.complete_frame(false);
        assert(app.saved_record() && *app.saved_record() == first && app.view() == View::Error);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(!app.pending_frame()->changed_pixels_only);
        driver.present();
        driver.key(Input::K3); assert(!app.pending_frame() && *app.saved_record() == first);
        driver.close(); assert(app.pending_frame() && app.pending_frame()->anchor == first.anchor); driver.present();
        driver.key(Input::K3); assert(app.pending_frame() && app.pending_frame()->anchor == failed_anchor); driver.present();
        confirmed = *app.saved_record(); const auto before_refresh = read(progress);
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::ManualRefresh && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == confirmed && read(progress) == before_refresh);
        driver.typography();
        driver.tap(Control::Back); driver.present();
        assert(app.view() == View::Reading && !fs::exists(settings));
        driver.typography();
        const auto applied_preview = app.canvas().pixels();
        driver.tap(Control::FontSizeMore); driver.present();
        assert(app.canvas().pixels() != applied_preview);
        driver.refresh(); assert(!fs::exists(settings));
        driver.close(); assert(app.view() == View::Reading); driver.present();
        assert(!fs::exists(settings) && *app.saved_record() == confirmed);
        driver.tap(342, 500); driver.present(); driver.tap(Control::Contents); driver.present();
        assert(app.view() == View::Contents); driver.refresh();
        driver.tap(Control::Typography); driver.present(); assert(app.view() == View::Typography);
        driver.close(); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.view() == View::Library); driver.refresh();
        assert(fs::exists(card / "PicoPage/cache/positions") && !fs::is_empty(card / "PicoPage/cache/positions"));
        driver.tap(Control::LibraryGrid); driver.present(); driver.refresh();
        driver.tap(Control::LibraryList); driver.present();
        driver.tap(Control::LibrarySort); driver.present();
        assert(*app.saved_record() == confirmed);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub");
        assert(app.pending_frame()->anchor == confirmed.anchor);
        app.complete_frame(false); driver.present();
        assert(*app.saved_record() == confirmed);
        driver.close();
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body && app.pending_frame()->anchor == confirmed.anchor);
        driver.present();
        driver.typography(); driver.tap(Control::FontSizeMore); driver.present(); driver.tap(Control::Apply);
        assert(app.view() == View::Reading && app.pending_frame() && app.pending_frame()->anchor == confirmed.anchor);
        driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == 40);
        assert(*app.saved_record() == confirmed);
    }
    const auto valid_progress = read(progress);
    for (const auto& invalid : {std::string("{broken"), std::string("{\"schema_version\":999}")}) {
        write(progress, invalid); fs::remove(progress.string() + ".bak");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/book.epub") && app.view() == View::Error);
        driver.present(); driver.close(); driver.present();
        assert(read(progress) == invalid);
    }
    write(progress, valid_progress);
    {
        fs::copy_file(fixtures / "missing-chinese-resource.epub", card / "Books/missing-resource.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/missing-resource.epub") && app.view() == View::Error);
        assert(app.status().find("无法解析文件内容") != std::string::npos);
        assert(app.status().find("Missing EPUB resource") == std::string::npos);
    }
}

void card_errors_and_images(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    const std::string& sync_config = kSyncConfig;
    for (const auto& item : {std::pair{"invalid", "EPUB 格式标识不正确"},
                             std::pair{"read-failure", "EPUB 格式标识读取失败"},
                             std::pair{"missing", "EPUB 缺少格式标识"},
                             std::pair{"oversized", "EPUB 格式标识过长"}}) {
        const auto name = std::string("mimetype-") + item.first + ".epub";
        fs::copy_file(fixtures / name, card / "Books" / name);
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.open_book("Books/" + name) && app.view() == View::Error);
        assert(app.status().find(item.second) != std::string::npos);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        assert(app.saved_record() && app.saved_record()->anchor.node == "/html[1]/body[1]/img[1]" && app.saved_record()->anchor.offset == 0);
        const auto saved = *app.saved_record();
        const auto decodes = graphics::image_decode_count();
        const auto body_pixels = app.canvas().pixels();
        driver.tap(342, 500); driver.present(); driver.close(); driver.present();
        assert(app.canvas().pixels() == body_pixels && graphics::image_decode_count() == decodes);
        assert(sleep_frame(app)); driver.present();
        assert(app.view() == View::Sleeping && *app.saved_record() == saved);
        assert(app.canvas().pixel(150, 300) == 0 && app.canvas().pixel(150, 600) == 5);
        const auto sleeping_decodes = graphics::image_decode_count();
        app.wake(); driver.present(); assert(*app.saved_record() == saved);
        assert(graphics::image_decode_count() == sleeping_decodes);
        use_unified_footer_layout(card);
        ReaderApp reopened(card.string()); Driver again{reopened};
        assert(reopened.initialize()); again.present();
        const auto before_open = graphics::image_decode_count();
        opened(reopened, "Books/cover.epub"); again.present();
        assert(graphics::image_decode_count() == before_open);
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nsort='name'\n");
        fs::copy_file(fixtures / "long-chapter.epub", card / "Books/long.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::EntryBase + 3);
        assert(app.view() == View::Library && app.pending_frame()->purpose == FramePurpose::Overlay && !app.saved_record());
        app.complete_frame(true);
        assert(app.view() == View::Reading && app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Contents); assert(app.view() == View::Contents); driver.present();
        driver.tap(Control::TocBase + 1); assert(app.view() == View::Reading); driver.present();
        const auto second = *app.saved_record();
        assert(second.anchor.resource.find("chapter2") != std::string::npos);
        driver.key(Input::K1);
        assert(app.pending_frame()->purpose == FramePurpose::Overlay && *app.saved_record() == second);
        app.complete_frame(true);
        assert(app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        const auto last = *app.saved_record();
        assert(last.anchor.resource.find("chapter1") != std::string::npos);
        driver.key(Input::K1);
        assert(app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        assert(!(app.saved_record()->anchor == last.anchor));
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor == last.anchor);
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor == second.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/long.epub"); driver.present();
        const auto start = *app.saved_record();
        driver.key(Input::K3); app.complete_frame(true);
        assert(app.save_due() && *app.saved_record() == start);
        driver.key(Input::K3); app.complete_frame(true);
        assert(app.save_due() && *app.saved_record() == start);
        app.save_progress();
        const auto second = *app.saved_record();
        assert(!app.save_due() && !app.pending_frame() && second.local_revision == start.local_revision + 2);
        app.set_battery(75, false, false);
        driver.key(Input::K3); app.complete_frame(true);
        assert(*app.saved_record() == second);
        driver.tap(342, 500);
        assert(app.view() == View::Tools && *app.saved_record() == second);
        driver.present();
        assert(app.saved_record()->local_revision == second.local_revision + 1);
        driver.close(); driver.present();
        driver.key(Input::K3); app.complete_frame(true);
        const auto unsaved = app.saved_record()->local_revision;
        assert(sleep_frame(app) && app.saved_record()->local_revision == unsaved + 1);
        driver.present();
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/long.epub"); driver.present();
        const auto first = app.canvas().pixels();
        driver.input_during_refresh(Input::K3);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 600);
        assert(!app.pending_frame() && app.canvas().pixels() == first);
        driver.key(Input::K3); driver.present();
        const auto second = app.canvas().pixels();
        assert(app.accepts_queued_page_turn({{0, Phase::Begin, Input::K3}}));
        assert(!app.accepts_queued_page_turn({{0, Phase::Begin, Input::K2}}));
        assert(!app.accepts_queued_page_turn({{0, Phase::Begin, Input::TouchCenter}, true, 342, 600}));
        driver.input_during_refresh(Input::TouchCenter, true, 342, 600);
        driver.input_during_refresh(Input::K2);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 1180);
        assert(!app.pending_frame() && app.view() == View::Reading);
        driver.input_during_refresh(Input::TouchCenter, true, 600, 600);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        driver.present();
        assert(app.canvas().pixels() != second);
        driver.input_during_refresh(Input::K1); driver.present();
        assert(app.canvas().pixels() == second);
        const AppInput::TouchBounds library_back{55, 45, 65, 55};
        assert(!app.accepts_tap_during_refresh(library_back));
        driver.tap(342, 500);
        assert(app.view() == View::Tools && app.pending_frame() && !app.accepts_tap_during_refresh(library_back));
        assert(app.prepare_frame());
        app.complete_frame(true);
        driver.input_during_refresh(Input::TouchCenter, true, 68, 1140);
        driver.input_during_refresh(Input::K3);
        assert(!app.pending_frame() && app.view() == View::Tools);
        assert(!app.accepts_tap_during_refresh({55, 45, 65, 104}));
        assert(app.accepts_tap_during_refresh(library_back));
        const auto saved = *app.saved_record();
        driver.tap(Control::Library);
        assert(app.view() == View::Library && !app.accepts_tap_during_refresh(library_back));
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(*app.saved_record() == saved);
    }
    {
        EpubDocument source;
        Chapter content;
        graphics::Font font;
        graphics::LayoutSpec spec;
        std::string error;
        assert(font.open(ctx.font));
        assert(source.open((fixtures / "valid.epub").string(), error));
        assert(source.load_chapter(0, content, error));
        auto heading = plan_content(font, content, 0, spec, true);
        assert(heading.error.empty() && heading.glyphs.size() > 10);
        assert(heading.glyphs.front().bold && heading.glyphs.front().font_px > spec.font_px);
        assert(heading.glyphs.front().x == spec.left);
        assert(std::any_of(heading.glyphs.begin(), heading.glyphs.end(),
                           [&spec](const auto& glyph) { return !glyph.bold && glyph.font_px == spec.font_px; }));
        auto tight = spec;
        tight.font_px = 35;
        tight.line_height = 42;
        const auto compact = plan_content(font, content, 0, tight, true);
        assert(compact.error.empty() && !compact.glyphs.empty() && compact.glyphs.front().font_px == 40);
        assert(plan_content(font, content, 0, tight, false).end == compact.end);

        Chapter article;
        article.text = U"甲乙丙";
        article.blocks = {{0, 1}, {1, 2, BlockKind::Heading}, {2, 3, BlockKind::Paragraph, 1}};
        article.runs = {{0, 3, {}}};
        article.author_styles.resize(1);
        auto original = spec;
        original.original_epub = true;
        original.height = 147;
        for (int line_height : {51, 63}) {
            original.line_height = line_height;
            for (int margin : {0, 6}) {
                article.author_styles.front().margin_px[0] = margin;
                const auto page = plan_content(font, article, 0, original, true);
                const std::size_t expected = margin ? 1 : 3;
                assert(page.error.empty() && page.end == expected && page.lines.size() == expected &&
                       page.glyphs.size() == expected);
                assert(plan_content(font, article, 0, original, false).end == expected);
            }
        }
        assert(source.open((fixtures / "image-flow.epub").string(), error));
        assert(source.load_chapter(0, content, error));
        auto first = plan_content(font, content, 0, spec, true);
        assert(first.error.empty() && first.images.size() == 1 && !first.glyphs.empty());
        assert(first.glyphs.front().index < first.images.front().begin);
        assert(first.glyphs.back().index > first.images.front().begin);
        assert(plan_content(font, content, 0, spec, false).end == first.end);
        auto second = plan_content(font, content, first.end, spec, true);
        assert(second.error.empty() && second.images.size() == 1 && !second.glyphs.empty());
        assert(second.glyphs.back().index > second.images.front().begin);
        assert(plan_content(font, content, first.end, spec, false).end == second.end);
    }
    ReadingRecord image_record, after_image;
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        image_record = *app.saved_record();
        assert(image_record.anchor.node.find("/p[1]/") != std::string::npos);
        assert(app.canvas().pixel(120, 200) == 0 && app.canvas().pixel(120, 500) == 5);
        const auto image_pixels = app.canvas().pixels();
        driver.key(Input::K2);
        assert(app.pending_frame()->purpose == FramePurpose::ManualRefresh && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == image_record && app.canvas().pixels() == image_pixels);
        const auto image_decodes = graphics::image_decode_count();
        driver.hold(120, 500);
        assert(app.view() == View::Loading && *app.saved_record() == image_record);
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.canvas().pixels() != image_pixels);
        assert(graphics::image_decode_count() > image_decodes && app.canvas().pixel(400, 102) == 1);
        const auto viewer_pixels = app.canvas().pixels();
        assert(app.show_power_menu()); driver.present();
        driver.tap(Control::PowerCancel); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == viewer_pixels);
        const auto viewer_decodes = graphics::image_decode_count();
        int gray_x = -1, gray_y = -1;
        for (int y = 104; y < 1192 && gray_x < 0; ++y)
            for (int x = 24; x < 660; ++x)
                if (app.canvas().pixel(x, y) == 5) { gray_x = x; gray_y = y; break; }
        assert(gray_x >= 0);
        for (const int gray : {4, 3, 2}) {
            driver.tap(560, 50);
            assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
            assert(app.canvas().pixel(gray_x, gray_y) == gray &&
                   graphics::image_decode_count() == viewer_decodes && *app.saved_record() == image_record);
            driver.present(); driver.refresh();
        }
        driver.tap(560, 50);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        assert(app.canvas().pixels() == viewer_pixels &&
               graphics::image_decode_count() == viewer_decodes && *app.saved_record() == image_record);
        driver.present();
        driver.refresh();
        driver.key(Input::K3);
        assert(!app.pending_frame() && *app.saved_record() == image_record);
        driver.tap(100, 50); driver.present();
        assert(app.canvas().pixels() == image_pixels && *app.saved_record() == image_record);
        driver.hold(120, 500); driver.present();
        driver.tap(Control::Dismiss); driver.present();
        assert(app.view() == View::Reading && app.canvas().pixels() == image_pixels);
        driver.typography();
        driver.tap(Control::FontSizeMore); driver.present();
        assert(*app.saved_record() == image_record);
        driver.close(); driver.present(); assert(*app.saved_record() == image_record);
        driver.key(Input::K3); driver.present(); after_image = *app.saved_record();
        assert(after_image.anchor.node == "/html[1]/body[1]/img[2]");
        assert(app.canvas().pixel(36, 76) == 1);
        driver.key(Input::K3); driver.present();
        assert(app.saved_record()->anchor.resource != after_image.anchor.resource);
        driver.key(Input::K1); driver.present(); assert(app.saved_record()->anchor == after_image.anchor);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        assert(app.saved_record()->anchor == after_image.anchor);
        driver.key(Input::K1); driver.present();
        assert(app.saved_record()->anchor == image_record.anchor && app.canvas().pixel(120, 200) == 0);
        image_record = *app.saved_record();
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
        assert(*app.saved_record() == image_record && app.canvas().pixel(120, 500) == 5);
    }
    write(card / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    write(card / "PicoPage/sync.toml", sync_config);
}

void card_sync_and_mapping(const Context& ctx) {
    const fs::path& card = ctx.card;
    const std::string& sync_config = kSyncConfig;
    const auto progress = card / "Books/book.epub.picopage/progress.json";
    const auto settings = card / "Books/book.epub.picopage/settings.toml";
    for (const auto failure : {ContentJob::StartFailure::InternalMemory, ContentJob::StartFailure::TaskCreate}) {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "mapping-start", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const auto progress_path = card / "Books/book.epub.picopage/progress.json";
        const auto progress_bytes = read(progress_path);
        assert(!progress_bytes.empty());
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view();
        auto request = driver.check_remote();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 3, failure);
        app.complete_network(request.id, 200, "{}", "");
        assert(app.view() == View::Sync && !app.content_busy()); driver.present();
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, ""); driver.present();
        app.poll_background();
        assert(app.view() == View::Loading && app.content_busy());
        driver.refresh(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(request.session && request.session->load());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 2, failure);
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        const auto recovered_pixels = app.canvas().pixels();
        assert(request.session && !request.session->load());
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.canvas().pixels() == recovered_pixels);
        driver.close(); driver.present(); driver.complete_content(); driver.sync_view();
        request = driver.check_remote();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 3, failure);
        app.complete_network(request.id, 200, remote, ""); driver.present(); app.poll_background();
        driver.tap(Control::SyncCancel); driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(request.session && request.session->load());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapDownload, 0, failure);

        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::MapUpload, 3, failure);
        driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request());
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        driver.complete_content();
        auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT");
        driver.confirm_upload(*upload);
        assert(*app.saved_record() == saved && read(progress_path) == progress_bytes);
    }
    {
        const auto path = card / "PicoPage/settings.toml";
        const bool existed = fs::exists(path);
        const auto original = read(path);
        const auto accounts = read(card / "PicoPage/sync.toml");
        for (bool asynchronous : {false, true}) {
            write(path, "schema_version=1\n[network]\nwifi_enabled=false # retain\n");
            use_unified_footer_layout(card);
            ReaderApp app(card.string(), "wifi-test", true, asynchronous); Driver driver{app};
            assert(app.initialize()); driver.present();
            assert(!app.wifi_enabled() && !app.prepare_portal() && !app.prepare_portal(true));
            driver.tap(Control::Import); driver.present(); assert(app.view() == View::Import);
            driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
            driver.refresh();
            driver.tap(Control::WifiToggle); driver.present(); assert(app.wifi_enabled());
            assert(read(path).find("wifi_enabled=true # retain") != std::string::npos);
            assert(read(card / "PicoPage/sync.toml") == accounts);
            const auto enabled_settings = read(path);
            const auto enabled_screen = app.canvas().pixels();
            assert(fs::create_directory(path.string() + ".tmp"));
            driver.tap(Control::WifiToggle); driver.present();
            assert(app.view() == View::WifiSettings && app.wifi_enabled());
            assert(read(path) == enabled_settings && app.canvas().pixels() != enabled_screen);
            assert(fs::remove(path.string() + ".tmp"));
            driver.tap(Control::WifiToggle); driver.present(); assert(!app.wifi_enabled());
            driver.tap(Control::WifiToggle); driver.present(); assert(app.wifi_enabled());
            driver.close(); driver.present(); assert(app.view() == View::Import);
            driver.tap(Control::WifiUpload); assert(app.take_portal_action() == PortalAction::Upload);
            assert(app.prepare_portal()); driver.present();
            driver.portal({PortalPhase::Waiting, "PicoPage-TEST", "abcd2345", "http://192.168.4.1", "", "", 0, ""}); driver.present();
            const auto admitted = read(path);
            write(path, "schema_version=1\n[network]\nwifi_enabled='invalid'\n");
            std::string import_error;
            auto in_flight = FileStore(card.string()).begin_import("Books/wifi-inflight.epub", 1, 0, import_error);
            assert(in_flight && app.wifi_enabled() && !app.prepare_portal());
            driver.tap(Control::WifiSettings); driver.present(); assert(app.view() == View::WifiSettings);
            assert(app.take_portal_action() == PortalAction::None && app.portal_visible());
            driver.tap(Control::Back); driver.present(); assert(app.view() == View::Portal);
            driver.tap(Control::WifiSettings); driver.present();
            driver.tap(Control::PortalStop); driver.present();
            assert(app.take_portal_action() == PortalAction::Stop && app.view() == View::Portal);
            driver.refresh();
            assert(read(path).find("'invalid'") != std::string::npos);
            assert(in_flight->cancel(import_error) == StoreStatus::Ok);
            in_flight.reset();
            write(path, admitted);
            PortalStatus old_closed{PortalPhase::Closed, "", "", "", "旧会话错误", "", 0, "", app.portal_generation()};
            app.show_portal(old_closed); driver.present();
            assert(app.view() == View::WifiSettings);
            driver.close(); driver.present(); assert(app.view() == View::Import);
            app.show_portal(old_closed);
            assert(app.view() == View::Import && !app.pending_frame());
            driver.close(); driver.present(); driver.tap(Control::Settings); driver.present();
            driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings);
            app.show_portal(old_closed);
            assert(app.view() == View::SyncSettings && !app.pending_frame());
            driver.close(); driver.present(); driver.close(); driver.present();
            driver.tap(Control::Import); driver.present();
            driver.tap(Control::WifiUpload);
            assert(app.take_portal_action() == PortalAction::Upload);
            app.show_portal(old_closed); assert(!app.pending_frame());
            assert(app.prepare_portal()); driver.present();
            assert(app.portal_generation() != old_closed.generation);
            app.show_portal(old_closed);
            old_closed.phase = PortalPhase::Waiting;
            app.show_portal(old_closed);
            assert(app.view() == View::Portal && !app.pending_frame());
            driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
            assert(app.view() == View::Import);
            driver.tap(Control::WifiSettings); driver.present();
            driver.tap(Control::WifiToggle); driver.present(); assert(!app.wifi_enabled());
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            opened(app, "Books/book.epub"); driver.present();
            driver.sync_view();
            driver.tap(Control::SyncCheck); driver.present();
            write(path, "schema_version=1\n[network]\nwifi_enabled=false\n");
            assert(!app.take_network_request()); driver.present();
            assert(app.view() == View::Sync && !app.wifi_enabled());
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            driver.tap(Control::Back); driver.present(); driver.complete_content(); driver.sync_view();
            const auto request = driver.check_remote();
            write(path, "schema_version=1\n[network]\nwifi_enabled=false\n");
            app.stop_wifi(); assert(request.cancelled->load()); driver.present();
            const auto saved = app.saved_record();
            assert(app.view() == View::NetworkClosing && !app.prepare_usb_transfer() && !app.prepare_portal());
            const auto config_while_closing = read(path);
            driver.tap(60, 50); driver.tap(520, 44); driver.tap(300, 180);
            assert(!app.pending_frame() && read(path) == config_while_closing);
            driver.refresh();
            app.complete_network(request.id + 1000, 200, "{}", "");
            assert(app.view() == View::NetworkClosing && !app.pending_frame());
            app.complete_network(request.id, 200, "{}", ""); driver.present();
            assert(app.view() == View::Sync && app.saved_record() == saved);
            write(path, "schema_version=1\n[network]\nwifi_enabled='invalid'\n");
            assert(!app.wifi_enabled() && !app.prepare_portal());
            use_unified_footer_layout(card);
            ReaderApp summary(card.string()); Driver summary_driver{summary};
            assert(summary.initialize()); summary_driver.present();
            summary_driver.tap(Control::Settings); summary_driver.present();
            const auto invalid_canvas = summary.canvas();
            write(path, "schema_version=1\n[network]\nwifi_enabled=true\n");
            summary_driver.close(); summary_driver.present();
            summary_driver.tap(Control::Settings); summary_driver.present();
            bool summary_changed = false;
            const auto wifi_row = summary.control_bounds_for_test(Control::WifiSettings);
            assert(wifi_row);
            for (int y = wifi_row->y; y < wifi_row->y + wifi_row->height; ++y)
                for (int x = 200; x < 648; ++x)
                    summary_changed |= invalid_canvas.pixel(x, y) != summary.canvas().pixel(x, y);
            assert(summary_changed);
        }
        if (existed) write(path, original); else fs::remove(path);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "mapping-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view(); auto request = driver.check_remote();
        app.complete_network(request.id, 200, remote, "");
        assert(app.view() == View::Loading && *app.saved_record() == saved);
        driver.present(); driver.refresh(); driver.tap(Control::SyncCancel); driver.present();
        driver.complete_content();
        assert(app.view() == View::Sync && !app.take_network_request() && *app.saved_record() == saved);
        request = driver.check_remote(); app.complete_network(request.id, 200, remote, "");
        driver.present(); driver.complete_content();
        assert(app.view() == View::Sync && *app.saved_record() == saved);
        driver.close(); driver.present(); driver.sync_view();
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        assert(app.view() == View::Loading && !app.take_network_request());
        driver.tap(Control::SyncCancel); driver.present(); driver.complete_content();
        assert(!app.take_network_request() && *app.saved_record() == saved);
        request = driver.check_remote(); app.complete_network(request.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        driver.complete_content();
        auto upload = app.take_network_request();
        assert(upload && upload->request.method == "PUT" && *app.saved_record() == saved);
        driver.confirm_upload(*upload);
        assert(*app.saved_record() == saved);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto before = *app.saved_record();
        const std::string remote = R"({"progress":"/body[1]/DocFragment[1]/body[1]/h1[1]/text()[1].0","percentage":0.1})";
        driver.sync_view(); const auto cancelled = driver.check_remote();
        driver.refresh(); assert(!cancelled.cancelled->load());
        assert(!app.prepare_usb_transfer());
        assert(cancelled.request.url.find("https://example.invalid/") == 0);
        driver.close(); driver.present();
        assert(app.view() == View::NetworkClosing && cancelled.cancelled->load());
        driver.refresh();
        driver.tap(60, 50); assert(!app.pending_frame());
        app.complete_network(cancelled.id, 200, remote, ""); driver.present();
        assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == before);

        driver.sync_view(); const auto stopped = driver.check_remote();
        driver.tap(Control::SyncCancel);
        assert(app.view() == View::NetworkClosing && stopped.cancelled->load() && app.pending_frame());
        driver.present(); assert(app.status().empty() && !app.take_network_request());
        app.complete_network(stopped.id, 200, remote, ""); driver.present();
        assert(app.view() == View::Sync);
        const auto candidate = driver.check_remote();
        app.complete_network(candidate.id, 200, remote, ""); driver.present();
        auto switched_account = sync_config;
        switched_account.replace(switched_account.find("test-user"), 9, "other-user");
        write(card / "PicoPage/sync.toml", switched_account);
        driver.tap(Control::SyncJump);
        assert(app.view() == View::Sync && app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        driver.present(); assert(*app.saved_record() == before && !app.take_network_request());
        driver.close(); driver.present();
        write(card / "PicoPage/sync.toml", sync_config);

        driver.sync_view(); const auto stale = driver.check_remote();
        assert(!app.open_book("Books/cover.epub"));
        driver.close(); driver.present();
        app.complete_network(stale.id, 200, remote, ""); driver.present();
        opened(app, "Books/cover.epub"); driver.present(); const auto cover = *app.saved_record();
        driver.sync_view(); const auto current = driver.check_remote();
        assert(current.id != stale.id);
        app.complete_network(stale.id, 200, remote, "");
        assert(!app.pending_frame() && !app.take_network_request() && *app.saved_record() == cover);
        app.complete_network(current.id, 200, "{}", ""); driver.present();
        assert(*app.saved_record() == cover && !app.take_network_request());
        const auto replay = driver.check_remote();
        assert(app.view() == View::Sync && replay.request.method == "GET");
        app.complete_network(replay.id, 200, "{}", ""); driver.present();
        driver.tap(342, 1164); assert(app.view() == View::Sync && !app.pending_frame());
        driver.tap(Control::SyncUpload); assert(app.view() == View::Confirmation); driver.present();
        driver.refresh(); assert(!app.take_network_request());
        driver.close(); driver.present();
        assert(app.view() == View::Reading && !app.take_network_request() && *app.saved_record() == cover);
        opened(app, "Books/book.epub"); driver.present();
        const auto sync_saved = *app.saved_record();
        driver.sync_view(); const auto no_record = driver.check_remote();
        app.complete_network(no_record.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        auto upload = app.take_network_request(); assert(upload && upload->request.method == "PUT");
        const bool settings_existed = fs::exists(settings);
        const auto original_settings = read(settings);
        write(settings, "schema_version=1\n[network]\nwifi_enabled=false\n");
        app.stop_wifi(); driver.present();
        assert(upload->cancelled->load());
        driver.tap(60, 50); assert(!app.pending_frame() && app.view() == View::NetworkClosing);
        if (settings_existed) write(settings, original_settings); else fs::remove(settings);
        app.complete_network(upload->id, 200, "{}", ""); driver.present();
        assert(app.view() == View::Sync && !app.take_network_request() && *app.saved_record() == sync_saved);
        driver.close(); driver.present();
        driver.sync_view(); const auto recheck = driver.check_remote();
        app.complete_network(recheck.id, 401, "{}", ""); driver.present(); driver.refresh();
        assert(!app.take_network_request() && *app.saved_record() == sync_saved);
        driver.tap(Control::SyncAccount); driver.present(); assert(app.view() == View::SyncSettings);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Sync);
        const auto retry = driver.check_remote();
        app.complete_network(retry.id, 200, "{}", ""); driver.present();
        driver.tap(Control::SyncUpload); driver.present(); driver.tap(Control::SyncConfirm); driver.present();
        upload = app.take_network_request(); assert(upload && upload->request.method == "PUT");
        driver.confirm_upload(*upload); driver.refresh();
        assert(*app.saved_record() == sync_saved);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const std::string external = "schema_version=1\n[reader]\nfont_size_px=48\nline_height=1.6\nmargin_x_px=44\n[display]\nrefresh_preset='clear'\n";
        write(settings, external);
        driver.typography(); driver.tap(Control::FontSizeMore); driver.present();
        driver.close(); driver.present();
        assert(read(settings) == external && *app.saved_record() == saved);
        driver.typography(); driver.tap(Control::FontSizeMore); driver.present(); driver.tap(Control::Apply); driver.present();
        auto actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        assert(actual.font_size_px == 50 && actual.line_height == 1.6 && actual.margin_x_px == 44 && actual.refresh_preset == "clear");
        assert(*app.saved_record() == saved);

        const auto body_before_refresh = app.canvas().pixels();
        write(settings, "schema_version=1\n[reader]\nfont_size_px=54\nline_height=1.55\nmargin_x_px=32\n[display]\nrefresh_preset='balanced'\n");
        driver.tap(342, 500); driver.present(); driver.tap(Control::Refresh); driver.present();
        assert(app.view() == View::Refresh);
        const auto refresh_file = read(settings);
        driver.tap(Control::RefreshFast); driver.present();
        assert(app.view() == View::RefreshConfirm && read(settings) == refresh_file);
        driver.refresh();
        driver.tap(Control::Back); driver.present();
        assert(app.view() == View::Refresh && read(settings) == refresh_file);
        driver.tap(Control::RefreshFast); driver.present();
        driver.tap(Control::RefreshAccept); driver.present();
        actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        if (actual.refresh_preset != "fast") std::cerr << "Refresh edit failed: " << app.status() << '\n';
        assert(actual.font_size_px == 54 && actual.line_height == 1.55 && actual.margin_x_px == 32 && actual.refresh_preset == "fast");
        driver.close(); driver.present();
        assert(*app.saved_record() == saved && app.canvas().pixels() == body_before_refresh);

        driver.typography(); driver.tap(Control::Defaults); driver.present();
        driver.tap(Control::FontSizeMore); driver.present(); driver.tap(Control::Apply); driver.present();
        actual = FileStore(card.string()).load_settings("Books/book.epub").settings;
        const auto global = FileStore(card.string()).load_settings().settings;
        assert(actual.font_size_px == global.font_size_px + 2 && actual.line_height == global.line_height && actual.margin_x_px == global.margin_x_px);
        assert(*app.saved_record() == saved);

        const auto applied_pixels = app.canvas().pixels();
        const auto book_overrides = read(settings);
        driver.typography(); driver.tap(Control::FontSizeMore); driver.present(); driver.tap(Control::Scope);
        assert(app.view() == View::Tools && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.status() == "阅读默认已保存，本书排版未变");
        driver.present();
        assert(FileStore(card.string()).load_settings().settings.font_size_px == actual.font_size_px + 2);
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == actual.font_size_px);
        assert(read(settings) == book_overrides && *app.saved_record() == saved);
        driver.close(); driver.present();
        assert(std::equal(applied_pixels.begin(), applied_pixels.begin() + 342 * 1128,
                          app.canvas().pixels().begin()) && *app.saved_record() == saved);

        const std::string invalid = "schema_version=1\n[reader]\nfont_size_px='invalid'\n";
        write(settings, invalid);
        driver.tap(342, 500); driver.present(); driver.tap(Control::Typography);
        assert(app.view() == View::Error); driver.present();
        assert(read(settings) == invalid && *app.saved_record() == saved);
        driver.close(); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Refresh);
        assert(app.view() == View::Error); driver.present();
        assert(read(settings) == invalid && *app.saved_record() == saved);
    }
    {
        write(settings, "schema_version=1\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        const auto before = app.canvas().pixels();
        const auto inherited = FileStore(card.string()).load_settings().settings.font_size_px;
        const auto overrides = read(settings);
        driver.typography(); driver.tap(Control::FontSizeLess); driver.present(); driver.tap(Control::Scope);
        assert(app.view() == View::Reading && app.pending_frame()->purpose == FramePurpose::Body);
        assert(app.status() == "阅读默认已保存，当前书已应用");
        assert(*app.saved_record() == saved);
        driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.font_size_px == inherited - 2);
        assert(read(settings) == overrides && *app.saved_record() == saved);
        assert(!std::equal(before.begin(), before.begin() + 342 * 1128, app.canvas().pixels().begin()));
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        fs::create_directory(progress.string() + ".tmp");
        driver.key(Input::K3); driver.present();
        if (app.pending_frame()) driver.present();
        assert(!app.prepare_usb_transfer() && *app.saved_record() == saved);
        assert(!app.prepare_sleep() && *app.saved_record() == saved);
        assert(app.view() == View::Error && app.pending_frame());
        driver.present();
        fs::remove(progress.string() + ".tmp");
        app.save_progress();
        assert(app.saved_record()->local_revision > saved.local_revision);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize());
        assert(!app.prepare_usb_transfer());
        driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        assert(app.prepare_usb_transfer());
        assert(!app.prepare_usb_transfer());
        const auto detached = card.string() + "-detached";
        fs::rename(card, detached);
        app.show_usb_transfer(true, "");
        assert(app.pending_frame()->refresh == RefreshIntent::Content && !app.pending_frame()->region);
        app.complete_frame(false);
        assert(app.view() == View::UsbTransfer && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(!app.open_book("Books/book.epub"));
        assert(!app.prepare_sleep());
        app.complete_network(123, 200, "{}", "");
        driver.refresh();
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        driver.tap(Control::UsbExit); driver.present();
        driver.refresh();
        driver.close(); driver.present();
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        driver.tap(Control::UsbExit); driver.present();
        driver.drag(358, 1120, {320, 1120, 358, 1120});
        assert(app.take_usb_transfer_action() == UsbTransferAction::None && !app.pending_frame());
        driver.tap(Control::UsbExitConfirm);
        assert(app.view() == View::PowerOff && app.pending_frame() && app.status().find("6 秒") != std::string::npos);
        shot("usb-restarting", app); app.complete_frame(true);
        assert(app.take_usb_transfer_action() == UsbTransferAction::Exit);
        app.show_usb_transfer(false, "设备仍忙，请稍后退出。"); driver.present();
        assert(app.view() == View::UsbTransfer && app.control_bounds_for_test(Control::UsbExitConfirm));
        driver.tap(Control::UsbExitConfirm); app.complete_frame(false);
        assert(app.view() == View::PowerOff && !app.pending_frame());
        assert(app.take_usb_transfer_action() == UsbTransferAction::Exit);
        assert(app.take_usb_transfer_action() == UsbTransferAction::None);
        assert(*app.saved_record() == saved);
        fs::rename(detached, card);
    }
}

void card_refresh_and_parts(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    const auto progress = card / "Books/book.epub.picopage/progress.json";
    const auto settings = card / "Books/book.epub.picopage/settings.toml";
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/nested.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Contents); driver.present();
        const auto collapsed = app.canvas().pixels();
        driver.tap(Control::TocToggleBase); driver.present();
        assert(app.view() == View::Contents && app.canvas().pixels() != collapsed && *app.saved_record() == saved);
        driver.refresh();
        driver.tap(Control::TocToggleBase); driver.present();
        assert(app.canvas().pixels() == collapsed && *app.saved_record() == saved);
        driver.tap(Control::TocToggleBase); driver.present();
        driver.tap(Control::TocBase + 1); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor != saved.anchor);
    }
    for (const std::string mode : {"balanced", "fast", "clear"}) {
        write(card / "PicoPage/settings.toml", "schema_version=1\n");
        write(settings, "schema_version=1\n[display]\nrefresh_preset=\"" + mode +
            "\"\nbalanced_full_refresh_pages=0\nfast_full_refresh_pages=0\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        unsigned body_frames = 0;
        driver.frame_observer = [&](const Frame& frame) {
            if (frame.purpose != FramePurpose::Body) return;
            ++body_frames;
            assert(frame.refresh == (mode == "clear" ? RefreshIntent::FullClean : RefreshIntent::Content));
        };
        for (unsigned turn = 0; turn < 64; ++turn) {
            driver.key(turn % 2 ? Input::K1 : Input::K3); driver.present();
        }
        assert(body_frames == 64);
        driver.frame_observer = {};
        driver.key(Input::K2);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        if (mode != "clear") {
            driver.tap(340, 500); driver.present(); driver.tap(Control::Refresh); driver.present();
            driver.tap(Control::RefreshInterval); driver.present();
            assert(app.view() == View::RefreshInterval);
            const auto disabled_pixels = app.canvas().pixels();
            assert(!app.control_bounds_for_test(Control::IntervalLess) && !app.control_bounds_for_test(Control::IntervalLessTen));
            for (int step = 0; step < 10; ++step) { driver.tap(Control::IntervalMoreTen); driver.present(); }
            const auto maximum_pixels = app.canvas().pixels();
            assert(!app.control_bounds_for_test(Control::IntervalMore) && !app.control_bounds_for_test(Control::IntervalMoreTen));
            driver.tap(Control::IntervalLess); driver.present();
            assert(app.canvas().pixels() != maximum_pixels && app.canvas().pixels() != disabled_pixels);
            driver.tap(Control::IntervalMoreTen); driver.present();
            assert(app.canvas().pixels() == maximum_pixels);
            driver.tap(Control::Back); driver.present();
            driver.tap(Control::RefreshInterval); driver.present();
            assert(app.canvas().pixels() == maximum_pixels);
            const auto saved = FileStore(card.string()).load_settings("Books/book.epub").settings;
            assert(saved.balanced_full_refresh_pages == (mode == "balanced" ? 100 : 0));
            assert(saved.fast_full_refresh_pages == (mode == "fast" ? 100 : 0));
        }
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n# preserved\n");
        write(settings, "schema_version=1\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.tap(340, 500); driver.present(); driver.tap(Control::Refresh); driver.present();
        driver.tap(Control::RefreshInterval); driver.present();
        assert(app.view() == View::RefreshInterval); driver.refresh();
        driver.tap(Control::IntervalMoreTen); driver.present();
        const auto interval_pixels = app.canvas().pixels();
        driver.tap(Control::IntervalMoreTen); driver.present();
        assert(app.canvas().pixels() != interval_pixels);
        driver.refresh();
        driver.tap(Control::IntervalLessTen); driver.present();
        assert(app.canvas().pixels() == interval_pixels);
        driver.tap(Control::IntervalMore); driver.present();
        assert(FileStore(card.string()).load_settings("Books/book.epub").settings.balanced_full_refresh_pages == 66);
        assert(*app.saved_record() == saved);
        driver.close(); driver.present();
        driver.close(); driver.present();
        driver.tap(340, 500); driver.present(); driver.tap(Control::Library); driver.present();
        driver.hold(Control::EntryBase); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.refresh(); driver.close(); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
        driver.tap(Control::LibraryGrid); driver.present();
        driver.hold(Control::EntryBase); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.refresh(); driver.close(); driver.present();
        driver.tap(Control::Settings); driver.present();
        driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings); driver.refresh();
        const auto global_before = read(card / "PicoPage/settings.toml");
        driver.tap(Control::SleepReading); driver.present(); driver.tap(Control::SleepMore); driver.present();
        driver.refresh(); driver.tap(Control::Back); driver.present();
        assert(app.auto_sleep_minutes() == 15 && FileStore(card.string()).load_settings().settings.sleep_screen == "reading");
        assert(sleep_frame(app));
        assert(app.view() == View::Sleeping && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present(); assert(*app.saved_record() == saved);
        driver.key(Input::K3); assert(!app.pending_frame());
        app.wake(); driver.present(); assert(app.view() == View::Settings && *app.saved_record() == saved);
        driver.tap(Control::StorageSettings); driver.present(); driver.complete_content();
        assert(app.view() == View::StorageSettings); driver.refresh();
        write(card / "PicoPage/cache/layout", "cache");
        const auto book_before = read(card / "Books/book.epub");
        const auto progress_before = read(progress);
        driver.tap(Control::ClearCache);
        assert(app.view() == View::Loading && app.pending_frame());
        app.poll_background();
        assert(fs::exists(card / "PicoPage/cache/layout"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::StorageSettings);
        assert(!fs::exists(card / "PicoPage/cache/layout") && read(progress) == progress_before);
        assert(read(card / "Books/book.epub") == book_before && *app.saved_record() == saved);
        driver.close(); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        write(card / "PicoPage/settings.toml", global_before + "# external edit\n");
        driver.tap(Control::SleepFramedCover); driver.present();
        assert(app.view() == View::Error && app.auto_sleep_minutes() == 15);
        assert(read(card / "PicoPage/settings.toml") == global_before + "# external edit\n");
    }
    {
        write(card / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='reading'\n");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = *app.saved_record();
        driver.key(Input::K3); assert(app.pending_frame());
        app.complete_frame(false); driver.present();
        assert(app.view() == View::Error && *app.saved_record() == saved);
        assert(sleep_frame(app)); driver.present();
        app.wake(); assert(app.pending_frame()->anchor == saved.anchor); driver.present();
        assert(*app.saved_record() == saved);
    }
    {
        const std::string managed = "Manage/sample.picopage.epub";
        fs::create_directories(card / "Manage");
        fs::copy_file(fixtures / "valid.epub", card / managed);
        write(card / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['Manage']\n");
        use_unified_footer_layout(card);
        fs::create_directories(card / "Manage/hidden.epub.PICOPAGE");
        fs::create_directories(card / "Manage/archive.picopage.2026");
        write(card / "Manage/notes.picopage.txt", "Text");
        auto listing = app_detail::scan_library_directory(FileStore(card.string()), card.string(), ReaderSettings{}, "Manage", "");
        assert(listing.folder_count == 1 && listing.entries.size() == 3);
        assert(listing.entries.front().name == "archive.picopage.2026");
        fs::remove(card / "Manage/archive.picopage.2026");
        fs::remove(card / "Manage/notes.picopage.txt");
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, managed); driver.present();
        driver.key(Input::K3); driver.present();
        const auto saved = *app.saved_record();
        const auto sidecar = card / (managed + ".picopage/progress.json");
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        driver.hold(Control::Tools); driver.present();
        assert(app.view() == View::BookDetails);
        driver.tap(Control::DetailReset); driver.present(); driver.complete_content();
        assert(app.view() == View::BookManagement); driver.refresh();
        driver.drag(358, 1120, {320, 1120, 358, 1120});
        assert(!app.pending_frame() && *app.saved_record() == saved);
        driver.tap(Control::Back); driver.present();
        assert(app.view() == View::BookDetails && *app.saved_record() == saved);
        driver.tap(Control::DetailReset); driver.present(); driver.complete_content();
        driver.tap(Control::ManageConfirm); driver.present(); driver.complete_content();
        assert(app.view() == View::BookDetails && !app.saved_record());
        FileStore store(card.string());
        assert(store.load_progress(managed, saved.book_id, saved.content_revision).status == StoreStatus::Cleared);
        const auto cleared = read(sidecar);
        fs::remove(sidecar);
        driver.tap(Control::DetailOpen); driver.present();
        assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor != saved.anchor);
        assert(read(sidecar.string() + ".bak") == cleared);
        const auto reset_record = read(sidecar);
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); driver.hold(Control::Tools); driver.present();
        driver.tap(Control::DetailDelete); driver.present(); driver.complete_content(); driver.refresh();
        driver.drag(358, 1120, {320, 1120, 358, 1120});
        assert(!app.pending_frame() && fs::exists(card / managed));
        driver.tap(Control::ManageConfirm); driver.present(); driver.complete_content();
        assert(app.view() == View::Library && !app.saved_record());
        assert(!fs::exists(card / managed) && read(sidecar) == reset_record);
    }
    {
        fs::create_directories(card / "Count");
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/long.epub");
        std::uint32_t total = 0;
        std::vector<std::uint8_t> prepared_pixels;
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && !app.book_pages());
            const auto record = *app.saved_record();
            const auto pixels = app.canvas().pixels();
            app.background_step([] { return true; });
            assert(app.background_due() && !app.book_pages() && !app.pending_frame());
            assert(*app.saved_record() == record && app.canvas().pixels() == pixels);
            app.background_step();
            unsigned checks = 0;
            app.background_step([&] { return ++checks >= 3; });
            assert(checks >= 3 && app.background_due() && !app.pending_frame());
            assert(*app.saved_record() == record && app.canvas().pixels() == pixels);
            unsigned slices = 0;
            while (app.background_due()) { app.background_step(); ++slices; assert(!app.pending_frame()); }
            assert(slices > 1 && *app.saved_record() == record && app.canvas().pixels() == pixels);
            assert(app.book_pages() && app.book_pages()->page == 1 && app.book_pages()->total > 40);
            total = app.book_pages()->total;
            driver.key(Input::K3); driver.present();
            assert(app.book_pages()->page == 2 && app.book_pages()->total == total);
            assert(app.canvas().pixels() != pixels);
            prepared_pixels = app.canvas().pixels();
            driver.key(Input::K1); driver.present();
            assert(app.book_pages()->page == 1);
        }
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && app.book_pages() && app.book_pages()->total == total);
            assert(std::string(app.background_state()) == "prefetch");
            driver.key(Input::K3); driver.present();
            assert(app.canvas().pixels() == prepared_pixels);
            driver.key(Input::K1); driver.present();
            driver.tap(342, 500); driver.present(); driver.tap(Control::Typography); driver.present();
            assert(app.view() == View::Typography);
            driver.tap(Control::FontSizeMore); driver.present(); driver.tap(Control::Apply); driver.present();
            assert(app.view() == View::Reading && app.background_due() && !app.book_pages());
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->total > total);
            total = app.book_pages()->total;
        }
        {
            const auto entry = *fs::directory_iterator(card / "PicoPage/cache/pages");
            const auto bytes = read(entry.path());
            write(entry.path(), bytes.substr(0, bytes.size() - 2));
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/long.epub"); driver.present();
            assert(app.background_due() && !app.book_pages());
            for (unsigned slice = 1; app.background_due(); ++slice) {
                app.background_step();
                if (slice % 3 == 0) driver.refresh();
            }
            assert(app.book_pages() && app.book_pages()->total == total);
        }
        {
            fs::copy_file(fixtures / "oversized-chapter.epub", card / "Count/oversized.epub");
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Count/oversized.epub"); driver.present();
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->page == 1 && app.book_pages()->total >= 1);
            driver.key(Input::K3);
            assert(app.view() == View::Error || app.book_pages()->page <= app.book_pages()->total);
        }
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Import); driver.present(); assert(app.view() == View::Import);
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Library);
        driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::SyncSettings); driver.present(); assert(app.view() == View::SyncSettings); driver.refresh();
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::StorageSettings); driver.present(); driver.complete_content(); assert(app.view() == View::StorageSettings); driver.refresh();
        driver.tap(Control::Back); driver.present(); assert(app.view() == View::Settings);
        driver.tap(Control::InputSettings); driver.present(); assert(app.view() == View::InputSettings);
        assert(FileStore(card.string()).load_settings().settings.library_view == "list");
        driver.tap(Control::LibraryViewGrid);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Overlay);
        assert(app.pending_frame()->refresh == RefreshIntent::Content && app.pending_frame()->changed_pixels_only);
        driver.present();
        assert(app.view() == View::InputSettings && app.status().empty());
        assert(FileStore(card.string()).load_settings().settings.library_view == "grid");
        assert(read(card / "PicoPage/settings.toml").find("roots=['Manage']") != std::string::npos);
        const auto valid = read(card / "PicoPage/settings.toml");
        write(card / "PicoPage/settings.toml", "schema_version=9\n");
        driver.tap(Control::LibraryViewList); driver.present();
        assert(app.view() == View::Error && read(card / "PicoPage/settings.toml") == "schema_version=9\n");
        write(card / "PicoPage/settings.toml", valid);
    }
    {
        fs::create_directories(card / "Memory");
        fs::copy_file(fixtures / "valid.epub", card / "Memory/book.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Memory/book.epub"); driver.present();
        const auto start = *app.saved_record();
        const auto pixels = app.canvas().pixels();
        static unsigned checks;
        set_chapter_memory_probe([](std::size_t) { return false; });
        for (unsigned turn = 0; turn < 20 && app.view() == View::Reading; ++turn) { driver.key(Input::K3); driver.present(); }
        assert(app.view() == View::Error && app.status().find("内存不足") != std::string::npos);
        const auto kept = *app.saved_record();
        assert(kept.anchor.resource == start.anchor.resource);
        set_chapter_memory_probe(nullptr);
        driver.close(); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == kept);
        checks = 0;
        set_chapter_memory_probe([](std::size_t) { return ++checks != 1; });
        driver.key(Input::K3); driver.present();
        set_chapter_memory_probe(nullptr);
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != start.anchor.resource);
        assert(app.canvas().pixels() != pixels);
        driver.key(Input::K1); driver.present();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource == start.anchor.resource);
    }
    {
        fs::create_directories(card / "Parts");
        fs::copy_file(fixtures / "multi-part.epub", card / "Parts/long.epub");
        std::uint32_t late_page = 0;
        Anchor late;
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Parts/long.epub"); driver.present();
            while (app.background_due()) app.background_step();
            assert(app.book_pages() && app.book_pages()->page == 1);
            const auto total = app.book_pages()->total;
            std::vector<Anchor> forward{app.saved_record()->anchor};
            for (std::uint32_t page = 2; page <= total; ++page) {
                driver.key(Input::K3); driver.present();
                assert(app.view() == View::Reading && app.book_pages()->page == page);
                forward.push_back(app.saved_record()->anchor);
            }
            assert(total > 200 && forward.back().resource != forward.front().resource);
            for (auto page = forward.size() - 1; page-- > 0;) {
                driver.key(Input::K1); driver.present();
                assert(app.view() == View::Reading && app.saved_record()->anchor == forward[page]);
                assert(app.book_pages()->page == page + 1);
            }
            driver.tap(342, 500); driver.present(); driver.tap(Control::Contents); driver.present();
            assert(app.view() == View::Contents);
            driver.tap(Control::TocBase + 1); driver.present();
            assert(app.view() == View::Reading);
            late = app.saved_record()->anchor;
            late_page = app.book_pages()->page;
            assert(late.node.find("/p[4501]/") != std::string::npos && late_page > total / 2);
            const auto jumped_pixels = app.canvas().pixels();
            driver.key(Input::K3); driver.present();
            driver.key(Input::K1); driver.present();
            assert(app.saved_record()->anchor == late && app.canvas().pixels() == jumped_pixels);
            driver.refresh();
            assert(app.saved_record()->anchor == late);
        }
        {
            use_unified_footer_layout(card);
            ReaderApp app(card.string()); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Parts/long.epub"); driver.present();
            assert(app.saved_record()->anchor == late && app.book_pages() && app.book_pages()->page == late_page);
            driver.key(Input::K1); driver.present();
            assert(app.view() == View::Reading && app.book_pages()->page + 1 >= late_page);
            const auto restored = app.saved_record()->anchor;
            use_unified_footer_layout(card);
            ReaderApp async(card.string(), "async-restore", true, true); Driver async_driver{async};
            assert(async.initialize()); async_driver.present(); opened(async, "Parts/long.epub"); async_driver.present();
            assert(async.saved_record()->anchor == restored);
            assert(std::equal(app.canvas().pixels().begin(), app.canvas().pixels().begin() + 342 * 1128,
                              async.canvas().pixels().begin()));
        }
    }
}

void card_cache_and_images(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    {
        FileStore store(card.string());
        EpubDocument doc;
        std::string error;
        assert(doc.open((fixtures / "multi-part.epub").string(), error));
        Chapter original, cached;
        assert(load_content(store, doc, 0, original, error, ChapterLoad::Reading, 2));
        const auto cache = card / "PicoPage/cache/content/content-reading-v6" / doc.metadata().book_id / "0/2";
        assert(fs::exists(cache));
        const auto data = read(cache);
        const auto old_cache = card / "PicoPage/cache/content/content-reading-v5" / doc.metadata().book_id / "0/2";
        auto old_data = data.substr(0, data.size() - 32);
        old_data.replace(old_data.find("content-reading-v6"), std::strlen("content-reading-v6"), "content-reading-v5");
        old_data += md5_hex(old_data);
        write(old_cache, old_data); fs::remove(cache);
        assert(!load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached));
        assert(cached.text.empty() && read(old_cache) == old_data);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && read(cache) == data);
        const std::string old_pages_header = "PPPAGES3\nepub-native-v1:pagination-v8\n";
        const std::string pages_header = "PPPAGES3\nepub-native-v1:pagination-v9\n";
        PageIndices page_indices(doc.spine().size());
        std::vector<bool> pages_counted(doc.spine().size(), true);
        for (auto& pages : page_indices) pages = {{0}};
        assert(write_page_cache(store, "pages/version-check", old_pages_header, page_indices, pages_counted));
        assert(!read_page_cache(store, "pages/version-check", pages_header, doc.spine()));
        assert(write_page_cache(store, "pages/version-check", pages_header, page_indices, pages_counted));
        assert(read_page_cache(store, "pages/version-check", pages_header, doc.spine()));
        for (std::uint32_t part = 0; part < 2; ++part) {
            assert(fs::exists(cache.parent_path() / std::to_string(part)));
            Chapter parsed, prior;
            assert(doc.load_chapter(0, parsed, error, ChapterLoad::Reading, part));
            assert(load_content(store, doc, 0, prior, error, ChapterLoad::Reading, part));
            assert(parsed.text == prior.text && parsed.part == prior.part && parsed.last_part == prior.last_part);
            for (std::uint32_t offset = 0; offset < parsed.text.size(); ++offset) {
                Anchor a, b;
                assert(parsed.anchor_at(offset, a) == prior.anchor_at(offset, b));
                assert(a == b);
            }
        }
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && cached.runs.size() == original.runs.size());
        for (std::uint32_t n = 0; n < cached.text.size(); ++n) {
            Anchor a, b;
            assert(cached.anchor_at(n, a) == original.anchor_at(n, b) && a == b);
        }
        static std::size_t cache_budget;
        cache_budget = std::max<std::size_t>(data.size() + 128, 512U * 1024);
        assert(cache_budget < 2U * 1024 * 1024);
        set_chapter_memory_probe([](std::size_t bytes) { return bytes <= cache_budget; });
        unsigned stops = 0;
        assert(load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached));
        set_chapter_memory_probe(nullptr);
        assert(cached.text == original.text);
        static unsigned allocations;
        allocations = 0;
        set_chapter_memory_probe([](std::size_t) { return ++allocations != 1; });
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        set_chapter_memory_probe(nullptr);
        assert(cached.text == original.text);
        fs::remove_all(cache.parent_path());
        ContentCacheEntry deferred;
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(cached.text == original.text && !deferred.bytes.empty() && !deferred.from_disk && !fs::exists(cache));
        assert(save_content_cache(store, deferred, [] { return true; }) == StoreStatus::Cancelled && !fs::exists(cache));
        write(card / "CacheBlocked", "not a directory");
        assert(save_content_cache(FileStore((card / "CacheBlocked").string()), deferred) == StoreStatus::IoError);
        assert(cached.text == original.text && save_content_cache(store, deferred) == StoreStatus::Ok);
        assert(read(cache) == data);
        stops = 0;
        assert(find_content(store, doc, 0, cached, error, ChapterLoad::Reading,
            [](const Chapter& c) { return c.part == 2; }, [&] { ++stops; return false; }, &deferred));
        assert(deferred.from_disk && deferred.bytes == data && cached.text == original.text);
        fs::remove_all(cache.parent_path());
        assert(find_content(store, doc, 0, cached, error, ChapterLoad::Reading,
            [](const Chapter& c) { return c.part == 2; }, {}, &deferred));
        assert(!deferred.bytes.empty() && !fs::exists(cache));
        assert(fs::exists(cache.parent_path() / "0") && fs::exists(cache.parent_path() / "1"));
        assert(save_content_cache(store, deferred) == StoreStatus::Ok);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(deferred.from_disk && deferred.bytes == data && cached.text == original.text);
        write(cache, data.substr(0, data.size() / 2));
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2));
        assert(cached.text == original.text && read(cache) == data);
        assert(!load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, [] { return true; }));
        assert(error == kChapterCancelled && cached.text.empty());
        ContentJob::Request hot;
        hot.kind = ContentJob::Kind::Chapter; hot.target = ContentJob::Target::End;
        hot.path = (fixtures / "multi-part.epub").string(); hot.root = card.string(); hot.identity = doc.metadata();
        hot.chapter = 0; hot.part = 2; hot.chapter_resource = doc.spine()[0].resource;
        ContentJob last(hot); assert(last.start()); last.wait();
        assert(last.result.error.empty() && !last.result.history.empty());
        hot.known_start = last.result.offset; hot.known_end = last.result.chapter.text.size();
        hot.font = (card / "missing-font.ttf").string();
        const auto opens = epub_open_count();
        ContentJob known(hot); assert(known.start()); known.wait();
        assert(known.result.error.empty() && known.result.offset == last.result.offset && known.result.history.empty());
        assert(known.result.content_cache.from_disk && known.result.content_cache.bytes == data);
        assert(epub_open_count() == opens && known.result.chapter.text == original.text);
        hot.content_cache = std::make_shared<ContentCacheEntry>(std::move(known.result.content_cache));
        fs::remove(cache);
        ContentJob disk_retained(hot); assert(disk_retained.start()); disk_retained.wait();
        assert(disk_retained.result.error.empty() && disk_retained.result.retained_cache_hit);
        assert(disk_retained.result.chapter.text == original.text && epub_open_count() == opens);
        hot.content_cache.reset();
        assert(save_content_cache(store, *disk_retained.request.content_cache) == StoreStatus::Ok);
        hot.known_end = *hot.known_end + 1;
        ContentJob stale(hot); assert(stale.start()); stale.wait();
        assert(!stale.result.error.empty());
        hot.target = ContentJob::Target::Start;
        hot.chapter_resource = "wrong-resource";
        ContentJob mismatch(hot); assert(mismatch.start()); mismatch.wait();
        assert(mismatch.result.error.empty() && mismatch.result.chapter.text == original.text && epub_open_count() == opens + 1);
        hot.chapter_resource = doc.spine()[0].resource;
        fs::remove(cache);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        hot.content_cache = std::make_shared<ContentCacheEntry>(std::move(deferred));
        const auto retained_opens = epub_open_count();
        ContentJob retained(hot); assert(retained.start()); retained.wait();
        assert(retained.result.error.empty() && retained.result.retained_cache_hit && retained.result.chapter.text == original.text);
        assert(epub_open_count() == retained_opens && !fs::exists(cache));
        auto damaged = std::make_shared<ContentCacheEntry>(*hot.content_cache);
        damaged->bytes.back() ^= 1; hot.content_cache = damaged;
        ContentJob repaired(hot); assert(repaired.start()); repaired.wait();
        assert(repaired.result.error.empty() && !repaired.result.retained_cache_hit && repaired.result.chapter.text == original.text);
        assert(epub_open_count() == retained_opens + 1);
        assert(save_content_cache(store, repaired.result.content_cache) == StoreStatus::Ok);
        stops = 0;
        assert(!load_content_cache(store, doc.metadata().book_id, doc.spine()[0].resource, 0, 2, cached,
                                   [&] { return ++stops == 10; }, nullptr, &deferred));
        assert(cached.text.empty() && deferred.bytes.empty() && !deferred.from_disk);
        const auto prefix = cache.parent_path() / "0";
        const auto timestamp = fs::file_time_type::clock::now() - std::chrono::hours(1);
        fs::last_write_time(prefix, timestamp); fs::remove(cache);
        assert(load_content(store, doc, 0, cached, error, ChapterLoad::Reading, 2, {}, &deferred));
        assert(fs::last_write_time(prefix) == timestamp && !deferred.bytes.empty());
        assert(save_content_cache(store, deferred) == StoreStatus::Ok);
        for (const auto kind : {ContentJob::Kind::Chapter, ContentJob::Kind::Pagination})
        for (bool cancel : {false, true}) {
            ContentJob::Request request;
            request.kind = kind; request.root = card.string();
            request.path = (fixtures / "multi-part.epub").string(); request.identity = doc.metadata();
            request.chapter = 0; request.part = 2; request.target = ContentJob::Target::Start;
            ContentJob::delay_starts_for_test(kind, std::chrono::milliseconds(100));
            ContentJob job(std::move(request));
            assert(!job.pause() && job.start());
            ContentJob::delay_starts_for_test(kind, std::chrono::milliseconds{});
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!job.pause()) {
                assert(!job.done() && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(!job.done());
            job.resume();
            while (!job.pause()) {
                assert(!job.done() && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (cancel) job.cancel(); else job.resume();
            while (!job.done()) {
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (kind == ContentJob::Kind::Chapter)
                assert(cancel ? job.result.chapter.text.empty() : job.result.chapter.text == original.text);
            else
                assert(cancel ? job.result.starts.empty() : !job.result.starts.empty());
        }
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "exclusive-storage-test", true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        const auto scans = identity_hash_count();
        const auto saved = *app.saved_record();
        opened(app, "Books/cover.epub"); driver.present();
        assert(identity_hash_count() == scans && *app.saved_record() == saved);
        app.invalidate_identity_cache();
        opened(app, "Books/cover.epub"); driver.present();
        assert(identity_hash_count() == scans + 1 && *app.saved_record() == saved);
    }
    {
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/worker.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "worker-test", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Count/worker.epub"); driver.present();
        const auto record = *app.saved_record();
        const auto pixels = app.canvas().pixels();
        const auto battery = footer_pixels(app, 540, 684);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step();
            app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(*app.saved_record() == record);
            assert(std::equal(pixels.begin(), pixels.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
            assert(footer_pixels(app, 540, 684) == battery);
            if (!app.book_pages()) assert(app.canvas().pixels() == pixels);
            assert(app.cache_usage().page_index <= 1024U * 1024);
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total > 40);
        const auto total = app.book_pages()->total;
        opened(app, "Count/worker.epub"); driver.present();
        assert(!app.book_pages());
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total == total);
        fs::copy_file(fixtures / "long-chapter.epub", card / "Count/worker-stale.epub");
        opened(app, "Count/worker-stale.epub"); driver.present();
        for (unsigned n = 0; n < 20; ++n) app.background_step();
        assert(app.open_book("Books/cover.epub")); driver.present();
        driver.complete_content();
        app.poll_background(true);
        assert(app.view() == View::Reading);
        use_unified_footer_layout(card);
        ReaderApp reference(card.string()); Driver ref_driver{reference};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Count/worker.epub"); ref_driver.present();
        while (reference.background_due()) reference.background_step();
        assert(reference.book_pages() && reference.book_pages()->total == total);
        app.invalidate_identity_cache();
        bool rejected_oversized_index = false;
        for (const auto& entry : fs::directory_iterator(card / "PicoPage/cache/pages")) {
            if (!entry.is_regular_file()) continue;
            const auto original = read(entry.path());
            if (original.find("Count/worker.epub\n") == std::string::npos) continue;
            std::size_t at = 0;
            for (unsigned n = 0; n < 9; ++n) at = original.find('\n', at) + 1;
            std::string oversized = original.substr(0, at);
            const std::uint32_t parts = 50000;
            oversized.append(reinterpret_cast<const char*>(&parts), sizeof(parts));
            oversized.append(parts * sizeof(std::uint32_t), '\0');
            oversized += md5_hex(oversized);
            write(entry.path(), oversized);
            use_unified_footer_layout(card);
            ReaderApp bounded(card.string()); Driver bounded_driver{bounded};
            assert(bounded.initialize()); bounded_driver.present();
            opened(bounded, "Count/worker.epub"); bounded_driver.present();
            assert(!bounded.book_pages() && bounded.cache_usage().page_index <= 1024U * 1024);
            rejected_oversized_index = true;
            write(entry.path(), original);
        }
        assert(rejected_oversized_index);
        const auto font_path = card / "Fonts/LXGWWenKai-Regular.ttf";
        const auto original_font = read(font_path);
        const auto font_time = fs::last_write_time(font_path);
        auto replaced_font = original_font;
        replaced_font.back() ^= 1;
        write(font_path, replaced_font); fs::last_write_time(font_path, font_time);
        {
            use_unified_footer_layout(card);
            ReaderApp replaced(card.string()); Driver replaced_driver{replaced};
            assert(replaced.initialize()); replaced_driver.present();
            opened(replaced, "Count/worker.epub"); replaced_driver.present();
            assert(!replaced.book_pages());
        }
        write(font_path, original_font); fs::last_write_time(font_path, font_time);
    }
    {
        fs::copy_file(fixtures / "image-flow.epub", card / "Books/prefetch-image.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "image-prefetch", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/prefetch-image.epub"); driver.present();
        driver.complete_content();
        const auto decodes = graphics::image_decode_count();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.cache_usage().next_layout && !app.cache_usage().next_bitmap && graphics::image_decode_count() == decodes);
        driver.key(Input::K3);
        assert(app.pending_frame()->purpose == FramePurpose::Body && app.content_busy());
        driver.present();
        assert(app.cache_usage().bitmap_hits == 0 && graphics::image_decode_count() == decodes);
        driver.complete_content();
        assert(app.canvas().pixel(36, 76) == 1);
    }
    {
        fs::copy_file(fixtures / "next-chapter-image.epub", card / "Books/next-chapter-image.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "next-chapter-image", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/next-chapter-image.epub"); driver.present();
        const auto decodes = graphics::image_decode_count();
        const auto saved = app.saved_record();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.cache_usage().next_layout && !app.cache_usage().next_bitmap && app.cache_usage().next_chapter);
        assert(graphics::image_decode_count() == decodes && app.saved_record() == saved);
        const auto opens = epub_open_count();
        driver.key(Input::K3);
        assert(app.cache_usage().chapter_prefetch_hits == 1 && epub_open_count() == opens);
        assert(app.content_busy());
        driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        assert(app.cache_usage().bitmap_hits == 0);
    }
}

void card_workers_and_power(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "preview-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        const auto saved = *app.saved_record();
        driver.tap(342, 500); driver.present();
        const auto before = graphics::image_decode_count();
        driver.tap(Control::Typography); driver.present();
        assert(app.view() == View::Typography && !app.content_busy() && graphics::image_decode_count() == before);
        driver.tap(Control::FontSizeMore);
        assert(app.view() == View::Loading && graphics::image_decode_count() == before);
        driver.present(); driver.refresh(); driver.tap(Control::Dismiss); driver.present();
        driver.complete_content();
        assert(app.view() == View::Tools && *app.saved_record() == saved);
        driver.tap(Control::Typography); driver.present();
        driver.tap(Control::FontSizeMore); driver.present(); driver.complete_content();
        if (app.pending_frame()) driver.present();
        assert(app.view() == View::Typography && *app.saved_record() == saved);
        const auto prepared = graphics::image_decode_count();
        driver.tap(Control::FontSizeLess); driver.present();
        assert(app.view() == View::Typography && !app.content_busy() && graphics::image_decode_count() == prepared);
        driver.close(); driver.present();
        assert(app.view() == View::Reading && *app.saved_record() == saved);
    }
    {
        fs::remove_all(card / "PicoPage/cache/images");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "image-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.open_book("Books/cover.epub") && app.content_busy());
        assert(app.pending_frame()->purpose == FramePurpose::Overlay);
        driver.present();
        const auto saved = app.saved_record();
        driver.refresh();
        app.poll_background();
        driver.tap(Control::Dismiss); driver.present();
        driver.complete_content();
        assert(app.view() == View::Library && app.saved_record() == saved);
        assert(app.open_book("Books/cover.epub")); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && !app.content_busy());
        const auto pixels = app.canvas().pixels();
        const auto decodes = graphics::image_decode_count();
        const auto verified_scans = identity_hash_count();
        assert(app.open_book("Books/cover.epub")); driver.present(); driver.complete_content();
        assert(graphics::image_decode_count() == decodes && app.canvas().pixels() == pixels);
        assert(identity_hash_count() == verified_scans);
        assert(app.open_book("Books/cover.epub")); driver.present(); app.poll_background();
        opened(app, "Books/book.epub"); driver.present();
        const auto switched = app.canvas().pixels();
        const auto switched_record = app.saved_record();
        driver.complete_content();
        assert(app.canvas().pixels() == switched && app.saved_record() == switched_record);
        assert(sleep_frame(app)); driver.present();
        const auto sleep_scans = identity_hash_count();
        app.wake(); driver.present();
        assert(app.view() == View::Loading && app.content_busy());
        driver.refresh(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == switched_record->anchor);
        assert(identity_hash_count() == sleep_scans);
        assert(app.open_book("Books/cover.epub"));
        const auto before_failure = app.saved_record();
        app.complete_frame(false);
        if (app.pending_frame()) driver.present();
        driver.complete_content();
        assert(app.view() == View::Error && app.saved_record() == before_failure);
    }
    {
        fs::create_directories(card / "Worker");
        fs::copy_file(fixtures / "multi-part.epub", card / "Worker/reference.epub");
        fs::copy_file(fixtures / "multi-part.epub", card / "Worker/async.epub");
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((card / "Worker/reference.epub").string(), detail));
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, 1));
        Anchor first;
        std::uint32_t start = 0;
        while (start < part.text.size() && !part.anchor_at(start, first)) ++start;
        assert(start < part.text.size());
        const ReadingRecord seeded{source.metadata().book_id, "epub-native-v1", "fixture", 1, first};
        FileStore store(card.string());
        assert(store.save_progress("Worker/reference.epub", seeded).status == StoreStatus::Ok);
        assert(store.save_progress("Worker/async.epub", seeded).status == StoreStatus::Ok);
        use_unified_footer_layout(card);
        ReaderApp reference(card.string()), async(card.string(), "async-chapter", true, true);
        Driver ref_driver{reference}, driver{async};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Worker/reference.epub"); ref_driver.present();
        assert(async.initialize()); driver.present(); opened(async, "Worker/async.epub"); driver.present();
        const auto same_body = [&] {
            assert(reference.saved_record()->anchor == async.saved_record()->anchor);
            assert(std::equal(reference.canvas().pixels().begin(), reference.canvas().pixels().begin() + 342 * 1128,
                              async.canvas().pixels().begin()));
        };
        same_body();
        const auto prepare_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!async.cache_usage().next_bitmap) {
            async.background_step(); async.poll_background();
            assert(!async.pending_frame() && std::chrono::steady_clock::now() < prepare_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(async.cache_usage().next_bitmap == 684U * 1216U / 2);
        driver.refresh();
        const auto bitmap_hits = async.cache_usage().bitmap_hits;
        bool reverse = false;
        PageTurnOrigin turn_origin = PageTurnOrigin::Middle;
        auto check_direction = [&](const Frame& frame) {
            if (frame.purpose == FramePurpose::Body)
                assert(frame.reverse_page_effect == reverse && frame.page_turn_origin == turn_origin);
            else assert(!frame.reverse_page_effect && frame.page_turn_origin == PageTurnOrigin::Middle);
        };
        ref_driver.frame_observer = check_direction;
        driver.frame_observer = check_direction;
        reverse = false;
        ref_driver.key(Input::K3); ref_driver.present();
        driver.key(Input::K3); driver.present();
        assert(async.cache_usage().bitmap_hits == bitmap_hits + 1);
        same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = true;
        turn_origin = PageTurnOrigin::Bottom;
        ref_driver.swipe(false, 300, 900); ref_driver.present();
        const auto previous = async.saved_record();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(1500));
        driver.swipe(false, 300, 900);
        assert(!async.pending_frame() && async.saved_record() == previous);
        driver.present();
        assert(async.view() == View::Loading && async.saved_record() == previous);
        driver.refresh(); driver.complete_content(); same_body();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds(0));
        const auto chapter_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!async.cache_usage().next_chapter) {
            async.background_step(); async.poll_background();
            assert(!async.pending_frame() && std::chrono::steady_clock::now() < chapter_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        reverse = false;
        turn_origin = PageTurnOrigin::Top;
        ref_driver.swipe(true, 300, 180); ref_driver.present();
        const auto chapter_opens = epub_open_count();
        const auto chapter_hits = async.cache_usage().chapter_prefetch_hits;
        driver.swipe(true, 300, 180);
        assert(async.view() == View::Reading && async.pending_frame());
        assert(epub_open_count() == chapter_opens && async.cache_usage().chapter_prefetch_hits == chapter_hits + 1);
        driver.present();
        driver.refresh(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor == first);
        reverse = false;
        turn_origin = PageTurnOrigin::Middle;
        for (auto* d : {&ref_driver, &driver}) {
            d->tap(342, 500); d->present(); d->tap(Control::Contents); d->present();
            d->tap(Control::TocBase + 2); d->present(); d->complete_content();
        }
        assert(async.saved_record()->anchor.resource.find("chapter2") != std::string::npos);
        same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = true;
        ref_driver.key(Input::K1); ref_driver.present();
        driver.key(Input::K1); driver.present(); driver.complete_content(); same_body();
        reverse = false;
        fs::copy_file(fixtures / "multi-part-link.epub", card / "Worker/link-reference.epub");
        fs::copy_file(fixtures / "multi-part-link.epub", card / "Worker/link-async.epub");
        opened(reference, "Worker/link-reference.epub"); ref_driver.present();
        opened(async, "Worker/link-async.epub"); driver.present();
        const auto origin = async.saved_record()->anchor;
        const auto config = store.load_settings("Worker/link-async.epub").settings;
        const auto link_x = config.margin_x_px + config.indent_chars * config.font_size_px + config.font_size_px / 2;
        ref_driver.tap(link_x, 80); ref_driver.present();
        driver.tap(link_x, 80); driver.present(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor.node.find("/p[4501]/") != std::string::npos);
        ref_driver.tap(150, 50); ref_driver.present();
        driver.tap(150, 50); driver.present(); driver.complete_content(); same_body();
        assert(async.saved_record()->anchor == origin);
    }
    {
        fs::remove(card / "PicoPage/network.toml");
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Import); driver.present(); assert(app.view() == View::Import);
        const int sleep_minutes = app.auto_sleep_minutes();
        assert(sleep_minutes > 0);
        input::AutoSleepTimer timer;
        const auto interval_us = sleep_minutes * 60'000'000LL;
        driver.tap(Control::WifiUpload);
        assert(!app.pending_frame() && app.view() == View::Import);
        assert(app.auto_sleep_minutes() == 0);
        assert(app.take_portal_action() == PortalAction::Upload && app.take_portal_action() == PortalAction::None);
        assert(app.auto_sleep_minutes() == 0);
        driver.portal({PortalPhase::Closed, "", "", "", "设备热点没有启动，请重试。", "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == "设备热点没有启动，请重试。");
        assert(app.auto_sleep_minutes() == sleep_minutes);
        driver.tap(Control::WifiUpload);
        assert(app.take_portal_action() == PortalAction::Upload);
        assert(app.prepare_portal()); driver.present(); assert(app.view() == View::Portal);
        const auto starting = app.canvas().pixels();
        PortalStatus status{PortalPhase::Waiting, "PicoPage-TEST", "abcd2345", "http://192.168.4.1", "", "", 0, ""};
        driver.portal(status);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.canvas().pixels() != starting);
        assert(app.canvas().pixel(40, 216) == 0 && app.canvas().pixel(30, 206) == 15);
        assert(app.canvas().pixel(40, 597) == 0 && app.canvas().pixel(30, 587) == 15);
        driver.refresh();
        driver.key(Input::K1); driver.key(Input::K3); driver.tap(60, 50); driver.tap(342, 500);
        assert(!app.pending_frame() && app.view() == View::Portal);
        assert(app.take_portal_action() == PortalAction::None && !app.prepare_sleep());
        assert(app.auto_sleep_minutes() == 0);
        const auto idle = app.canvas().pixels();
        status.phase = PortalPhase::Receiving;
        driver.portal(status);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        assert(app.pending_frame()->region && app.pending_frame()->region->y == 898 &&
               app.pending_frame()->region->height == 174 && app.pending_frame()->region->width == 684);
        driver.present();
        assert(app.auto_sleep_minutes() == 0);
        assert(!timer.due(app.auto_sleep_minutes(), interval_us, 0));
        const auto stride = app.canvas().stride();
        assert(std::equal(idle.begin(), idle.begin() + 898 * stride, app.canvas().pixels().begin()));
        assert(std::equal(idle.begin() + 1072 * stride, idle.end(), app.canvas().pixels().begin() + 1072 * stride));
        assert(!std::equal(idle.begin() + 898 * stride, idle.begin() + 1072 * stride, app.canvas().pixels().begin() + 898 * stride));
        driver.tap(Control::PortalStop);
        assert(app.take_portal_action() == PortalAction::Stop); driver.present();
        assert(app.auto_sleep_minutes() == 0);
        driver.tap(342, 1136);
        assert(app.take_portal_action() == PortalAction::None && !app.pending_frame());
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Library && app.status().empty());
        assert(app.auto_sleep_minutes() == sleep_minutes);
        const auto closed_us = 2 * interval_us;
        assert(!timer.due(app.auto_sleep_minutes(), closed_us, 0));
        assert(!timer.due(app.auto_sleep_minutes(), closed_us + interval_us - 1, 0));
        assert(timer.due(app.auto_sleep_minutes(), closed_us + interval_us, 0));
        const auto next_input_us = closed_us + interval_us + 1;
        assert(!timer.due(app.auto_sleep_minutes(), next_input_us + interval_us - 1, next_input_us));
        driver.portal(status);
        assert(!app.pending_frame() && app.view() == View::Library);
        opened(app, "Books/book.epub"); driver.present();
        driver.key(Input::K3); driver.present();
        assert(app.prepare_portal()); driver.present();
        assert(app.view() == View::Portal && !app.save_due());
        const auto saved = *app.saved_record();
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Import && *app.saved_record() == saved);
        driver.tap(Control::WifiUpload);
        assert(app.take_portal_action() == PortalAction::Upload);
        assert(app.prepare_portal()); driver.present();
        driver.portal({PortalPhase::Waiting, "PicoPage-TEST", "abcd2345", "http://192.168.4.1", "", "", 0, ""});
        driver.present(); driver.refresh();
        assert(app.view() == View::Portal && *app.saved_record() == saved && !app.prepare_sleep());
        fs::copy_file(card / "Books/book.epub", card / "Books/wifi-import.epub");
        driver.tap(Control::PortalStop);
        assert(app.take_portal_action() == PortalAction::Stop); driver.present();
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.view() == View::Library && *app.saved_record() == saved);
        fs::remove(card / "Books/wifi-import.epub");

        fs::create_directories(card / "PicoPage");
        { std::ofstream file(card / "PicoPage/network.toml"); file << "schema_version = 2\n[[wifi]]\nssid = \"home\"\npassword = \"preview-password\"\n"; }
        driver.tap(Control::Import); driver.present(); assert(app.view() == View::Import);
        driver.tap(Control::WifiUpload);
        assert(app.take_portal_action() == PortalAction::Upload);
        driver.tap(Control::WifiUploadStation);
        assert(app.take_portal_action() == PortalAction::UploadStation);
        assert(app.prepare_portal(true)); driver.present();
        assert(app.view() == View::Portal && !app.prepare_sleep());
        assert(app.auto_sleep_minutes() == 0);
        const std::string refused = "无法连接「home」，密码可能不正确。可以改用设备热点传书。";
        driver.portal({PortalPhase::Closed, "", "", "", refused, "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == refused && *app.saved_record() == saved);
        assert(app.auto_sleep_minutes() == sleep_minutes);
        driver.tap(Control::WifiUploadStation);
        assert(app.take_portal_action() == PortalAction::UploadStation);
        assert(app.prepare_portal(true)); driver.present();
        const auto connecting = app.canvas().pixels();
        PortalStatus station{PortalPhase::Waiting, "", "", "http://192.168.1.23/abc234", "", "home", 0, ""};
        driver.portal(station);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.canvas().pixels() != connecting);
        assert(app.canvas().pixel(40, 298) == 0 && app.canvas().pixel(30, 288) == 15);
        const auto shown_address = [&](const char* url) {
            station.url = url;
            driver.portal(station); driver.present();
            std::vector<std::uint8_t> pixels;
            for (int y = 310; y < 360; ++y)
                for (int x = 360; x < 684; ++x) pixels.push_back(app.canvas().pixel(x, y));
            return pixels;
        };
        const auto longest = shown_address("http://192.168.200.200/wmwmwm");
        assert(longest != shown_address("http://192.168.200.200/wmwmw7"));
        shot("portal-long-address", app);
        shown_address("http://192.168.1.23/abc234");
        const auto waiting = app.canvas().pixels();
        station.saved_books = 2; station.latest_book = "呼兰河传";
        driver.portal(station);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        assert(app.pending_frame()->region && app.pending_frame()->region->y == 607 && app.pending_frame()->region->height == 465);
        driver.present();
        assert(app.canvas().pixels() != waiting && app.view() == View::Portal);
        driver.refresh();
        driver.key(Input::K1); driver.key(Input::K3); driver.tap(342, 500);
        assert(!app.pending_frame() && app.take_portal_action() == PortalAction::None);
        const std::string lost = "与已保存的 Wi-Fi 连接已断开。可以改用设备热点传书。";
        driver.portal({PortalPhase::Closed, "", "", "", lost, "", 0, ""}); driver.present();
        assert(app.view() == View::Import && app.status() == lost && *app.saved_record() == saved);
        driver.tap(Control::WifiUploadStation);
        assert(app.take_portal_action() == PortalAction::UploadStation);
        assert(app.prepare_portal(true)); driver.present();
        driver.portal(station); driver.present();
        assert(app.begin_sleep()); driver.present();
        app.stop_wifi(true);
        assert(app.take_portal_action() == PortalAction::Stop && !app.prepare_sleep());
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.prepare_sleep() && app.view() == View::Sleeping);
        fs::remove(card / "PicoPage/network.toml");
    }
    {
        fs::create_directories(card / "SaveWorker");
        fs::copy_file(fixtures / "multi-part.epub", card / "SaveWorker/book.epub");
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "save-worker", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "SaveWorker/book.epub");
        const auto first = app.pending_frame()->anchor;
        app.complete_frame(true);
        app.save_progress();
        assert(app.save_busy() && !app.saved_record());
        driver.key(Input::K3);
        assert(app.pending_frame() && app.pending_frame()->purpose == FramePurpose::Body);
        const auto second = app.pending_frame()->anchor;
        assert(first != second);
        app.complete_frame(true);
        const auto drain = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        drain();
        assert(app.saved_record()->anchor == first && app.save_due());
        app.save_progress(); drain();
        assert(app.saved_record()->anchor == second && !app.save_due());
        const auto sidecar = card / "SaveWorker/book.epub.picopage";
        fs::rename(sidecar, sidecar.string() + ".held");
        write(sidecar, "not a directory");
        driver.key(Input::K3); app.complete_frame(true);
        app.save_progress(); drain();
        assert(app.saved_record()->anchor == second && app.view() == View::Error);
        assert(app.status().find("进度未保存") != std::string::npos);
        if (app.pending_frame()) app.complete_frame(true);
        const auto hashes = identity_hash_count();
        assert(app.open_book("Books/cover.epub"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::Error && app.saved_record()->anchor == second);
        assert(identity_hash_count() == hashes);
        fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
    }
    {
        std::string text;
        for (int i = 0; i < 300; ++i) text += "短文测试。";
        write(card / "Txt/short.txt", text);
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Txt/short.txt"); driver.present();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library);
        int percent = -1;
        for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/positions")) {
            const auto bytes = read(item.path());
            if (bytes.find("\nTxt/short.txt\n") != std::string::npos) percent = std::stoi(bytes.substr(bytes.rfind('\n') + 1));
        }
        assert(percent > 0 && percent < 60);
    }
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "position-worker", true, true);
        Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "SaveWorker/book.epub");
        app.complete_frame(true);
        driver.key(Input::K3); assert(app.pending_frame()); app.complete_frame(true);
        const auto sidecar = card / "SaveWorker/book.epub.picopage";
        fs::rename(sidecar, sidecar.string() + ".held");
        write(sidecar, "not a directory");
        assert(app.open_book("Books/cover.epub"));
        driver.present(); driver.complete_content();
        assert(app.view() == View::Error);
        if (fs::exists(card / "PicoPage/cache/positions"))
            for (const auto& item : fs::directory_iterator(card / "PicoPage/cache/positions"))
                assert(read(item.path()).find("\nSaveWorker/book.epub\n") == std::string::npos);
        fs::remove(sidecar); fs::rename(sidecar.string() + ".held", sidecar);
    }
    write(card / "PicoPage/network.toml", "schema_version=2\n[[wifi]]\nssid=\"home\"\npassword=\"password\"\n");
    {
        use_unified_footer_layout(card);
        ReaderApp app(card.string()); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(app.show_power_menu()); app.complete_frame(false);
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::FullClean);
        driver.present();
        assert(app.view() == View::Library && app.take_power_request().action == PowerAction::None);
        app.power_unavailable("请先结束当前任务，再关机或重启。");
        assert(app.pending_frame() && app.pending_frame()->refresh == RefreshIntent::Content);
        driver.present();
        assert(app.prepare_portal()); driver.present();
        assert(!app.show_power_menu() && app.view() == View::Portal);
        driver.portal({PortalPhase::Closed, "", "", "", "", "", 0, ""}); driver.present();
        assert(app.prepare_usb_transfer()); app.show_usb_transfer(true, ""); driver.present();
        assert(!app.show_power_menu() && app.view() == View::UsbTransfer);
    }
}

}

void run_app_card_flow_suite(const Context& ctx) {
    card_reading_base(ctx);
    card_errors_and_images(ctx);
    card_sync_and_mapping(ctx);
    card_refresh_and_parts(ctx);
    card_cache_and_images(ctx);
    card_workers_and_power(ctx);
}

}
