#include "pico_page/store.h"

#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace pico_page;

#ifndef __THROW
#define __THROW
#endif
static std::string unreadable_path;
extern "C" int lstat(const char* path, struct stat* info) __THROW {
    static const auto system_lstat = reinterpret_cast<int (*)(const char*, struct stat*)>(dlsym(RTLD_NEXT, "lstat"));
    if (unreadable_path == path) { unreadable_path.clear(); errno = EIO; return -1; }
    return system_lstat(path, info);
}

static void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << text;
    assert(output.good());
}

static std::string get(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

static void library_file_tests(const fs::path& root) {
    const FileStore store(root.string());
    const auto language = i18n::Language::SimplifiedChinese;
    const auto record = root / "PicoPage/data/library-move.txt";
    const auto recent = root / "PicoPage/data/recent-books.txt";
    const auto last = root / "PicoPage/data/last-book.txt";
    std::string error;
    put(root / "Books/a.epub", "book a");
    put(root / "Books/a.epub.picopage/bookmarks.json", "marks a");
    put(root / "Books/b.txt", "book b");
    assert(store.create_library_folder("Books/小说") == StoreStatus::Ok);
    assert(store.create_library_folder("Books/小说") == StoreStatus::NameInUse);
    for (const auto* name : {"", ".hidden", "a/b", "a:b", "tail.", "tail ", "x.picopage", "tab\t"}) assert(!valid_library_name(name));
    assert(valid_library_name("背影 - 朱自清.epub") && !valid_library_name(std::string(241, 'a')));
    assert(store.create_library_folder("Books/a:b") == StoreStatus::UnsafePath);
    assert(store.create_library_folder("PicoPage/x") == StoreStatus::UnsafePath);

    const ReadingRecord progress{"book-a", "revision", "writer", 1, {"chapter", "/body/p[1]", 3}};
    assert(store.save_progress("Books/a.epub", progress).status == StoreStatus::Ok);
    store.save_cache(FileStore::position_cache_name("Books/a.epub"),
                     store.encode_cached_position("Books/a.epub", progress, "第一章", "12%", language));
    assert(store.save_last_book("Books/b.txt", error) == StoreStatus::Ok);
    assert(store.save_last_book("Books/a.epub", error) == StoreStatus::Ok);
    assert(store.move_library_item("Books/a.epub", "Books/小说/甲.epub", language) == StoreStatus::Ok);
    assert(!fs::exists(root / "Books/a.epub") && !fs::exists(root / "Books/a.epub.picopage") && !fs::exists(record));
    assert(get(root / "Books/小说/甲.epub") == "book a" && get(root / "Books/小说/甲.epub.picopage/bookmarks.json") == "marks a");
    assert(store.recalled_position("Books/小说/甲.epub", language) == std::make_pair(std::string("第一章"), std::string("12%")));
    assert(store.load_last_book(error) == std::optional<std::string>("Books/小说/甲.epub"));

    fs::create_directories(root / "Private");
    assert(store.move_library_item("Books/小说/甲.epub", "Private/甲.epub", language) == StoreStatus::Ok);
    assert(store.load_last_book(error) == std::optional<std::string>("Books/b.txt"));
    assert(store.load_recent_books(error).size() == 1 && get(recent).find("Private") == std::string::npos);
    assert(get(root / "Private/甲.epub.picopage/bookmarks.json") == "marks a");
    assert(store.move_library_item("Books/b.txt", "Private/b.txt", language) == StoreStatus::Ok);
    assert(!store.load_last_book(error) && error.empty() && !fs::exists(last) && store.load_recent_books(error).empty());
    assert(store.move_library_item("Private/b.txt", "Books/b.txt", language) == StoreStatus::Ok);
    assert(store.move_library_item("Private/甲.epub", "Books/小说/甲.epub", language) == StoreStatus::Ok);
    assert(store.save_last_book("Books/b.txt", error) == StoreStatus::Ok);
    assert(store.save_last_book("Books/小说/甲.epub", error) == StoreStatus::Ok);
    for (const auto* path : {"Private", "Private/a.txt", "private/a.txt"}) assert(is_private_library_path(path));
    for (const auto* path : {"", "Privately/a.txt", "Books/Private/a.txt"}) assert(!is_private_library_path(path));

    assert(store.move_library_item("Books/小说", "Books/小说/内", language) == StoreStatus::Invalid);
    assert(store.move_library_item("Books/小说", "Books/读完", language) == StoreStatus::Ok);
    const auto books = store.load_recent_books(error);
    assert(books.size() == 2 && books[0].path == "Books/读完/甲.epub" && books[1].path == "Books/b.txt");
    assert(store.recalled_position("Books/读完/甲.epub", language).second == "12%");
    assert(store.remove_library_item("Books/读完") == StoreStatus::FolderNotEmpty && fs::exists(root / "Books/读完/甲.epub"));

    put(root / "Books/读完/b.txt", "other b");
    assert(store.move_library_item("Books/b.txt", "Books/读完/b.txt", language) == StoreStatus::NameInUse);
    assert(get(root / "Books/读完/b.txt") == "other b" && get(root / "Books/b.txt") == "book b");
    put(root / "Books/c.txt.picopage/progress.json", "kept");
    put(root / "Books/b.txt.picopage/progress.json", "own");
    assert(store.move_library_item("Books/b.txt", "Books/c.txt", language) == StoreStatus::NameInUse);
    assert(get(root / "Books/c.txt.picopage/progress.json") == "kept" && !fs::exists(record));
    put(root / "Books/ 前导空格.txt", "imported");
    assert(store.move_library_item("Books/ 前导空格.txt", "Books/读完/ 前导空格.txt", language) == StoreStatus::Ok);
    assert(store.move_library_item("Books/读完/ 前导空格.txt", "Books/读完/ 改名.txt", language) == StoreStatus::UnsafePath);
    fs::remove(root / "Books/读完/ 前导空格.txt");
    put(root / "Books/unopened.txt", "never opened");
    assert(store.move_library_item("Books/unopened.txt", "Books/c.txt", language) == StoreStatus::NameInUse);
    assert(fs::exists(root / "Books/unopened.txt") && !fs::exists(root / "Books/c.txt") && !fs::exists(record));
    fs::remove(root / "Books/unopened.txt");
    assert(store.move_library_item("Books/b.txt", "Books/b.pdf", language) == StoreStatus::UnsafePath);
    assert(store.move_library_item("Books/b.txt", "Books/没有/b.txt", language) == StoreStatus::Missing);
    for (const auto* companion : {"Books/b.txt.picopage", "Books/读完/d.txt.picopage"}) {
        unreadable_path = (root / companion).string();
        assert(store.move_library_item("Books/b.txt", "Books/读完/d.txt", language) == StoreStatus::IoError);
        assert(unreadable_path.empty());
        assert(get(root / "Books/b.txt") == "book b" && get(root / "Books/b.txt.picopage/progress.json") == "own");
        assert(!fs::exists(root / "Books/读完/d.txt") && !fs::exists(record));
    }

    assert(store.remove_library_item("Books/b.txt") == StoreStatus::Ok);
    assert(!fs::exists(root / "Books/b.txt") && get(root / "Books/b.txt.picopage/progress.json") == "own");
    assert(store.create_library_folder("Books/空") == StoreStatus::Ok && store.remove_library_item("Books/空") == StoreStatus::Ok);
    assert(store.remove_library_item("Books/读完/甲.epub.picopage") == StoreStatus::UnsafePath);

    put(root / "Books/旧书/a.epub.picopage/progress.json", "left");
    put(root / "Books/旧书/a.epub.picopage/bookmarks/one.json", "left");
    put(root / "Books/旧书/._a.epub", "mac");
    put(root / "Books/旧书/.DS_Store", "mac");
    put(root / "Books/旧书/notes.pdf", "mine");
    assert(store.remove_library_item("Books/旧书") == StoreStatus::FolderNotEmpty);
    assert(get(root / "Books/旧书/a.epub.picopage/progress.json") == "left" && fs::exists(root / "Books/旧书/._a.epub"));
    fs::remove(root / "Books/旧书/notes.pdf");
    fs::create_directories(root / "Books/旧书/内");
    assert(store.remove_library_item("Books/旧书") == StoreStatus::FolderNotEmpty && fs::exists(root / "Books/旧书/a.epub.picopage"));
    fs::remove(root / "Books/旧书/内");
    assert(store.remove_library_item("Books/旧书") == StoreStatus::Ok && !fs::exists(root / "Books/旧书"));

    const auto interrupted = [&](bool book_moved, bool companion_moved, const std::string& unreadable = {}) {
        fs::remove_all(root / "Books/x"); fs::remove_all(root / "Books/y");
        put(root / (book_moved ? "Books/y/d.epub" : "Books/x/d.epub"), "book d");
        put(root / (companion_moved ? "Books/y/d.epub.picopage/bookmarks.json" : "Books/x/d.epub.picopage/bookmarks.json"), "marks d");
        fs::create_directories(root / "Books/y");
        put(last, "Books/x/d.epub\n");
        put(recent, "PPRECENT1\n0\tBooks/x/d.epub\n0\tBooks/y/d.epub\n");
        put(record, "PPMOVE1\nBooks/x/d.epub\nBooks/y/d.epub\n");
        if (!unreadable.empty()) {
            unreadable_path = (root / unreadable).string();
            store.finish_library_move();
            assert(unreadable_path.empty() && fs::exists(record));
        }
        store.finish_library_move();
        assert(!fs::exists(record));
        const std::string home = book_moved ? "Books/y/d.epub" : "Books/x/d.epub";
        assert(get(root / home) == "book d" && get(root / (home + ".picopage/bookmarks.json")) == "marks d");
        assert(store.load_last_book(error) == std::optional<std::string>(home));
        assert(store.load_recent_books(error).size() == (book_moved ? 1 : 2) && error.empty());
    };
    interrupted(false, false);
    interrupted(true, false);
    interrupted(true, true);
    for (const auto* path : {"PicoPage/data/library-move.txt", "Books/x/d.epub", "Books/y/d.epub",
                             "Books/x/d.epub.picopage", "Books/y/d.epub.picopage"}) interrupted(true, false, path);
    put(record, "PPMOVE1\n../x\nBooks/y\n");
    store.finish_library_move();
    assert(!fs::exists(record));
    fs::remove_all(root / "Books");
    fs::remove_all(root / "PicoPage");
}

static void key_settings_tests(const fs::path& root) {
    const FileStore store(root.string());
    const auto global = root / "PicoPage/settings.toml";
    put(global, "schema_version = 1\n");
    std::string error;
    auto snapshot = store.settings_snapshot();
    auto values = snapshot.global_settings;
    assert(values.keys == KeySettings{});
    values.font_size_px = 42;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    const auto baseline = get(global);
    assert(baseline.find("[keys]") == std::string::npos);

    snapshot = store.settings_snapshot();
    values.keys[KeyBinding::K2] = KeyAction::Toolbar;
    values.keys[KeyBinding::K3Hold] = KeyAction::Sleep;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    const auto custom = get(global);
    assert(custom.find("[keys]") != std::string::npos && custom.find("k2 = \"toolbar\"") != std::string::npos);
    assert(custom.find("k3_hold = \"sleep\"") != std::string::npos);
    assert(custom.find("k1") == std::string::npos && custom.find("k3 =") == std::string::npos);
    snapshot = store.settings_snapshot();
    assert(snapshot.config.diagnostics.empty() && snapshot.global_settings.keys == values.keys);
    values.keys[KeyBinding::K1] = KeyAction::Sleep;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Invalid && get(global) == custom);
    values.keys = {};
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok && get(global) == baseline);

    const std::string entries = "[keys] # physical buttons\nk1 = 'sleep' # left\nk2 = 7\nk3 = 'none'\n"
                                "k1_hold = 'bookmark'\nk3_hold = 'back'\n";
    put(global, baseline + entries);
    snapshot = store.settings_snapshot();
    values = snapshot.global_settings;
    assert(snapshot.config.diagnostics.empty() && get(global) == baseline + entries && values.font_size_px == 42);
    assert(values.keys.invalid(KeyBinding::K1) && values.keys[KeyBinding::K1] == KeyAction::Previous);
    assert(values.keys.invalid(KeyBinding::K2) && values.keys[KeyBinding::K2] == KeyAction::Refresh);
    assert(values.keys.invalid(KeyBinding::K1Hold) && values.keys[KeyBinding::K1Hold] == KeyAction::None);
    assert(!values.keys.invalid(KeyBinding::K3) && values.keys[KeyBinding::K3] == KeyAction::None);
    assert(!values.keys.invalid(KeyBinding::K3Hold) && values.keys[KeyBinding::K3Hold] == KeyAction::Back);
    values.font_size_px = 44;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    assert(get(global).find(entries) != std::string::npos);
    snapshot = store.settings_snapshot();
    values.keys.set_invalid(KeyBinding::K2, false);
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    assert(get(global).find("k2 =") == std::string::npos && store.load_settings().settings.keys == values.keys);

    const std::string book = "Books/keys.epub";
    put(root / book, "book");
    const auto sidecar = root / (book + ".picopage/settings.toml");
    snapshot = store.settings_snapshot(book);
    values.keys = {};
    assert(store.apply_settings(snapshot, values, true, error) == StoreStatus::Invalid && !fs::exists(sidecar));
    put(sidecar, "schema_version = 1\n[keys]\nk1 = 'home'\n");
    const auto config = store.load_settings(book);
    assert(config.diagnostics.size() == 1 && config.diagnostics.front().field == "keys");
    assert(config.settings.keys == snapshot.global_settings.keys);
    assert(store.apply_settings(store.settings_snapshot(), values, false, error) == StoreStatus::Ok);
    const auto restored = get(global);
    assert(restored.find("[keys]") == std::string::npos && restored.find("# physical buttons") != std::string::npos);
    assert(restored.find("# left") != std::string::npos && store.load_settings().settings.keys == KeySettings{});
}

static void timezone_settings_tests(const fs::path& root) {
    const FileStore store(root.string());
    const auto global = root / "PicoPage/settings.toml";
    const std::string original = "# settings note\nschema_version=1\n[system]\nlanguage = 'en' # language note\n";
    put(global, original);
    auto snapshot = store.settings_snapshot();
    auto values = snapshot.config.settings;
    std::string error;
    assert(snapshot.config.diagnostics.empty() && values.timezone_offset_minutes == 480 && get(global) == original);
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok && get(global) == original);
    values.auto_sleep_minutes = 15;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    assert(get(global).find("timezone = \"UTC+8\"") != std::string::npos);

    const std::string prefix = original + "timezone = ";
    const std::string suffix = " # timezone note\n";
    put(global, prefix + "\"UTC+8\"" + suffix);
    const std::pair<const char*, int> legal[] = {
        {"UTC-12", -720}, {"UTC-11", -660}, {"UTC-10", -600}, {"UTC-9:30", -570},
        {"UTC-9", -540}, {"UTC-8", -480}, {"UTC-7", -420}, {"UTC-6", -360},
        {"UTC-5", -300}, {"UTC-4", -240}, {"UTC-3:30", -210}, {"UTC-3", -180},
        {"UTC-2", -120}, {"UTC-1", -60}, {"UTC+0", 0}, {"UTC+1", 60}, {"UTC+2", 120},
        {"UTC+3", 180}, {"UTC+3:30", 210}, {"UTC+4", 240}, {"UTC+4:30", 270}, {"UTC+5", 300},
        {"UTC+5:30", 330}, {"UTC+5:45", 345}, {"UTC+6", 360}, {"UTC+6:30", 390}, {"UTC+7", 420},
        {"UTC+8", 480}, {"UTC+8:45", 525}, {"UTC+9", 540}, {"UTC+9:30", 570}, {"UTC+10", 600},
        {"UTC+10:30", 630}, {"UTC+11", 660}, {"UTC+12", 720}, {"UTC+12:45", 765}, {"UTC+13", 780}, {"UTC+14", 840},
    };
    for (const auto& [label, minutes] : legal) {
        snapshot = store.settings_snapshot();
        values = snapshot.config.settings;
        values.timezone_offset_minutes = minutes;
        assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
        const auto readback = store.load_settings();
        assert(readback.diagnostics.empty() && readback.settings.timezone_offset_minutes == minutes);
        assert(get(global) == prefix + "\"" + label + "\"" + suffix);
    }
    const std::string valid = get(global);
    for (const auto* invalid : {"'UTC'", "'UTC+08:00'", "'UTC+8:00'", "'UTC-0'", "'UTC+0:00'", "'GMT+8'", "8",
                               "'UTC+15'", "'UTC-13'", "'UTC+4:45'", "'UTC−8'", "' UTC+8'"}) {
        const auto malformed = prefix + invalid + suffix;
        put(global, malformed);
        const auto readback = store.load_settings();
        assert(readback.diagnostics.size() == 1 && readback.diagnostics.front().field == "system.timezone");
        assert(readback.settings.timezone_offset_minutes == 480 && get(global) == malformed);
    }
    put(global, valid);
    snapshot = store.settings_snapshot();
    values = snapshot.config.settings;
    values.timezone_offset_minutes = 1;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Invalid && get(global) == valid);

    const std::string book = "Books/timezone.txt";
    put(root / book, "sample");
    const auto book_settings = root / (book + ".picopage/settings.toml");
    const std::string disallowed = "schema_version = 1\n[system]\ntimezone = 'UTC-12'\n";
    put(book_settings, disallowed);
    const auto book_config = store.load_settings(book);
    assert(book_config.diagnostics.size() == 1 && book_config.diagnostics.front().field == "system");
    assert(book_config.settings.timezone_offset_minutes == 840 && get(book_settings) == disallowed);
    fs::remove(book_settings);
    snapshot = store.settings_snapshot(book);
    values = snapshot.config.settings;
    values.timezone_offset_minutes = -720;
    assert(store.apply_settings(snapshot, values, true, error) == StoreStatus::Invalid && !fs::exists(book_settings));

    const std::string inline_system = "schema_version = 1\nsystem = { language = 'en' } # system note\n"
                                      "[power]\nauto_sleep_minutes = 10 # idle note\n";
    put(global, inline_system);
    snapshot = store.settings_snapshot();
    values = snapshot.config.settings;
    assert(snapshot.config.diagnostics.empty() && values.timezone_offset_minutes == 480);
    values.auto_sleep_minutes = 15;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    assert(get(global) == "schema_version = 1\nsystem = { timezone = \"UTC+8\", language = 'en' } # system note\n"
                          "[power]\nauto_sleep_minutes = 15 # idle note\n");

    put(global, "schema_version = 1\nsystem = { language = 'en', timezone = '''\nUTC+8''' } # system note\n");
    snapshot = store.settings_snapshot();
    values = snapshot.config.settings;
    assert(snapshot.config.diagnostics.empty() && values.timezone_offset_minutes == 480);
    values.timezone_offset_minutes = -570;
    assert(store.apply_settings(snapshot, values, false, error) == StoreStatus::Ok);
    assert(get(global) == "schema_version = 1\nsystem = { language = 'en', timezone = \"UTC-9:30\" } # system note\n");
    assert(store.load_settings().settings.timezone_offset_minutes == -570);
}

static void clock_sync_tests(const fs::path& root) {
    const FileStore store(root.string());
    const auto record = root / "PicoPage/data/last-clock-sync.txt";
    constexpr std::int64_t first = 1704067200, last = 4102444799;
    assert(store.last_clock_sync() == 0);
    for (const auto& bytes : {std::string("1704067199\n"), std::string("4102444800\n"),
                              std::string("1704067200\nextra\n"), std::string(65, '1')}) {
        put(record, bytes);
        assert(store.last_clock_sync() == 0);
    }
    fs::remove(record);
    assert(store.save_clock_sync(first) == StoreStatus::Ok && get(record) == "1704067200\n");
    assert(store.save_clock_sync(last + 1) == StoreStatus::Invalid);
    fs::create_directory(record.string() + ".tmp");
    assert(store.save_clock_sync(last) == StoreStatus::IoError && store.last_clock_sync() == first);
    fs::remove(record.string() + ".tmp");
    assert(store.save_clock_sync(last) == StoreStatus::Ok && get(record) == "4102444799\n");
    put(root / "PicoPage/cache/clock-test", "derived");
    assert(store.clear_cache() == StoreStatus::Ok);
    assert(FileStore(root.string()).last_clock_sync() == last);
    put(record, "corrupt\n");
    assert(store.last_clock_sync() == first);
}

static void bookmark_tests(const fs::path& root, const FileStore& store) {
    const std::string book = "Books/书签.epub", id = "0123456789abcdef", revision = "epub-native-v1";
    const fs::path file = root / (book + ".picopage/bookmarks.json");
    put(root / book, "bookmark epub");
    auto loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Missing && loaded.bookmarks.empty() && loaded.next_sequence == 1);
    assert(!fs::exists(root / (book + ".picopage")));

    Bookmark first{1, {"text/c1.xhtml", "/body/p[2]/text()[1]", 7}, "第一章", "春天来了", 12, {}, {}};
    Bookmark second{2, {"text/c3.xhtml", "/body/p[1]/text()[1]", 0}, "", "", -1, {}, {}};
    BookmarkList committed;
    assert(store.save_bookmarks(book, id, revision, loaded, {first, second}, 3, committed) == StoreStatus::Ok);
    assert(committed.status == StoreStatus::Ok && committed.bookmarks.size() == 2 &&
           committed.source && committed.source->size == get(file).size() && !committed.backup_source);
    const auto two = get(file);
    assert(two.find("created_at") == std::string::npos && two.find("\"next_sequence\":\t\"3\"") != std::string::npos);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Ok && loaded.bookmarks == committed.bookmarks && loaded.next_sequence == 3);

    assert(store.save_bookmarks(book, id, revision, loaded, {second}, 3, committed) == StoreStatus::Ok);
    assert(get(file.string() + ".bak") == two && committed.backup_source && committed.backup_source->size == two.size());
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.bookmarks.size() == 1 && loaded.bookmarks[0] == second && loaded.next_sequence == 3);

    const auto one = get(file);
    Bookmark late = first; late.sequence = 3;
    assert(store.save_bookmarks(book, id, revision, loaded, {late}, 3, committed) == StoreStatus::Invalid);
    assert(store.save_bookmarks(book, id, revision, loaded, {second, first}, 3, committed) == StoreStatus::Invalid);
    assert(store.save_bookmarks(book, id, revision, loaded, {second, second}, 3, committed) == StoreStatus::Invalid);
    Bookmark untimed = first; untimed.created_at = "2026-10-08T12:00:00Z";
    assert(store.save_bookmarks(book, id, revision, loaded, {untimed}, 3, committed) == StoreStatus::Invalid);
    Bookmark control = first; control.excerpt = "line\nbreak";
    assert(store.save_bookmarks(book, id, revision, loaded, {control}, 3, committed) == StoreStatus::Invalid);
    std::vector<Bookmark> full;
    for (std::uint64_t i = 1; i <= kMaxBookmarks + 1; ++i) { auto item = first; item.sequence = i; full.push_back(item); }
    assert(store.save_bookmarks(book, id, revision, loaded, full, kMaxBookmarks + 2, committed) == StoreStatus::Invalid);
    assert(get(file) == one);

    Bookmark timed = first; timed.sequence = 4; timed.created_at = "2026-10-08T12:00:00Z"; timed.time_source = "ntp";
    assert(store.save_bookmarks(book, id, revision, loaded, {second, timed}, 5, committed) == StoreStatus::Ok);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.bookmarks.size() == 2 && loaded.bookmarks[1] == timed);

    const auto current = get(file);
    put(file, current + "\n");
    assert(store.save_bookmarks(book, id, revision, loaded, {}, 5, committed) == StoreStatus::ExternalChange);
    assert(get(file) == current + "\n");
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Ok && loaded.bookmarks.size() == 2);

    put(file, current);
    loaded = store.load_bookmarks(book, id, revision);
    auto edited = current;
    edited[edited.find("春天")] ^= 0x01;
    put(file, edited);
    assert(store.save_bookmarks(book, id, revision, loaded, {}, 5, committed) == StoreStatus::ExternalChange);
    assert(get(file) == edited);
    put(file, current);
    const auto bak = get(file.string() + ".bak");
    put(file.string() + ".bak", bak + " ");
    assert(store.save_bookmarks(book, id, revision, loaded, {}, 5, committed) == StoreStatus::ExternalChange);
    put(file.string() + ".bak", bak);

    put(file, "{damaged");
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Invalid && loaded.bookmarks.empty());
    assert(store.save_bookmarks(book, id, revision, loaded, {first}, 5, committed) == StoreStatus::Invalid);
    assert(get(file) == "{damaged");
    put(file, current);
    assert(store.load_bookmarks(book, id, revision).status == StoreStatus::Ok);

    const auto backup = get(file.string() + ".bak");
    fs::remove(file);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Ok && loaded.recovered_backup && !loaded.source &&
           loaded.backup_source && loaded.backup_source->size == backup.size());
    assert(store.save_bookmarks(book, id, revision, loaded, loaded.bookmarks, loaded.next_sequence, committed) == StoreStatus::Ok);
    assert(get(file.string() + ".bak") == backup);
    put(file, current);

    const auto kept_main = get(file), kept_backup = get(file.string() + ".bak");
    fs::remove(file);
    put(file.string() + ".bak", "{damaged backup");
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Invalid && !loaded.recovered_backup && loaded.bookmarks.empty());
    assert(store.save_bookmarks(book, id, revision, loaded, {first}, 5, committed) == StoreStatus::Invalid);
    assert(!fs::exists(file) && get(file.string() + ".bak") == "{damaged backup");
    put(file, kept_main); put(file.string() + ".bak", kept_backup);

    put(file.string() + ".bak", "{\"schema_version\":2}");
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::UnsupportedVersion && loaded.bookmarks.empty());
    assert(store.save_bookmarks(book, id, revision, loaded, {first}, 5, committed) == StoreStatus::UnsupportedVersion);
    assert(get(file.string() + ".bak") == "{\"schema_version\":2}" && get(file) == kept_main);
    put(file.string() + ".bak", kept_backup);

    put(file.string() + ".bak", "{\"schema_version\":2}");
    loaded = store.load_bookmarks(book, "fedcba9876543210", revision);
    assert(loaded.status == StoreStatus::UnsupportedVersion);
    assert(store.save_bookmarks(book, "fedcba9876543210", revision, loaded, {first}, 5, committed) == StoreStatus::UnsupportedVersion);
    assert(get(file) == kept_main && get(file.string() + ".bak") == "{\"schema_version\":2}");
    put(file.string() + ".bak", kept_backup);

    loaded = store.load_bookmarks(book, id, revision);
    Bookmark literal = first; literal.sequence = 6; literal.excerpt = "printf(\"\\u0000\") \\\\u0000";
    assert(store.save_bookmarks(book, id, revision, loaded, {literal}, 7, committed) == StoreStatus::Ok);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Ok && loaded.bookmarks.size() == 1 && loaded.bookmarks[0] == literal);
    auto escaped = get(file);
    escaped.replace(escaped.find("printf"), 6, "\\u0000");
    put(file, escaped);
    assert(store.load_bookmarks(book, id, revision).status == StoreStatus::Invalid);
    put(file, kept_main); put(file.string() + ".bak", kept_backup);

    put(file, "{\"schema_version\":2}");
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::UnsupportedVersion);
    assert(store.save_bookmarks(book, id, revision, loaded, {}, 1, committed) == StoreStatus::UnsupportedVersion);
    assert(get(file) == "{\"schema_version\":2}");
    put(file, current);

    const std::string other = "fedcba9876543210";
    auto foreign_backup = current;
    foreign_backup.replace(foreign_backup.find(id), id.size(), other);
    put(file.string() + ".bak", foreign_backup);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.status == StoreStatus::Ok);
    assert(store.save_bookmarks(book, id, revision, loaded, {literal}, 7, committed) == StoreStatus::Ok);
    const auto backup_archive = root / (book + ".picopage/bookmarks.fedcba98.1.json");
    assert(get(backup_archive) == foreign_backup && get(file.string() + ".bak") == current);
    loaded = store.load_bookmarks(book, id, revision);
    assert(loaded.bookmarks == std::vector<Bookmark>{literal} && loaded.source == committed.source &&
           loaded.backup_source == committed.backup_source);
    fs::remove(backup_archive);
    put(file, current); put(file.string() + ".bak", kept_backup);

    loaded = store.load_bookmarks(book, other, revision);
    assert(loaded.status == StoreStatus::IdentityMismatch && loaded.bookmarks.empty() && loaded.foreign_book_id == id);
    assert(store.load_bookmarks(book, id, "txt-utf8-v1").status == StoreStatus::IdentityMismatch);
    const auto old_backup = get(file.string() + ".bak");
    assert(store.save_bookmarks(book, other, revision, loaded, {first}, 2, committed) == StoreStatus::Ok);
    const auto archive = root / (book + ".picopage/bookmarks.01234567.1.json");
    assert(get(archive) == current && get(archive.string() + ".bak") == old_backup);
    assert(!fs::exists(file.string() + ".bak"));
    loaded = store.load_bookmarks(book, other, revision);
    assert(loaded.status == StoreStatus::Ok && loaded.bookmarks.size() == 1);
    assert(store.load_bookmarks(book, id, revision).status == StoreStatus::IdentityMismatch);
    const auto replaced = get(file);
    loaded = store.load_bookmarks(book, id, revision);
    assert(store.save_bookmarks(book, id, revision, loaded, {second}, 3, committed) == StoreStatus::Ok);
    assert(get(archive) == current && get(root / (book + ".picopage/bookmarks.fedcba98.1.json")) == replaced);
    loaded = store.load_bookmarks(book, other, revision);
    assert(store.save_bookmarks(book, other, revision, loaded, {}, 1, committed) == StoreStatus::Ok);
    assert(fs::exists(root / (book + ".picopage/bookmarks.01234567.2.json")) && get(archive) == current);

    const auto kept = get(file);
    store.clear_cache();
    assert(get(file) == kept);
    ReadingRecord position{other, revision, "device-a", 1, first.anchor};
    assert(store.save_progress(book, position).record && get(file) == kept);
}

static void dictionary_files_tests(const fs::path& root, const FileStore& store) {
    std::vector<std::string> names;
    bool complete = false;
    std::string path;
    const auto directory = root / "Dictionaries";
    assert(store.dictionary_files(names, complete) == StoreStatus::Missing && names.empty() && !complete);
    put(directory / "English/main.ifo", "metadata");
    put(directory / "中文/词典.ifo.gz", "compressed metadata");
    put(directory / "English/res/hidden.ifo", "resource");
    put(directory / ".hidden/ignored.ifo", "hidden");
    put(directory / "English/main.idx.oft", "ignored cache");
    fs::create_directory_symlink(directory / "English", directory / "linked");
    assert(store.dictionary_files(names, complete) == StoreStatus::Ok && complete);
    assert((names == std::vector<std::string>{"English/main.ifo", "中文/词典.ifo.gz"}));
    assert(store.dictionary_path(names[0], path) == StoreStatus::Ok && path == (directory / names[0]).string());
    assert(store.dictionary_path("linked/main.ifo", path) == StoreStatus::UnsafePath && path.empty());
    assert(store.dictionary_path("../main.ifo", path) == StoreStatus::UnsafePath);
    assert(store.dictionary_path("missing.ifo", path) == StoreStatus::Missing);
    fs::create_symlink(directory / "English/main.ifo", directory / "English/main.idx");
    assert(store.dictionary_path("English/main.ifo", path) == StoreStatus::UnsafePath);
    fs::remove(directory / "English/main.idx");
    fs::create_directory(directory / "English/main.dict.dz");
    assert(store.dictionary_path("English/main.ifo", path) == StoreStatus::UnsafePath);
    fs::remove(directory / "English/main.dict.dz");
    assert(store.dictionary_files(names, complete, [] { return true; }) == StoreStatus::IoError && names.empty() && !complete);
    put(directory / "a/b/c/d/depth4.ifo", "metadata");
    put(directory / "a/b/c/d/e/depth5.ifo", "metadata");
    assert(store.dictionary_files(names, complete) == StoreStatus::Ok && !complete && names.size() == 3);
    assert(std::find(names.begin(), names.end(), "a/b/c/d/depth4.ifo") != names.end());
    fs::remove_all(directory);
    for (unsigned i = 0; i < 33; ++i) put(directory / (std::to_string(i) + ".ifo"), "metadata");
    assert(store.dictionary_files(names, complete) == StoreStatus::Ok && !complete && names.size() == 32);
    fs::remove_all(directory);
    for (unsigned i = 0; i < 257; ++i) fs::create_directories(directory / std::to_string(i));
    assert(store.dictionary_files(names, complete) == StoreStatus::Ok && !complete && names.empty());
    fs::remove_all(directory);
}

int main() {
    char temporary[] = "/tmp/pico-store-XXXXXX";
    const char* directory = mkdtemp(temporary);
    assert(directory);
    const fs::path root(directory);
    FileStore store(root.string());
    const std::string book = "Books/中文.epub";
    const fs::path sidecar = root / (book + ".picopage");
    const fs::path progress = sidecar / "progress.json";
    put(root / book, "original epub");
    ReadingRecord first{"sha256:one", "source-v1", "device-a", 1, {"chapter.xhtml", "/p[1]", 9}};
    auto saved = store.save_progress(book, first);
    assert(saved.status == StoreStatus::Ok && saved.record && *saved.record == first);
    auto loaded = store.load_progress(book, first.book_id, first.content_revision);
    assert(loaded.record && *loaded.record == first);

    const std::string first_bytes = get(progress);
    std::string invalid_text = first_bytes;
    invalid_text.replace(invalid_text.find("chapter.xhtml"), 1, 1, char(0xff));
    put(progress, invalid_text);
    assert(!store.load_progress(book, first.book_id, first.content_revision).record);
    put(progress, first_bytes);
    ReadingRecord second = first;
    second.local_revision = 9007199254740993ULL;
    second.anchor.offset = 15;
    saved = store.save_progress(book, second);
    assert(saved.record && *saved.record == second);
    assert(store.load_progress(book, first.book_id, first.content_revision).record->local_revision == second.local_revision);
    const auto progress_backup = progress.string() + ".bak";
    const auto second_bytes = get(progress);
    constexpr auto reuse_confirmed = ProgressSavePolicy::ReuseConfirmed;
    assert(store.save_progress(book, second, reuse_confirmed).record);
    assert(get(progress) == second_bytes && get(progress_backup) == first_bytes);
    fs::remove(progress_backup);
    assert(store.save_progress(book, second, reuse_confirmed).record && get(progress_backup) == second_bytes);
    put(progress_backup, "{partial");
    assert(store.save_progress(book, second, reuse_confirmed).record && get(progress_backup) == second_bytes);
    put(progress_backup, first_bytes);
    put(progress.string() + ".tmp", first_bytes);
    assert(store.load_progress(book, first.book_id, first.content_revision).record->local_revision == second.local_revision);

    put(progress, "{partial");
    loaded = store.load_progress(book, first.book_id, first.content_revision);
    assert(loaded.recovered_backup && loaded.record && *loaded.record == first);
    fs::remove(progress);
    assert(store.load_progress(book, first.book_id, first.content_revision).recovered_backup);
    assert(store.save_progress(book, first, reuse_confirmed).record);
    loaded = store.load_progress(book, first.book_id, first.content_revision);
    assert(!loaded.recovered_backup && loaded.record && *loaded.record == first);
    assert(store.save_progress(book, second).record);
    assert(get(progress.string() + ".bak") == first_bytes);
    put(progress, "{partial");
    fs::remove(progress.string() + ".bak");
    loaded = store.load_progress(book, first.book_id, first.content_revision);
    assert(!loaded.record && loaded.status == StoreStatus::Invalid);
    put(progress, first_bytes);
    assert(store.load_progress(book, "sha256:other", first.content_revision).status == StoreStatus::IdentityMismatch);
    ReadingRecord other = second;
    other.book_id = "sha256:other";
    assert(!store.save_progress(book, other).record && get(progress) == first_bytes);
    assert(store.archive_foreign_progress(book, first.book_id, first.content_revision) == StoreStatus::Ok && get(progress) == first_bytes);
    auto other_bytes = first_bytes;
    other_bytes.replace(other_bytes.find(first.book_id), first.book_id.size(), other.book_id);
    put(progress_backup, other_bytes);
    for (const auto policy : {ProgressSavePolicy::RequireCommit, reuse_confirmed}) {
        assert(store.save_progress(book, second, policy).status == StoreStatus::IdentityMismatch);
        unreadable_path = progress_backup;
        assert(store.save_progress(book, second, policy).status == StoreStatus::IoError);
        assert(unreadable_path.empty());
        assert(get(progress) == first_bytes && get(progress_backup) == other_bytes);
    }
    fs::remove(progress_backup);
    put(progress.string() + ".bak", first_bytes);
    assert(store.archive_foreign_progress(book, other.book_id, other.content_revision) == StoreStatus::Ok);
    assert(!fs::exists(progress) && !fs::exists(progress.string() + ".bak"));
    std::vector<fs::path> kept;
    for (const auto& item : fs::directory_iterator(progress.parent_path()))
        if (item.path().filename().string().rfind("progress.", 0) == 0 && get(item.path()) == first_bytes) kept.push_back(item.path());
    assert(kept.size() == 2 && store.save_progress(book, other).record);
    for (const auto& file : kept) fs::remove(file);
    fs::remove(progress.string() + ".bak");
    put(progress, first_bytes);

    fs::remove(progress.string() + ".tmp");
    fs::create_directory(progress.string() + ".tmp");
    assert(!store.save_progress(book, second).record && get(progress) == first_bytes);
    fs::remove(progress.string() + ".tmp");
    fs::create_directory(progress.string() + ".bak.tmp");
    assert(!store.save_progress(book, second).record && get(progress) == first_bytes);
    fs::remove(progress.string() + ".bak.tmp");
    fs::create_directory(progress.string() + ".bak");
    assert(!store.save_progress(book, second).record && get(progress) == first_bytes);
    fs::remove(progress.string() + ".bak");

    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_IGN);
        struct rlimit limit {64, 64};
        assert(setrlimit(RLIMIT_FSIZE, &limit) == 0);
        assert(!store.save_progress(book, second).record);
        _exit(0);
    }
    int child_status = 0;
    assert(waitpid(child, &child_status, 0) == child && WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
    assert(get(progress) == first_bytes);

    std::string future = first_bytes;
    const auto schema = future.find("\"schema_version\":1");
    assert(schema != std::string::npos);
    future.replace(schema, 18, "\"schema_version\":2");
    put(progress, future);
    put(progress.string() + ".bak", first_bytes);
    assert(store.load_progress(book, first.book_id, first.content_revision).status == StoreStatus::UnsupportedVersion);
    assert(!store.save_progress(book, second).record && get(progress) == future);
    assert(store.save_progress("../outside.epub", first).status == StoreStatus::UnsafePath);

    const fs::path global = root / "PicoPage/settings.toml";
    const std::string global_text = "# retain this comment\nschema_version=1\n[reader]\nfont='Fonts/custom.ttf'\nfont_size_px=38\nline_height=1.6\n[library]\nroots=['/Books']\n";
    put(global, global_text);
    const auto book_settings = sidecar / "settings.toml";
    const std::string book_settings_text = "schema_version=1\n# book preferences\n[reader]\nfont_size_px=42 # preferred size\n";
    put(book_settings, book_settings_text);
    auto config = store.load_settings(book);
    assert(config.diagnostics.empty());
    assert(config.settings.font == "Fonts/custom.ttf" && config.settings.font_size_px == 42);
    assert(config.settings.library_roots == std::vector<std::string>{"Books"});
    assert(config.settings.paragraph_gap_lines == 0 && config.settings.indent_chars == 2);
    assert(config.settings.original_weight_adjustment == 0 && !config.settings.justify);
    put(global, "schema_version=1\n[library]\nroots=['/private','Shelf','Private/Novels']\n");
    assert(store.load_settings().settings.library_roots == std::vector<std::string>{"Shelf"});
    put(global, "schema_version=1\n[library]\nroots=['Private']\n");
    assert(store.load_settings().settings.library_roots == ReaderSettings{}.library_roots);
    put(global, global_text);
    std::string error;
    auto snapshot = store.settings_snapshot(book);
    auto preview = snapshot.config.settings;
    preview.font_size_px = 44;
    preview.paragraph_gap_lines = 0.6;
    preview.indent_chars = 1;
    preview.original_weight_adjustment = -1;
    preview.justify = true;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
    assert(get(global) == global_text);
    assert(get(book_settings).find("# book preferences") != std::string::npos);
    assert(get(book_settings).find("font_size_px=44 # preferred size") != std::string::npos);
    assert(get(book_settings).find("paragraph_gap_lines = 0.6") != std::string::npos);
    config = store.load_settings(book);
    assert(config.diagnostics.empty() && config.settings.font_size_px == 44);
    assert(config.settings.paragraph_gap_lines == 0.6 && config.settings.indent_chars == 1);
    assert(config.settings.original_weight_adjustment == -1 && config.settings.justify);
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::ExternalChange);

    snapshot = store.settings_snapshot(book);
    const auto applied_book = get(book_settings);
    put(global, global_text + "# external edit\n");
    preview.font_size_px = 46;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::ExternalChange);
    assert(get(book_settings) == applied_book);
    put(global, global_text);
    snapshot = store.settings_snapshot(book);
    fs::create_directory(book_settings.string() + ".tmp");
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::IoError);
    assert(get(book_settings) == applied_book);
    fs::remove(book_settings.string() + ".tmp");
    assert(store.clear_book_settings(snapshot, error) == StoreStatus::Ok);
    config = store.load_settings(book);
    assert(config.diagnostics.empty() && config.settings.font_size_px == 38 && config.settings.indent_chars == 2);
    assert(config.settings.original_weight_adjustment == 0 && !config.settings.justify);
    assert(get(book_settings).find("# preferred size") != std::string::npos);

    const std::string refresh_override = "[display]\nrefresh_preset='fast'\nfast_full_refresh_pages=20\nbalanced_full_refresh_pages=10\n";
    put(book_settings, "schema_version=1\n[reader]\nfont_size_px=38\noriginal_epub=false\n" + refresh_override);
    snapshot = store.settings_snapshot(book);
    assert(snapshot.has_typography_overrides);
    assert(store.clear_book_typography(snapshot, error) == StoreStatus::Ok);
    snapshot = store.settings_snapshot(book);
    assert(!snapshot.has_typography_overrides && !snapshot.config.settings.original_epub);
    assert(get(book_settings).find("font_size_px") == std::string::npos);
    assert(get(book_settings).find(refresh_override) != std::string::npos);
    fs::remove(book_settings);
    snapshot = store.settings_snapshot(book);
    assert(!snapshot.has_typography_overrides);
    assert(store.clear_book_typography(snapshot, error) == StoreStatus::Ok && !fs::exists(book_settings));

    put(book_settings, "schema_version=1\nreader={font_size_px=42}\n");
    snapshot = store.settings_snapshot(book);
    assert(snapshot.config.diagnostics.empty());
    preview = snapshot.config.settings;
    preview.font_size_px = 48;
    const auto inline_settings = get(book_settings);
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    assert(get(book_settings) == inline_settings);
    for (const std::string quote : {"'", "\""}) {
        const std::string original = "schema_version=1\n[reader]\nfont=" + quote +
            "Fonts/old.ttf" + quote + " # font note\n[display]\nrefresh_preset=" + quote +
            "clear" + quote + " # refresh note\n";
        put(book_settings, original);
        snapshot = store.settings_snapshot(book);
        assert(snapshot.config.diagnostics.empty());
        preview = snapshot.config.settings;
        preview.font = "Fonts/new.ttf";
        preview.refresh_preset = "fast";
        assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
        config = store.load_settings(book);
        assert(config.settings.font == "Fonts/new.ttf" && config.settings.refresh_preset == "fast");
        assert(get(book_settings).find(" # font note\n") != std::string::npos);
        assert(get(book_settings).find(" # refresh note\n") != std::string::npos);
        assert(get(global) == global_text);
        put(book_settings, "schema_version=1\n[display]\nrefresh_preset=" + quote + quote + quote +
            "clear" + quote + quote + quote + " # preserved multiline syntax\n");
        snapshot = store.settings_snapshot(book);
        assert(snapshot.config.diagnostics.empty());
        preview = snapshot.config.settings;
        preview.refresh_preset = "fast";
        const auto multiline = get(book_settings);
        assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
        assert(get(book_settings) == multiline);
    }
    put(book_settings, book_settings_text);
    snapshot = store.settings_snapshot(book);
    preview = snapshot.global_settings;
    preview.font_size_px = 40;
    preview.original_weight_adjustment = 1;
    preview.justify = true;
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.font_size_px == 40);
    assert(store.load_settings(book).settings.font_size_px == 42 && get(book_settings) == book_settings_text);
    snapshot = store.settings_snapshot(book);
    assert(snapshot.config.settings.original_weight_adjustment == 1 && snapshot.config.settings.justify);
    preview = snapshot.config.settings;
    preview.font_size_px = 40;
    preview.original_epub = false;
    preview.justify = false;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
    assert(get(book_settings).find("font_size_px") == std::string::npos);
    config = store.load_settings(book);
    assert(config.settings.font_size_px == 40 && !config.settings.original_epub);
    assert(config.settings.original_weight_adjustment == 1 && !config.settings.justify);
    assert(store.load_settings().settings.justify);
    put(global, global_text);
    put(book_settings, book_settings_text);

    snapshot = store.settings_snapshot(book);
    preview = snapshot.config.settings;
    preview.paragraph_gap_lines = 2;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    assert(get(book_settings) == book_settings_text);
    preview = snapshot.config.settings;
    preview.original_weight_adjustment = 2;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    assert(get(book_settings) == book_settings_text);
    put(book_settings, "schema_version=1\n[reader]\njustify=1\n");
    config = store.load_settings(book);
    assert(config.diagnostics.size() == 1 && config.diagnostics.front().field == "reader.justify");
    fs::remove(book_settings);
    snapshot = store.settings_snapshot(book);
    preview = snapshot.config.settings;
    preview.indent_chars = 0;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
    assert(store.load_settings(book).settings.indent_chars == 0);
    put(book_settings, book_settings_text);

    {
        auto state = store.settings_snapshot();
        auto values = state.config.settings; values.library_sort = "name_desc"; values.font_weight = "medium";
        assert(store.apply_settings(state, values, false, error) == StoreStatus::Ok);
        assert(store.load_settings().settings.library_sort == "name_desc");
        assert(store.load_settings().settings.font_weight == "medium");
        state = store.settings_snapshot(book); values = state.config.settings; values.library_sort = "recent";
        assert(store.apply_settings(state, values, true, error) == StoreStatus::Invalid);
        put(global, "schema_version=1\n[reader]\nfont_weight='unsupported'\n");
        assert(!store.load_settings().diagnostics.empty());
        put(global, "schema_version=1\n[library]\nsort='unsupported'\n");
        assert(!store.load_settings().diagnostics.empty());
        put(global, "schema_version=1\n");
        put(root / "Books/recent.epub", "test");
        assert(store.save_last_book(book, error, 1704067200) == StoreStatus::Ok);
        assert(store.save_last_book("Books/recent.epub", error, 0) == StoreStatus::Ok);
        auto recent = store.load_recent_books(error);
        assert(error.empty() && recent.size() == 2 && recent[0].path == "Books/recent.epub" && recent[0].opened_at == 0);
        assert(store.save_last_book(book, error, 1704153600) == StoreStatus::Ok);
        recent = store.load_recent_books(error);
        assert(recent.size() == 2 && recent[0].path == book && recent[0].opened_at == 1704153600);
        const auto record = root / "PicoPage/data/recent-books.txt";
        put(record, "PPRECENT1\n0\t../escape.epub\n");
        assert(store.load_recent_books(error).size() == 2 && error.empty());
        assert(store.save_last_book(book, error, 0) == StoreStatus::Ok);
        fs::create_directory(record.string() + ".tmp");
        const auto before = get(record);
        assert(store.save_last_book(book, error, 1704153600) == StoreStatus::IoError && get(record) == before);
        fs::remove(record.string() + ".tmp");
        fs::remove(root / "Books/recent.epub");
    }
    assert(store.save_last_book(book, error) == StoreStatus::Ok);
    assert(store.load_last_book(error) == std::optional<std::string>(book));
    assert(store.save_last_book("../outside.epub", error) == StoreStatus::UnsafePath);
    assert(store.save_last_book(book, error) == StoreStatus::Ok);
    put(root / "PicoPage/data/last-book.txt", "../outside.epub\n");
    assert(store.load_last_book(error) == std::optional<std::string>(book) && !error.empty());
    assert(store.save_last_book(book, error) == StoreStatus::Ok);
    fs::create_directory(root / "PicoPage/data/last-book.txt.tmp");
    assert(store.save_last_book(book, error) == StoreStatus::IoError);
    fs::remove(root / "PicoPage/data/last-book.txt.tmp");
    put(global, "schema_version=1\n[reader]\nfont='Fonts/new.ttf'\n");
    config = store.load_settings(book);
    assert(config.settings.font == "Fonts/new.ttf" && config.settings.font_size_px == 42);
    const std::string malformed = "schema_version=1\n[reader\nfont_size_px=48\n";
    put(global, malformed);
    config = store.load_settings();
    assert(config.settings.font_size_px == 38 && !config.diagnostics.empty());
    assert(config.diagnostics[0].path == "PicoPage/settings.toml" && get(global) == malformed);
    put(global, "schema_version=1\n[reader]\nfont_size_px='big'\n");
    config = store.load_settings();
    assert(config.settings.font_size_px == 38 && config.diagnostics[0].field == "reader.font_size_px");
    assert(config.settings.auto_sleep_minutes == 10);
    const std::string dictionary_text =
        "schema_version=1\n# dictionary preferences\n[dictionary]\nenabled = [\n"
        "  'English/main.ifo', # first choice\n  \"中文/词典.ifo.gz\",\n] # preserve order note\n";
    put(global, dictionary_text);
    snapshot = store.settings_snapshot();
    assert(snapshot.config.diagnostics.empty());
    assert((snapshot.global_settings.dictionary_enabled == std::vector<std::string>{"English/main.ifo", "中文/词典.ifo.gz"}));
    preview = snapshot.global_settings;
    std::reverse(preview.dictionary_enabled.begin(), preview.dictionary_enabled.end());
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.dictionary_enabled == preview.dictionary_enabled);
    assert(get(global).find("# first choice") != std::string::npos && get(global).find("# preserve order note") != std::string::npos);
    assert(get(global).find("# dictionary preferences") != std::string::npos);
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::ExternalChange);
    snapshot = store.settings_snapshot(book); preview = snapshot.config.settings;
    preview.dictionary_enabled.clear();
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    snapshot = store.settings_snapshot(); preview = snapshot.global_settings;
    preview.dictionary_enabled.clear();
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.dictionary_enabled.empty());
    for (const auto* invalid : {"../outside.ifo", "/outside.ifo", "English/../outside.ifo", "English/.hidden.ifo", "English/word.idx"}) {
        snapshot = store.settings_snapshot(); preview = snapshot.global_settings;
        preview.dictionary_enabled = {invalid};
        assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Invalid);
        assert(store.load_settings().settings.dictionary_enabled.empty());
    }
    snapshot = store.settings_snapshot(); preview = snapshot.global_settings;
    preview.dictionary_enabled = {"English/main.ifo", "English/main.ifo"};
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Invalid);
    preview.dictionary_enabled = {"Missing/main.ifo"};
    fs::create_directory(global.string() + ".tmp");
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::IoError);
    assert(store.load_settings().settings.dictionary_enabled.empty());
    fs::remove(global.string() + ".tmp");
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.dictionary_enabled == preview.dictionary_enabled);
    const std::string wifi_text = "schema_version=1\n# keep network comments\n[network]\nwifi_enabled=false # user switch\n";
    put(global, wifi_text);
    assert(!store.load_settings(book).settings.wifi_enabled);
    snapshot = store.settings_snapshot(); preview = snapshot.global_settings;
    preview.wifi_enabled = true;
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.wifi_enabled);
    assert(get(global).find("wifi_enabled=true # user switch") != std::string::npos);
    snapshot = store.settings_snapshot(book); preview = snapshot.config.settings;
    preview.wifi_enabled = false;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    put(book_settings, "schema_version=1\n[network]\nwifi_enabled=true\n");
    assert(store.load_settings(book).diagnostics[0].field == "network");
    put(book_settings, "schema_version=1\n");
    put(global, "schema_version=1\n[network]\nwifi_enabled='false'\n");
    assert(store.load_settings().diagnostics[0].field == "network.wifi_enabled");
    assert(get(global).find("'false'") != std::string::npos);
    put(global, "schema_version=1\n[power]\nauto_sleep_minutes=0\n");
    assert(store.load_settings().settings.auto_sleep_minutes == 0);
    put(global, "schema_version=1\n[power]\nauto_sleep_minutes=241\n");
    config = store.load_settings();
    assert(config.settings.auto_sleep_minutes == 10 && config.diagnostics[0].field == "power.auto_sleep_minutes");
    put(book_settings, "schema_version=1\n[power]\nauto_sleep_minutes=5\n");
    put(global, "schema_version=1\n");
    config = store.load_settings(book);
    assert(config.settings.auto_sleep_minutes == 10 && config.diagnostics[0].field == "power");
    put(book_settings, "schema_version=1\n");
    put(global, "schema_version=1\n# user comment\n[power]\nauto_sleep_minutes=10 # idle\n");
    snapshot = store.settings_snapshot(); preview = snapshot.config.settings;
    assert(preview.balanced_full_refresh_pages == 55 && preview.fast_full_refresh_pages == 70);
    preview.sleep_screen = "reading"; preview.auto_sleep_minutes = 15;
    preview.fast_full_refresh_pages = 3;
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.sleep_screen == "reading" && store.load_settings().settings.auto_sleep_minutes == 15);
    assert(store.load_settings().settings.fast_full_refresh_pages == 3 && get(global).find("# idle") != std::string::npos);
    const auto reading_sleep = get(global);
    snapshot = store.settings_snapshot(); preview = snapshot.config.settings;
    assert(!preview.fine_text_edges && reading_sleep.find("fine_text_edges") == std::string::npos);
    preview.sleep_hide_book = preview.fine_text_edges = true;
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    snapshot = store.settings_snapshot(); assert(snapshot.config.settings.sleep_hide_book && get(global).find("sleep_hide_book = true") != std::string::npos);
    assert(snapshot.config.settings.fine_text_edges && get(global).find("fine_text_edges = true") != std::string::npos);
    assert(store.load_settings(book).settings.fine_text_edges);
    put(book_settings, "schema_version=1\n[display]\nfine_text_edges=false\n");
    config = store.load_settings(book);
    assert(config.settings.fine_text_edges && config.diagnostics[0].field == "display.fine_text_edges");
    put(book_settings, "schema_version=1\n");
    preview.sleep_hide_book = preview.fine_text_edges = false;
    preview.sleep_screen = ReaderSettings{}.sleep_screen;
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.sleep_screen == ReaderSettings{}.sleep_screen && get(global).find("sleep_screen") == std::string::npos &&
           get(global).find("sleep_hide_book") == std::string::npos && get(global).find("fine_text_edges") == std::string::npos);
    put(global, reading_sleep);
    snapshot = store.settings_snapshot(); preview = snapshot.config.settings;
    preview.library_view = "grid";
    assert(store.apply_settings(snapshot, preview, false, error) == StoreStatus::Ok);
    assert(store.load_settings().settings.library_view == "grid" && get(global).find("# user comment") != std::string::npos);
    assert(store.load_settings().settings.auto_sleep_minutes == 15);
    preview.library_roots = {"Elsewhere"};
    assert(store.apply_settings(store.settings_snapshot(), preview, false, error) == StoreStatus::Invalid);
    snapshot = store.settings_snapshot(book); preview = snapshot.config.settings;
    preview.library_view = "list";
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    std::uint64_t card_total = 0, card_free = 0;
    assert(store.card_space(card_total, card_free) && card_total >= card_free && card_total > 0);
    snapshot = store.settings_snapshot(book); preview = snapshot.config.settings;
    preview.sleep_screen = "simple";
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    preview = snapshot.config.settings; preview.fast_full_refresh_pages = 101;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    preview = snapshot.config.settings;
    preview.fast_full_refresh_pages = -1;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Invalid);
    preview.fast_full_refresh_pages = 0;
    preview.balanced_full_refresh_pages = 0;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
    assert(store.load_settings(book).settings.fast_full_refresh_pages == 0);
    assert(store.load_settings(book).settings.balanced_full_refresh_pages == 0);
    snapshot = store.settings_snapshot(book);
    preview = snapshot.config.settings; preview.fast_full_refresh_pages = 1;
    assert(store.apply_settings(snapshot, preview, true, error) == StoreStatus::Ok);
    snapshot = store.settings_snapshot(book);
    assert(store.clear_book_settings(snapshot, error) == StoreStatus::Ok);
    assert(store.load_settings(book).settings.fast_full_refresh_pages == 3);
    assert(store.load_settings().settings.sleep_screen == "reading");
    put(book_settings, book_settings_text);
    put(global, "schema_version=2\n[reader]\nfont_size_px=52\n");
    config = store.load_settings();
    assert(config.settings.font_size_px == 38 && config.diagnostics[0].status == StoreStatus::UnsupportedVersion);
    put(global, std::string("schema_version=1\n[reader]\nfont='Fonts/") + char(0xff) + ".ttf'\n");
    config = store.load_settings();
    assert(!config.diagnostics.empty() && config.settings.font == "Fonts/LXGWWenKai-Regular.ttf" &&
           config.settings.library_roots == std::vector<std::string>{"Books"});

    put(sidecar / "prepared/map", "required");
    put(sidecar / "cover.png", "manual");
    const std::string cache_payload("gray\0alpha", 10);
    assert(store.save_cache("lockscreens/current", cache_payload, "PPLOCK4\nA", "digest") == StoreStatus::Ok);
    const auto cache_contents = std::string("PPLOCK4\nA") + cache_payload + "digest";
    const auto lock_cache = root / "PicoPage/cache/lockscreens/current";
    assert(get(lock_cache) == cache_contents);
    {
        std::unique_ptr<CacheReader> reader;
        assert(store.open_cache("lockscreens/current", cache_contents.size() - 1, reader) == StoreStatus::Invalid && !reader);
        assert(store.open_cache("../outside", 100, reader) == StoreStatus::UnsafePath && !reader);
        assert(store.open_cache("missing", 100, reader) == StoreStatus::Missing && !reader);
        assert(store.open_cache("lockscreens/current", cache_contents.size(), reader) == StoreStatus::Ok);
        assert(reader->size() == cache_contents.size() && reader->read(nullptr, 0));
        std::string bytes(reader->size(), '\0');
        assert(!reader->read(bytes.data(), bytes.size() + 1));
        assert(reader->read(bytes.data(), 4) && reader->read(bytes.data() + 4, bytes.size() - 4));
        assert(bytes == cache_contents && !reader->read(bytes.data(), 1));
        assert(store.save_cache("lockscreens/current", "replacement") == StoreStatus::Ok);
        assert(reader->rewind() && reader->read(bytes.data(), bytes.size()) && bytes == cache_contents);
        reader.reset();
        assert(store.open_cache("lockscreens/current", 100, reader) == StoreStatus::Ok);
        assert(reader->read(bytes.data(), 4));
        fs::resize_file(lock_cache, 5);
        assert(!reader->read(bytes.data(), 2) && !reader->rewind());
        reader.reset();
        assert(store.save_cache("lockscreens/current", cache_payload, "PPLOCK4\nA", "digest") == StoreStatus::Ok);
    }
    {
        constexpr auto block_bytes = CacheReader::BlockChecksums::block_bytes;
        constexpr std::string_view tail = "end of cache";
        constexpr std::uint32_t expected = 0xb5912f95U;
        const std::string cache_name = "epub-fonts-v1/verified-blocks";
        std::string payload(block_bytes, 'a');
        payload.append(tail);
        assert(store.save_cache(cache_name, payload) == StoreStatus::Ok);
        std::unique_ptr<CacheReader> reader;
        assert(store.open_cache(cache_name, payload.size(), reader) == StoreStatus::Ok);
        CacheReader::BlockChecksums proof;
        std::string block(block_bytes, '\0');
        assert(!reader->read_verified_block(0, block.data(), proof));
        assert(reader->matches_crc32(expected, {}, &proof) && proof.valid());
        assert(!reader->matches_crc32(expected ^ 1U, {}, &proof) && !proof.valid());
        assert(reader->matches_crc32(expected, {}, &proof) && proof.valid());
        unsigned stop_checks = 0;
        assert(!reader->matches_crc32(expected, [&] { return ++stop_checks == 2; }, &proof) && !proof.valid());
        assert(reader->matches_crc32(expected, {}, &proof) && proof.valid());
        assert(reader->read_verified_block(0, block.data(), proof) && block == payload.substr(0, block_bytes));
        assert(reader->read_verified_block(1, block.data(), proof) && std::string_view(block).substr(0, tail.size()) == tail);
        assert(!reader->read_verified_block(2, block.data(), proof));

        payload[block_bytes] ^= 1;
        assert(store.save_cache(cache_name, payload) == StoreStatus::Ok);
        assert(reader->read_verified_block(1, block.data(), proof) && std::string_view(block).substr(0, tail.size()) == tail);
        assert(store.open_cache(cache_name, payload.size(), reader) == StoreStatus::Ok);
        assert(reader->read_verified_block(0, block.data(), proof));
        assert(!reader->read_verified_block(1, block.data(), proof));

        payload.pop_back();
        assert(store.save_cache(cache_name, payload) == StoreStatus::Ok);
        assert(store.open_cache(cache_name, payload.size(), reader) == StoreStatus::Ok);
        assert(!reader->read_verified_block(0, block.data(), proof));
    }
    fs::create_directory(lock_cache.string() + ".tmp");
    assert(store.save_cache("lockscreens/current", "replacement", "prefix", "suffix") == StoreStatus::IoError);
    assert(get(lock_cache) == cache_contents);
    fs::remove(lock_cache.string() + ".tmp");
    for (rlim_t limit : {2, 6, 16}) {
        const auto child = fork();
        assert(child >= 0);
        if (!child) {
            std::signal(SIGXFSZ, SIG_IGN);
            const rlimit bound{limit, limit};
            assert(setrlimit(RLIMIT_FSIZE, &bound) == 0);
            assert(store.save_cache("lockscreens/current", cache_payload, "head", "tail") == StoreStatus::IoError);
            _exit(0);
        }
        int status = 0;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        assert(get(lock_cache) == cache_contents);
    }
    assert(store.save_cache("lockscreens/current", "", "header", "tail") == StoreStatus::Ok);
    assert(get(lock_cache) == "headertail");
    {
        std::unique_ptr<CacheWriter> writer;
        assert(store.begin_cache("lockscreens/current", 32, writer) == StoreStatus::Ok);
        assert(writer->write(0, "head........tail"));
        assert(writer->write(4, "payload"));
        char part[7]{};
        assert(writer->read(4, part, sizeof(part)) && std::string(part, sizeof(part)) == "payload");
        writer.reset();
        assert(get(lock_cache) == "headertail" && !fs::exists(lock_cache.string() + ".tmp"));
        assert(store.begin_cache("lockscreens/current", 32, writer) == StoreStatus::Ok);
        assert(writer->write(0, "new entry"));
        assert(!writer->write(31, "too long") && !writer->commit(9));
        writer.reset();
        assert(get(lock_cache) == "headertail");
        assert(store.begin_cache("lockscreens/current", 32, writer) == StoreStatus::Ok);
        assert(writer->write(0, "payload trailing"));
        assert(writer->commit(7));
        writer.reset();
        assert(get(lock_cache) == "payload");
        assert(store.begin_cache("../escape", 32, writer) != StoreStatus::Ok && !writer);
    }
    {
        const auto storage_root = root / "StorageUsage";
        put(storage_root / "PicoPage/settings.toml", "schema_version=1\n[library]\nroots=['/Books', '/Missing']\n");
        put(storage_root / "Books/one.EPUB", "book");
        put(storage_root / "Books/Sub/two.txt", "txt");
        put(storage_root / "Books/one.EPUB.picopage/progress.json", "record");
        put(storage_root / "PicoPage/cache/entry", "data");
        FileStore storage(storage_root.string());
        const auto usage = storage.storage_usage();
        assert(usage.books == 7 && usage.cache == 4 && usage.available.has_value());
        assert(!storage.storage_usage([] { return true; }).books);
        fs::remove_all(storage_root / "PicoPage/cache");
        fs::create_directory_symlink(root / "outside", storage_root / "PicoPage/cache");
        assert(!storage.storage_usage().cache);
    }
    assert(store.save_cache("../outside/keep", cache_payload, "prefix", "suffix") == StoreStatus::UnsafePath);
    put(root / "PicoPage/cache/books/one/layout", "disposable");
    put(root / "outside/keep", "keep");
    fs::create_directory_symlink(root / "outside", root / "PicoPage/cache/external");
    assert(store.clear_cache([] { return true; }) == StoreStatus::Cancelled);
    assert(fs::exists(root / "PicoPage/cache/books/one/layout"));
    unsigned clear_checks = 0;
    assert(store.clear_cache([&] { return ++clear_checks > 4; }) == StoreStatus::Cancelled);
    assert(get(root / book) == "original epub" && get(root / "outside/keep") == "keep");
    assert(store.clear_cache() == StoreStatus::Ok);
    assert(fs::is_empty(root / "PicoPage/cache"));
    assert(get(root / book) == "original epub" && get(sidecar / "prepared/map") == "required");
    assert(get(sidecar / "cover.png") == "manual" && get(progress) == future);
    assert(get(root / "outside/keep") == "keep" && fs::exists(global));
    assert(store.load_last_book(error) == std::optional<std::string>(book));
    fs::remove(root / "PicoPage/cache");
    fs::create_directory_symlink(root / "outside", root / "PicoPage/cache");
    assert(store.clear_cache() == StoreStatus::UnsafePath && get(root / "outside/keep") == "keep");
    fs::create_directory_symlink(root / "outside", root / "Linked");
    assert(store.save_progress("Linked/book.epub", first).status == StoreStatus::UnsafePath);

    constexpr std::uint32_t import_crc = 0xcbf43926u;
    auto importing = store.begin_import("Books/Imported/check.epub", 9, import_crc, error);
    assert(importing);
    assert(importing->append(0, "1234", 4, error) == StoreStatus::Ok);
    assert(importing->append(4, "56789", 5, error) == StoreStatus::Ok);
    assert(!fs::exists(root / "Books/Imported/check.epub"));
    assert(importing->finish(error) == StoreStatus::Ok);
    importing.reset();
    for (const auto* path : {"Dictionaries/a/a.ifo", "Dictionaries/a/a.idx", "Dictionaries/a/a.dict.dz",
                             "Dictionaries/a/a.syn.dz", "Dictionaries/a/a.ifo.gz"}) {
        auto dictionary = store.begin_import(path, 9, import_crc, error);
        assert(dictionary && error.empty());
        assert(dictionary->append(0, "123456789", 9, error) == StoreStatus::Ok && dictionary->finish(error) == StoreStatus::Ok);
        assert(fs::exists(root / path));
    }
    assert(!store.begin_import("Dictionaries/a/a.toml", 9, import_crc, error) && !error.empty());
    fs::remove_all(root / "Dictionaries");
    std::uint64_t asset_size = 0;
    std::uint32_t asset_crc = 0;
    assert(store.inspect_asset("Books/Imported/check.epub", asset_size, asset_crc, error) == StoreStatus::Ok);
    assert(asset_size == 9 && asset_crc == import_crc);
    std::string asset_head;
    assert(store.read_asset_head("Books/Imported/check.epub", asset_size, asset_head, error) == StoreStatus::Ok);
    assert(asset_size == 9 && asset_head == "123456789");
    for (std::size_t size : {0u, 1u, 255u, 256u, 257u}) {
        std::string payload(size, '\0');
        for (std::size_t i = 0; i < size; ++i) payload[i] = static_cast<char>(i);
        put(root / "Books/head.txt", payload);
        assert(store.read_asset_head("Books/head.txt", asset_size, asset_head, error) == StoreStatus::Ok);
        assert(asset_size == size && asset_head == payload.substr(0, 256));
    }
    for (const auto* path : {"../outside.epub", "/Books/head.txt", "Books/../head.txt",
                             "PicoPage/network.toml", "PicoPage/cache/head.txt",
                             "Books/Imported/check.epub.picopage/progress.json"}) {
        assert(store.read_asset_head(path, asset_size, asset_head, error) == StoreStatus::UnsafePath);
        assert(asset_size == 0 && asset_head.empty() && !error.empty());
    }
    fs::create_symlink(root / "Books/head.txt", root / "Books/head-link.txt");
    assert(store.read_asset_head("Books/head-link.txt", asset_size, asset_head, error) == StoreStatus::UnsafePath);
    fs::create_directories(root / "Books/head-dir.txt");
    assert(store.read_asset_head("Books/head-dir.txt", asset_size, asset_head, error) == StoreStatus::Invalid);
    fs::resize_file(root / "Books/head.txt", 64 * 1024 * 1024 + 1);
    assert(store.read_asset_head("Books/head.txt", asset_size, asset_head, error) == StoreStatus::Invalid);
    assert(asset_size == 0 && asset_head.empty());
    assert(store.read_asset_head("Books/missing.txt", asset_size, asset_head, error) == StoreStatus::Missing);
    assert(FileStore((root / "not-mounted").string()).read_asset_head(
        "Books/head.txt", asset_size, asset_head, error) == StoreStatus::IoError);
    assert(asset_size == 0 && asset_head.empty());
    auto txt_import = store.begin_import("Books/Imported/note.txt", 9, import_crc, error);
    assert(txt_import && txt_import->append(0, "123456789", 9, error) == StoreStatus::Ok);
    assert(txt_import->finish(error) == StoreStatus::Ok);
    txt_import.reset();
    assert(!store.begin_import("Books/Imported/check.epub", 9, import_crc, error));
    assert(get(root / "Books/Imported/check.epub") == "123456789");
    assert(!store.begin_import("../outside.epub", 9, import_crc, error));
    assert(!store.begin_import("/Books/outside.epub", 9, import_crc, error));
    assert(!store.begin_import("PicoPage/network.toml", 9, import_crc, error));
    assert(!store.begin_import("Books/zero.epub", 0, 0, error));
    assert(!store.begin_import("Books/large.epub", 64 * 1024 * 1024 + 1, 0, error));
    fs::create_directory_symlink(root / "outside", root / "Books/linked");
    assert(!store.begin_import("Books/linked/book.epub", 9, import_crc, error));
    assert(store.read_asset_head("Books/linked/book.epub", asset_size, asset_head, error) == StoreStatus::UnsafePath);
    assert(store.inspect_asset("PicoPage/network.toml", asset_size, asset_crc, error) == StoreStatus::UnsafePath);
    importing = store.begin_import("Fonts/reader.ttf", 9, import_crc, error);
    assert(importing && importing->append(0, "123456789", 9, error) == StoreStatus::Ok);
    assert(importing->finish(error) == StoreStatus::Ok);
    importing.reset();
    importing = store.begin_import("LockScreens/01-night.JPG", 9, import_crc, error);
    assert(importing && importing->append(0, "123456789", 9, error) == StoreStatus::Ok);
    assert(importing->finish(error) == StoreStatus::Ok);
    importing.reset();
    assert(!store.begin_import("LockScreens/01-night.JPG", 9, import_crc, error));
    assert(!store.begin_import("LockScreens/large.png", 2 * 1024 * 1024 + 1, 0, error));
    assert(!store.begin_import("LockScreens/nested/a.png", 9, import_crc, error));
    assert(!store.begin_import("LockScreens/.hidden.png", 9, import_crc, error));
    assert(!store.begin_import("LockScreens/notes.txt", 9, import_crc, error));
    assert(!store.begin_import("Fonts/cover.png", 9, import_crc, error));
    assert(!store.begin_import("Articles/old.epub", 9, import_crc, error));
    assert(!store.begin_import("PicoPage/fonts/reader.ttf", 9, import_crc, error));
    assert(!store.begin_import("PicoPage/images/cover.png", 9, import_crc, error));
    importing = store.begin_import("Books/Imported/bad.epub", 9, import_crc, error);
    assert(importing && importing->append(0, "123456788", 9, error) == StoreStatus::Ok);
    assert(importing->finish(error) == StoreStatus::Invalid);
    assert(importing->append(9, "9", 1, error) == StoreStatus::Invalid);
    importing.reset();
    assert(!fs::exists(root / "Books/Imported/bad.epub") && !fs::exists(root / "Books/Imported/bad.epub.import.tmp"));
    importing = store.begin_import("Books/interrupted.epub", 9, import_crc, error);
    assert(importing && importing->append(1, "1", 1, error) == StoreStatus::Invalid);
    assert(importing->finish(error) == StoreStatus::Invalid);
    importing.reset();
    assert(!fs::exists(root / "Books/interrupted.epub.import.tmp"));
    importing = store.begin_import("Books/readback.epub", 9, import_crc, error);
    assert(importing && importing->append(0, "123456789", 9, error) == StoreStatus::Ok);
    put(root / "Books/readback.epub.import.tmp", "987654321");
    assert(importing->finish(error) == StoreStatus::IoError);
    importing.reset();
    assert(!fs::exists(root / "Books/readback.epub"));
    put(root / "Books/stale.epub.import.tmp", "incomplete transfer");
    importing = store.begin_import("Books/stale.epub", 9, import_crc, error);
    assert(importing && fs::file_size(root / "Books/stale.epub.import.tmp") == 0);
    assert(importing->append(0, "123456789", 9, error) == StoreStatus::Ok);
    assert(importing->finish(error) == StoreStatus::Ok);
    importing.reset();
    assert(get(root / "Books/stale.epub") == "123456789");
    fs::create_directory_symlink(root / "outside", root / "Books/unsafe.epub.import.tmp");
    assert(!store.begin_import("Books/unsafe.epub", 9, import_crc, error));
    assert(fs::is_symlink(root / "Books/unsafe.epub.import.tmp"));
    importing = store.begin_import("Books/cancel.epub", 9, import_crc, error);
    assert(importing && importing->append(0, "1234", 4, error) == StoreStatus::Ok);
    assert(importing->cancel(error) == StoreStatus::Ok);
    assert(importing->cancel(error) == StoreStatus::Ok);
    assert(!fs::exists(root / "Books/cancel.epub.import.tmp"));
    importing.reset();
    importing = store.begin_import("Books/race.epub", 9, import_crc, error);
    assert(importing && importing->append(0, "123456789", 9, error) == StoreStatus::Ok);
    put(root / "Books/race.epub", "external file");
    assert(importing->finish(error) == StoreStatus::ExternalChange);
    importing.reset();
    assert(get(root / "Books/race.epub") == "external file");

    const std::string managed = "Books/manage.epub";
    const auto managed_progress = root / (managed + ".picopage/progress.json");
    put(root / managed, "managed original");
    assert(store.save_progress(managed, first).record);
    assert(store.save_progress(managed, second).record);
    put(root / (managed + ".picopage/settings.toml"), "preserved settings");
    BookSnapshot book_state;
    const std::string large = "Books/large.epub";
    put(root / large, "book");
    fs::resize_file(root / large, 256ULL * 1024 * 1024 + 1);
    assert(store.book_snapshot(large, book_state) == StoreStatus::Invalid);
    fs::resize_file(root / large, 256ULL * 1024 * 1024);
    assert(store.inspect_asset(large, asset_size, asset_crc, error) == StoreStatus::Invalid);
    unsigned checks = 0;
    assert(store.book_snapshot(large, book_state, [&] { return ++checks == 3; }) == StoreStatus::Cancelled);
    fs::remove(root / large);
    assert(store.book_snapshot(managed, book_state) == StoreStatus::Ok);
    for (bool remove : {false, true}) {
        assert(store.manage_book(book_state, remove, first.book_id, first.content_revision, {}, [] { return false; }) ==
               StoreStatus::Cancelled);
        assert(fs::exists(root / managed) && store.load_progress(managed, first.book_id, first.content_revision).record == second);
    }
    put(managed_progress, first_bytes);
    assert(store.manage_book(book_state, false, first.book_id, first.content_revision) == StoreStatus::ExternalChange);
    assert(get(managed_progress) == first_bytes);
    assert(store.book_snapshot(managed, book_state) == StoreStatus::Ok);
    put(root / "Books/new-copy.epub", "replacement book");
    bool replaced = false;
    const auto replace_while_reading = [&] {
        if (!replaced) fs::rename(root / "Books/new-copy.epub", root / managed);
        replaced = true;
        return false;
    };
    assert(store.manage_book(book_state, true, first.book_id, first.content_revision, replace_while_reading) ==
           StoreStatus::ExternalChange);
    assert(get(root / managed) == "replacement book");
    put(root / managed, "replaced content");
    assert(store.manage_book(book_state, true, first.book_id, first.content_revision) == StoreStatus::ExternalChange);
    assert(get(root / managed) == "replaced content");
    put(root / managed, "managed original");
    assert(store.book_snapshot(managed, book_state) == StoreStatus::Ok);
    assert(store.manage_book(book_state, false, first.book_id, first.content_revision) == StoreStatus::Ok);
    assert(store.load_progress(managed, first.book_id, first.content_revision).status == StoreStatus::Cleared);
    const auto cleared = get(managed_progress);
    assert(cleared == get(managed_progress.string() + ".bak"));
    fs::remove(managed_progress);
    assert(store.load_progress(managed, first.book_id, first.content_revision).status == StoreStatus::Cleared);
    put(managed_progress, "{partial");
    assert(store.load_progress(managed, first.book_id, first.content_revision).status == StoreStatus::Cleared);
    assert(store.save_progress(managed, first).record);
    assert(get(managed_progress.string() + ".bak") == cleared);
    fs::remove(managed_progress);
    assert(store.load_progress(managed, first.book_id, first.content_revision).status == StoreStatus::Cleared);
    assert(store.save_progress(managed, first).record);
    assert(store.book_snapshot(managed, book_state) == StoreStatus::Ok);
    assert(store.manage_book(book_state, true, first.book_id, first.content_revision) == StoreStatus::Ok);
    assert(!fs::exists(root / managed));
    assert(get(managed_progress) == first_bytes && get(root / (managed + ".picopage/settings.toml")) == "preserved settings");
    assert(store.book_snapshot("Books/linked/book.epub", book_state) == StoreStatus::UnsafePath);
    assert(store.book_snapshot("PicoPage/config.epub", book_state) == StoreStatus::UnsafePath);

    bookmark_tests(root, store);
    dictionary_files_tests(root, store);
    clock_sync_tests(root / "clock");
    library_file_tests(root / "library");
    timezone_settings_tests(root / "timezone");
    key_settings_tests(root / "keys");

    fs::remove_all(root);
    std::cout << "store: committed recovery, configuration, cache and bookmark boundaries passed\n";
}
