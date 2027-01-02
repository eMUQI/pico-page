#pragma once

#include "pico_page/clock_time.h"
#include "pico_page/record.h"
#include "pico_page/i18n.h"
#include "pico_page/keys.h"
#include "pico_page/statistics_store.h"

#include <ctime>
#include <optional>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pico_page {

enum class StoreStatus {
    Ok, Missing, Invalid, UnsupportedVersion, IdentityMismatch, IoError, UnsafePath, ExternalChange,
    Cleared, Cancelled, StatisticsCatalogFull, MirrorIncomplete, StatisticsBindingInvalid,
    StatisticsCleanupIncomplete, NameInUse, FolderNotEmpty
};

enum class FilePublication { Unchanged, Removed, Renamed };

struct CacheRemoval {
    std::string_view name;
    bool removed = false;
};

struct ProgressResult {
    StoreStatus status = StoreStatus::Missing;
    std::optional<ReadingRecord> record;
    bool recovered_backup = false;
    std::string detail;
};

enum class ProgressSavePolicy { RequireCommit, ReuseConfirmed };

/** A reader-created position in one book. The anchor uses the progress.json format. */
struct Bookmark {
    /** Unique within a bookmark list and increasing in creation order. */
    std::uint64_t sequence = 0;
    Anchor anchor;
    /** Chapter label and page-start text captured at creation, for display only. May be empty. */
    std::string chapter, excerpt;
    /** Whole-book percentage at creation, 0 through 100; -1 when unknown. Display only. */
    int percent = -1;
    /** Present only when the creating device had a trusted clock; never written otherwise. */
    std::optional<std::string> created_at, time_source;
};

inline bool operator==(const Bookmark& a, const Bookmark& b) {
    return a.sequence == b.sequence && a.anchor == b.anchor && a.chapter == b.chapter &&
           a.excerpt == b.excerpt && a.percent == b.percent && a.created_at == b.created_at &&
           a.time_source == b.time_source;
}

/** Size and CRC-32 of a file slot; detects changes made after loading without retaining its bytes. */
struct SlotDigest {
    std::uint64_t size = 0;
    std::uint32_t crc32 = 0;
};
inline bool operator==(const SlotDigest& a, const SlotDigest& b) { return a.size == b.size && a.crc32 == b.crc32; }
inline bool operator!=(const SlotDigest& a, const SlotDigest& b) { return !(a == b); }

/**
 * Bookmarks of one book as loaded from `<book>.picopage/bookmarks.json`.
 * Ok and Missing carry a usable (possibly empty) list. IdentityMismatch means the file belongs
 * to other content; its bookmarks are withheld, and the next save archives it first.
 * Invalid, UnsupportedVersion, IoError and UnsafePath forbid saving until reloaded.
 */
struct BookmarkList {
    StoreStatus status = StoreStatus::Missing;
    std::vector<Bookmark> bookmarks;  // Sorted by sequence.
    std::uint64_t next_sequence = 1;
    /** Main and backup slots at load; nullopt for a missing slot. Compared again before any change. */
    std::optional<SlotDigest> source, backup_source;
    /** IdentityMismatch only: the book_id recorded in the file, used to name its archive. */
    std::string foreign_book_id;
    bool recovered_backup = false;
    std::string detail;
};

constexpr std::size_t kMaxBookmarks = 100;
constexpr std::size_t kBookmarkFileLimit = 64 * 1024;

struct BookSnapshot {
    std::string path;
    std::uint64_t size = 0;
    std::uint32_t crc32 = 0;
    std::optional<std::string> progress, backup;
};

struct RecentBook {
    static constexpr std::size_t limit = 128;
    std::string path;
    std::int64_t opened_at = 0;  // Unix seconds; 0 means that the clock was unset.
};

/** Books below this card-root folder stay out of the library, recent books and statistics lists. */
inline constexpr char kPrivateLibraryRoot[] = "Private";
bool is_private_library_path(std::string_view path);

/** A supported basename directly below LockScreens; hidden files and path components are refused. */
bool valid_lock_screen_name(const std::string& name);

constexpr std::size_t kMaxLibraryNameBytes = 240;
/** A book or folder name that FAT stores unchanged and the library lists: no separators or reserved
 * characters, no leading dot, no surrounding space or trailing dot. */
bool valid_library_name(const std::string& name);

/** StarDict metadata path relative to Dictionaries/, without traversal or hidden components. */
bool valid_dictionary_id(const std::string& path);

struct ReaderSettings {
    KeySettings keys;
    i18n::Language language = i18n::Language::SimplifiedChinese;
    int timezone_offset_minutes = clock_time::default_offset_minutes;
    StatisticsOptions statistics;
    std::string font = "Fonts/LXGWWenKai-Regular.ttf";
    std::string font_weight = "regular";  // light, regular, medium or bold; unsupported heavier weights are synthesized.
    int original_weight_adjustment = 0;
    int font_size_px = 38;
    double line_height = 1.5;
    int margin_x_px = 36;
    double paragraph_gap_lines = 0;
    int indent_chars = 2;
    bool justify = false;
    bool fullscreen_reading = true;
    bool original_epub = true;
    bool txt_reflow = false;
    std::string refresh_preset = "balanced";
    static constexpr int max_full_refresh_pages = 100;
    int balanced_full_refresh_pages = 55;
    int fast_full_refresh_pages = 70;
    bool fine_text_edges = false;  // Global only; keeps the lightest anti-aliasing grays, which lengthen page turns.
    static constexpr const char* default_library_root = "Books";
    std::vector<std::string> library_roots = {default_library_root};
    std::string library_view = "list";
    std::string library_folders = "first";  // Global only: first or recent.
    std::string library_sort = "recent";  // Global only: recent, name or name_desc.
    std::vector<std::string> dictionary_enabled;  // Global only; ordered metadata paths below Dictionaries/.
    bool onboarding_in_progress = false;
    bool onboarding_done = false;  // Global only; successful first-boot completion.
    bool wifi_enabled = true;  // Global only; applies to station and access-point sessions.
    int auto_sleep_minutes = 10;  // Global only; 0 disables idle sleep.
    std::string sleep_screen = "framed_cover";  // Global only: framed_cover, cover, reading, simple or custom.
    std::string sleep_image;  // Global only; empty selects alphabetical rotation.
    bool sleep_overlay = false;  // Global only; composite transparent PNGs over the pre-sleep frame.
    bool sleep_hide_book = false;  // Global only; sleep screens show no cover, title, text or position.
};

struct ConfigDiagnostic {
    StoreStatus status;
    std::string path;
    std::string field;
    std::string detail;
};

struct ConfigResult {
    ReaderSettings settings;
    std::vector<ConfigDiagnostic> diagnostics;
};

struct SettingsSnapshot {
    ConfigResult config;
    ReaderSettings global_settings;
    std::string book_path;
    std::optional<std::string> global_source;
    std::optional<std::string> book_source;
    bool has_typography_overrides = false;
};

/** A single-owner staged resource import; destruction attempts to remove its remaining staging file.
 * Call cancel() explicitly when cleanup errors must be reported; destruction cannot report them.
 */
class FileImport {
public:
    ~FileImport();
    FileImport(const FileImport&) = delete;
    FileImport& operator=(const FileImport&) = delete;
    /** Appends the next block, at most 2048 bytes; offsets must be contiguous. */
    StoreStatus append(std::uint64_t offset, const void* data, std::size_t size, std::string& error);
    /**
     * Verifies size/CRC, synchronizes, reads back and publishes without replacing any destination.
     * Failure after publication can leave the destination present; inspect it before retrying.
     * This closes the transaction even on failure; cancel() only cleans up remaining staging data.
     */
    StoreStatus finish(std::string& error);
    /** Closes the transaction and removes only its unpublished staging file; reports cleanup errors. */
    StoreStatus cancel(std::string& error);
    std::uint64_t received() const { return received_; }
private:
    friend class FileStore;
    FileImport(std::string root, std::string path, std::uint64_t size, std::uint32_t crc, int fd);
    std::string root_, path_;
    std::uint64_t expected_size_, received_ = 0;
    std::uint32_t expected_crc_, crc_ = 0;
    int fd_;
    bool terminal_ = false;
    bool owns_temporary_ = true;
};

/** A single-owner bounded cache reader. Release it before cache cleanup or card handoff. */
class CacheReader {
public:
    class BlockChecksums {
    public:
        static constexpr std::size_t block_bytes = 4096;
        bool valid() const { return static_cast<bool>(prefixes_); }
    private:
        friend class CacheReader;
        std::size_t file_bytes_ = 0;
        std::unique_ptr<std::uint32_t[]> prefixes_;
    };

    ~CacheReader();
    CacheReader(const CacheReader&) = delete;
    CacheReader& operator=(const CacheReader&) = delete;
    std::size_t size() const { return size_; }
    /**
     * Reads exactly byte_count bytes into caller-owned storage, advancing the cursor.
     * False on bounds, truncation or I/O failure; a partial read may modify both buffer and cursor.
     */
    bool read(char* bytes, std::size_t byte_count);
    /**
     * Seeks to byte_offset and reads byte_count bytes without allocating a payload buffer.
     * Changes the cursor used by read(); on success it is byte_offset + byte_count.
     * A failed read may leave a changed cursor and partial output, as with read().
     */
    bool read_at(std::size_t byte_offset, char* bytes, std::size_t byte_count);
    /** Returns to byte zero on the same open file; refuses a changed length. */
    bool rewind();
    /**
     * Verifies the published payload against a CRC32 from its source. When requested, provides
     * block checksums for a verified nonempty file up to 2 MiB if memory is available.
     */
    bool matches_crc32(std::uint32_t expected, const std::function<bool()>& stop = {},
                       BlockChecksums* block_checksums = nullptr);
    /**
     * Reads and verifies one aligned block, including a short final block. The buffer holds block_bytes.
     * A false result leaves its contents unspecified.
     */
    bool read_verified_block(std::size_t block_index, char* bytes, const BlockChecksums& checksums);
private:
    friend class FileStore;
    CacheReader(int fd, std::size_t size) : fd_(fd), size_(size) {}
    int fd_;
    std::size_t size_, offset_ = 0;
};

/** Single-owner temporary cache. Range writes never touch the published entry.
 * Release before card handoff; destruction attempts to discard an uncommitted temporary file.
 * A failed read, write or sync prevents a later commit. Callers initialize every published byte.
 */
class CacheWriter {
public:
    ~CacheWriter();
    CacheWriter(const CacheWriter&) = delete;
    CacheWriter& operator=(const CacheWriter&) = delete;
    /** Writes the entire borrowed byte range at byte_offset; false permanently prevents publication. */
    bool write(std::size_t byte_offset, std::string_view bytes);
    /** Reads exactly byte_count staged bytes; false may leave partial output and prevents publication. */
    bool read(std::size_t byte_offset, char* bytes, std::size_t byte_count);
    /** Synchronizes staged bytes before caller-controlled readback; never publishes. */
    bool sync();
    /** Truncates to byte_count, syncs and publishes. A failed publication may leave a cache missing or replaced. */
    bool commit(std::size_t byte_count);
private:
    friend class FileStore;
    CacheWriter(int fd, std::string root, std::string path, std::size_t limit)
        : fd_(fd), root_(std::move(root)), path_(std::move(path)), limit_(limit) {}
    int fd_;
    std::string root_, path_;
    std::size_t limit_;
    bool failed_ = false, committed_ = false;
};

/** Optional byte counts are unknown when a scan fails or exceeds its entry budget. */
struct StorageUsage {
    std::optional<std::uint64_t> books, cache, available;
    std::vector<std::string> roots;
};

/**
 * Serial file access for one mounted card. The caller must stop all operations
 * before unmounting or transferring filesystem ownership to another writer.
 * Paths passed to methods are relative to the card root, without a leading '/'.
 */
class FileStore {
public:
    explicit FileStore(std::string card_root);

    static std::string position_cache_name(const std::string& book_path);
    std::string encode_cached_position(const std::string& book_path, const ReadingRecord& visible,
                                       const std::string& chapter, const std::string& percent, i18n::Language language) const;
    std::pair<std::string, std::string> recalled_position(const std::string& book_path,
                                                          i18n::Language language) const;

    int cached_progress_percent(const std::string& book_path, const ReadingRecord& required) const;

    StoreStatus load_statistics_options(StatisticsOptions& options) const;
    StoreStatus save_statistics_options(const StatisticsOptions& options, const StatisticsOptions* expected = nullptr) const;
    StoreStatus begin_statistics_writer(std::uint64_t& writer) const;
    StoreStatus statistics_book_id(const StatisticsBookSource& source, std::uint64_t& id, bool create) const;
    /** Reads the committed duration for a caller-verified book. Ok sets zero for unbound or cleared history. */
    StoreStatus statistics_total_ms(const StatisticsBookSource& source, std::uint64_t& total_ms,
                                    const std::function<bool()>& stop = {}) const;
    /** StatisticsBindingInvalid identifies an unusable book-local marker before any records were applied. */
    StoreStatus commit_statistics(std::uint64_t writer, const StatisticsBookSource& source,
                                  const std::vector<StatisticsWrite>& records) const;
    /** Books below kPrivateLibraryRoot count towards times and days, but are listed only when queried by ID. */
    StoreStatus query_statistics(const StatisticsQuery& query, StatisticsReport& report,
                                 const std::function<bool()>& stop = {}) const;
    /** A single-book clear fences IDs through discard_through. MirrorIncomplete and
     * StatisticsCleanupIncomplete report an effective clear with unfinished card work.
     * stop is checked between deletions after both copies of the clear are committed. */
    StoreStatus clear_statistics(std::uint64_t book_id, std::uint64_t discard_through = UINT64_MAX,
                                 const std::function<bool()>& stop = {}) const;
    /** Resumes an effective clear while the scope is still empty. Repairs the redundant copy
     * before removing old files. */
    StoreStatus finish_statistics_cleanup(std::uint64_t book_id, const std::function<bool()>& stop = {}) const;

    /**
     * Read a committed position matching the caller-verified original content.
     * A valid backup may recover a missing or malformed main file. Temporary
     * files, unsupported schemas and identity mismatches are never adopted.
     */
    ProgressResult load_progress(const std::string& book_path,
                                 const std::string& book_id,
                                 const std::string& content_revision) const;

    /**
     * Rename progress files that belong to other content, without replacing any file, so the book now at
     * book_path can keep its own record. Files matching book_id and content_revision stay in place.
     */
    StoreStatus archive_foreign_progress(const std::string& book_path,
                                         const std::string& book_id,
                                         const std::string& content_revision) const;

    /**
     * Commit a successfully presented record and acknowledge its exact value.
     * On any write, sync, verification or publication error, record is empty.
     * A failure after publication may leave a valid record for the next load.
     * ReuseConfirmed may skip republishing an already confirmed record with valid main and backup files.
     */
    ProgressResult save_progress(const std::string& book_path,
                                 const ReadingRecord& record,
                                 ProgressSavePolicy policy = ProgressSavePolicy::RequireCommit) const;

    /**
     * Reads the bookmarks of a book whose identity the caller verified. The slots are read one
     * after the other, so at most one kBookmarkFileLimit buffer and its cJSON tree are held at
     * once; the result keeps only digests of the slots. A missing main slot
     * recovers a valid backup; a malformed main slot is reported as Invalid and never replaced
     * from the backup, so a hand-edited file is not silently discarded.
     */
    BookmarkList load_bookmarks(const std::string& book_path, const std::string& book_id,
                                const std::string& content_revision) const;

    /**
     * Replaces the bookmark list after checking that both slots still match loaded's digests.
     * Transiently holds the current main slot, the encoded list and their cJSON trees.
     * When loaded reports IdentityMismatch, the foreign slots are first renamed, without
     * replacing any file, to `bookmarks.<id prefix>.<n>.json` (and `.json.bak`) with the
     * smallest free n. bookmarks must be sorted by unique sequence below next_sequence.
     * On success committed holds the new state; on failure it is left unchanged and the
     * caller reloads before retrying. ExternalChange reports a file modified since loading.
     */
    StoreStatus save_bookmarks(const std::string& book_path, const std::string& book_id,
                               const std::string& content_revision, const BookmarkList& loaded,
                               const std::vector<Bookmark>& bookmarks, std::uint64_t next_sequence,
                               BookmarkList& committed) const;

    /**
     * Apply built-in defaults, global settings, then optional book overrides.
     * An invalid key action falls back individually and is marked in keys.
     * Other invalid settings reject the entire layer without rewriting it.
     * A missing layer is normal. Font availability is resolved by the renderer.
     */
    ConfigResult load_settings(const std::string& book_path = "") const;
    /** Boot-only metadata check; ambiguous or bounded-out legacy scans suppress onboarding. */
    bool needs_onboarding() const;

    SettingsSnapshot settings_snapshot(const std::string& book_path = "") const;

    /**
     * Applies changed settings to one layer after comparing both
     * source snapshots. Invalid source layers or unsafe TOML edits are rejected.
     * Existing comments and untouched fields are preserved. Book changes equal
     * to global values remove the corresponding override. library.roots is
     * read-only through this API. Only reader and display fields can be set per book.
     * Refresh the snapshot after every successful save.
     */
    StoreStatus apply_settings(const SettingsSnapshot& snapshot, const ReaderSettings& values,
                               bool book_only, std::string& error) const;

    /** Restores typography while retaining the book's EPUB layout mode and refresh settings. */
    StoreStatus clear_book_typography(const SettingsSnapshot& snapshot, std::string& error) const;

    /** Removes reader/display book overrides except the EPUB layout mode, retaining comments and schema. */
    StoreStatus clear_book_settings(const SettingsSnapshot& snapshot, std::string& error) const;

    /** Saves the last path, then updates bounded recent history after successful page presentation.
     * Each file commits independently; an error can leave the last path newer than the history.
     * utc is Unix seconds; an unset or out-of-range clock is stored as 0. */
    StoreStatus save_last_book(const std::string& book_path, std::string& error,
                               std::int64_t utc = std::time(nullptr)) const;

    /** At most 128 paths in last-opened order. A valid backup can recover a missing or malformed main file. */
    std::vector<RecentBook> load_recent_books(std::string& error,
        const std::function<bool(std::size_t)>& admit = {}) const;

    /** Loads the last existing book, recovering a valid committed backup when needed. */
    std::optional<std::string> load_last_book(std::string& error) const;

    /**
     * Starts a new resource import of 1 byte through 64 MiB. Allowed destinations
     * are EPUB or TXT books in Books/, fonts or license text in Fonts/, PNG or JPEG
     * images of at most 2 MiB directly in LockScreens/, and files with .ifo, .idx, .dict,
     * .syn, .gz or .dz extensions in Dictionaries/. File contents are checked when used.
     * Existing destinations are preserved. An abandoned regular staging file for this
     * destination is removed before starting; unsafe paths are refused.
     * No settings, credentials or reading records are importable.
     * The caller serializes card access until the returned transaction is released.
     */
    std::unique_ptr<FileImport> begin_import(const std::string& path, std::uint64_t size,
                                           std::uint32_t crc32, std::string& error) const;

    StoreStatus inspect_asset(const std::string& path, std::uint64_t& size,
                              std::uint32_t& crc32, std::string& error) const;

    /**
     * Moves or renames one book together with its .picopage companion, or one folder. Never replaces
     * an existing item: NameInUse reports that the book or its companion name is taken. Last-opened
     * paths and positions cached in language follow the item, except that a move below
     * kPrivateLibraryRoot removes last-opened paths and hides the book in statistics lists; it fails before
     * moving anything when statistics cannot be updated. PicoPage/data/library-move.txt names
     * the pair until every part is in place. The caller first closes the book and its asynchronous work.
     */
    StoreStatus move_library_item(const std::string& from, const std::string& to, i18n::Language language) const;
    /** Completes a move interrupted by power loss. Call after mounting, before reading last-opened paths. */
    void finish_library_move() const;
    StoreStatus create_library_folder(const std::string& path) const;
    /** Deletes one original book, keeping its companion, or one empty folder; otherwise FolderNotEmpty. */
    StoreStatus remove_library_item(const std::string& path) const;

    /** Reads at most the first 256 raw bytes of an inspect_asset-permitted resource.
     * Reports its observed total size without scanning or decoding the remainder.
     * The caller serializes card access as for inspect_asset. Unsafe paths, nonregular
     * files and resources above 64 MiB are refused. Failure clears size and bytes.
     */
    StoreStatus read_asset_head(const std::string& path, std::uint64_t& size,
                               std::string& bytes, std::string& error) const;

    /**
     * Captures the original book digest and exact progress slots before confirmation.
     * observe receives each borrowed block of the original in order and may reject it.
     */
    StoreStatus book_snapshot(const std::string& path, BookSnapshot& snapshot,
                              const std::function<bool()>& stop = {},
                              const std::function<bool(std::string_view)>& observe = {}) const;

    /**
     * Revalidates the snapshot, then deletes only the original book or commits a
     * cleared marker to both progress slots. The caller must first stop the book
     * session and its asynchronous work. Remote records and book settings remain.
     * Returning false from begin_commit vetoes publication. After it succeeds,
     * cancellation is deferred until the operation finishes.
     * Failure may leave a published slot; reload before retrying.
     */
    StoreStatus manage_book(const BookSnapshot& snapshot, bool delete_original,
                            const std::string& book_id, const std::string& revision,
                            const std::function<bool()>& stop = {},
                            const std::function<bool()>& begin_commit = {}) const;

    /**
     * Replaces PicoPage/network.toml, PicoPage/sync.toml or PicoPage/lock.toml with exact bytes of at most 8 KiB.
     * Success requires removal of the temporary copy of the previous credentials.
     * Any other name is rejected. The caller validates the contents.
     */
    StoreStatus save_private(const std::string& name, const std::string& bytes,
                             std::string& error) const;

    /**
     * Removes replacement files before deleting PicoPage/network.toml, PicoPage/sync.toml or PicoPage/lock.toml.
     * Returns Missing if none exist. Any other name is rejected.
     */
    StoreStatus remove_private(const std::string& name) const;

    /** Reports the capacity and free space of the mounted card in bytes; false when unavailable. */
    bool card_space(std::uint64_t& total, std::uint64_t& available) const;
    /** Measures configured book roots and cache with at most 2000 entries per tree.
     * Runs blocking filesystem calls; invoke outside the application/input task.
     * Checks stop between entries. A cancelled result must be discarded by the caller.
     */
    StorageUsage storage_usage(const std::function<bool()>& stop = {}) const;

    /** Deletes only PicoPage/cache children after all users of those files stop.
     * Checks stop between directory entries; cancellation returns Cancelled and may leave
     * some children deleted. A single filesystem operation cannot be interrupted.
     * If supplied, tracked reports whether this call unlinked the named top-level
     * cache file, including on failure or cancellation.
     */
    StoreStatus clear_cache(const std::function<bool()>& stop = {}, CacheRemoval* tracked = nullptr) const;
    /**
     * Creates a missing top-level directory such as Books or Fonts; never replaces an existing
     * entry. error_number reports a failed mkdir call (EROFS, ENOSPC, ...); otherwise it is 0.
     */
    StoreStatus create_top_level_directory(const std::string& name, int& error_number) const;
    /** Lists metadata IDs below Dictionaries, excluding hidden and res folders.
     * Bounds: 32 dictionaries, 256 directories, four nested directory levels and
     * 8192 directory entries. Ok with complete=false retains a partial list.
     * Cancellation/I/O failure clears names. Runs only on the storage worker.
     */
    StoreStatus dictionary_files(std::vector<std::string>& names, bool& complete,
                                 const std::function<bool()>& stop = {}) const;
    /** Resolves one metadata ID while rejecting unsafe source/companion paths.
     * Does not keep files open; callers retain exclusive filesystem ownership.
     */
    StoreStatus dictionary_path(const std::string& id, std::string& path) const;
    /** Enumerates up to 256 regular PNG/JPEG files; refuses oversized or unsafe directories. */
    StoreStatus lock_screen_files(std::vector<std::string>& names, const std::function<bool()>& stop = {}) const;
    /** Reads at most 2 MiB, checking cancellation between bounded chunks. */
    StoreStatus read_lock_screen(const std::string& name, std::vector<std::uint8_t>& bytes,
                                 const std::function<bool()>& stop = {}) const;
    /** Opens a validated lock-screen source, bounded to 2 MiB, without loading its bytes. */
    StoreStatus open_lock_screen(const std::string& name, std::unique_ptr<CacheReader>& reader) const;
    std::string last_lock_screen() const;
    StoreStatus save_lock_screen(const std::string& name) const;
    std::int64_t last_clock_sync() const;
    StoreStatus save_clock_sync(std::int64_t utc_seconds) const;

    /** Reads a rebuildable file below PicoPage/cache. Admission receives its bounded byte size
     * before allocation; refusal returns Invalid. The caller validates the contents. */
    StoreStatus load_cache(const std::string& name, std::size_t limit, std::string& bytes,
                           const std::function<bool(std::size_t)>& admit = {}) const;

    /** Visits names in one cache directory. Each name is valid only during the callback.
     * A false callback ends with Ok. Exceeding the entry limit returns Invalid.
     */
    StoreStatus visit_cache_entries(const std::string& directory, std::size_t max_entries,
                                    const std::function<bool(std::string_view)>& visit,
                                    const std::function<bool()>& stop = {}) const;

    /** Opens a regular rebuildable file without loading its payload; rejects lengths above limit.
     * On failure reader is empty. The caller validates the bytes and serializes card access.
     */
    StoreStatus open_cache(const std::string& name, std::size_t limit,
                           std::unique_ptr<CacheReader>& reader) const;
    /** Creates a bounded random-access temporary cache. Limit is at most 2 MiB,
     * or 64 MiB below dictionaries/ for streamed dictionary index expansion. */
    StoreStatus begin_cache(const std::string& name, std::size_t limit,
                            std::unique_ptr<CacheWriter>& writer) const;

    /**
     * Replaces a rebuildable file below PicoPage/cache, creating parent directories.
     * An interrupted call may leave the entry missing; it never holds user data.
     * Prefix, payload and suffix are written in order without concatenation.
     * All input buffers are borrowed until this synchronous call returns.
     * publication reports the last successful change to the target by this call,
     * even on failure. Renamed does not imply a successful directory sync.
     */
    StoreStatus save_cache(const std::string& name, const std::string& bytes,
                           std::string_view prefix = {}, std::string_view suffix = {},
                           FilePublication* publication = nullptr) const;

private:
    std::pair<std::string, std::string> read_cached_position(const std::string& path,
                                                             std::optional<i18n::Language> language,
                                                             const ReadingRecord* required) const;
    int current_statistics_progress(std::uint64_t id, const StatisticsBookSource& source,
                                    std::uint64_t recorded_signature, std::string& bound_content) const;
    void rename_opened_paths(const std::string& from, const std::string& to) const;
    StoreStatus rebind_moved_books(const std::string& located, const std::string& target) const;
    StoreStatus rebind_moved_statistics(const std::string& located, const std::string& target) const;
    std::uint64_t position_signature(const std::string& path, const ReadingRecord& record) const;
    std::string root_;
};

}
