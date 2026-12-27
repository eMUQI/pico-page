#include "app_test_support.h"

namespace pico_page::app_test {

void run_app_covers_suite(const Context& ctx) {
    const fs::path& card = ctx.card;
    const fs::path& fixtures = ctx.fixtures;
    for (const auto* fixture : {"gif-image-cover", "image-cover", "valid"}) {
        const auto home = card / (std::string("CoverDecoderUpgrade-") + fixture);
        fs::create_directories(home / "Books");
        fs::copy_file(fixtures / (std::string(fixture) + ".epub"), home / "Books/book.epub");
        write(home / "PicoPage/settings.toml", "schema_version=1\n[library]\nview='grid'\n");
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        struct stat info{};
        assert(stat((home / "Books/book.epub").c_str(), &info) == 0);
        const auto entry = cover_entry("Books/book.epub", info, kLibraryCoverWidth, kLibraryCoverHeight, true);
        const auto cache = home / "PicoPage/cache" / entry.name;
        const bool has_cover = std::string_view(fixture) != "valid";
        if (has_cover) assert(read(cache).size() == entry.header.size() + entry.bytes);
        else assert(!fs::exists(cache));
        auto obsolete = entry.header;
        obsolete[7] = '3';
        write(cache, obsolete);
        const auto decodes = graphics::image_decode_count();
        if (std::string_view(fixture) == "gif-image-cover") {
            set_chapter_memory_probe([](std::size_t) { return false; });
            {
                use_unified_footer_layout(home);
                ReaderApp app(home.string()); Driver driver{app};
                assert(app.initialize()); driver.present();
            }
            set_chapter_memory_probe(nullptr);
            assert(read(cache) == obsolete && graphics::image_decode_count() == decodes);
        }
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        assert(graphics::image_decode_count() == decodes + (has_cover ? 1 : 0));
        const auto recovered = read(cache);
        if (has_cover) {
            assert(recovered.find(entry.header) == 0);
            assert(recovered.size() == entry.header.size() + entry.bytes);
        } else assert(recovered == obsolete);
        {
            use_unified_footer_layout(home);
            ReaderApp app(home.string()); Driver driver{app};
            assert(app.initialize()); driver.present();
        }
        assert(graphics::image_decode_count() == decodes + (has_cover ? 1 : 0));
        assert(read(cache) == recovered);
    }
    {
        const auto root = card / "CoverWorker";
        fs::create_directories(root / "Books");
        fs::create_directories(root / "PicoPage");
        for (const auto name : {"a.epub", "b.epub"}) fs::copy_file(fixtures / "image-cover.epub", root / "Books" / name);
        for (const bool cancel : {false, true}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "cover-worker", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            driver.tap(Control::LibraryGrid); driver.present();
            assert(app.background_due() && !app.pending_frame());
            app.poll_background(); driver.refresh();
            if (cancel) { driver.tap(Control::Settings); driver.present(); assert(app.view() == View::Settings); }
            const auto before = app.canvas().pixels();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            unsigned frames = 0;
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) { ++frames; driver.present(); }
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (cancel) assert(frames == 0 && app.canvas().pixels() == before);
            else {
                assert(frames == 1 && app.view() == View::Library);
                assert(app.canvas().pixel(60, 250) == 0 && app.canvas().pixel(270, 400) == 5);
            }
        }
    }
    {
        const auto root = card / "CoverWorkerBatch";
        fs::create_directories(root / "Books");
        write(root / "PicoPage/settings.toml",
              "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='grid'\n");
        for (const auto name : {"a.epub", "b.epub", "c.epub"}) fs::copy_file(fixtures / "image-cover.epub", root / "Books" / name);
        FileStore store(root.string());
        for (const auto& [relative, gray] : {std::pair{"Books/b.epub", '\x22'}, std::pair{"Books/c.epub", '\x77'}}) {
            struct stat info{};
            assert(stat((root / relative).c_str(), &info) == 0);
            const auto entry = cover_entry(relative, info, kLibraryCoverWidth, kLibraryCoverHeight, true);
            assert(store.save_cache(entry.name, entry.header, {}, std::string(entry.bytes, gray)) == StoreStatus::Ok);
        }
        for (const bool mixed : {true, false}) {
            ReaderApp app(root.string(), "cover-worker-batch", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            assert(app.canvas().pixel(56, 400) == 15 && app.canvas().pixel(270, 400) == 15 &&
                   app.canvas().pixel(484, 400) == 15);
            const auto decodes = graphics::image_decode_count();
            std::vector<std::uint8_t> first_cover_pixels;
            driver.frame_observer = [&](const Frame&) {
                assert(app.canvas().pixel(270, 400) == 2 && app.canvas().pixel(484, 400) == 7);
                first_cover_pixels.push_back(app.canvas().pixel(56, 400));
            };
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto expected = mixed ? std::vector<std::uint8_t>{15, 5} : std::vector<std::uint8_t>{5};
            assert(first_cover_pixels == expected);
            assert(graphics::image_decode_count() == decodes + (mixed ? 1 : 0));
        }
    }
    {
        const auto root = card / "CoverRetry";
        fs::create_directories(root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", root / "Books/book.epub");
        write(root / "PicoPage/settings.toml", "schema_version=1\n[library]\nview='grid'\n");
        for (const unsigned failures : {0U, 1U, 3U}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp app(root.string(), "cover-retry", true, true); Driver driver{app};
            assert(app.initialize()); driver.present();
            ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryCovers, failures, ContentJob::StartFailure::TaskCreate);
            static std::atomic<bool> refuse_cover_memory{false};
            refuse_cover_memory = failures == 0;
            if (failures == 0) set_chapter_memory_probe([](std::size_t) { return !refuse_cover_memory.exchange(false); });
            const auto decodes = graphics::image_decode_count();
            app.poll_background();
            assert(app.background_due() && !app.pending_frame());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (app.background_due()) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            set_chapter_memory_probe(nullptr);
            assert(app.view() == View::Library && !app.saved_record());
            if (failures < 3) {
                assert(graphics::image_decode_count() == decodes + 1);
                assert(app.canvas().pixel(60, 250) == 0);
            } else {
                assert(graphics::image_decode_count() == decodes);
                assert(app.status() == "封面暂未生成，可继续阅读");
                driver.key(Input::K2); driver.present();
                assert(!app.background_due());
                driver.tap(Control::LibraryList); driver.present();
                driver.complete_content();
                while (app.background_due()) {
                    app.poll_background();
                    if (app.pending_frame()) driver.present();
                    assert(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                assert(graphics::image_decode_count() == decodes + 1);
            }
        }
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
        for (const bool recover : {false, true}) {
            fs::remove_all(root / "PicoPage/cache/covers");
            use_unified_footer_layout(root);
            ReaderApp io_app(root.string(), "cover-io-retry", true, true); Driver io_driver{io_app};
            assert(io_app.initialize()); io_driver.present();
            unreadable_cover = (root / "Books/book.epub").string(); cover_read_attempts = 0; cover_read_failures = recover ? 1 : 3;
            io_app.poll_background();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (io_app.background_due()) {
                io_app.poll_background();
                if (io_app.pending_frame()) io_driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            unreadable_cover.clear();
            if (recover) {
                assert(cover_read_attempts == 2 && cover_read_failures == 0 && io_app.canvas().pixel(60, 250) == 0);
            } else {
                assert(cover_read_attempts == 3 && io_app.status() == "封面暂未生成，可继续阅读");
                assert(!fs::exists(root / "PicoPage/cache/covers") || fs::is_empty(root / "PicoPage/cache/covers"));
                io_driver.key(Input::K2); io_driver.present();
                assert(!io_app.background_due() && cover_read_attempts == 3);
            }
        }
#endif
        fs::remove_all(root / "PicoPage/cache/covers");
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "cover-retry-cancel", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::LibraryCovers, 1, ContentJob::StartFailure::TaskCreate);
        const auto decodes = graphics::image_decode_count();
        app.poll_background();
        assert(app.background_due() && !app.pending_frame());
        driver.tap(Control::Settings); driver.present();
        app.poll_background();
        assert(app.view() == View::Settings && !app.background_due());
        assert(graphics::image_decode_count() == decodes);
    }
    {
        const auto root = card / "CoverWorker";
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "details-worker", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::LibraryGrid); driver.present();
        driver.hold(Control::EntryBase); driver.present();
        assert(app.view() == View::Loading); driver.refresh();
        app.poll_background(); driver.tap(Control::Dismiss); driver.present(); driver.complete_content();
        assert(app.view() == View::Library && !app.saved_record());
        driver.hold(Control::EntryBase); driver.present(); driver.complete_content();
        assert(app.view() == View::BookDetails && !app.saved_record());
        assert(app.canvas().pixel(50, 180) == 0);
        const auto hashes = identity_hash_count();
        driver.tap(Control::DetailOpen); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && app.saved_record());
        assert(identity_hash_count() == hashes);
    }
    {
        const auto root = card / "FolderCards";
        fs::create_directories(root / "Books/Fiction");
        write(root / "PicoPage/settings.toml",
              "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\nview='grid'\n[statistics]\nenabled=false\n");
        ReaderApp app(root.string(), "folder-cards", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.background_due());
        driver.tap(Control::LibraryList); driver.present();
        assert(std::string_view(app.background_state()) == "covers");
        driver.tap(Control::LibraryGrid); driver.present();
        assert(!app.background_due());
        shot("library-folder-card", app);
        for (const auto& [x, y] : {std::pair{90, 0}, std::pair{0, 120}, std::pair{179, 120}, std::pair{90, 239}})
            assert(card_cover_pixel(app, 0, x, y) == 1);
    }
    {
        const auto root = card / "CoverlessMemory";
        fs::create_directories(root / "Books");
        write(root / "PicoPage/settings.toml",
              "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\n[statistics]\nenabled=false\n");
        fs::copy_file(fixtures / "valid.epub", root / "Books/plain.epub");
        fs::copy_file(fixtures / "epub3-missing-cover.epub", root / "Books/broken.epub");
        fs::copy_file(fixtures / "sample.txt", root / "Books/read.txt");
        ReaderApp app(root.string(), "coverless-memory", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto drain = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (app.background_due()) {
                app.poll_background(); app.background_step();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        drain();
        assert(app.open_book("Books/read.txt")); driver.present(); driver.complete_content(); drain();
        assert(app.view() == View::Reading);
        const auto opens = epub_open_count();
        driver.tap(342, 500); driver.present();
        driver.tap(Control::Library); driver.present(); driver.complete_content(); drain();
        assert(app.view() == View::Library && epub_open_count() == opens);
    }
}

}
