#include "library_listing.h"
#include "content_job.h"
#include "pico_page/host_work_probe.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <dirent.h>
#include <strings.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include <limits>
#include <numeric>

namespace pico_page::app_detail {
namespace {

struct ListingHeapRoom {
    std::size_t free = 0, largest = 0;

    static ListingHeapRoom current() {
#ifdef ESP_PLATFORM
        multi_heap_info_t info{};
        heap_caps_get_info(&info, MALLOC_CAP_SPIRAM);
        return {info.total_free_bytes, info.largest_free_block};
#else
        const auto bytes = host_work::memory_pressure ? 0U : std::numeric_limits<std::size_t>::max();
        return {bytes, bytes};
#endif
    }

    bool fits(std::size_t block, std::size_t total) const {
        return largest >= block && free >= total;
    }

    bool reserve_entry(LibraryListing& result, std::size_t path_bytes, std::size_t name_bytes) {
        const bool grow = result.entries.size() == result.entries.capacity();
        const auto capacity = std::max<std::size_t>(1, 2 * result.entries.size());
        const auto vector_bytes = grow ? capacity * sizeof(Entry) : 0;
        const auto total = vector_bytes + path_bytes + name_bytes;
        const auto block = std::max({vector_bytes, path_bytes, name_bytes});
        if (grow || !fits(block, total)) *this = current();
        if (!fits(block, total)) {
            result = {};
            result.status = LibraryScan::NoMemory;
            return false;
        }
        free -= total;
        if (grow) result.entries.reserve(capacity);
        return true;
    }
};

void enumerate_directory(const std::string& root, const std::string& listing,
                         LibraryListing& result, const std::function<bool()>& cancelled) {
    const auto absolute = root + "/" + listing;
    struct stat info{};
    errno = 0;
    const bool exists = safe_existing(root, listing, &info);
    DIR* dir = exists && S_ISDIR(info.st_mode) ? opendir(absolute.c_str()) : nullptr;
    if (!dir) {
        result.status = exists && !S_ISDIR(info.st_mode) ? LibraryScan::NotDirectory
                      : errno == ENOENT ? LibraryScan::Missing : LibraryScan::Unavailable;
        return;
    }
    ListingHeapRoom heap_room;
    while (!cancelled || !cancelled()) {
        errno = 0;
        const auto* item = readdir(dir);
        if (!item) {
            if (errno) result.status = LibraryScan::Partial;
            break;
        }
        const std::string_view name(item->d_name);
        if (name.empty() || name.front() == '.' || name.size() > 240) continue;
        bool directory = item->d_type == DT_DIR;
        if (item->d_type == DT_UNKNOWN) {
            const auto child = absolute + "/" + item->d_name;
            struct stat info{};
#ifdef ESP_PLATFORM
            const int status = stat(child.c_str(), &info);
#else
            const int status = lstat(child.c_str(), &info);
#endif
            if (status != 0) {
                if (errno != ENOENT) result.status = LibraryScan::Partial;
                continue;
            }
            directory = S_ISDIR(info.st_mode);
            if (!directory && !S_ISREG(info.st_mode)) continue;
        } else if (!directory && item->d_type != DT_REG) continue;
        if (directory ? is_companion_directory(name) : !is_book_file(name)) continue;
        const auto path_length = listing.size() + 1 + name.size();
        if (!heap_room.reserve_entry(result, path_length + 1, name.size() + 1)) break;
        std::string path;
        path.reserve(path_length);
        path.append(listing).push_back('/');
        path.append(name);
        result.entries.push_back({std::move(path), std::string(name), directory});
        if (result.entries.size() == 512) {
            if (result.status != LibraryScan::Partial) result.status = LibraryScan::Limited;
            break;
        }
    }
    if (closedir(dir) != 0 && result.status != LibraryScan::NoMemory) result.status = LibraryScan::Partial;
    if (result.status == LibraryScan::Partial && result.entries.empty()) result.status = LibraryScan::Unavailable;
}

void enumerate_roots(const std::string& root, const std::vector<std::string>& roots,
                     LibraryListing& result, const std::function<bool()>& cancelled) {
    ListingHeapRoom heap_room;
    for (const auto& path : roots) {
        if (cancelled && cancelled()) return;
        struct stat info{};
        errno = 0;
        if (!safe_existing(root, path, &info)) {
            if (errno != ENOENT) result.status = LibraryScan::Partial;
            continue;
        }
        if (!S_ISDIR(info.st_mode)) continue;
        const auto name_start = path.find_last_of('/') + 1;
        if (!heap_room.reserve_entry(result, path.size() + 1, path.size() - name_start + 1)) return;
        result.entries.push_back({path, path.substr(name_start), true});
    }
    if (result.status == LibraryScan::Partial && result.entries.empty()) result.status = LibraryScan::Unavailable;
}

void rank_recent_entries(std::vector<Entry>& entries, const std::vector<RecentBook>& recent,
                         const std::function<bool()>& cancelled) {
    static_assert(RecentBook::limit <= 256);
    const auto count = std::min(recent.size(), RecentBook::limit);
    std::array<std::uint8_t, RecentBook::limit> by_path;
    const auto end = by_path.begin() + count;
    std::iota(by_path.begin(), end, 0);
    std::sort(by_path.begin(), end, [&](auto a, auto b) {
        PP_HOST_WORK(host_work::add(host_work::LibraryRankComparisons);)
        return recent[a].path < recent[b].path;
    });
    const auto lower = [&](const std::string& path) {
        return std::lower_bound(by_path.begin(), end, path, [&](auto index, const auto& key) {
            PP_HOST_WORK(host_work::add(host_work::LibraryRankComparisons);)
            return recent[index].path < key;
        });
    };
    for (auto& entry : entries) {
        if (cancelled && cancelled()) return;
        const auto exact = lower(entry.path);
        if (exact != end) {
            PP_HOST_WORK(host_work::add(host_work::LibraryRankComparisons);)
            if (recent[*exact].path == entry.path) entry.recent_rank = *exact;
        }
        if (entry.directory && exact != end) {
            const auto prefix = entry.path + "/";
            for (auto child = lower(prefix); child != end; ++child) {
                PP_HOST_WORK(host_work::add(host_work::LibraryRankComparisons);)
                if (recent[*child].path.compare(0, prefix.size(), prefix) != 0) break;
                entry.recent_rank = std::min<std::size_t>(entry.recent_rank, *child);
            }
        }
        if (entry.recent_rank < count) entry.opened_at = recent[entry.recent_rank].opened_at;
    }
}

void restore_omitted_entry(LibraryListing& listing) {
    if (!listing.omitted_entry) return;
    const auto index = std::min(listing.omitted_entry_index, listing.entries.size());
    listing.entries.insert(listing.entries.begin() + index, std::move(*listing.omitted_entry));
    listing.omitted_entry.reset();
    listing.omitted_entry_index = 0;
}

bool can_order(const LibraryListing& listing) {
    return listing.status == LibraryScan::Complete || listing.status == LibraryScan::Limited ||
        listing.status == LibraryScan::Partial;
}

}

bool is_book_file(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || !dot) return false;
    const std::string extension(name.substr(dot));
    return strcasecmp(extension.c_str(), ".epub") == 0 || strcasecmp(extension.c_str(), ".txt") == 0;
}

bool is_companion_directory(std::string_view name) {
    const auto dot = name.rfind('.');
    return dot != std::string_view::npos && strcasecmp(std::string(name.substr(dot)).c_str(), ".picopage") == 0;
}

std::string folder_summary(const std::string& root, const std::string& path, i18n::Language language,
                           const std::function<bool()>& stop) {
    constexpr unsigned entry_limit = 512;
    DIR* directory = opendir((root + "/" + path).c_str());
    if (!directory) return i18n::text(language, "文件夹");
    unsigned books = 0, folders = 0, seen = 0;
    while (const auto* item = readdir(directory)) {
        if (++seen > entry_limit || (stop && stop())) {
            closedir(directory);
            return i18n::text(language, "文件夹");
        }
        const std::string_view name(item->d_name);
        if (name.empty() || name.front() == '.') continue;
        if (item->d_type == DT_DIR) folders += !is_companion_directory(name);
        else if (item->d_type == DT_REG) books += is_book_file(name);
    }
    closedir(directory);
    std::string summary;
    if (folders) summary = i18n::format(language, "{count} 个文件夹", {{"count", std::to_string(folders)}});
    if (books) {
        if (folders) summary += " · ";
        summary += i18n::format(language, "{count} 本书", {{"count", std::to_string(books)}});
    }
    return summary.empty() ? i18n::text(language, "空文件夹") : summary;
}

LibraryHistory load_library_history(const FileStore& store, const ReaderSettings& settings) {
    if (settings.library_sort != "recent") return {};
    std::string error;
    auto books = store.load_recent_books(error, [](std::size_t bytes) {
        return ListingHeapRoom::current().fits(bytes + 1, 2 * bytes + RecentBook::limit * sizeof(RecentBook));
    });
    return {std::move(books), !error.empty()};
}

void update_library_resume_omission(LibraryListing& listing, std::string_view resume, bool show_resume) {
    show_resume = listing.recent && show_resume && !resume.empty();
    if (show_resume && listing.omitted_entry && listing.omitted_entry->path == resume) return;
    restore_omitted_entry(listing);
    if (!show_resume) return;
    const auto found = std::find_if(listing.entries.begin(), listing.entries.end(),
        [&](const auto& entry) { return !entry.directory && entry.path == resume; });
    if (found == listing.entries.end()) return;
    listing.omitted_entry_index = static_cast<std::size_t>(found - listing.entries.begin());
    listing.omitted_entry = std::move(*found);
    listing.entries.erase(found);
}

void order_library_listing(LibraryListing& listing, const ReaderSettings& settings, const std::string& folder,
    const std::string& resume, const LibraryHistory& history, bool preserve_status, const std::function<bool()>& cancelled) {
    if (!can_order(listing) || (cancelled && cancelled())) return;
    restore_omitted_entry(listing);
    for (auto& entry : listing.entries) {
        if (cancelled && cancelled()) return;
        entry.described = false;
        if (!preserve_status) entry.status.clear();
        entry.recent_rank = RecentBook::limit;
        entry.opened_at = 0;
    }
    const bool sort_by_recent = settings.library_sort == "recent" && !is_private_library_path(folder);
    listing.history_error = sort_by_recent && history.error;
    listing.recent = sort_by_recent && !history.error;
    listing.resume_opened_at = 0;
    if (sort_by_recent) {
        const auto& recent = history.books;
        if (!recent.empty()) rank_recent_entries(listing.entries, recent, cancelled);
        if (cancelled && cancelled()) return;
        const auto end = recent.begin() + std::min(recent.size(), RecentBook::limit);
        const auto last = std::find_if(recent.begin(), end, [&](const auto& item) { return item.path == resume; });
        if (last != end) listing.resume_opened_at = last->opened_at;
    }
    listing.folder_count = std::count_if(listing.entries.begin(), listing.entries.end(),
                                        [](const auto& entry) { return entry.directory; });
    const bool folders_first = settings.library_folders == "first" || !listing.recent;
    const bool descending = settings.library_sort == "name_desc";
    std::sort(listing.entries.begin(), listing.entries.end(), [&](const Entry& a, const Entry& b) {
        if (folders_first && a.directory != b.directory) return a.directory > b.directory;
        if (listing.recent && a.recent_rank != b.recent_rank) return a.recent_rank < b.recent_rank;
        if (a.directory != b.directory) return a.directory > b.directory;
        return descending ? a.name > b.name : a.name < b.name;
    });
    const auto& roots = settings.library_roots;
    update_library_resume_omission(listing, resume,
        folder.empty() || std::find(roots.begin(), roots.end(), folder) != roots.end());
}

LibraryListing scan_library_directory(const FileStore& store, const std::string& root,
    const ReaderSettings& settings, const std::string& folder, const std::string& resume,
    const std::function<bool()>& cancelled, LibraryListing* previous) {
    LibraryListing result;
    if (cancelled && cancelled()) return result;
    const auto& roots = settings.library_roots;
    if (previous) {
        result = std::move(*previous);
    } else {
        const auto listing = folder.empty() && roots.size() == 1 ? roots.front() : folder;
        const auto default_root = ReaderSettings::default_library_root;
        if (folder.empty() && std::find(roots.begin(), roots.end(), default_root) != roots.end()) {
            int error_number = 0;
            if (store.create_top_level_directory(default_root, error_number) == StoreStatus::IoError &&
                error_number && listing == default_root) {
                result.status = LibraryScan::CreateFailed;
                std::uint64_t total = 0, available = 1;
                result.create_full = error_number == ENOSPC || (store.card_space(total, available) && available == 0);
                result.create_denied = error_number == EACCES || error_number == EROFS;
                return result;
            }
        }
        if (listing.empty()) enumerate_roots(root, roots, result, cancelled);
        else enumerate_directory(root, listing, result, cancelled);
    }
    if (cancelled && cancelled()) return {};
    if (!can_order(result)) return result;
    const auto history = load_library_history(store, settings);
    order_library_listing(result, settings, folder, resume, history, false, cancelled);
    if (cancelled && cancelled()) return {};
    return result;
}
}
