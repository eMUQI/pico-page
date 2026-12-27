#include "app_test_support.h"

namespace pico_page::app_test {

namespace {

static void lock_screen_toc_continuation_test(const fs::path& root, const fs::path& fixtures) {
    constexpr auto book = "Books/split.epub";
    fs::create_directories(root / "Books");
    fs::copy_file(fixtures / "toc-continuation.epub", root / book);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='cover'\n");
    use_unified_footer_layout(root);

    const auto sleep_title = [&] {
        ReaderApp app(root.string(), "toc-sleep", true, true);
        Driver driver{app};
        assert(app.initialize());
        driver.present();
        opened(app, book);
        driver.present();
        driver.complete_content();
        assert(sleep_frame(app) && app.view() == View::Sleeping);
        driver.present();
        const auto& canvas = app.canvas();
        std::vector<std::uint8_t> pixels;
        for (int y = 1060; y < 1106; ++y)
            for (int x = 360; x < 652; ++x) pixels.push_back(canvas.pixel(x, y));
        return pixels;
    };
    const auto first_title = sleep_title();
    assert(std::any_of(first_title.begin(), first_title.end(), [](auto pixel) { return pixel == 15; }));
    EpubDocument document;
    std::string error;
    assert(document.open((root / book).string(), error));
    Chapter part;
    assert(document.load_chapter(0, part, error, ChapterLoad::Reading, 1));
    std::uint32_t offset = 0;
    Anchor start;
    assert(part.anchor_at(0, start) && !part.fragment_offset("child", offset));
    const FileStore store(root.string());
    assert(store.save_progress(book, {document.metadata().book_id, "epub-native-v1", "fixture", 1, start}).status == StoreStatus::Ok);
    assert(store.clear_cache() == StoreStatus::Ok);
    assert(sleep_title() == first_title);

    ContentCacheEntry cached;
    assert(load_content(store, document, 0, part, error, ChapterLoad::Reading, 1, {}, &cached));
    assert(save_content_cache(store, cached) == StoreStatus::Ok);
    assert(sleep_title() == first_title);

    const auto without_context = cached.bytes.substr(0, cached.bytes.size() - 36);
    assert(store.save_cache(cached.name, without_context + md5_hex(without_context)) == StoreStatus::Ok);
    assert(sleep_title() == first_title);
}

static void lock_screen_test(const fs::path& root, const fs::path& fixtures) {
    std::vector<std::uint8_t> encoded;
    std::string detail;
    assert(EpubDocument::read_cover((fixtures / "image-cover.epub").string(), encoded, detail));
    const std::string png(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    {
        const auto card = root / "SelectionLayout";
        const std::string long_name = "06-用于验证单行省略且不覆盖保存状态的长文件名.png";
        for (const auto& name : {std::string("01.png"), std::string("02.png"), std::string("03.png"),
                                 std::string("04.png"), std::string("05.png"), long_name})
            write(card / "LockScreens" / name, png);
        use_unified_footer_layout(card);
        ReaderApp app(card.string(), "selection-layout", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        FileStore settings_store(card.string());
        constexpr int cell_controls[] = {Control::SleepFramedCover, Control::SleepReading, Control::SleepSimple, Control::SleepCustom};
        for (int selected = 0; selected < 4; ++selected) {
            if (selected) { driver.tap(cell_controls[selected]); driver.present(); }
            for (int cell = 0; cell < 4; ++cell)
                assert(app.canvas().pixel(102 + cell * 160, 455) == (cell == selected ? 1 : 15));
            constexpr const char* styles[] = {"framed_cover", "reading", "simple", "custom"};
            assert(settings_store.load_settings().settings.sleep_screen == styles[selected]);
        }
        const auto overlay_off = app.canvas().pixels();
        driver.tap(Control::SleepOverlay); driver.present();
        assert(app.canvas().pixels() != overlay_off && settings_store.load_settings().settings.sleep_overlay);
        driver.refresh();
        driver.tap(Control::SleepOverlay); driver.present(); assert(app.canvas().pixels() == overlay_off);
        driver.tap(Control::SleepOverlay); driver.present(); driver.tap(Control::Back); driver.present();
        assert(settings_store.load_settings().settings.sleep_screen == "custom" && settings_store.load_settings().settings.sleep_overlay);
        driver.tap(Control::PowerSettings); driver.present(); driver.tap(Control::SleepChoose); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreens);
        for (int selected = 0; selected < 6; ++selected) {
            driver.tap(Control::LockScreenBase + selected); driver.present();
            for (int row = 0; row < 6; ++row)
                assert(choice_marked(app, Control::LockScreenBase + row) == (row == selected));
            const char* const names[] = {"01.png", "02.png", "03.png", "04.png", "05.png", long_name.c_str()};
            assert(settings_store.load_settings().settings.sleep_image == names[selected]);
        }
        driver.refresh(); driver.tap(300, 1000); assert(!app.pending_frame());
        assert(settings_store.load_settings().settings.sleep_image == long_name);
    }
    write(root / "LockScreens/01.png", png);
    write(root / "LockScreens/02.PNG", png);
    write(root / "LockScreens/._ignored.png", png);
    write(root / "LockScreens/sub/hidden.png", png);
    fs::create_symlink(root / "LockScreens/01.png", root / "LockScreens/link.png");
    FileStore store(root.string());
    std::vector<std::string> names;
    assert(store.lock_screen_files(names) == StoreStatus::Ok &&
           names == std::vector<std::string>({"01.png", "02.PNG"}));
    assert(!valid_lock_screen_name("../outside.png") && !valid_lock_screen_name(".hidden.png"));
    assert(!valid_lock_screen_name(std::string("a\0.png", 6)));
    assert(store.read_lock_screen("link.png", encoded) == StoreStatus::UnsafePath);
    auto run = [&](bool sleeping, const std::string& name = std::string(), const std::string& shown = std::string(), bool overlay = false) {
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
        request.sleep_image = name; request.lock_screen_prepare = !sleeping; request.preview = sleeping;
        request.lock_screen_shown = shown;
        request.sleep_overlay = overlay;
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        return std::move(job.result);
    };
    auto cold = run(true);
    assert(cold.image && cold.cache_finished && cold.error.empty() && store.last_lock_screen().empty());
    auto first = run(false);
    assert(first.cache_finished && first.lock_screen == "01.png" && !first.image);
    assert(store.last_lock_screen().empty());
    auto ready = run(true);
    assert(ready.image && ready.image->width() == 684 && ready.image->height() == 1216);
    assert(store.last_lock_screen().empty());
    assert(store.save_lock_screen(ready.lock_screen) == StoreStatus::Ok);
    const auto cache_path = root / "PicoPage/cache/lockscreens/current";
    auto damaged_cache = read(cache_path);
    damaged_cache[damaged_cache.size() - 33] ^= 1;
    write(cache_path, damaged_cache);
    const auto before_repair = graphics::image_decode_count();
    assert(run(true, "01.png").image && graphics::image_decode_count() == before_repair + 1);
    assert(run(false, "01.png").cache_finished && run(true, "01.png").image);
    assert(run(false).lock_screen == "02.PNG");
    auto second = run(true);
    assert(second.image && second.lock_screen == "02.PNG" && store.last_lock_screen() == "01.png");
    fs::create_directory(root / "PicoPage/data/last-lock-screen.txt.tmp");
    const auto unsaved = run(false, "", second.lock_screen);
    assert(!unsaved.cursor_saved && unsaved.lock_screen == "01.png" && store.last_lock_screen() == "01.png");
    fs::remove(root / "PicoPage/data/last-lock-screen.txt.tmp");
    const auto recorded = run(false, "", second.lock_screen);
    assert(recorded.cursor_saved && recorded.lock_screen == "01.png" && store.last_lock_screen() == "02.PNG");
    assert(std::distance(fs::directory_iterator(cache_path.parent_path()), fs::directory_iterator{}) == 1);
    assert(store.clear_cache() == StoreStatus::Ok && store.last_lock_screen() == "02.PNG");
    assert(run(true, "01.png").image);
    assert(run(false, "01.png").cache_finished);
    assert(run(true, "01.png").image && store.last_lock_screen() == "02.PNG");
    const auto original_time = fs::last_write_time(root / "LockScreens/01.png");
    write(root / "LockScreens/01.png", std::string(png.size(), 'x'));
    fs::last_write_time(root / "LockScreens/01.png", original_time);
    assert(!run(true, "01.png").image);
    write(root / "LockScreens/01.png", png);
    fs::last_write_time(root / "LockScreens/01.png", original_time);
    assert(run(true, "01.png").image);
    write(root / "LockScreens/01.png", "broken PNG");
    assert(!run(true, "01.png").image && !run(false, "01.png").cache_finished);
    fs::remove(root / "LockScreens/01.png");
    assert(!run(true, "01.png").image);
    write(root / "LockScreens/01.png", png);
    write(root / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='01.png'\n");
    auto snapshot = store.settings_snapshot();
    assert(snapshot.config.diagnostics.empty() && snapshot.config.settings.sleep_image == "01.png");
    auto values = snapshot.config.settings; values.sleep_image = "../outside.png";
    assert(store.apply_settings(snapshot, values, false, detail) != StoreStatus::Ok);
    values.sleep_image = "02.PNG";
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok);
    assert(store.load_settings().settings.sleep_image == "02.PNG");
    assert(!store.load_settings().settings.sleep_overlay);
    snapshot = store.settings_snapshot(); values = snapshot.config.settings; values.sleep_overlay = true;
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok && store.load_settings().settings.sleep_overlay);
    snapshot = store.settings_snapshot(); values.sleep_overlay = false;
    assert(store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok && !store.load_settings().settings.sleep_overlay);
    {
        write(root / "LockScreens/alpha.png", std::string(reinterpret_cast<const char*>(kRgbaPng), sizeof(kRgbaPng)));
        write(root / "LockScreens/opaque.png", std::string(reinterpret_cast<const char*>(kOpaqueRgbaPng), sizeof(kOpaqueRgbaPng)));
        {
            assert(store.clear_cache() == StoreStatus::Ok);
            struct rlimit original{}, limited{};
            assert(getrlimit(RLIMIT_NOFILE, &original) == 0);
            limited = original; limited.rlim_cur = std::min<rlim_t>(original.rlim_cur, 64);
            assert(setrlimit(RLIMIT_NOFILE, &limited) == 0);
            std::vector<int> held;
            for (int fd; (fd = ::open("/dev/null", O_RDONLY)) >= 0;) held.push_back(fd);
            assert(held.size() >= 2);
            for (int n = 0; n < 2; ++n) { ::close(held.back()); held.pop_back(); }
            const auto prepared = run(false, "alpha.png");
            assert(setrlimit(RLIMIT_NOFILE, &original) == 0);
            for (int fd : held) ::close(fd);
            assert(prepared.cache_finished && !prepared.image && prepared.error.empty());
        }
        assert(run(false, "alpha.png").cache_finished);
        assert(fs::file_size(cache_path) > 512 * 1024);
        {
            const auto cache_bytes = read(cache_path);
            const auto header = cache_bytes.substr(0, cache_bytes.size() - 684U * 1216 * 2 - 33);
            std::unique_ptr<CacheReader> reader;
            assert(store.open_cache("lockscreens/current", cache_bytes.size(), reader) == StoreStatus::Ok);
            bool alpha = false;
            unsigned checks = 0;
            assert(!read_lock_screen_cache(*reader, header, nullptr, alpha, [&] { return ++checks == 4; }));
            assert(read_lock_screen_cache(*reader, header, nullptr, alpha, {}) && alpha);
            graphics::Canvas output; output.clear(7);
            checks = 0;
            assert(!read_lock_screen_cache(*reader, header, &output, alpha, [&] { return ++checks == 4; }));
            reader.reset();
            std::string layer; bool source_alpha = false;
            const std::vector<std::uint8_t> source(std::begin(kRgbaPng), std::end(kRgbaPng));
            assert(graphics::decode_png_layer(source, 684, 1216, layer, source_alpha, detail));
            graphics::Canvas expected; expected.clear(7);
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            const auto check_overlay = [&](bool cold) {
                ContentJob::Request request;
                request.kind = ContentJob::Kind::LockScreen; request.root = root.string(); request.sleep_image = "alpha.png";
                request.sleep_overlay = true; request.lock_background = std::make_shared<graphics::Canvas>();
                request.lock_background->clear(7); request.lock_cache_limit_for_test = 684 * 2;
                const auto* storage = request.lock_background->data();
                const auto decoded = graphics::image_decode_count();
                ContentJob job(std::move(request)); assert(job.start()); job.wait();
                assert(job.result.image && job.result.cache_finished && job.result.error.empty());
                assert(job.result.image->data() == storage && job.result.image->pixels() == expected.pixels());
                assert(graphics::image_decode_count() == decoded + (cold ? 1 : 0));
            };
            check_overlay(false);
            for (bool truncated : {false, true}) {
                ContentJob::Request request;
                request.kind = ContentJob::Kind::LockScreen; request.root = root.string(); request.sleep_image = "alpha.png";
                request.sleep_overlay = true; request.lock_background = std::make_shared<graphics::Canvas>();
                request.lock_background->clear(7);
                request.lock_cache_validated_for_test = [&] {
                    auto changed = cache_bytes;
                    if (truncated) changed.resize(changed.size() - 1);
                    else changed.back() ^= 1;
                    write(cache_path, changed);
                };
                const auto decoded = graphics::image_decode_count();
                ContentJob failed(std::move(request)); assert(failed.start()); failed.wait();
                assert(!failed.result.image && !failed.result.cache_finished && failed.result.retryable_failure());
                assert(failed.result.error.find("缓存读取失败") != std::string::npos);
                assert(graphics::image_decode_count() == decoded);
                write(cache_path, cache_bytes);
            }
            for (int failure = 0; failure < 5; ++failure) {
                auto damaged = cache_bytes;
                if (failure == 0) damaged[header.size() + 10000] ^= 1;
                if (failure == 1) damaged.back() ^= 1;
                if (failure == 2) damaged.resize(damaged.size() - 9);
                if (failure == 3) damaged[header.size()] = 'Z';
                if (failure == 4) damaged[0] = 'X';
                write(cache_path, damaged);
                check_overlay(true);
            }
            check_overlay(false);
        }
        {
            ContentJob::Request blocked;
            blocked.kind = ContentJob::Kind::LockScreen; blocked.root = root.string(); blocked.sleep_image = "alpha.png";
            blocked.lock_canvas_limit_for_test = 342 * 1216 - 1;
            const auto before = graphics::image_decode_count();
            ContentJob refused(std::move(blocked)); assert(refused.start()); refused.wait();
            assert(refused.result.cache_finished && refused.result.retryable_failure() && !refused.result.image);
            assert(!refused.result.error.empty() && graphics::image_decode_count() == before);
        }
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
        request.sleep_image = "opaque.png"; request.lock_cache_limit_for_test = 512 * 1024;
        const auto decoded = graphics::image_decode_count();
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        assert(job.result.image && job.result.cache_finished && job.result.error.empty());
        assert(graphics::image_decode_count() == decoded + 1 && fs::file_size(cache_path) < 512 * 1024);
        graphics::Canvas expected;
        const std::vector<std::uint8_t> opaque(std::begin(kOpaqueRgbaPng), std::end(kOpaqueRgbaPng));
        assert(graphics::render_image(expected, opaque, 0, 0, 684, 1216, detail));
        assert(job.result.image->pixels() == expected.pixels());
        const auto before_hot = graphics::image_decode_count();
        auto hot = run(true, "opaque.png", "", true);
        assert(hot.image && hot.image->pixels() == expected.pixels() && graphics::image_decode_count() == before_hot);
        fs::remove(cache_path);
        assert(run(false, "opaque.png").cache_finished);
        hot = run(true, "opaque.png", "", true);
        assert(hot.image && hot.image->pixels() == expected.pixels() && fs::file_size(cache_path) < 512 * 1024);
        fs::remove(root / "LockScreens/alpha.png"); fs::remove(root / "LockScreens/opaque.png");
    }
    {
        const std::vector<std::uint8_t> source(std::begin(kAdam7Png), std::end(kAdam7Png));
        write(root / "LockScreens/adam7.png", std::string(source.begin(), source.end()));
        std::string layer; bool alpha = false;
        assert(graphics::decode_png_layer(source, 684, 1216, layer, alpha, detail) && alpha);
        for (bool cold : {true, false}) {
            ContentJob::Request request;
            request.kind = ContentJob::Kind::LockScreen; request.root = root.string();
            request.sleep_image = "adam7.png"; request.sleep_overlay = true;
            request.lock_background = std::make_shared<graphics::Canvas>();
            for (int y = 0; y < 1216; ++y) for (int x = 0; x < 684; ++x)
                request.lock_background->pixel(x, y, static_cast<std::uint8_t>((x + y) % 16));
            auto expected = *request.lock_background;
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            const auto decoded = graphics::image_decode_count();
            ContentJob job(std::move(request)); assert(job.start()); job.wait();
            assert(job.result.image && job.result.cache_finished && job.result.image->pixels() == expected.pixels());
            assert(graphics::image_decode_count() == decoded + (cold ? 1 : 0));
        }
        fs::remove(root / "LockScreens/adam7.png");
    }
    {
        const auto rotation_root = root / "DamagedRotation";
        const std::vector<std::uint8_t> source(std::begin(kRgbaPng), std::end(kRgbaPng));
        std::string broken(source.begin(), source.end()); broken.back() ^= 1;
        write(rotation_root / "LockScreens/01-broken.png", broken);
        write(rotation_root / "LockScreens/02.png", std::string(source.begin(), source.end()));
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = rotation_root.string(); request.sleep_overlay = true;
        request.lock_background = std::make_shared<graphics::Canvas>();
        request.lock_background->clear(7);
        auto expected = *request.lock_background;
        std::string layer; bool alpha = false;
        assert(graphics::decode_png_layer(source, 684, 1216, layer, alpha, detail));
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        ContentJob job(std::move(request)); assert(job.start()); job.wait();
        assert(job.result.image && job.result.cache_finished && job.result.lock_screen == "02.png");
        assert(job.result.image->pixels() == expected.pixels());
    }
    {
        const auto overlay_root = root / "Overlay";
        const std::vector<std::uint8_t> rgba(std::begin(kRgbaPng), std::end(kRgbaPng));
        write(overlay_root / "LockScreens/01.png", std::string(reinterpret_cast<const char*>(rgba.data()), rgba.size()));
        write(overlay_root / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='01.png'\nsleep_overlay=true\n");
        use_unified_footer_layout(overlay_root);
        ReaderApp app(overlay_root.string(), "overlay", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        std::string layer, error; bool alpha = false;
        assert(graphics::decode_png_layer(rgba, 684, 1216, layer, alpha, error) && alpha);
        auto original = app.canvas();
        assert(app.begin_sleep()); driver.present();
        const auto feedback = app.canvas().pixels();
        assert(!app.prepare_sleep() && app.sleep_pending());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.canvas().pixels() == feedback);
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending());
        assert(app.cache_usage().cover_pixels == 0);
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(100));
        assert(app.begin_sleep()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep(); driver.present();
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending() && app.cache_usage().cover_pixels == 0);
        const auto decoded = graphics::image_decode_count();
        auto expected = original;
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixels() == expected.pixels() && graphics::image_decode_count() == decoded);
        app.wake(); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(Control::SleepOverlay); driver.present();
        assert(!FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        ContentJob::fail_starts_for_test(ContentJob::Kind::LockScreenPreview, 1, ContentJob::StartFailure::TaskCreate);
        driver.tap(Control::SleepPreview); driver.present(); driver.complete_content();
        assert(app.view() == View::PowerSettings && !FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        driver.tap(Control::SleepPreview); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreenPreview);
        driver.refresh(); driver.tap(Control::Back); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(Control::SleepOverlay); driver.present();
        auto preview_expected = app.canvas();
        assert(graphics::composite_image_layer(preview_expected, layer, 0, 1216));
        const auto before_preview = graphics::image_decode_count();
        driver.tap(Control::SleepPreview); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreenPreview && graphics::image_decode_count() == before_preview);
        assert(std::equal(preview_expected.pixels().begin() + 120 * 342, preview_expected.pixels().begin() + 1048 * 342,
                          app.canvas().pixels().begin() + 120 * 342));
        driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present();
        assert(app.view() == View::Settings && FileStore(overlay_root.string()).load_settings().settings.sleep_overlay);
        for (bool started : {false, true}) {
            use_unified_footer_layout(overlay_root);
            ReaderApp sleeping(overlay_root.string(), "preview-sleep", true, true); Driver sleep_driver{sleeping};
            assert(sleeping.initialize()); sleep_driver.present();
            sleep_driver.tap(Control::Settings); sleep_driver.present(); sleep_driver.tap(Control::PowerSettings); sleep_driver.present();
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreenPreview, std::chrono::seconds(30));
            sleep_driver.tap(Control::SleepPreview); sleep_driver.present();
            if (started) sleeping.poll_background();
            assert(sleeping.view() == View::Loading && sleeping.content_busy());
            assert(sleep_frame(sleeping)); sleep_driver.present();
            sleeping.wake(); sleep_driver.present(); sleeping.poll_background();
            assert(sleeping.view() == View::Settings && !sleeping.content_busy());
            const auto returned = sleeping.canvas().pixels();
            sleeping.poll_background();
            assert(sleeping.view() == View::Settings && sleeping.canvas().pixels() == returned);
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreenPreview, std::chrono::milliseconds{});
        }
        fs::create_directories(overlay_root / "Books");
        fs::copy_file(fixtures / "image-cover.epub", overlay_root / "Books/cover.epub");
        FileStore overlay_store(overlay_root.string());
        auto book_snapshot = overlay_store.settings_snapshot("Books/cover.epub");
        auto book_values = book_snapshot.config.settings; book_values.sleep_overlay = false;
        assert(overlay_store.apply_settings(book_snapshot, book_values, true, error) == StoreStatus::Invalid);
        app.set_battery(75, true);
        opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        original = app.canvas(); expected = original;
        const auto reading_device = footer_pixels(app, 540, 684);
        assert(std::any_of(reading_device.begin(), reading_device.end(), [](auto pixel) { return pixel != 15; }));
        expected.fill_rect(0, 1128, 684, 88, 15);
        assert(graphics::composite_image_layer(expected, layer, 0, 1216));
        assert(app.begin_sleep()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep(); driver.present();
        const auto cancelled_until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < cancelled_until);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.canvas().pixels() == original.pixels() && !app.sleep_pending());
        assert(sleep_frame(app)); driver.present();
        assert(app.canvas().pixels() == expected.pixels());
        app.wake(); driver.present(); driver.complete_content();
        assert(app.view() == View::Reading && footer_pixels(app, 540, 684) == reading_device);
    }
    assert(run(false, "02.PNG").cache_finished);
    {
        const auto rotating = root / "Rotation";
        write(rotating / "LockScreens/00-broken.png", "broken PNG");
        write(rotating / "LockScreens/01.png", png);
        write(rotating / "LockScreens/02.png", png);
        write(rotating / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        FileStore rotating_store(rotating.string());
        use_unified_footer_layout(rotating);
        ReaderApp app(rotating.string(), "rotation", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto settle = [&] {
            while (app.background_due()) {
                app.background_step(); app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        assert(rotating_store.last_lock_screen().empty());
        assert(sleep_frame(app));
        app.complete_frame(false);
        assert(app.view() == View::Error && rotating_store.last_lock_screen().empty());
        app.cancel_sleep(); driver.present(); driver.close(); driver.present();
        assert(sleep_frame(app) && app.view() == View::Sleeping && rotating_store.last_lock_screen().empty());
        driver.present();
        assert(rotating_store.last_lock_screen().empty());
        app.wake(); driver.present(); settle();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(sleep_frame(app)); driver.present(); app.wake(); driver.present();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(sleep_frame(app) && rotating_store.last_lock_screen() == "02.png");
        driver.present(); app.wake(); driver.present(); settle();
        assert(rotating_store.last_lock_screen() == "01.png");
        assert(rotating_store.clear_cache() == StoreStatus::Ok);
        const auto decoded = graphics::image_decode_count();
        assert(sleep_frame(app)); driver.present();
        assert(rotating_store.last_lock_screen() == "01.png" && graphics::image_decode_count() == decoded + 1);
        fs::create_directory(rotating / "PicoPage/data/last-lock-screen.txt.tmp");
        app.wake(); driver.present(); settle(); app.poll_background();
        assert(app.view() == View::Library && !app.pending_frame() && app.status().find("未保存") == std::string::npos);
        assert(rotating_store.last_lock_screen() == "01.png");
        fs::remove(rotating / "PicoPage/data/last-lock-screen.txt.tmp");
        assert(sleep_frame(app) && rotating_store.last_lock_screen() == "02.png");
        driver.present();
    }
    {
        const auto rotating = root / "Rotation";
        use_unified_footer_layout(rotating);
        ReaderApp rebooted(rotating.string(), "rotation-reboot", true, true); Driver driver{rebooted};
        assert(rebooted.initialize()); driver.present();
        assert(FileStore(rotating.string()).last_lock_screen() == "02.png");
        assert(sleep_frame(rebooted)); driver.present(); rebooted.wake(); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (rebooted.background_due()) {
            rebooted.background_step(); rebooted.poll_background();
            if (rebooted.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(FileStore(rotating.string()).last_lock_screen() == "01.png");
    }
    for (const auto* mode : {"cover", "reading", "simple", "custom"}) {
        const auto feedback = root / (std::string("ImmediateFeedback-") + mode);
        write(feedback / "PicoPage/settings.toml", std::string("schema_version=1\n[power]\nsleep_screen='") + mode + "'\n");
        use_unified_footer_layout(feedback);
        ReaderApp app(feedback.string(), "immediate-feedback", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        assert(app.begin_sleep() && app.pending_frame());
        assert(app.view() == View::Library && !app.sleep_pending());
        const auto feedback_pixels = app.canvas().pixels();
        assert(feedback_pixels != original);
        app.poll_background();
        assert(app.canvas().pixels() == feedback_pixels);
        app.cancel_sleep();
        assert(app.canvas().pixels() == feedback_pixels);
        driver.present();
        assert(app.canvas().pixels() == original && !app.pending_frame());
        app.show_error("测试错误。"); driver.present();
        const auto error_pixels = app.canvas().pixels();
        assert(app.begin_sleep()); driver.present();
        app.cancel_sleep(); driver.present();
        assert(app.view() == View::Error && app.canvas().pixels() == error_pixels);
        assert(app.begin_sleep()); driver.present();
        app.show_error("新的测试错误。");
        const auto newer_error = app.canvas().pixels();
        app.cancel_sleep(); driver.present();
        assert(app.canvas().pixels() == newer_error);
    }
    for (int action : {0, 1, 2}) {
        const bool fail_frame = action == 1, open_menu = action == 2;
        const auto waiting = root / (fail_frame ? "WaitFrameFailure" : open_menu ? "WaitPowerMenu" : "WaitCancel");
        write(waiting / "LockScreens/01.png", png);
        write(waiting / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        use_unified_footer_layout(waiting);
        ReaderApp app(waiting.string(), "wait-footer", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        const auto decodes = graphics::image_decode_count();
        assert(app.begin_sleep());
        assert(app.pending_frame() && !app.sleep_pending());
        const auto help = *app.control_bounds_for_test(Control::Help);
        const int notice_top = app.pending_frame()->region->y;
        assert(notice_top < help.y && help.y - notice_top < 12 && notice_top + app.pending_frame()->region->height == 1216);
        assert(std::equal(original.begin(), original.begin() + notice_top * app.canvas().stride(), app.canvas().pixels().begin()));
        for (int x = 36; x < 648; ++x) assert(app.canvas().pixel(x, help.y) == 15 && app.canvas().pixel(x, help.y + help.height - 1) == 15);
        assert(!app.prepare_sleep() && graphics::image_decode_count() == decodes);
        app.poll_background();
        assert(std::string(app.background_state()) != "sleep-cover");
        app.complete_frame(!fail_frame);
        if (!fail_frame) {
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(1500));
            assert(!app.prepare_sleep() && app.sleep_pending());
            ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        app.cancel_sleep();
        assert(!app.sleep_pending());
        if (open_menu) {
            assert(app.show_power_menu());
            assert(app.power_menu_pending());
            pico_page::input::SleepInput suppressed;
            suppressed.begin();
            const auto before_menu = app.canvas().pixels();
            for (const auto kind : {pico_page::platform::EventKind::Touch, pico_page::platform::EventKind::K1,
                                    pico_page::platform::EventKind::K2, pico_page::platform::EventKind::K3}) {
                suppressed.accept({kind, pico_page::platform::EventPhase::Begin, 1, 600, 50});
                suppressed.accept({kind, pico_page::platform::EventPhase::End, 1, 600, 50});
                assert(suppressed.active() && !suppressed.power() && !suppressed.menu());
                assert(app.power_menu_pending() && app.canvas().pixels() == before_menu);
            }
            driver.present();
            while (app.view() != View::PowerMenu) {
                app.poll_background();
                if (app.pending_frame()) driver.present();
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(!app.power_menu_pending());
            suppressed.clear();
            driver.tap(Control::PowerCancel); driver.present();
            assert(app.view() == View::Library && app.canvas().pixels() == original);
        } else if (fail_frame) {
            assert(app.view() == View::Error && app.status().find("屏幕局部更新失败") != std::string::npos);
            const auto error_pixels = app.canvas().pixels();
            driver.present(); app.wake(false);
            assert(app.view() == View::Error && !app.pending_frame() && app.canvas().pixels() == error_pixels);
        } else {
            assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == notice_top &&
                   app.pending_frame()->region->height == 1216 - notice_top);
            driver.present();
            assert(app.view() == View::Library && app.canvas().pixels() == original);
        }
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(FileStore(waiting.string()).last_lock_screen().empty());
    }
#ifdef PICO_PAGE_WRAP_MALLOC_TEST
    {
        const auto waiting = root / "WaitAllocationFailure";
        write(waiting / "LockScreens/01.png", png);
        write(waiting / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        use_unified_footer_layout(waiting);
        ReaderApp app(waiting.string(), "wait-allocation-failure", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto original = app.canvas().pixels();
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds(1500));
        fail_wait_footer_malloc = true;
        assert(app.begin_sleep());
        assert(!app.prepare_sleep() && app.sleep_pending());
        ContentJob::delay_starts_for_test(ContentJob::Kind::LockScreen, std::chrono::milliseconds{});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!failed_wait_footer_mallocs.load()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.view() == View::Library && !app.pending_frame() && app.canvas().pixels() == original);
        app.cancel_sleep(); fail_wait_footer_malloc = false;
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.pending_frame() && app.cache_usage().cover_pixels == 0);
        assert(FileStore(waiting.string()).last_lock_screen().empty());
        const auto decodes = graphics::image_decode_count();
        assert(sleep_frame(app) && app.view() == View::Sleeping);
        assert(graphics::image_decode_count() == decodes + 1);
        driver.present();
    }
#endif
    for (bool slept : {false, true}) {
        const auto blocked = root / (slept ? "CommitFailuresSlept" : "CommitFailuresCancelled");
        write(blocked / "LockScreens/01.png", png);
        write(blocked / "PicoPage/cache/lockscreens", "blocked");
        write(blocked / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\n");
        fs::create_directories(blocked / "PicoPage/data/last-lock-screen.txt.tmp");
        use_unified_footer_layout(blocked);
        ReaderApp app(blocked.string(), "commit-failures", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        const auto decodes = graphics::image_decode_count();
        assert(sleep_frame(app) && app.view() == View::Sleeping && graphics::image_decode_count() == decodes + 1);
        driver.present(); app.wake(slept); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.background_due()) {
            app.background_step(); app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.poll_background();
        assert(app.view() == View::Library && !app.pending_frame());
        assert(app.status().find("未保存") == std::string::npos && app.status().find("简洁屏保") == std::string::npos);
        assert(FileStore(blocked.string()).last_lock_screen().empty());
    }
    for (bool overlay : {false, true}) {
        const auto blocked = root / (overlay ? "AlphaCacheFailure" : "CacheFailure");
        const std::string source = overlay ? std::string(reinterpret_cast<const char*>(kRgbaPng), sizeof(kRgbaPng)) : png;
        write(blocked / "LockScreens/01.png", source);
        write(blocked / "PicoPage/cache/lockscreens", "blocked");
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreen; request.root = blocked.string(); request.preview = true;
        request.sleep_overlay = overlay;
        if (overlay) request.lock_background = std::make_shared<graphics::Canvas>();
        ContentJob job(request); assert(job.start()); job.wait();
        assert(job.result.image && !job.result.cache_finished && job.result.retryable_failure());
        assert(job.result.error.find("缓存未保存") != std::string::npos);
        if (overlay) {
            std::string layer; bool alpha = false;
            assert(graphics::decode_png_layer(std::vector<std::uint8_t>(source.begin(), source.end()), 684, 1216, layer, alpha, detail) && alpha);
            graphics::Canvas expected;
            assert(graphics::composite_image_layer(expected, layer, 0, 1216));
            assert(job.result.image->pixels() == expected.pixels());
        }
        request.lock_screen_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        const auto decoded = graphics::image_decode_count();
        ContentJob expired(request); assert(expired.start()); expired.wait();
        assert(!expired.result.image && !expired.result.cache_finished && expired.result.retryable_failure());
        assert(graphics::image_decode_count() == decoded);
    }
    {
        const auto resumed = root / "WakeFailure";
        fs::create_directories(resumed / "Books");
        fs::copy_file(fixtures / "image-cover.epub", resumed / "Books/cover.epub");
        write(resumed / "LockScreens/broken.png", "broken PNG");
        write(resumed / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='custom'\nsleep_image='broken.png'\n");
        use_unified_footer_layout(resumed);
        ReaderApp app(resumed.string(), "wake-failure", true, true); Driver driver{app};
        assert(app.initialize()); driver.present(); opened(app, "Books/cover.epub"); driver.present(); driver.complete_content();
        const auto saved = *app.saved_record();
        const auto body = app.canvas().pixels();
        assert(sleep_frame(app)); driver.present();
        assert(FileStore(resumed.string()).clear_cache() == StoreStatus::Ok);
        const auto decodes = graphics::image_decode_count();
        bool notice_seen = false;
        driver.frame_observer = [&](const Frame& frame) {
            if (app.status().find("简洁屏保") != std::string::npos && frame.region && frame.region->y == 1128) {
                assert(app.view() == View::Reading);
                notice_seen = true;
            }
        };
        app.wake(); driver.present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (app.content_busy() || !notice_seen) {
            app.poll_background();
            if (app.pending_frame()) {
                driver.present();
            }
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(app.view() == View::Reading && !app.content_busy());
        driver.frame_observer = {};
        assert(graphics::image_decode_count() > decodes);
        assert(*app.saved_record() == saved);
        assert(std::equal(body.begin(), body.begin() + 1128 * app.canvas().stride(), app.canvas().pixels().begin()));
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        assert(app.view() == View::Library);
        for (int i = 0; i < 2; ++i) {
            assert(sleep_frame(app)); driver.present();
            app.wake(); driver.present(); app.poll_background();
            assert(app.view() == View::Library && !app.content_busy() && *app.saved_record() == saved);
            assert(app.status().find("简洁屏保") != std::string::npos);
            assert(app.pending_frame() && app.pending_frame()->region && app.pending_frame()->region->y == 1144);
            driver.present();
        }
    }
    {
        const auto empty = root / "WakeEmptyLibrary";
        write(empty / "LockScreens/broken.png", "broken PNG");
        write(empty / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[power]\nsleep_screen='custom'\nsleep_image='broken.png'\n");
        ReaderApp app(empty.string(), "wake-empty", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app)); driver.present();
        app.wake(); driver.present(); app.poll_background(); driver.present();
        assert(app.view() == View::Library && app.status().find("简洁屏保") != std::string::npos);
        const auto help = *app.control_bounds_for_test(Control::Help);
        assert(help.y + help.height < 1144);
        driver.tap(342, 1180);
        assert(app.view() == View::Library && !app.pending_frame());
        driver.tap(Control::Help); driver.present();
        assert(app.view() == View::Help);
    }
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "locks", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        ContentJob::fail_starts_for_test(ContentJob::Kind::LockScreen, 1, ContentJob::StartFailure::TaskCreate);
        assert(app.background_due()); app.background_step();
        assert(!app.background_due());
        const auto retry_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app.background_due()) {
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.background_step();
        while (app.background_due()) {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.prepare_sleep() && app.sleep_pending());
        app.cancel_sleep();
        while (std::string(app.background_state()) == "sleep-cover") {
            app.poll_background();
            assert(std::chrono::steady_clock::now() < retry_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.sleep_pending() && app.view() == View::Library && app.cache_usage().cover_pixels == 0);
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        auto expected = run(true, "02.PNG"); assert(expected.image);
        assert(app.canvas().pixels() == expected.image->pixels());
        app.wake(); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings);
        driver.tap(Control::SleepChoose); driver.present(); driver.complete_content();
        assert(app.view() == View::LockScreens); driver.refresh();
        driver.tap(Control::SleepRotation); driver.present(); driver.tap(Control::Back); driver.present();
        assert(store.load_settings().settings.sleep_image.empty());
    }
    {
        const auto switched = root / "CoverSwitch";
        write(switched / "LockScreens/custom.png", png);
        write(switched / "PicoPage/settings.toml", "schema_version=1\n[power]\nsleep_screen='framed_cover'\nsleep_image='custom.png'\n");
        fs::create_directories(switched / "Books");
        fs::copy_file(fixtures / "image-cover.epub", switched / "Books/cover.epub");
        use_unified_footer_layout(switched);
        ReaderApp app(switched.string(), "cover-switch", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app)); driver.present();
        const auto default_sleep_pixels = app.canvas().pixels();
        app.wake(); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        driver.tap(Control::SleepCustom); driver.present();
        driver.tap(Control::Back); driver.present(); driver.tap(Control::Back); driver.present();
        opened(app, "Books/cover.epub"); driver.present();
        driver.complete_content();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present();
        driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
        assert(app.view() == View::PowerSettings);
        const auto prepare_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::string(app.background_state()) != "sleep-cover") {
            app.poll_background();
            if (app.pending_frame()) driver.present();
            app.background_step();
            assert(std::chrono::steady_clock::now() < prepare_deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        driver.tap(Control::SleepFramedCover); driver.present();
        assert(app.view() == View::PowerSettings);
        assert(!app.prepare_sleep() && app.sleep_pending());
        assert(sleep_frame(app)); driver.present();
        assert(std::equal(default_sleep_pixels.begin(), default_sleep_pixels.begin() + 1120 * app.canvas().stride(),
                          app.canvas().pixels().begin()));
    }
    for (const bool usb : {true, false}) {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "lock-transfer", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        app.background_step();
        assert(std::string(app.background_state()) == "sleep-cover");
        driver.tap(Control::Import); driver.present();
        assert(app.view() == View::Import);
        driver.tap(usb ? Control::UsbStart : Control::WifiUpload);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            const bool ready = usb ? app.take_usb_transfer_action() == UsbTransferAction::Start :
                                     app.take_portal_action() == PortalAction::Upload;
            if (ready) break;
            app.poll_background();
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(usb ? app.prepare_usb_transfer() : app.prepare_portal());
        if (app.pending_frame()) driver.present();
    }
    for (int i = 0; i < 257; ++i) write(root / "LockScreens" / ("overflow-" + std::to_string(i) + ".png"), png);
    assert(store.lock_screen_files(names) == StoreStatus::Invalid && names.empty());
    fs::remove_all(root / "LockScreens");
    const auto missing = run(false);
    assert(!run(true).image && !missing.cache_finished && !missing.retryable_failure());
    {
        use_unified_footer_layout(root);
        ReaderApp app(root.string(), "empty-locks", true, true); Driver driver{app};
        assert(app.initialize()); driver.present();
        assert(sleep_frame(app) && app.view() == View::Sleeping); driver.present();
        app.wake(); driver.present(); app.poll_background();
        assert(app.view() == View::Library && app.status().find("简洁屏保") != std::string::npos);
        if (app.pending_frame()) driver.present();
        for (const int choice : {Control::SleepFramedCover, Control::SleepReading, Control::SleepSimple}) {
            driver.tap(Control::Settings); driver.present(); driver.tap(Control::PowerSettings); driver.present();
            driver.tap(choice); driver.present();
            assert(sleep_frame(app)); driver.present(); app.wake(); driver.present(); app.poll_background();
            assert(app.view() == View::Settings);
            driver.close(); driver.present(); assert(app.view() == View::Library);
        }
    }
}


}

void run_app_lock_screen_suite(const Context& ctx) {
    lock_screen_toc_continuation_test(ctx.card / "TocContinuation", ctx.fixtures);
    lock_screen_test(ctx.card / "CustomLocks", ctx.fixtures);
}

}
