#include "pico_page/store.h"
#include "store_internal.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pico_page {
namespace {
constexpr const char* move_record_path = "PicoPage/data/library-move.txt";
constexpr const char* move_record_header = "PPMOVE1\n";
constexpr std::size_t move_record_limit = 2 * 1024 + 16;
constexpr const char* companion_suffix = ".picopage";

struct LibraryMove { std::string from, to; };

std::string parent_of(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? "" : path.substr(0, slash);
}

std::string name_of(const std::string& path) {
    const auto slash = path.rfind('/');
    return path.substr(slash == std::string::npos ? 0 : slash + 1);
}

bool ends_with_ignoring_case(const std::string& value, const char* suffix) {
    const std::string_view ending(suffix);
    return value.size() >= ending.size() && strcasecmp(value.c_str() + value.size() - ending.size(), suffix) == 0;
}

bool book_name(const std::string& name) {
    return ends_with_ignoring_case(name, ".epub") || ends_with_ignoring_case(name, ".txt");
}

bool desktop_metadata(const std::string& name) {
    return name.compare(0, 2, "._") == 0 || strcasecmp(name.c_str(), ".DS_Store") == 0 ||
           strcasecmp(name.c_str(), "Thumbs.db") == 0 || strcasecmp(name.c_str(), "desktop.ini") == 0;
}

StoreStatus visit_books(const std::string& root, const std::string& path,
                        const std::function<StoreStatus(const std::string&)>& visit) {
    std::vector<std::string> pending{path};
    while (!pending.empty()) {
        const auto folder = std::move(pending.back());
        pending.pop_back();
        DIR* entries = opendir((root + "/" + folder).c_str());
        if (!entries) return StoreStatus::IoError;
        std::vector<std::string> books;
        errno = 0;
        while (const auto* entry = readdir(entries)) {
            const std::string name(entry->d_name);
            if (entry->d_type != DT_DIR || name.front() == '.') continue;
            const auto child = folder + "/" + name;
            if (ends_with_ignoring_case(name, companion_suffix)) books.push_back(child.substr(0, child.size() - std::strlen(companion_suffix)));
            else pending.push_back(child);
        }
        const bool read_failed = errno != 0;
        if (closedir(entries) != 0 || read_failed) return StoreStatus::IoError;
        for (const auto& book : books)
            if (const auto status = visit(book); status != StoreStatus::Ok) return status;
    }
    return StoreStatus::Ok;
}

StoreStatus remove_bookless_folder(const std::string& absolute) {
    DIR* entries = opendir(absolute.c_str());
    if (!entries) return StoreStatus::IoError;
    std::vector<std::string> records, metadata;
    bool occupied = false;
    errno = 0;
    while (const auto* entry = readdir(entries)) {
        const std::string name(entry->d_name);
        if (name == "." || name == "..") continue;
        if (entry->d_type == DT_DIR && ends_with_ignoring_case(name, companion_suffix)) records.push_back(name);
        else if (entry->d_type == DT_REG && desktop_metadata(name)) metadata.push_back(name);
        else { occupied = true; break; }
    }
    const bool read_failed = !occupied && errno != 0;
    if (closedir(entries) != 0 || read_failed) return StoreStatus::IoError;
    if (occupied) return StoreStatus::FolderNotEmpty;
    for (const auto& name : metadata)
        if (unlink((absolute + "/" + name).c_str()) != 0) return StoreStatus::IoError;
    for (const auto& name : records) {
        const auto status = store_internal::remove_directory_tree(absolute + "/" + name);
        if (status != StoreStatus::Ok) return status;
    }
    return rmdir(absolute.c_str()) == 0 ? StoreStatus::Ok : StoreStatus::IoError;
}

bool library_path(const std::string& path) {
    if (!store_internal::relative_path(path)) return false;
    for (std::size_t start = 0; start < path.size();) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto part = path.substr(start, end - start);
        if (ends_with_ignoring_case(part, companion_suffix) || (!start && strcasecmp(part.c_str(), "PicoPage") == 0)) return false;
        start = end + 1;
    }
    return true;
}

bool present(const std::string& root, const std::string& path) {
    return store_internal::safe_path(root, path) == StoreStatus::Ok;
}

bool rename_item(const std::string& root, const std::string& from, const std::string& to) {
    if (std::rename((root + "/" + from).c_str(), (root + "/" + to).c_str()) != 0) return false;
    return store_internal::sync_directory(root + "/" + parent_of(to)) &&
           (parent_of(from) == parent_of(to) || store_internal::sync_directory(root + "/" + parent_of(from)));
}

void discard_move_record(const std::string& root) {
    if (unlink((root + "/" + move_record_path).c_str()) == 0) store_internal::sync_directory(root + "/PicoPage/data");
}

StoreStatus read_move_record(const std::string& root, LibraryMove& move) {
    std::string bytes;
    const auto status = store_internal::read_file(root, move_record_path, move_record_limit, bytes);
    if (status != StoreStatus::Ok) return status;
    const std::string_view header(move_record_header);
    const auto split = bytes.find('\n', header.size());
    if (bytes.compare(0, header.size(), header) != 0 || split == std::string::npos || bytes.back() != '\n') return StoreStatus::Invalid;
    move = {bytes.substr(header.size(), split - header.size()), bytes.substr(split + 1, bytes.size() - split - 2)};
    return library_path(move.from) && library_path(move.to) ? StoreStatus::Ok : StoreStatus::Invalid;
}
}

bool is_private_library_path(std::string_view path) {
    constexpr std::string_view root(kPrivateLibraryRoot);
    return path.size() >= root.size() && strncasecmp(path.data(), root.data(), root.size()) == 0 &&
           (path.size() == root.size() || path[root.size()] == '/');
}

bool valid_library_name(const std::string& name) {
    if (name.empty() || name.size() > kMaxLibraryNameBytes || name.front() == '.' || name.front() == ' ' ||
        name.back() == '.' || name.back() == ' ' || name.find_first_of("\"*/:<>?\\|") != std::string::npos ||
        ends_with_ignoring_case(name, companion_suffix)) return false;
    return std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

StoreStatus FileStore::move_library_item(const std::string& from, const std::string& to, i18n::Language language) const {
    if (!library_path(from) || !library_path(to) || (name_of(to) != name_of(from) && !valid_library_name(name_of(to)))) return StoreStatus::UnsafePath;
    finish_library_move();
    if (store_internal::safe_path(root_, move_record_path) != StoreStatus::Missing) return StoreStatus::IoError;
    auto status = store_internal::safe_path(root_, from);
    if (status != StoreStatus::Ok) return status;
    struct stat info{};
    if (stat((root_ + "/" + from).c_str(), &info) != 0) return StoreStatus::IoError;
    const bool directory = S_ISDIR(info.st_mode);
    if (!directory && (!book_name(name_of(from)) || !book_name(name_of(to)))) return StoreStatus::UnsafePath;
    if (directory && to.compare(0, from.size() + 1, from + "/") == 0) return StoreStatus::Invalid;
    if (!parent_of(to).empty() && !present(root_, parent_of(to))) return StoreStatus::Missing;

    const bool same_name = strcasecmp(from.c_str(), to.c_str()) == 0;
    const auto companion = from + companion_suffix, target_companion = to + companion_suffix;
    const auto companion_status = directory ? StoreStatus::Missing : store_internal::safe_path(root_, companion);
    const auto target_companion_status = directory ? StoreStatus::Missing : store_internal::safe_path(root_, target_companion);
    for (const auto checked : {companion_status, target_companion_status})
        if (checked != StoreStatus::Ok && checked != StoreStatus::Missing) return checked;
    const bool move_companion = companion_status == StoreStatus::Ok;
    status = store_internal::safe_path(root_, to);
    if (!same_name && status == StoreStatus::Ok) return StoreStatus::NameInUse;
    if (status != StoreStatus::Ok && status != StoreStatus::Missing) return status;
    if (!same_name && target_companion_status == StoreStatus::Ok) return StoreStatus::NameInUse;

    std::vector<std::string> opened;
    if (directory) {
        std::string error;
        for (const auto& book : load_recent_books(error))
            if (book.path.compare(0, from.size() + 1, from + "/") == 0) opened.push_back(book.path);
    } else opened.push_back(from);
    std::vector<std::pair<std::string, std::pair<std::string, std::string>>> positions;
    for (const auto& path : opened) {
        auto position = recalled_position(path, language);
        if (!position.second.empty()) positions.emplace_back(to + path.substr(from.size()), std::move(position));
    }

    const bool from_private = is_private_library_path(from), to_private = is_private_library_path(to);
    if (to_private && !from_private) {
        status = rebind_moved_books(from, to);
        if (status != StoreStatus::Ok) return status;
    }
    std::string error;
    status = store_internal::commit_file(root_, move_record_path, std::nullopt, move_record_header + from + "\n" + to + "\n",
                                         move_record_limit, error);
    if (status != StoreStatus::Ok) return status;
    if (!rename_item(root_, from, to)) {
        if (present(root_, from)) discard_move_record(root_);
        return StoreStatus::IoError;
    }
    if (move_companion && !rename_item(root_, companion, target_companion)) {
        if (present(root_, companion) && rename_item(root_, to, from)) discard_move_record(root_);
        return StoreStatus::IoError;
    }
    rename_opened_paths(from, to);
    if (from_private && !to_private) rebind_moved_books(to, to);
    discard_move_record(root_);
    for (const auto& [path, position] : positions)
        if (const auto record = store_internal::position_cache_record(root_, path)) {
            const auto bytes = encode_cached_position(path, *record, position.first, position.second, language);
            if (!bytes.empty()) save_cache(position_cache_name(path), bytes);
        }
    return StoreStatus::Ok;
}

StoreStatus FileStore::rebind_moved_books(const std::string& located, const std::string& target) const {
    struct stat info{};
    if (stat((root_ + "/" + located).c_str(), &info) != 0) return StoreStatus::IoError;
    if (!S_ISDIR(info.st_mode)) return rebind_moved_statistics(located, target);
    return visit_books(root_, located, [&](const std::string& book) {
        return rebind_moved_statistics(book, target + book.substr(located.size()));
    });
}

void FileStore::finish_library_move() const {
    LibraryMove move;
    const auto recorded = read_move_record(root_, move);
    if (recorded != StoreStatus::Ok && recorded != StoreStatus::Invalid) return;
    if (recorded == StoreStatus::Ok) {
        const auto companion = move.from + companion_suffix, target = move.to + companion_suffix;
        const auto source_status = store_internal::safe_path(root_, move.from), target_status = store_internal::safe_path(root_, move.to);
        const auto companion_status = store_internal::safe_path(root_, companion);
        const auto target_companion_status = store_internal::safe_path(root_, target);
        for (const auto checked : {source_status, target_status, companion_status, target_companion_status})
            if (checked == StoreStatus::IoError) return;
        if (source_status != StoreStatus::Ok && target_status == StoreStatus::Ok) {
            if (companion_status == StoreStatus::Ok && target_companion_status != StoreStatus::Ok &&
                !rename_item(root_, companion, target)) return;
            rename_opened_paths(move.from, move.to);
            if (is_private_library_path(move.from) && !is_private_library_path(move.to)) rebind_moved_books(move.to, move.to);
        }
    }
    discard_move_record(root_);
}

StoreStatus FileStore::create_library_folder(const std::string& path) const {
    if (!library_path(path) || !valid_library_name(name_of(path))) return StoreStatus::UnsafePath;
    const auto status = store_internal::safe_path(root_, path);
    if (status == StoreStatus::Ok) return StoreStatus::NameInUse;
    if (status != StoreStatus::Missing) return status;
    if (!parent_of(path).empty() && !present(root_, parent_of(path))) return StoreStatus::Missing;
    return mkdir((root_ + "/" + path).c_str(), 0700) == 0 && store_internal::sync_directory(root_ + "/" + parent_of(path))
        ? StoreStatus::Ok : StoreStatus::IoError;
}

StoreStatus FileStore::remove_library_item(const std::string& path) const {
    if (!library_path(path)) return StoreStatus::UnsafePath;
    const auto status = store_internal::safe_path(root_, path);
    if (status != StoreStatus::Ok) return status;
    const auto absolute = root_ + "/" + path;
    struct stat info{};
    if (stat(absolute.c_str(), &info) != 0) return StoreStatus::IoError;
    if (S_ISDIR(info.st_mode)) {
        const auto removed = remove_bookless_folder(absolute);
        if (removed != StoreStatus::Ok) return removed;
    } else {
        if (!book_name(name_of(path))) return StoreStatus::UnsafePath;
        if (unlink(absolute.c_str()) != 0) return StoreStatus::IoError;
    }
    return store_internal::sync_directory(root_ + "/" + parent_of(path)) ? StoreStatus::Ok : StoreStatus::IoError;
}

}
