#include "library_edit.h"
#include "content_job.h"
#include "library_listing.h"

#include <algorithm>
#include <dirent.h>

namespace pico_page {
namespace {
constexpr std::size_t folder_limit = 128, scanned_entry_limit = 2000;
constexpr unsigned depth_limit = 8;

std::string file_name(const std::string& path) {
    const auto slash = path.rfind('/');
    return path.substr(slash == std::string::npos ? 0 : slash + 1);
}

void list_folders(const std::string& root, LibraryEditWork& work, const std::function<bool()>& stop) {
    std::size_t scanned = 0;
    std::vector<LibraryEditWork::Folder> waiting;
    for (auto path = work.roots.rbegin(); path != work.roots.rend(); ++path)
        if (safe_existing(root, *path)) waiting.push_back({*path, 0});
    while (!waiting.empty() && !stop()) {
        auto folder = std::move(waiting.back());
        waiting.pop_back();
        if (work.folders.size() == folder_limit) { work.folders_complete = false; return; }
        work.folders.push_back(folder);
        std::vector<std::string> children;
        if (DIR* directory = opendir((root + "/" + folder.path).c_str())) {
            while (const auto* entry = readdir(directory)) {
                if (stop()) break;
                if (++scanned > scanned_entry_limit) { work.folders_complete = false; break; }
                const std::string_view name(entry->d_name);
                if (entry->d_type == DT_DIR && !name.empty() && name.front() != '.' && name.size() <= kMaxLibraryNameBytes &&
                    !app_detail::is_companion_directory(name)) children.emplace_back(name);
            }
            closedir(directory);
        }
        if (children.empty()) continue;
        if (folder.depth == depth_limit) { work.folders_complete = false; continue; }
        std::sort(children.begin(), children.end(), std::greater<>());
        for (const auto& name : children) waiting.push_back({folder.path + "/" + name, folder.depth + 1});
    }
}
}

void LibraryEditWork::run(const std::string& root, i18n::Language language, const std::function<bool()>& stop) {
    if (action == Action::ListFolders) { list_folders(root, *this, stop); return; }
    const FileStore store(root);
    if (create_destination) {
        destination_status = store.create_library_folder(destination);
        if (destination_status != StoreStatus::Ok) return;
    }
    for (auto& item : items) {
        if (stop()) return;
        if (action == Action::Delete) { item.status = store.remove_library_item(item.path); continue; }
        item.moved_to = action == Action::Rename ? destination : destination + "/" + file_name(item.path);
        item.status = store.move_library_item(item.path, item.moved_to, language);
    }
}

}
