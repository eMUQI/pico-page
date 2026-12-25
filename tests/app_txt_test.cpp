#include "app_test_support.h"

namespace pico_page::app_test {

void run_app_txt_suite(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    for (const bool async : {false, true}) {
        const auto home = card / (async ? "txt-reflow-async" : "txt-reflow-sync");
        fs::create_directories(home / "Books");
        fs::create_directories(home / "Fonts");
        fs::copy_file(ctx.font, home / "Fonts/LXGWWenKai-Regular.ttf");
        const std::string path = "Books/reflow.txt";
        write(home / path,
            "Chapter I\r\n\r\n"
            "The first line of this English paragraph is deliberately wrapped before\r\n"
            "the next phrase.\r\n\r\n"
            "A verse line,\r\n"
            "And another verse line.\r\n\r\n"
            "This long line leads directly into a numbered heading in the next line.\r\n"
            "Chapter II\r\n");
        use_unified_footer_layout(home);
        {
            EpubDocument document;
            Chapter part;
            std::string error;
            assert(document.open((home / path).string(), error));
            assert(document.load_chapter(0, part, error));
            assert(document.metadata().txt_headings.size() == 2);
            const auto join = part.text.find(U"\r\nthe next phrase");
            assert(join != std::u32string::npos);
            assert(part.txt_soft_breaks == std::vector<std::uint32_t>{static_cast<std::uint32_t>(join)});
        }
        Anchor start;
        std::vector<std::uint8_t> reflowed;
        {
            ReaderApp app(home.string(), "txt-reflow", true, async); Driver driver{app};
            assert(app.initialize()); driver.present();
            opened(app, path); driver.present();
            const auto original = app.canvas().pixels();
            start = app.saved_record()->anchor;
            assert(!FileStore(home.string()).load_settings(path).settings.txt_reflow);
            driver.typography();
            driver.tap(Control::TxtReflowParagraphs); driver.present();
            assert(!FileStore(home.string()).load_settings(path).settings.txt_reflow);
            driver.tap(Control::Apply);
            assert(app.pending_frame() || app.content_busy());
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == start);
            reflowed = app.canvas().pixels();
            assert(reflowed != original && FileStore(home.string()).load_settings(path).settings.txt_reflow);
            assert(!FileStore(home.string()).load_settings().settings.txt_reflow);
        }
        {
            ReaderApp app(home.string(), "txt-reflow", true, async); Driver driver{app};
            assert(app.initialize()); driver.present();
            opened(app, path); driver.present();
            assert(app.saved_record()->anchor == start && app.canvas().pixels() == reflowed);
        }
    }
    {
        const auto home = card / "txt-part-indent";
        FileStore store(home.string());
        graphics::Font font;
        assert(font.open(ctx.font));
        const graphics::LayoutSpec spec;
        for (const std::string encoding : {"utf-8", "gb18030", "utf-16-le", "utf-16-be"})
        for (const bool after_newline : {false, true}) {
            const bool utf16 = encoding == "utf-16-le" || encoding == "utf-16-be";
            const bool big_endian = encoding == "utf-16-be";
            std::string bytes;
            if (utf16) bytes = big_endian ? "\xfe\xff" : "\xff\xfe";
            else if (encoding == "gb18030") bytes = "\xd6\xd0";
            const auto append_ascii = [&](char scalar) {
                if (big_endian) bytes.push_back('\0');
                bytes.push_back(scalar);
                if (utf16 && !big_endian) bytes.push_back('\0');
            };
            const auto prefix_bytes = kTxtPartBytes - (after_newline ? (utf16 ? 2 : 1) : 0);
            while (bytes.size() < prefix_bytes) append_ascii('x');
            if (after_newline) { append_ascii('\r'); append_ascii('\n'); }
            for (const char scalar : std::string_view("first\nsecond")) append_ascii(scalar);
            const auto path = home / "Books" / (encoding + (after_newline ? "-new.txt" : "-continued.txt"));
            write(path, bytes);
            EpubDocument document;
            std::string error;
            assert(document.open(path.string(), error));
            Chapter part;
            assert(load_content(store, document, 0, part, error, ChapterLoad::Reading, 1));
            const auto check_indent = [&](const Chapter& text) {
                assert(text.text == U"first\nsecond");
                const auto page = plan_content(font, text, 0, spec, true);
                assert(page.error.empty() && page.lines.size() == 2 && !page.glyphs.empty());
                assert(page.glyphs.front().x == spec.left + (after_newline ? spec.indent_chars * spec.font_px : 0));
                const auto second = std::find_if(page.glyphs.begin(), page.glyphs.end(),
                                                 [](const graphics::PositionedGlyph& glyph) { return glyph.index == 6; });
                assert(second != page.glyphs.end() && second->x == spec.left + spec.indent_chars * spec.font_px);
            };
            check_indent(part);
            Chapter cached;
            assert(load_content_cache(store, document.metadata().book_id, document.spine()[0].resource, 0, 1, cached));
            check_indent(cached);
        }
    }
    for (const std::string encoding : {"utf-8", "gb18030", "utf-16-le", "utf-16-be"})
    for (const bool async : {false, true}) {
        const auto home = card / ("toc-" + encoding + (async ? "-async" : "-sync"));
        fs::create_directories(home / "Books");
        const std::string path = "Books/book.txt";
        fs::copy_file(fixtures / ("toc-" + encoding + ".txt"), home / path);
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((home / path).string(), detail));
        const auto heading = source.metadata().txt_headings[1];
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, heading.part));
        Anchor expected;
        assert(part.anchor_at(heading.offset, expected));
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-toc", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        const auto original = *app.saved_record();
        driver.tap(342, 500); driver.present();
        const auto first_heading_pixels = app.canvas().pixels();
        driver.tap(Control::Contents); driver.present();
        assert(app.view() == View::Contents && *app.saved_record() == original);
        driver.key(Input::K2); driver.present();
        if (encoding == "utf-8") {
            driver.tap(Control::ContentsJumpOpen); driver.present(); jump_digits(driver, "2");
            driver.tap(Control::ContentsJumpGo); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == expected && app.canvas().pixel(0, 102) == 1);
            driver.tap(100, 50); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == original.anchor);
            open_contents(driver);
        }
        driver.tap(Control::TocBase + 1); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor == expected);
        driver.tap(342, 500); driver.present();
        bool heading_changed = false;
        for (int y = 0; y < 54; ++y)
            for (int x = 132; x < 636; ++x) {
                const auto at = static_cast<std::size_t>(y) * 342 + x / 2;
                if (first_heading_pixels[at] != app.canvas().pixels()[at]) heading_changed = true;
            }
        assert(heading_changed);
        driver.close(); driver.present();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor.node == "part:1");
        driver.key(Input::K1); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor == expected);
        if (encoding == "utf-8" && async) {
            std::vector<Anchor> shown{expected};
            for (unsigned turn = 0; turn < 40; ++turn) {
                driver.key(Input::K3); driver.present(); driver.complete_content();
                shown.push_back(app.saved_record()->anchor);
            }
            for (unsigned turn = 0; turn < 40; ++turn) {
                driver.key(Input::K1); driver.present(); driver.complete_content();
                assert(app.saved_record()->anchor == shown[39 - turn]);
            }
        }
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); driver.complete_content();
        opened(app, path); driver.present();
        assert(app.saved_record()->anchor == expected);
    }
    {
        const auto home = card / "txt-continuous-stress";
        fs::create_directories(home / "Books");
        const std::string path = "Books/stress.txt";
        fs::copy_file(fixtures / "txt-stress.txt", home / path);
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-stress", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        std::vector<Anchor> shown{app.saved_record()->anchor};
        for (unsigned turn = 0; turn < 1200; ++turn) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor != shown.back());
            const auto& current = app.saved_record()->anchor;
            const auto& previous = shown.back();
            const auto part = std::stoul(current.node.substr(5)), prior_part = std::stoul(previous.node.substr(5));
            assert(part > prior_part || (part == prior_part && current.offset > previous.offset));
            shown.push_back(current);
        }
        for (unsigned turn = 0; turn < 200; ++turn) {
            driver.key(Input::K1); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == shown[1199 - turn]);
        }
        for (unsigned turn = 0; turn < 200; ++turn) {
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == shown[1001 + turn]);
        }
        driver.key(Input::K3); driver.present(); driver.complete_content();
        driver.key(Input::K3); driver.present(); driver.complete_content();
        const auto two_pages_later = app.saved_record()->anchor;
        driver.key(Input::K1); driver.present(); driver.complete_content();
        driver.key(Input::K1); driver.present(); driver.complete_content();
        unsigned queued_body_frames = 0;
        driver.frame_observer = [&](const Frame& frame) { if (frame.purpose == FramePurpose::Body) ++queued_body_frames; };
        driver.key(Input::K3);
        assert(app.pending_frame());
        driver.present(); driver.complete_content();
        for (unsigned input = 0; input < 8; ++input) driver.input_during_refresh(Input::K3);
        driver.present(); driver.complete_content();
        assert(queued_body_frames == 2 && app.saved_record()->anchor == two_pages_later);
        driver.frame_observer = {};
        driver.key(Input::K2); driver.present();
        assert(app.saved_record()->anchor == two_pages_later);
        const auto final = *app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); driver.complete_content();
        use_unified_footer_layout(home);
        ReaderApp restarted(home.string(), "txt-stress-restarted", true, true); Driver again{restarted};
        assert(restarted.initialize()); again.present(); opened(restarted, path); again.present();
        assert(restarted.saved_record()->anchor == final.anchor);
    }
    for (const auto encoding : {TxtEncoding::Gb18030, TxtEncoding::Utf16Le, TxtEncoding::Utf16Be})
    for (const bool async : {false, true}) {
        const std::string name = encoding == TxtEncoding::Gb18030 ? "gb18030" :
            encoding == TxtEncoding::Utf16Le ? "utf-16-le" : "utf-16-be";
        const auto home = card / (name + (async ? "-async" : "-sync"));
        fs::create_directories(home / "Books");
        const std::string path = "Books/book.txt";
        fs::copy_file(fixtures / (name + ".txt"), home / path);
        const auto original = read(home / path);
        EpubDocument source; Chapter part; std::string detail;
        assert(source.open((home / path).string(), detail));
        assert(source.metadata().txt_encoding == encoding && source.metadata().txt_offsets.front() == 0);
        assert(source.metadata().txt_offsets.back() == original.size());
        assert(source.load_chapter(0, part, detail, ChapterLoad::Reading, 1));
        Anchor anchor;
        assert(part.anchor_at(2, anchor) && anchor.node == "part:1" && anchor.offset == 2);
        const std::string revision = encoding == TxtEncoding::Gb18030 ? "txt-gb18030-v1" :
            encoding == TxtEncoding::Utf16Le ? "txt-utf16le-v1" : "txt-utf16be-v1";
        const ReadingRecord seed{source.metadata().book_id, revision, "fixture", 1, anchor};
        assert(FileStore(home.string()).save_progress(path, seed).status == StoreStatus::Ok);
        use_unified_footer_layout(home);
        ReaderApp app(home.string(), "txt-encoding", true, async); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, path); driver.present();
        assert(app.saved_record()->anchor == anchor && app.saved_record()->content_revision == revision);
        if (async && encoding == TxtEncoding::Gb18030) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Open;
            request.root = home.string(); request.relative_path = path; request.path = (home / path).string();
            request.book_index = source.txt_index();
            ContentJob job(request); assert(job.start()); job.wait();
            assert(job.result.error.empty() && job.result.document->txt_index() == source.txt_index());
            assert(job.result.chapter.part == 1 && job.result.offset == anchor.offset);
            assert(job.result.document->read_stats().source_read_bytes <= kTxtPartBytes + 6);

            const auto confirmed = *app.saved_record();
            const auto pixels = app.canvas().pixels();
            const auto hashes = identity_hash_count();
            assert(sleep_frame(app)); driver.present();
            app.wake(); driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && *app.saved_record() == confirmed && app.canvas().pixels() == pixels);
            assert(identity_hash_count() == hashes);
        }
        driver.key(Input::K1); driver.present(); driver.complete_content();
        const auto saved = *app.saved_record();
        assert(saved.anchor != anchor && saved.content_revision == revision);
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); driver.complete_content();
        assert(app.view() == View::Library);
        const auto hashes = identity_hash_count();
        opened(app, path); driver.present();
        assert(app.saved_record()->anchor == saved.anchor && app.saved_record()->content_revision == revision);
        assert(identity_hash_count() == hashes && read(home / path) == original);
        if (async) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Chapter; request.root = home.string(); request.path = (home / path).string();
            request.identity = source.metadata(); request.chapter_resource = source.spine()[0].resource;
            request.part = 1;
            ContentJob::delay_starts_for_test(request.kind, std::chrono::milliseconds(100));
            ContentJob cancelled(request); assert(cancelled.start()); cancelled.cancel(); cancelled.wait();
            ContentJob::delay_starts_for_test(request.kind, std::chrono::milliseconds{});
            assert(cancelled.result.chapter.text.empty() && cancelled.result.error == kChapterCancelled);
            assert(FileStore(home.string()).load_progress(path, saved.book_id, revision).record->anchor == saved.anchor);
        }
        if (async && encoding == TxtEncoding::Gb18030) {
            const auto progress_path = home / (path + ".picopage/progress.json");
            const auto progress = read(progress_path);
            const auto modified = fs::last_write_time(home / path);
            auto changed = original;
            changed.replace(0, 2, "\xd2\xd2");
            assert(changed != original && changed.size() == original.size());
            for (const bool storage_handed_over : {false, true}) {
                assert(app.view() == View::Reading && sleep_frame(app)); driver.present();
                write(home / path, changed);
                fs::last_write_time(home / path, storage_handed_over ? modified : modified + std::chrono::seconds(2));
                if (storage_handed_over) app.invalidate_identity_cache();
                app.wake(); driver.present(); driver.complete_content();
                assert(app.view() == View::Reading && app.status().find("内容已更换") != std::string::npos);
                app.save_progress(); driver.complete_content();
                assert(app.saved_record() && app.saved_record()->book_id != saved.book_id && read(progress_path) != progress);
                const auto archived = home / (path + ".picopage/progress." + saved.book_id.substr(0, 8) + ".1.json");
                assert(read(archived) == progress);
                app.invalidate_identity_cache();
                fs::rename(archived, progress_path);
                fs::remove(progress_path.string() + ".bak"); fs::remove(archived.string() + ".bak");
                write(home / path, original);
                fs::last_write_time(home / path, modified);
                opened(app, path); driver.present();
                assert(app.saved_record()->anchor == saved.anchor && read(progress_path) == progress);
            }
        }
    }
}

}
