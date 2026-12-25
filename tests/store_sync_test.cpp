#include "app_test_support.h"

namespace fs = std::filesystem;

static fs::path failing_directory;
static unsigned directory_syncs = 0;
static unsigned fail_from_sync = 0;
static bool fail_file_sync = false;
static bool fail_unlink = false;
static fs::path failed_publication, corrupt_publication, blocked_removal, failed_rollback;

static int checked_rename(const char* from, const char* to) {
    if (failed_publication == from || failed_rollback == from) { errno = EIO; return -1; }
    const int result = rename(from, to);
    if (!result && corrupt_publication == from) std::ofstream(to) << "corrupt";
    return result;
}

static fs::path interrupt_after_removal;
static std::atomic<bool> pause_removal;
static thread_local bool fail_next_read;

static dirent* checked_readdir(DIR* directory) {
    if (fail_next_read) {
        fail_next_read = false;
        errno = EIO;
        return nullptr;
    }
    return readdir(directory);
}

static int checked_unlink(const char* path) {
    if (fail_unlink || blocked_removal == path) { errno = EIO; return -1; }
    const int status = unlink(path);
    if (!status && interrupt_after_removal == path) {
        if (!pause_removal) fail_next_read = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (pause_removal) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
    }
    return status;
}

static int checked_fsync(int fd) {
    struct stat descriptor{}, selected{};
    assert(fstat(fd, &descriptor) == 0);
    if (fail_file_sync && S_ISREG(descriptor.st_mode)) { errno = EIO; return -1; }
    if (!failing_directory.empty() && stat(failing_directory.c_str(), &selected) == 0 &&
        selected.st_dev == descriptor.st_dev && selected.st_ino == descriptor.st_ino) {
        ++directory_syncs;
        if (fail_from_sync && directory_syncs >= fail_from_sync) { errno = EIO; return -1; }
    }
    return fsync(fd);
}

#define readdir checked_readdir
#define unlink checked_unlink
#define fsync checked_fsync
#define rename checked_rename
#include "../firmware/components/reader_store/store.cpp"
#undef rename
#undef fsync
#undef unlink
#undef readdir

static void update_record_retry(const fs::path& root) {
    using namespace pico_page;
    FileStore store(root.string());
    const auto cache = root / "PicoPage/cache";
    const auto record = cache / update::state_cache;
    update::State pending;
    pending.pending_from = "0.1.0";
    pending.pending_to = "0.2.0";
    for (bool fail_rename : {true, false}) {
        for (bool skip : {true, false}) {
            assert(store.save_cache(update::state_cache, update::encode_state(pending)) == StoreStatus::Ok);
            ReaderApp app(root.string());
            app.set_firmware_version(pending.pending_from);
            assert(app.initialize() && app.view() == View::Update);
            app_test::Driver driver{app};
            driver.present();
            const auto tap = [&](int control) {
                driver.tap(control);
                driver.present();
            };
            if (fail_rename) failed_publication = record.string() + ".tmp";
            else {
                failing_directory = cache;
                directory_syncs = 0;
                fail_from_sync = 1;
            }
            tap(skip ? app_detail::Control::UpdateSkip : app_detail::Control::UpdateDismiss);
            assert(app.view() == View::Update);
            if (fail_rename) assert(!fs::exists(record) && fs::exists(failed_publication));
            else assert(directory_syncs == 1 && fs::exists(record));
            failed_publication.clear();
            fail_from_sync = 0;
            failing_directory = cache;
            directory_syncs = 0;
            std::string bytes;
            if (skip) {
                const auto held = cache / "held";
                if (fail_rename) std::ofstream(record) << "replacement";
                else fs::rename(record, held);
                tap(app_detail::Control::UpdateSkip);
                assert(app.view() == View::Update && directory_syncs == 0);
                if (fail_rename) {
                    assert(std::ifstream(record) >> bytes && bytes == "replacement");
                    assert(fs::remove(record));
                } else {
                    assert(!fs::exists(record));
                    fs::rename(held, record);
                }
            }
            tap(skip ? app_detail::Control::UpdateSkip : app_detail::Control::UpdateDismiss);
            assert(app.view() == View::Library && directory_syncs == 1);
            failing_directory.clear();
            directory_syncs = 0;
            update::State saved;
            assert(store.load_cache(update::state_cache, update::state_limit, bytes) == StoreStatus::Ok);
            assert(update::decode_state(bytes, saved) && saved.pending_to.empty() && saved.pending_from.empty());
            assert(saved.skipped == (skip ? pending.pending_to : ""));
        }
    }
}

static void update_after_cache_clear(const fs::path& root) {
    using namespace pico_page;
    enum class Fault { AfterRemoval, Cancel, BeforeRemoval, Replace, Delete, Fresh, FreshReplace };
    const auto record = root / "PicoPage/cache" / update::state_cache;
    const auto manifest = [](const std::string& version) {
        return R"({"manifest":2,"board":"read_pico","layout":"ota7","version":")" + version +
            R"(","published_at":"2026-10-18","url":"https://example.org/app.bin","size":1234,"sha256":")" +
            std::string(64, 'a') + R"(","data_schema":{"progress":2,"config":1},"notes":"test"})";
    };
    for (auto fault : {Fault::AfterRemoval, Fault::Cancel, Fault::BeforeRemoval, Fault::Replace,
                       Fault::Delete, Fault::Fresh, Fault::FreshReplace}) {
        fs::remove_all(root);
        app_test::write(root / "PicoPage/network.toml", provision::network_toml({{{"home", "password123"}, 0}}));
        ReaderApp app(root.string(), "test", false, true);
        app.set_firmware_version("0.1.0");
        app.set_battery(80);
        assert(app.initialize() && app.view() == View::Library);
        app_test::Driver driver{app};
        const auto tap = [&](int control) {
            driver.tap(control);
            if (app.pending_frame()) driver.present();
        };
        const auto check = [&](const std::string& version) {
            tap(app_detail::Control::UpdateCheck);
            const auto request = app.take_update_request();
            assert(request && request->kind == UpdateOperation::Kind::Check);
            app.complete_update(request->id, UpdateFailure::None, 200, manifest(version), "");
            driver.present();
        };
        driver.present();
        tap(app_detail::Control::Settings);
        tap(app_detail::Control::UpdateOpen);
        const bool fresh = fault == Fault::Fresh || fault == Fault::FreshReplace;
        const bool replaced = fault == Fault::Replace || fault == Fault::FreshReplace;
        check(fresh ? "0.1.0" : "0.2.0");
        assert(fs::exists(record));
        if (fresh) tap(app_detail::Control::Back);
        else {
            tap(app_detail::Control::UpdateStart);
            const auto download = app.take_update_request();
            assert(download && download->kind == UpdateOperation::Kind::Download);
            app.complete_update(download->id, UpdateFailure::None, 0, "", "");
            driver.present();
            tap(app_detail::Control::UpdateLater);
        }
        assert(app.view() == View::Settings);
        tap(app_detail::Control::StorageSettings);
        driver.complete_content();
        const bool kept = fault == Fault::BeforeRemoval || fault == Fault::Delete;
        if (kept) blocked_removal = record;
        else interrupt_after_removal = record;
        pause_removal = fault == Fault::Cancel;
        tap(app_detail::Control::ClearCache);
        if (fault == Fault::Cancel) {
            app.poll_background();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (fs::exists(record)) {
                assert(std::chrono::steady_clock::now() < deadline);
                std::this_thread::yield();
            }
            tap(app_detail::Control::Dismiss);
            assert(app.view() == View::StorageSettings && app.status() == "已取消清理，部分缓存可能已删除");
            tap(app_detail::Control::Back);
            tap(app_detail::Control::UpdateOpen);
            assert(app.view() == View::Settings && !app.take_update_request());
            pause_removal = false;
        }
        driver.complete_content();
        assert(fs::exists(record) == kept);
        if (fault != Fault::Cancel) {
            assert(app.view() == View::StorageSettings && app.status() == "缓存未完全清理，请检查 TF 卡");
            tap(app_detail::Control::Back);
        }
        interrupt_after_removal.clear();
        blocked_removal.clear();
        if (replaced) std::ofstream(record) << "external";
        if (fault == Fault::Delete) assert(fs::remove(record));
        tap(app_detail::Control::UpdateOpen);
        const bool external = replaced || fault == Fault::Delete;
        if (fresh) check("0.2.0");
        else {
            driver.tap(app_detail::Control::UpdateRestart);
            const auto install = app.take_power_request();
            assert(install.install && app.prepare_power(install));
            driver.present();
            const auto expected = external ? InstallResult::RecordFailed : InstallResult::Recorded;
            assert(app.complete_install_activation(true) == expected && app.close_power_files());
        }
        if (replaced) assert(app_test::read(record) == "external");
        else if (fault == Fault::Delete) assert(!fs::exists(record));
        else {
            update::State state;
            assert(update::decode_state(app_test::read(record), state) && state.manifest && state.manifest->version == "0.2.0");
            assert(state.pending_from == (fresh ? "" : "0.1.0") && state.pending_to == (fresh ? "" : "0.2.0"));
        }
    }
}

int main() {
    char temporary[] = "/tmp/pico-store-sync-XXXXXX";
    const char* directory = mkdtemp(temporary);
    assert(directory);
    const fs::path root(directory);
    fs::create_directory(root / "ota");
    update_record_retry(root / "ota");
    update_after_cache_clear(root / "clear");
    fs::create_directory(root / "Books");
    std::ofstream(root / "Books/book.epub") << "book";
    pico_page::FileStore store(root.string());
    pico_page::ReadingRecord record{"book", "source-v1", "writer", 1, {"chapter", "node", 0}};
    assert(store.save_progress("Books/book.epub", record).record);

    failing_directory = root / "Books/book.epub.picopage";
    fail_from_sync = 2;
    ++record.local_revision;
    ++record.anchor.offset;
    assert(!store.save_progress("Books/book.epub", record).record);
    assert(store.load_progress("Books/book.epub", "book", "source-v1").record->local_revision == 2);
    assert(!store.save_progress("Books/book.epub", record, pico_page::ProgressSavePolicy::ReuseConfirmed).record);
    assert(!store.save_progress("Books/book.epub", record).record);
    fail_from_sync = 0;
    assert(store.save_progress("Books/book.epub", record).record);

    fail_file_sync = true;
    assert(!store.save_progress("Books/book.epub", record).record);
    fail_file_sync = false;
    assert(store.save_progress("Books/book.epub", record).record);
    fs::remove(root / "Books/book.epub.picopage/progress.json");
    auto backup = store.load_progress("Books/book.epub", "book", "source-v1");
    assert(backup.record && backup.recovered_backup);
    fail_file_sync = true;
    assert(!store.save_progress("Books/book.epub", *backup.record).record);
    fail_file_sync = false;
    assert(store.save_progress("Books/book.epub", *backup.record).record);

    std::ofstream(root / "Books/new.epub") << "new book";
    failing_directory = root / "Books";
    directory_syncs = 0;
    fail_from_sync = 1;
    assert(!store.save_progress("Books/new.epub", record).record);
    assert(fs::is_directory(root / "Books/new.epub.picopage"));
    assert(!store.save_progress("Books/new.epub", record).record);
    fail_from_sync = 0;
    assert(store.save_progress("Books/new.epub", record).record);

    std::string error;
    failing_directory.clear();
    assert(store.save_last_book("Books/book.epub", error) == pico_page::StoreStatus::Ok);
    fail_file_sync = true;
    assert(store.save_last_book("Books/new.epub", error) == pico_page::StoreStatus::IoError);
    fail_file_sync = false;
    assert(store.load_last_book(error) == std::optional<std::string>("Books/book.epub"));
    failing_directory = root / "PicoPage/data";
    directory_syncs = 0;
    fail_from_sync = 2;
    assert(store.save_last_book("Books/new.epub", error) == pico_page::StoreStatus::IoError);
    assert(store.load_last_book(error) == std::optional<std::string>("Books/new.epub"));
    assert(store.save_last_book("Books/new.epub", error) == pico_page::StoreStatus::IoError);
    fail_from_sync = 0;
    assert(store.save_last_book("Books/new.epub", error) == pico_page::StoreStatus::Ok);
    std::ofstream(root / "PicoPage/data/last-book.txt") << "../invalid.epub\n";
    directory_syncs = 0;
    fail_from_sync = 1;
    assert(store.save_last_book("Books/book.epub", error) == pico_page::StoreStatus::IoError);
    fs::remove(root / "PicoPage/data/last-book.txt");
    assert(store.load_last_book(error) == std::optional<std::string>("Books/new.epub"));

    failing_directory.clear();
    fail_from_sync = 0;
    for (const auto* name : {"sync.toml", "network.toml"}) {
        using pico_page::StoreStatus;
        const auto path = root / "PicoPage" / name;
        const fs::path staged = path.string() + ".tmp", previous = path.string() + ".swap";
        assert(store.save_private(name, "old", error) == StoreStatus::Ok);
        failed_publication = staged;
        assert(store.save_private(name, "new", error) == StoreStatus::IoError);
        failed_publication.clear();
        std::string value;
        assert(std::ifstream(path) >> value && value == "old");
        corrupt_publication = staged;
        assert(store.save_private(name, "new", error) == StoreStatus::IoError);
        corrupt_publication.clear();
        assert(std::ifstream(path) >> value && value == "old");
        assert(!fs::exists(previous) && !fs::exists(staged));

        failed_publication = staged;
        failed_rollback = previous;
        assert(store.save_private(name, "new", error) == StoreStatus::IoError);
        failed_publication.clear();
        failed_rollback.clear();
        assert(!fs::exists(path) && std::ifstream(previous) >> value && value == "old");
        assert(store.save_private(name, "other", error) != StoreStatus::Ok);
        assert(std::ifstream(staged) >> value && value == "new");
        assert(store.remove_private(name) == StoreStatus::Ok);
        assert(store.save_private(name, "old", error) == StoreStatus::Ok);

        blocked_removal = previous;
        assert(store.save_private(name, "new", error) == StoreStatus::IoError);
        assert(std::ifstream(path) >> value && value == "new");
        assert(std::ifstream(previous) >> value && value == "old");
        assert(store.remove_private(name) == StoreStatus::IoError && fs::exists(path));
        blocked_removal.clear();
        std::ofstream(staged) << "pending";
        assert(store.remove_private(name) == StoreStatus::Ok);
        assert(!fs::exists(path) && !fs::exists(previous) && !fs::exists(staged));
    }
    auto importing = store.begin_import("Books/unsynced.epub", 9, 0xcbf43926u, error);
    assert(importing && importing->append(0, "123456789", 9, error) == pico_page::StoreStatus::Ok);
    fail_file_sync = true;
    assert(importing->finish(error) == pico_page::StoreStatus::IoError);
    fail_file_sync = false;
    assert(importing->finish(error) == pico_page::StoreStatus::Invalid);
    importing.reset();
    assert(!fs::exists(root / "Books/unsynced.epub"));
    importing = store.begin_import("Books/published.epub", 9, 0xcbf43926u, error);
    assert(importing && importing->append(0, "123456789", 9, error) == pico_page::StoreStatus::Ok);
    failing_directory = root / "Books";
    directory_syncs = 0;
    fail_from_sync = 1;
    assert(importing->finish(error) == pico_page::StoreStatus::IoError);
    importing.reset();
    assert(fs::exists(root / "Books/published.epub"));
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    assert(store.inspect_asset("Books/published.epub", size, crc, error) == pico_page::StoreStatus::Ok);
    assert(size == 9 && crc == 0xcbf43926u);
    assert(!store.begin_import("Books/published.epub", 9, crc, error));

    failing_directory.clear();
    std::ofstream(root / "Books/retry.epub.import.tmp") << "partial";
    fail_unlink = true;
    assert(!store.begin_import("Books/retry.epub", 9, 0xcbf43926u, error));
    assert(error == "staging_cleanup_failed" && fs::exists(root / "Books/retry.epub.import.tmp"));
    fail_unlink = false;
    importing = store.begin_import("Books/retry.epub", 9, 0xcbf43926u, error);
    assert(importing);
    fail_unlink = true;
    assert(importing->cancel(error) == pico_page::StoreStatus::IoError);
    assert(error == "staging_cleanup_failed");
    fail_unlink = false;
    assert(importing->cancel(error) == pico_page::StoreStatus::Ok);
    importing.reset();
    assert(!fs::exists(root / "Books/retry.epub.import.tmp"));
    pico_page::BookSnapshot snapshot;
    assert(store.book_snapshot("Books/book.epub", snapshot) == pico_page::StoreStatus::Ok);
    fail_file_sync = true;
    assert(store.manage_book(snapshot, false, "book", "source-v1") == pico_page::StoreStatus::IoError);
    assert(store.load_progress("Books/book.epub", "book", "source-v1").record);
    fail_file_sync = false;
    assert(store.book_snapshot("Books/book.epub", snapshot) == pico_page::StoreStatus::Ok);
    assert(store.manage_book(snapshot, false, "book", "source-v1") == pico_page::StoreStatus::Ok);
    fs::remove(root / "Books/book.epub.picopage/progress.json");
    assert(store.load_progress("Books/book.epub", "book", "source-v1").status == pico_page::StoreStatus::Cleared);

    fs::remove_all(root);
    std::cout << "store: failed durability remains unacknowledged across retries\n";
}
