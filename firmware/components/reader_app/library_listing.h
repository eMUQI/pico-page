#pragma once

#include "pico_page/store.h"

namespace pico_page::app_detail {

struct Entry {
    std::string path, name;
    bool directory;
    std::string status = {};
    bool described = false;
    std::size_t recent_rank = RecentBook::limit;
    std::int64_t opened_at = 0;
};

enum class LibraryScan { Complete, Limited, Partial, Unavailable, Missing, NotDirectory, CreateFailed, NoMemory };

struct LibraryListing {
    std::vector<Entry> entries;
    std::optional<Entry> omitted_entry;
    LibraryScan status = LibraryScan::Complete;
    bool create_full = false, create_denied = false;
    bool recent = false, history_error = false;
    std::int64_t resume_opened_at = 0;
    std::size_t folder_count = 0;
};

LibraryListing scan_library_directory(const FileStore& store, const std::string& root,
    const ReaderSettings& settings, const std::string& folder, const std::string& resume,
    const std::function<bool()>& cancelled = {}, LibraryListing* previous = nullptr);

}
