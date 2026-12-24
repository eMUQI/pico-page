#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

void run_stream_and_count_checks(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    {
        const auto root = card / "SparseOriginalCache";
        fs::create_directories(root);
        const FileStore store(root.string());
        EpubDocument doc;
        std::string error;
        assert(doc.open((fixtures / "multi-part.epub").string(), error));
        Chapter first, late, restored;
        ContentCacheEntry first_cache, late_cache, restored_cache;
        assert(load_content(store, doc, 0, first, error, ChapterLoad::Original, 0, {}, &first_cache));
        assert(save_content_cache(store, first_cache) == StoreStatus::Ok);
        assert(load_content(store, doc, 0, late, error, ChapterLoad::Original, 2, {}, &late_cache));
        assert(save_content_cache(store, late_cache) == StoreStatus::Ok);
        const auto cache_dir = (root / "PicoPage/cache" / late_cache.name).parent_path();
        assert(!fs::exists(cache_dir / "1"));
        Anchor anchor;
        assert(late.anchor_at(0, anchor));
        const auto parsed_bytes = doc.read_stats().xml_feed_bytes;
        std::uint32_t offset = 1;
        bool read_source = false;
        const auto before_source_read = [&] {
            assert(doc.read_stats().xml_feed_bytes == parsed_bytes);
            read_source = true;
        };
        assert(load_anchored_content(store, doc, 0, restored, error, ChapterLoad::Original,
                                     anchor, offset, {}, &restored_cache, false, before_source_read));
        assert(restored_cache.from_disk && restored.part == 2 && offset == 0 && restored.text == late.text);
        assert(!read_source && doc.read_stats().xml_feed_bytes == parsed_bytes);
        bool cancel_scan = false;
        const auto cache_directory = fs::path(late_cache.name).parent_path().string();
        assert(store.visit_cache_entries(cache_directory, 64,
            [&](std::string_view) { cancel_scan = true; return true; },
            [&] { return cancel_scan; }) == StoreStatus::Cancelled);
        assert(store.save_cache(late_cache.name, "invalid") == StoreStatus::Ok);
        assert(load_anchored_content(store, doc, 0, restored, error, ChapterLoad::Original,
                                     anchor, offset, {}, &restored_cache, false, before_source_read));
        assert(!restored_cache.from_disk && restored.part == 2 && offset == 0 && restored.text == late.text);
        assert(read_source && doc.read_stats().xml_feed_bytes > parsed_bytes);
    }
    {
        const auto root = card / "CountWithoutCache";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "long-chapter.epub", root / "Books/book.epub");
        const auto font = read(ctx.font);
        write(root / "Fonts/LXGWWenKai-Regular.ttf", font + std::string(8U * 1024 * 1024, '\0'));
        write(root / "PicoPage/cache/pages", "Blocks only the optional pagination cache directory.");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "count-without-cache", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        bool counted_before_identity = false;
        const auto opens = epub_open_count();
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.book_pages() && std::string(app.background_state()) == "font-identity")
                counted_before_identity = true;
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(app.saved_record() == saved);
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(counted_before_identity && app.book_pages() && app.book_pages()->total > 40);
        assert(epub_open_count() - opens < 5);
        const auto total = app.book_pages()->total;
        opened(app, "Books/book.epub"); driver.present();
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            if (app.pending_frame()) driver.present_pagination_footer();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.book_pages() && app.book_pages()->total == total);
        use_unified_footer_layout(root);
        ReaderApp reference(root.string()); Driver ref_driver{reference};
        assert(reference.initialize()); ref_driver.present(); opened(reference, "Books/book.epub"); ref_driver.present();
        while (reference.background_due()) {
            reference.background_step();
            assert(std::chrono::steady_clock::now() < deadline);
        }
        assert(reference.book_pages() && reference.book_pages()->total == total);
    }
    {
        const auto root = card / "CountInputReuse";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "count-input-reuse", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto initial = app.cache_usage().page_index;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.cache_usage().page_index < initial + 64 * sizeof(std::uint32_t)) {
            app.background_step(); app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        fs::remove_all(root / "PicoPage/cache/content");
        fs::resize_file(root / "Books/book.epub", 0);
        const auto counted = app.cache_usage().page_index;
        driver.key(Input::K2); driver.present();
        driver.key(Input::K3); driver.present();
        driver.key(Input::K1); driver.present();
        while (app.cache_usage().page_index == counted) {
            app.background_step(); app.poll_background();
            assert(std::string(app.background_state()) != "failed");
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.cache_usage().page_index > counted && app.view() == View::Reading);
    }
    for (const bool cached_source : {false, true}) {
        const auto root = card / (cached_source ? "ChapterReturnCached" : "ChapterReturn");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        std::vector<fs::path> cached_files;
        const auto cache_timestamp = fs::file_time_type::clock::now() - std::chrono::hours(1);
        if (cached_source) {
            EpubDocument source; Chapter content; std::string detail;
            assert(source.open((root / "Books/book.epub").string(), detail));
            for (std::size_t index = 0; index < source.spine().size(); ++index)
                assert(load_content(FileStore(root.string()), source, index, content, detail, ChapterLoad::Reading, 0));
            for (const auto& entry : fs::recursive_directory_iterator(root / "PicoPage/cache/content"))
                if (entry.is_regular_file()) {
                    cached_files.push_back(entry.path());
                    fs::last_write_time(entry.path(), cache_timestamp);
                }
        }
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "chapter-return", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto first = app.saved_record()->anchor;
        const auto first_pixels = app.canvas().pixels();
        const auto opened_count = epub_open_count();
        assert(app.cache_usage().chapter_stream > 0);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.saved_record()->anchor.resource != first.resource && epub_open_count() == opened_count);
        const auto opens = epub_open_count();
        for (unsigned turn = 0; turn < 3; ++turn) {
            driver.key(Input::K1); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor == first && epub_open_count() == opens);
            assert(std::equal(first_pixels.begin(), first_pixels.begin() + 342 * 1128, app.canvas().pixels().begin()));
            driver.key(Input::K3); driver.present(); driver.complete_content();
            assert(app.saved_record()->anchor.resource != first.resource && epub_open_count() == opens);
        }
        if (cached_source) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.background_due()) {
                app.background_step(); app.poll_background();
                if (app.pending_frame()) driver.present_pagination_footer();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (const auto& path : cached_files) assert(fs::last_write_time(path) == cache_timestamp);
        }
        static std::uint64_t memory_retry_open;
        memory_retry_open = epub_open_count() + 1;
        set_chapter_memory_probe([](std::size_t) { return epub_open_count() >= memory_retry_open; });
        driver.key(Input::K1); driver.present(); driver.complete_content();
        set_chapter_memory_probe(nullptr);
        assert(app.view() == View::Reading && app.saved_record()->anchor == first && epub_open_count() == memory_retry_open);
    }
    {
        const auto root = card / "ChapterStream";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ContentJob::Request request;
        request.kind = ContentJob::Kind::Open; request.root = root.string();
        request.relative_path = "Books/book.epub"; request.path = (root / request.relative_path).string();
        request.chapter_session = std::make_shared<ChapterSession>();
        ContentJob opened_job(request); assert(opened_job.start()); opened_job.wait();
        assert(opened_job.result.error.empty() && opened_job.result.chapter.part == 0);
        auto& reader = request.chapter_session->document;
        assert(reader.read_stats().stream_active && opened_job.result.chapter_stream_bytes > 0);
        const auto before = reader.read_stats();
        request.kind = ContentJob::Kind::Chapter; request.part = 1; request.identity = reader.metadata();
        request.chapter_resource = reader.spine()[0].resource;
        const auto opens = epub_open_count();
        ContentJob next(request); assert(next.start()); next.wait();
        assert(next.result.error.empty() && next.result.chapter.part == 1 && epub_open_count() == opens);
        EpubDocument reference; Chapter expected; std::string detail;
        assert(reference.open(request.path, detail));
        assert(reference.load_chapter(0, expected, detail, ChapterLoad::Reading, 1));
        assert(next.result.chapter.text == expected.text && next.result.chapter.runs.size() == expected.runs.size());
        assert(reader.read_stats().xml_feed_bytes - before.xml_feed_bytes < reference.read_stats().xml_feed_bytes);
        auto reverse = request;
        reverse.target = ContentJob::Target::End; reverse.part = 0;
        reverse.known_start = 0; reverse.known_end = opened_job.result.chapter.text.size();
        const auto reused_opens = epub_open_count();
        ContentJob previous(reverse); assert(previous.start()); previous.wait();
        assert(previous.result.error.empty() && !reader.read_stats().stream_active);
        reverse.target = ContentJob::Target::Start; reverse.chapter = 1;
        reverse.chapter_resource = reader.spine()[1].resource;
        ContentJob next_chapter(reverse); assert(next_chapter.start()); next_chapter.wait();
        assert(next_chapter.result.error.empty() && next_chapter.result.chapter.resource == reverse.chapter_resource);
        assert(epub_open_count() == reused_opens);
        ContentJob resumed(request); assert(resumed.start()); resumed.wait();
        assert(resumed.result.error.empty() && reader.read_stats().stream_active);
        request.part = 2;
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::seconds(2));
        ContentJob cancelled(request); assert(cancelled.start()); cancelled.cancel(); cancelled.wait();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        assert(cancelled.result.error == kChapterCancelled && reader.metadata().book_id.empty());
        assert(!reader.read_stats().stream_active && reader.read_stats().zip_allocated_bytes == 0);
    }
    {
        const auto root = card / "ChapterPrefetchCancel";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "valid.epub", root / "Books/book.epub");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "chapter-prefetch-cancel", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/book.epub"); driver.present();
        const auto saved = app.saved_record();
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::seconds(2));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::string(app.background_state()) != "chapter-prefetch") {
            app.background_step(); app.poll_background();
            assert(!app.pending_frame() && std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto opens = epub_open_count();
        driver.refresh();
        assert(app.saved_record() == saved && !app.cache_usage().next_chapter);
        while (!app.reading_prefetch_due()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.reading_prefetch_step();
        assert(std::string_view(app.background_state()) == "chapter-prefetch");
        ContentJob::delay_starts_for_test(ContentJob::Kind::Chapter, std::chrono::milliseconds{});
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != saved->anchor.resource);
        assert(epub_open_count() == opens && app.cache_usage().chapter_prefetch_hits == 0);
        driver.key(Input::K1); driver.present(); driver.complete_content();
        set_chapter_memory_probe([](std::size_t) { return false; });
        for (unsigned i = 0; i < 10; ++i) { app.background_step(); app.poll_background(); }
        assert(!app.cache_usage().next_chapter && app.saved_record()->anchor == saved->anchor);
        set_chapter_memory_probe(nullptr);
        driver.key(Input::K3); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record()->anchor.resource != saved->anchor.resource);
        driver.key(Input::K1); driver.present(); driver.complete_content();
        host_work::reset();
        host_work::enabled = true;
        while (!app.cache_usage().next_chapter) {
            app.reading_prefetch_step(); app.poll_background();
            assert(!app.pending_frame() && std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        host_work::enabled = false;
        assert(host_work::counters[0][host_work::SourceBytes] == 0);
        fs::copy_file(fixtures / "long-chapter.epub", root / "Books/other.epub");
        opened(app, "Books/other.epub"); driver.present();
        assert(!app.cache_usage().next_chapter && app.saved_record()->book_id != saved->book_id);
        assert(app.cache_usage().chapter_stream > 0);
        assert(sleep_frame(app)); driver.present();
        assert(app.cache_usage().chapter_stream == 0);
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading);
        assert(app.prepare_usb_transfer() && app.cache_usage().chapter_stream == 0);
    }
    {
        const auto root = card / "OriginalLibraryStream";
        write(root / "PicoPage/settings.toml", "schema_version=1\n[reader]\nfullscreen_reading=false\noriginal_epub=true\n");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "multi-part.epub", root / "Books/long.epub");
        ReaderApp app(root.string(), "original-library", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        opened(app, "Books/long.epub"); driver.present(); driver.complete_content();
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library && app.cache_usage().chapter_stream != 0);
        assert(app.prepare_usb_transfer() && app.cache_usage().chapter_stream == 0);
    }
}

void run_bookmark_checks(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    for (const bool async : {false, true}) {
        const auto root = card / (async ? "BookmarksAsync" : "BookmarksSync");
        const std::string book = "Books/long.epub";
        fs::create_directories(root / "PicoPage");
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "long-chapter.epub", root / book);
        const auto marks = root / (book + ".picopage/bookmarks.json");
        const auto progress = root / (book + ".picopage/progress.json");
        FileStore store(root.string());
        const auto ribbon = [](const ReaderApp& app) { return app.canvas().pixel(634, 10) == 1; };
        const auto step = [](Driver& driver, Input key) {
            driver.key(key);
            if (driver.app.pending_frame()) driver.present();
            driver.complete_content();
        };
        const auto tools = [](Driver& driver) {
            driver.tap(342, 500); driver.present(); assert(driver.app.view() == View::Tools);
        };
        const auto bookmark_list = [&](Driver& driver) {
            tools(driver);
            driver.tap(Control::Contents); driver.present(); assert(driver.app.view() == View::Contents);
            driver.tap(Control::ContentsBookmarks); driver.present(); assert(driver.app.view() == View::Contents);
        };
        {
            const auto reflow = card / (async ? "ReflowAsync" : "ReflowSync");
            fs::create_directories(reflow / "Books");
            fs::copy_file(fixtures / "long-chapter.epub", reflow / book);
            const auto config = reflow / "PicoPage/settings.toml";
            write(config, "schema_version=1\n[reader]\noriginal_epub=false\nfont_size_px=48\n");
            {
                ReaderApp app(reflow.string(), "bookmarks", async, async); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                for (int page = 1; page <= 5; ++page) {
                    if (page > 1) step(driver, Input::K3);
                    if (page == 1 || page == 2 || page == 5) {
                        tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
                        driver.close(); driver.present();
                    }
                }
                for (int i = 0; i < 4; ++i) step(driver, Input::K1);
            }
            write(config, "schema_version=1\n[reader]\noriginal_epub=false\nfont_size_px=38\n");
            ReaderApp app(reflow.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            FileStore reflow_store(reflow.string());
            const auto identity = app.saved_record()->book_id;
            const auto before = reflow_store.load_bookmarks(book, identity, "epub-native-v1");
            assert(before.bookmarks.size() == 3 && before.bookmarks.front().anchor == app.saved_record()->anchor);
            tools(driver);
            graphics::Font font;
            assert(font.open_fallback() && font.set_pixel_size(20));
            graphics::Canvas expected(100, 30);
            const std::u32string_view label = U"删 2 个";
            int width = 0;
            for (auto c : label) width += font.advance(c);
            int above = 0, rows = 0;
            assert(font.ink_rows(U'中', above, rows) && rows > 0);
            int x = expected.width() - width;
            for (auto c : label) {
                font.draw(expected, c, x, 14 + above - rows / 2, 1);
                x += font.advance(c);
            }
            for (int y = 0; y < expected.height(); ++y)
                for (int column = expected.width() - width; column < expected.width(); ++column)
                    assert(app.canvas().pixel(548 + column, 57 + y) == expected.pixel(column, y));
            driver.tap(Control::BookmarkToggle); driver.present();
            const auto after = reflow_store.load_bookmarks(book, identity, "epub-native-v1");
            assert(after.bookmarks.size() == 1 && after.bookmarks.front().anchor == before.bookmarks.back().anchor);
        }
        Anchor marked;
        std::string id;
        {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            for (int i = 0; i < 3; ++i) step(driver, Input::K3);
            assert(!ribbon(app) && !fs::exists(marks));
            marked = app.saved_record()->anchor;
            id = app.saved_record()->book_id;
            const auto position = *app.saved_record();
            const auto saved_progress = read(progress);
            tools(driver);
            driver.refresh();
            driver.tap(Control::BookmarkToggle); driver.present();
            assert(app.view() == View::Tools && *app.saved_record() == position && read(progress) == saved_progress);
            auto list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.status == StoreStatus::Ok && list.bookmarks.size() == 1 && list.next_sequence == 2);
            assert(list.bookmarks[0].anchor == marked && !list.bookmarks[0].excerpt.empty());
            assert(!list.bookmarks[0].chapter.empty() && list.bookmarks[0].percent >= 0 && !list.bookmarks[0].created_at);
            driver.close(); driver.present();
            assert(app.view() == View::Reading && ribbon(app));
            step(driver, Input::K3); assert(!ribbon(app));
            step(driver, Input::K1); assert(ribbon(app) && app.saved_record()->anchor == marked);
            for (int i = 0; i < 4; ++i) step(driver, Input::K3);
            assert(app.saved_record()->anchor != marked);

            bookmark_list(driver);
            driver.refresh();
            driver.tap(Control::BookmarkBase);
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == marked && ribbon(app));

            step(driver, Input::K3);
            tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 2 && list.bookmarks[1].sequence == 2);
            driver.close(); driver.present(); step(driver, Input::K1);
            tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 1 && list.bookmarks[0].sequence == 2 && list.next_sequence == 3);
            driver.close(); driver.present(); assert(!ribbon(app));
            tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
            list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.bookmarks.size() == 2 && list.bookmarks[1].sequence == 3 && list.bookmarks[1].anchor == marked);
            if (async) {
                driver.close(); driver.present();
                step(driver, Input::K3);
                driver.key(Input::K3);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_due());
                app.save_progress();
                assert(app.save_busy());
                const auto turned = app.saved_record();
                driver.tap(342, 500);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.view() == View::Tools);
                driver.tap(Control::BookmarkToggle);
                assert(app.status() == "正在保存书签…" && app.save_busy());
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(Control::BookmarkToggle);
                assert(!app.pending_frame() && app.save_busy());
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (app.save_busy() || app.pending_frame()) {
                    app.poll_background();
                    while (app.pending_frame()) app.complete_frame(true);
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(app.status() == "已加书签" && app.view() == View::Tools);
                list = store.load_bookmarks(book, id, "epub-native-v1");
                assert(list.bookmarks.size() == 3 && list.bookmarks[2].sequence == 4);
                const auto stored = store.load_progress(book, id, "epub-native-v1");
                assert(stored.record && app.saved_record() && stored.record->anchor == app.saved_record()->anchor);
                assert(!turned || turned->anchor != marked);
                driver.tap(Control::BookmarkToggle); driver.present();
                assert(store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() == 2);
                driver.tap(Control::BookmarkToggle);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_busy() && app.prepare_usb_transfer() && !app.save_busy());
                assert(store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() == 3);
            }
        }
        if (async) {
            const auto viewer_root = card / "BookmarksViewer";
            fs::create_directories(viewer_root / "PicoPage");
            fs::create_directories(viewer_root / "Books");
            fs::copy_file(fixtures / "image-flow.epub", viewer_root / "Books/images.epub");
            use_unified_footer_layout(viewer_root);
            ReaderApp app(viewer_root.string(), "bookmarks", true, true); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Books/images.epub"); driver.present();
            assert(!ribbon(app));
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            driver.tap(Control::Dismiss);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Reading && app.save_busy());
            const auto page_pixels = app.canvas().pixels();
            driver.hold(120, 500);
            assert(app.view() == View::Loading);
            driver.present(); driver.complete_content();
            assert(app.view() == View::Reading && app.canvas().pixels() != page_pixels && !app.save_busy());
            driver.tap(100, 50); driver.present();
            assert(app.view() == View::Reading && ribbon(app));
            FileStore viewer_store(viewer_root.string());
            assert(viewer_store.load_bookmarks("Books/images.epub", app.saved_record()->book_id, "epub-native-v1").bookmarks.size() == 1);
        }
        if (async) {
            const auto image_root = card / "BookmarksProgressive";
            fs::create_directories(image_root / "Books");
            fs::copy_file(fixtures / "image-flow.epub", image_root / "Books/images.epub");
            use_unified_footer_layout(image_root);
            ReaderApp app(image_root.string(), "bookmark-image", true, true); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, "Books/images.epub");
            while (app.pending_frame()) app.complete_frame(true);
            app.save_progress();
            const auto save_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy()) {
                app.poll_background(true);
                assert(std::chrono::steady_clock::now() < save_deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto saved = app.saved_record();
            assert(saved && !ribbon(app) && app.content_busy());
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            driver.close();
            while (app.pending_frame()) app.complete_frame(true);
            bool patched = false;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.save_busy() || app.content_busy() || app.pending_frame()) {
                app.poll_background();
                while (app.pending_frame()) {
                    if (app.pending_frame()->region) {
                        patched = true;
                        assert(app.pending_frame()->purpose == FramePurpose::Overlay && ribbon(app));
                    }
                    app.complete_frame(true);
                }
                assert(app.saved_record() == saved && std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(patched);
            assert(ribbon(app));
            assert(!app.save_due());
            FileStore image_store(image_root.string());
            const auto list = image_store.load_bookmarks("Books/images.epub", saved->book_id, "epub-native-v1");
            assert(list.bookmarks.size() == 1 && list.bookmarks.front().anchor == saved->anchor);
            const auto rendered = app.canvas().pixels();
            const auto decodes = graphics::image_decode_count();
            for (const bool marked : {false, true}) {
                tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
                driver.close(); driver.present();
                assert(ribbon(app) == marked && app.saved_record() == saved && !app.content_busy());
                assert(graphics::image_decode_count() == decodes);
                assert(std::equal(rendered.begin() + 64 * 342, rendered.begin() + 1128 * 342,
                                  app.canvas().pixels().begin() + 64 * 342));
            }
            ContentJob::Request request;
            request.kind = ContentJob::Kind::Open;
            request.root = image_root.string(); request.path = (image_root / "Books/images.epub").string();
            request.relative_path = "Books/images.epub"; request.content_revision = "epub-native-v1";
            ContentJob job(std::move(request));
            assert(job.start()); job.wait();
            assert(job.result.error.empty() && job.result.bookmarks.status == StoreStatus::Ok);
            assert(job.result.bookmarks.bookmarks.size() == 1 && job.result.bookmarks.bookmarks.front().anchor == saved->anchor);
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.save_busy());
            fs::remove(marks); fs::create_directory(marks);
            assert(!app.prepare_usb_transfer() && !app.save_busy());
            assert(app.status() == "书签未删除，请检查 TF 卡后重试" || app.status() == "书签未保存，请检查 TF 卡后重试" ||
                   app.status() == "书签文件已在别处修改，已重新读取，请核对当前书签");
            fs::remove(marks); write(marks, before);
            assert(app.prepare_usb_transfer());
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            fs::remove(marks); fs::create_directory(marks);
            driver.tap(Control::Typography);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Error && !app.save_busy());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.view() != View::Error) {
                app.poll_background();
                while (app.pending_frame()) app.complete_frame(true);
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.status().find("书签") != std::string::npos);
            fs::remove(marks); write(marks, before);
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto count = store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size();
            const auto book_settings = root / (book + ".picopage/settings.toml");
            const bool settings_existed = fs::exists(book_settings);
            const auto settings_before = read(book_settings);
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            driver.tap(Control::Refresh);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.view() == View::Refresh && !app.save_busy());
            driver.tap(Control::RefreshClear);
            assert(!app.save_busy() && store.load_bookmarks(book, id, "epub-native-v1").bookmarks.size() != count);
            while (app.pending_frame()) app.complete_frame(true);
            if (settings_existed) write(book_settings, settings_before); else fs::remove(book_settings);
        }
        if (async) {
            const auto marks_before = read(marks), backup_before = read(marks.string() + ".bak");
            const std::pair<int, View> tabs[] = {{Control::Typography, View::Typography}, {Control::Refresh, View::Refresh}, {Control::Sync, View::Sync}};
            for (const auto& tab : tabs) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-panels", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                tools(driver); driver.tap(Control::BookmarkToggle);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.save_busy());
                driver.tap(tab.first);
                assert(!app.save_busy() && app.view() == tab.second);
                driver.present();
            }
            write(marks, marks_before); write(marks.string() + ".bak", backup_before);
            for (const int tab : {Control::Typography, Control::Refresh}) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-panel-failure", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto settings_path = root / (book + ".picopage/settings.toml");
                const auto settings_before = read(settings_path), marks_before = read(marks);
                const auto temporary = fs::path(marks.string() + ".tmp");
                fs::remove_all(temporary); fs::create_directory(temporary);
                tools(driver); driver.tap(Control::BookmarkToggle);
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(tab);
                assert(app.view() == View::Error && !app.save_busy());
                driver.present();
                assert(app.status().find("书签未") == 0 && read(settings_path) == settings_before && read(marks) == marks_before);
                fs::remove_all(temporary);
            }
            for (const bool show_bookmarks : {false, true}) {
                use_unified_footer_layout(root);
                ReaderApp app(root.string(), "bookmark-contents-failure", true, true); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto temporary = fs::path(marks.string() + ".tmp");
                fs::remove_all(temporary); fs::create_directory(temporary);
                tools(driver); driver.tap(Control::BookmarkToggle);
                while (app.pending_frame()) app.complete_frame(true);
                driver.tap(Control::Contents);
                while (app.pending_frame()) app.complete_frame(true);
                assert(app.view() == View::Contents);
                if (show_bookmarks) {
                    driver.tap(Control::ContentsBookmarks);
                    while (app.pending_frame()) app.complete_frame(true);
                }
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (app.view() != View::Error) {
                    app.poll_background();
                    while (app.pending_frame()) app.complete_frame(true);
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(app.status().find("书签未") == 0);
                fs::remove_all(temporary);
            }
        }
        {
            const auto external_root = card / (async ? "BookmarkExternalAsync" : "BookmarkExternalSync");
            fs::create_directories(external_root / "Books");
            fs::copy_file(fixtures / "long-chapter.epub", external_root / book);
            FileStore external(external_root.string());
            for (const bool adding : {true, false}) {
                use_unified_footer_layout(external_root);
                ReaderApp app(external_root.string(), "bookmark-external", async, async); Driver driver{app};
                assert(app.initialize()); driver.present(); opened(app, book); driver.present();
                const auto identity = app.saved_record()->book_id;
                auto base = external.load_bookmarks(book, identity, "epub-native-v1");
                std::vector<Bookmark> replacement;
                auto next = base.next_sequence;
                if (adding) {
                    Bookmark bookmark; bookmark.sequence = next++; bookmark.anchor = app.saved_record()->anchor;
                    replacement.push_back(bookmark);
                }
                BookmarkList committed;
                assert(external.save_bookmarks(book, identity, "epub-native-v1", base, replacement, next, committed) == StoreStatus::Ok);
                tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
                assert(app.status() == "书签文件已在别处修改，已重新读取，请核对当前书签");
                assert(external.load_bookmarks(book, identity, "epub-native-v1").bookmarks.size() == (adding ? 1u : 0u));
                driver.close(); driver.present();
                assert(ribbon(app) == adding);
            }
        }
        if (async) {
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            const auto before = read(marks);
            const auto temporary = fs::path(marks.string() + ".tmp");
            fs::remove_all(temporary); fs::create_directory(temporary);
            tools(driver); driver.tap(Control::BookmarkToggle);
            while (app.pending_frame()) app.complete_frame(true);
            assert(app.show_power_menu()); driver.present();
            driver.tap(Control::PowerCancel); driver.present();
            fs::remove_all(temporary);
            assert(read(marks) == before && app.view() == View::Tools);
            driver.tap(Control::BookmarkToggle); driver.present();
            assert(app.status() == "已删除本页书签" || app.status() == "已加书签");
            assert(app.prepare_usb_transfer());
        }
        {
            write(root / (book + ".picopage/settings.toml"), "schema_version = 1\n[reader]\nfont_size_px = 30\n");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book); driver.present();
            for (int i = 0; i < 6; ++i) step(driver, Input::K3);
            bookmark_list(driver);
            driver.tap(Control::BookmarkBase + 1);
            if (app.pending_frame()) driver.present();
            driver.complete_content();
            assert(app.view() == View::Reading && app.saved_record()->anchor == marked && ribbon(app));
        }
        const auto original = read(marks);
        {
            write(marks, "{damaged");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book);
            assert(app.status() == "书签文件无法读取，已保留原文件；阅读进度不受影响");
            driver.present();
            bookmark_list(driver);
            driver.tap(300, 578); assert(!app.pending_frame() && app.view() == View::Contents);
            driver.close(); driver.present();
            tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
            assert(app.view() == View::Tools && read(marks) == "{damaged");
            driver.close(); driver.present();
            const auto before = read(progress);
            step(driver, Input::K3);
            assert(read(progress) != before && read(marks) == "{damaged");
        }
        {
            auto foreign = original;
            foreign.replace(foreign.find(id), id.size(), std::string(64, 'f'));
            write(marks, foreign);
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "bookmarks", async, async); Driver driver{app};
            assert(app.initialize()); driver.present(); opened(app, book);
            assert(app.status() == "书签与当前原书不符，未使用；原文件已保留");
            driver.present();
            bookmark_list(driver);
            driver.tap(300, 578); assert(!app.pending_frame() && app.view() == View::Contents);
            driver.close(); driver.present();
            assert(!ribbon(app));
            tools(driver); driver.tap(Control::BookmarkToggle); driver.present();
            assert(read(root / (book + ".picopage/bookmarks.ffffffff.1.json")) == foreign);
            const auto list = store.load_bookmarks(book, id, "epub-native-v1");
            assert(list.status == StoreStatus::Ok && list.bookmarks.size() == 1 && list.bookmarks[0].sequence == 1);
        }
    }
}

}

void run_app_bookmarks_suite(const Context& ctx) {
    run_stream_and_count_checks(ctx);
    run_bookmark_checks(ctx);
}

}
