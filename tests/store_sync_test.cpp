#include "pico_page/app.h"
#include "pico_page/update.h"

#include <cassert>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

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

static int checked_unlink(const char* path) {
    if (fail_unlink || blocked_removal == path) { errno = EIO; return -1; }
    return unlink(path);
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

#define unlink checked_unlink
#define fsync checked_fsync
#define rename checked_rename
#include "../firmware/components/reader_store/store.cpp"
#undef rename
#undef fsync
#undef unlink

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
            const auto present = [&] {
                assert(app.pending_frame() && app.prepare_frame());
                app.complete_frame(true);
            };
            std::uint64_t sequence = 0;
            const auto tap = [&](int x, int y) {
                app.input({{++sequence, Phase::Begin, Input::TouchCenter}, true, x, y});
                app.input({{sequence, Phase::End, Input::TouchCenter}, true, x, y});
                present();
            };
            present();
            if (fail_rename) failed_publication = record.string() + ".tmp";
            else {
                failing_directory = cache;
                directory_syncs = 0;
                fail_from_sync = 1;
            }
            tap(300, skip ? 1130 : 1020);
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
                tap(500, 1130);
                assert(app.view() == View::Update && directory_syncs == 0);
                if (fail_rename) {
                    assert(std::ifstream(record) >> bytes && bytes == "replacement");
                    assert(fs::remove(record));
                } else {
                    assert(!fs::exists(record));
                    fs::rename(held, record);
                }
            }
            tap(500, 1130);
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

int main() {
    char temporary[] = "/tmp/pico-store-sync-XXXXXX";
    const char* directory = mkdtemp(temporary);
    assert(directory);
    const fs::path root(directory);
    fs::create_directory(root / "ota");
    update_record_retry(root / "ota");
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
