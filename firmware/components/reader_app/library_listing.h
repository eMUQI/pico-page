#pragma once

#include "pico_page/store.h"
#include <string_view>

namespace pico_page::app_detail {

struct Entry {
    std::string path, name;
    bool directory;
    std::string status = {};
    bool described = false;
    std::size_t recent_rank = RecentBook::limit;
    std::int64_t opened_at = 0;
    std::string title = {}, author = {};
};

enum class LibraryScan { Complete, Limited, Partial, Unavailable, Missing, NotDirectory, CreateFailed, NoMemory };

struct LibraryListing {
    std::vector<Entry> entries;
    std::optional<Entry> omitted_entry;
    std::size_t omitted_entry_index = 0;
    LibraryScan status = LibraryScan::Complete;
    bool create_full = false, create_denied = false;
    bool recent = false, history_error = false;
    std::int64_t resume_opened_at = 0;
    std::size_t folder_count = 0;
};

bool is_book_file(std::string_view name);
bool is_companion_directory(std::string_view name);
/** Counts direct children of at most 512 directory entries. */
std::string folder_summary(const std::string& root, const std::string& path, i18n::Language language,
                           const std::function<bool()>& stop = {});

struct LibraryHistory {
    std::vector<RecentBook> books;
    bool error = false;
};

LibraryHistory load_library_history(const FileStore& store, const ReaderSettings& settings);
void update_library_resume_omission(LibraryListing& listing, std::string_view resume, bool show_resume);
void order_library_listing(LibraryListing& listing, const ReaderSettings& settings, const std::string& folder,
    const std::string& resume, const LibraryHistory& history, bool preserve_status, const std::function<bool()>& cancelled = {});

LibraryListing scan_library_directory(const FileStore& store, const std::string& root,
    const ReaderSettings& settings, const std::string& folder, const std::string& resume,
    const std::function<bool()>& cancelled = {}, LibraryListing* previous = nullptr);

}
