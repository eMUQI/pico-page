#pragma once

#include "pico_page/store.h"

namespace pico_page {

struct LibraryEditWork {
    enum class Action { ListFolders, Move, Rename, Delete };
    struct Item {
        std::string path;
        StoreStatus status = StoreStatus::Cancelled;
        std::string moved_to = {};
    };
    struct Folder {
        std::string path;
        unsigned depth = 0;
    };
    Action action = Action::ListFolders;
    std::vector<Item> items;
    std::vector<std::string> roots;
    std::string destination;
    bool create_destination = false;
    StoreStatus destination_status = StoreStatus::Ok;
    std::vector<Folder> folders;
    bool folders_complete = true;

    void run(const std::string& root, i18n::Language language, const std::function<bool()>& stop);
};

}
