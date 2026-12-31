#include "app_impl.h"

namespace pico_page {
namespace {
constexpr int target_list_top = 184, target_row_height = 88;
constexpr std::size_t targets_per_screen = 10;
constexpr std::size_t results_per_screen = 6;
constexpr const char* common_folder_names[] = {
    "小说", "散文", "历史", "传记", "技术", "漫画", "在读", "待读", "读完", "收藏",
};

std::string parent_folder(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? "" : path.substr(0, slash);
}

bool inside_folder(const std::string& path, const std::string& folder) {
    return path == folder || path.compare(0, folder.size() + 1, folder + "/") == 0;
}

std::string storable_name(std::string name, std::size_t limit) {
    for (auto& c : name)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f || std::strchr("\"*/:<>?\\|", c)) c = '-';
    if (name.size() > limit) {
        while (limit && (static_cast<unsigned char>(name[limit]) & 0xc0) == 0x80) --limit;
        name.resize(limit);
    }
    const auto first = name.find_first_not_of(". "), last = name.find_last_not_of(". ");
    return first == std::string::npos ? "" : name.substr(first, last - first + 1);
}
}

bool ReaderApp::Impl::organizer_selected(const std::string& path) const {
    return std::find(organizer.selected.begin(), organizer.selected.end(), path) != organizer.selected.end();
}

std::string ReaderApp::Impl::folder_label(const std::string& path) const {
    return path == library_home_root ? std::string(tr("书库")) : path == kPrivateLibraryRoot ? std::string(tr("私密书架")) : basename(path);
}

const app_detail::Entry* ReaderApp::Impl::listed_entry(const std::string& path) const {
    if (library_listing.omitted_entry && library_listing.omitted_entry->path == path) return &*library_listing.omitted_entry;
    const auto found = std::find_if(library_listing.entries.begin(), library_listing.entries.end(),
                                    [&](const auto& entry) { return entry.path == path; });
    return found == library_listing.entries.end() ? nullptr : &*found;
}

std::string ReaderApp::Impl::organizer_item_title(const std::string& path) const {
    if (path == detail_path && organizer.from_details && !detail_metadata.title.empty() && detail_metadata.title != basename(path))
        return trf("《{title}》", {{"title", detail_metadata.title}});
    const auto* entry = listed_entry(path);
    if (entry && entry->directory) return trf("「{name}」", {{"name", entry->name}});
    return trf("《{title}》", {{"title", entry ? entry_title(*entry) : book_file_title(path)}});
}

std::string ReaderApp::Impl::organizer_item_names() const {
    constexpr std::size_t shown = 3;
    std::string names;
    const bool chinese = settings.language == i18n::Language::SimplifiedChinese || settings.language == i18n::Language::TraditionalChinese;
    for (std::size_t i = 0; i < std::min(shown, organizer.selected.size()); ++i) {
        if (i && !chinese) names += ", ";
        names += organizer_item_title(organizer.selected[i]);
    }
    return organizer.selected.size() > shown
        ? trf("{names}等 {count} 项", {{"names", names}, {"count", std::to_string(organizer.selected.size())}}) : names;
}

void ReaderApp::Impl::open_organizer() {
    const auto first_visible = library_begin();
    organizer = {};
    organizer.active = true;
    app_detail::update_library_resume_omission(library_listing, "", false);
    library_page = std::min(first_visible / library_page_size(), library_pages() - 1);
    message.clear();
    draw_library(); overlay();
}

void ReaderApp::Impl::close_organizer() {
    const auto first_visible = library_begin();
    organizer = {};
    app_detail::update_library_resume_omission(library_listing, has_book() ? book_path : last_book, library_resume());
    const auto first_page = library_first_page_size();
    library_page = first_visible < first_page ? 0 : 1 + (first_visible - first_page) / library_page_entries;
    library_page = std::min(library_page, library_pages() - 1);
    draw_library(); overlay();
}

void ReaderApp::Impl::draw_organizer(bool decode, bool& undecoded) {
    const auto count = organizer.selected.size();
    header(tr("整理"), Back, folder.empty() ? std::string(tr("书库")) : folder_label(folder), 420);
    const bool all = count == library_listing.entries.size();
    header_action(OrganizeAll, all ? tr("取消全选") : tr("全选"));
    strip(116, 76, count ? trf("已选 {count} 项", {{"count", std::to_string(count)}}) : std::string(tr("点选书或文件夹")),
          {{OrganizeNewFolder, tr("新建文件夹")}}, 24);
    draw_library_entries(216, decode, undecoded);
    constexpr int button_width = 188, button_step = 212;
    const ActionButton commands[] = {{OrganizeMove, tr("移动"), count > 0}, {OrganizeRename, tr("重命名"), count == 1},
                                     {OrganizeDelete, tr("删除"), count > 0}};
    for (int i = 0; i < 3; ++i) {
        const int x = page_left + i * button_step;
        if (commands[i].enabled) button(commands[i].id, commands[i].label, x, paged_action_top, button_width, action_height);
        else disabled_button(commands[i].label, x, paged_action_top, button_width, action_height);
    }
    footer_bar(notice(), library_page, library_pages(), true);
}

void ReaderApp::Impl::draw_move_targets() {
    view = View::OrganizeMove;
    hits.clear(); canvas.clear();
    const auto new_folder = tr("新建文件夹");
    header(tr("移动到"), Back, organizer.from_details ? tr("书籍详情") : tr("整理"), page_right - text_width(new_folder, 28) - 24);
    header_action(OrganizeNewFolder, new_folder);
    label(library_text_font(), trf("点选文件夹，立即移动{names}", {{"names", organizer_item_names()}}), page_left, 136, 24, page_width, muted);
    const auto& folders = organizer.work->folders;
    const auto screens = std::max<std::size_t>(1, (folders.size() + targets_per_screen - 1) / targets_per_screen);
    organizer.folder_page = std::min(organizer.folder_page, screens - 1);
    const auto begin = organizer.folder_page * targets_per_screen, end = std::min(begin + targets_per_screen, folders.size());
    auto& font = library_text_font();
    for (auto i = begin; i < end; ++i) {
        const auto& target = folders[i];
        const bool current = std::all_of(organizer.selected.begin(), organizer.selected.end(),
                                         [&](const auto& path) { return parent_folder(path) == target.path; });
        const bool within_selection = std::any_of(organizer.selected.begin(), organizer.selected.end(),
                                                  [&](const auto& path) { return inside_folder(target.path, path); });
        const bool available = !current && !within_selection;
        const std::uint8_t gray = available ? 1 : unavailable;
        const int y = target_list_top + static_cast<int>(i - begin) * target_row_height, middle = y + target_row_height / 2;
        const int left = page_left + static_cast<int>(std::min(target.depth, 6U)) * 40;
        folder_icon(left, middle - 15, 36, 30, gray);
        const int right = current ? page_right - label_right(tr("当前位置"), page_right, middle - 16, 24, 220, muted) - 24 : page_right;
        label(target.depth ? font : ui, folder_label(target.path), left + 56, middle - 18, 28, right - left - 56, gray);
        if (i + 1 < end) rule(y + target_row_height - 2);
        if (available) hits.push_back({0, y, 684, target_row_height, OrganizeFolderBase + static_cast<int>(i)});
    }
    footer_bar(organizer.work->folders_complete ? "" : tr("文件夹较多，只列出一部分"), organizer.folder_page, screens);
}

void ReaderApp::Impl::draw_organizer_deletion() {
    view = View::OrganizeDelete;
    std::size_t folders = 0;
    for (const auto& path : organizer.selected)
        if (const auto* entry = listed_entry(path)) folders += entry->directory;
    const auto count = organizer.selected.size();
    const auto amount = std::to_string(count);
    std::vector<std::string> explanation;
    if (folders < count) explanation.push_back(tr("原书会从 TF 卡删除。阅读记录和排版设置会保留，把同名原书放回原文件夹即可恢复。"));
    if (folders) explanation.push_back(tr("文件夹里没有书时才能删除，留下的阅读记录会一并删除。"));
    sheet(count == 1 ? std::string(folders ? tr("删除这个文件夹？") : tr("删除这本书？")) : !folders ? trf("删除 {count} 本书？", {{"count", amount}}) : folders == count ? trf("删除 {count} 个文件夹？", {{"count", amount}}) :
          trf("删除 {count} 项？", {{"count", amount}}), explanation, "", 0, organizer_item_names());
    actions({Back, tr("取消")}, {OrganizeConfirm, folders ? tr("删除") : tr("删除原书")}, Emphasis::Left);
}

void ReaderApp::Impl::draw_organizer_result() {
    view = View::OrganizeResult;
    hits.clear(); canvas.clear();
    header(tr("整理结果"), 0);
    const auto& work = *organizer.work;
    const bool deleting = work.action == LibraryEditWork::Action::Delete;
    std::vector<Row> failures;
    std::size_t failed = 0;
    for (const auto& item : work.items) {
        if (item.status == StoreStatus::Ok) continue;
        if (++failed > results_per_screen) continue;
        const auto reason_text = item.status == StoreStatus::NameInUse ? trf("「{folder}」里已有同名文件或阅读记录", {{"folder", folder_label(parent_folder(item.moved_to))}}) :
            std::string(item.status == StoreStatus::Cancelled ? tr("已停止，没有处理") : item.status == StoreStatus::FolderNotEmpty ? tr("里面还有书、文件夹或其他文件") :
                        item.status == StoreStatus::Missing ? tr("文件已不在原来的位置") : tr("TF 卡读写失败，请检查后重试"));
        failures.push_back({0, basename(item.path), reason_text, "", Row::Trail::None, true, true});
    }
    const auto done = work.items.size() - failed;
    int y = headline(trf(deleting ? "{count} 项没有删除" : "{count} 项没有移动", {{"count", std::to_string(failed)}}), 140) + 12;
    if (done) y = note(deleting ? trf("另外 {count} 项已删除。", {{"count", std::to_string(done)}}) :
                       trf("另外 {count} 项已移到「{folder}」。", {{"count", std::to_string(done)}, {"folder", folder_label(work.destination)}}), y);
    y = rows(y + 40, failures, 112);
    if (failed > results_per_screen) note(trf("还有 {count} 项未列出。", {{"count", std::to_string(failed - results_per_screen)}}), y + 24);
    action({OrganizeDone, tr("完成")});
}

void ReaderApp::Impl::open_name_entry(bool folder_name) {
    organizer.entry_from_targets = view == View::OrganizeMove;
    organizer.names.clear(); organizer.extension.clear();
    const auto add = [&](const std::string& name) {
        const auto value = storable_name(name, kMaxLibraryNameBytes - organizer.extension.size());
        if (!value.empty() && std::find(organizer.names.begin(), organizer.names.end(), value) == organizer.names.end())
            organizer.names.push_back(value);
    };
    std::string current;
    if (folder_name) {
        constexpr std::size_t author_choices = 5;
        for (const auto& path : organizer.selected) {
            const auto* entry = listed_entry(path);
            if (organizer.from_details) add(detail_metadata.author);
            else if (entry && organizer.names.size() < author_choices) add(entry->author);
        }
        for (const auto* name : common_folder_names) add(tr(name));
    } else {
        const auto& path = organizer.selected.front();
        const auto* entry = listed_entry(path);
        current = basename(path);
        if (!entry || !entry->directory) {
            organizer.extension = current.substr(current.rfind('.'));
            current.resize(current.size() - organizer.extension.size());
            const auto title = organizer.from_details ? detail_metadata.title : entry ? entry->title : "";
            const auto author = organizer.from_details ? detail_metadata.author : entry ? entry->author : "";
            if (!title.empty() && title != basename(path)) {
                if (title != current) add(title);
                if (!author.empty()) { add(title + " - " + author); add(author + " - " + title); }
            }
        }
    }
    organizer.original_name = current;
    open_entry(folder_name ? TextEntry::Field::FolderName : TextEntry::Field::FileName, current);
}

void ReaderApp::Impl::draw_name_entry() {
    const bool folder_name = entry.field == TextEntry::Field::FolderName;
    const auto back_label = organizer.entry_from_targets ? tr("移动到") : organizer.from_details ? tr("书籍详情") : tr("整理");
    header(folder_name ? tr("新建文件夹") : tr("重命名"), Back, back_label);
    draw_entry_field(128, organizer.extension);
    const auto count = organizer.selected.size();
    std::string hint;
    if (entry.name_issue == TextEntry::NameIssue::InUse)
        hint = trf("「{folder}」里已有同名文件或阅读记录，请换一个名称。", {{"folder", folder_label(organizer_folder())}});
    else if (entry.name_issue == TextEntry::NameIssue::WriteFailed)
        hint = tr("没有完成，请检查 TF 卡后重试。");
    else if (entry.name_issue == TextEntry::NameIssue::InputRejected)
        hint = folder_name && count
            ? trf("超出长度上限，未输入。选中的 {count} 项会一起移进去。", {{"count", std::to_string(count)}})
            : std::string(tr("超出长度上限，未输入。"));
    else if (entry.value.size() > entry_limit())
        hint = tr("名称过长，请删减。");
    else if (!entry.value.empty() && entry.value.find_first_not_of(' ') == std::string::npos)
        hint = tr("请输入名称。");
    else if (!entry.value.empty() && !valid_library_name(entry.value + organizer.extension))
        hint = tr("名称不能以点或空格开头结尾，也不能包含 \" * / : < > ? \\ |");
    if (hint.empty() && folder_name)
        hint = count ? trf("建在「{folder}」里，选中的 {count} 项会一起移进去。", {{"folder", folder_label(organizer_folder())}, {"count", std::to_string(count)}})
                     : trf("建在「{folder}」里。", {{"folder", folder_label(organizer_folder())}});
    if (hint.empty())
        hint = organizer.extension.empty() ? tr("里面的书和阅读记录不受影响。") : tr("只改 TF 卡里的文件名，阅读记录会一起保留。");
    note(hint, 224);
    constexpr int names_label_top = 312, names_top = 352;
    if (!organizer.names.empty())
        label(folder_name ? tr("作者和常用名称") : tr("使用书里的信息"), page_left, names_label_top, 24, 440, muted);
    if (!entry.value.empty()) {
        const int width = label_right(tr("清空"), page_right, names_label_top, 24, 160);
        hits.push_back({page_right - width - 24, names_label_top - 24, width + 60, 72, EntryClear});
    }
    auto& font = library_text_font();
    const int columns = folder_name ? 3 : 1, row_height = folder_name ? 72 : 88, column_width = page_width / columns;
    const int rows_shown = std::min<int>((keyboard_top - names_top) / row_height, (static_cast<int>(organizer.names.size()) + columns - 1) / columns);
    for (int i = 0; i < std::min<int>(rows_shown * columns, static_cast<int>(organizer.names.size())); ++i) {
        const int x = page_left + i % columns * column_width, y = names_top + i / columns * row_height;
        label(font, organizer.names[static_cast<std::size_t>(i)], x, y + row_height / 2 - 19, 28, column_width - 16);
        hits.push_back({i % columns ? x : 0, y, i % columns ? column_width : column_width + page_left, row_height, OrganizeNameBase + i});
    }
    for (int row = 1; row < rows_shown; ++row) rule(names_top + row * row_height - 2);
    draw_keyboard();
}

std::string ReaderApp::Impl::organizer_folder() const {
    return organizer.from_details ? parent_folder(detail_path) : folder.empty() ? library_home_root : folder;
}

void ReaderApp::Impl::name_entry_done() {
    auto work = std::make_shared<LibraryEditWork>();
    work->destination = organizer_folder() + "/" + entry.value + organizer.extension;
    if (entry.field == TextEntry::Field::FolderName) {
        work->action = LibraryEditWork::Action::Move;
        work->create_destination = true;
    } else {
        work->action = LibraryEditWork::Action::Rename;
        work->destination = parent_folder(organizer.selected.front()) + "/" + entry.value + organizer.extension;
    }
    for (const auto& path : organizer.selected) work->items.push_back({path});
    begin_library_edit(std::move(work));
}

void ReaderApp::Impl::begin_library_edit(std::shared_ptr<LibraryEditWork> work) {
    const bool listing_only = work->action == LibraryEditWork::Action::ListFolders;
    if (!listing_only) {
        if (!bookmark_io_ready()) return;
        if (!persist()) { error(message); return; }
        if (has_book() && std::any_of(work->items.begin(), work->items.end(),
                                      [&](const auto& item) { return inside_folder(book_path, item.path); })) close_current_book();
        clear_prefetch(); counting_session.reset(); identities.clear();
    }
    abandon_content();
    if (counting_job) counting_job->cancel();
    ContentJob::Request request;
    request.kind = ContentJob::Kind::EditLibrary;
    request.generation = foreground_generation;
    request.root = root;
    request.library_language = settings.language;
    request.library_edit = std::move(work);
    const auto action = request.library_edit->action;
    pending_content = std::move(request);
    loading(listing_only ? tr("正在读取文件夹…") : action == LibraryEditWork::Action::Delete ? tr("正在删除…") : tr("正在移动…"));
}

void ReaderApp::Impl::cancel_library_edit() {
    const auto work = pending_content ? pending_content->library_edit : foreground_job->request.library_edit;
    const bool started = foreground_job && foreground_job->started();
    if (started && work->action != LibraryEditWork::Action::ListFolders) {
        foreground_job->cancel();
        return;
    }
    abandon_content();
    if (organizer.from_details) draw_details();
    else draw_library();
    overlay();
}

static void relocate_path(std::string& path, const LibraryEditWork::Item& item) {
    if (item.status == StoreStatus::Ok && !path.empty() && inside_folder(path, item.path))
        path = item.moved_to.empty() ? "" : item.moved_to + path.substr(item.path.size());
}

void ReaderApp::Impl::relocate_edited_items(const LibraryEditWork& work) {
    for (const auto& item : work.items) {
        if (item.status != StoreStatus::Ok) continue;
        relocate_path(last_book, item); relocate_path(last_recorded, item);
        for (auto& source : statistics_sources) if (!item.moved_to.empty()) relocate_path(source.second.path, item);
        if (is_private_library_path(last_book)) {
            std::string detail;
            last_book = last_recorded = store.load_last_book(detail).value_or("");
        }
        covers.erase(std::remove_if(covers.begin(), covers.end(), [&](const auto& cover) { return inside_folder(cover.path, item.path); }), covers.end());
    }
}

void ReaderApp::Impl::finish_library_edit(const std::shared_ptr<LibraryEditWork>& work) {
    if (work->action == LibraryEditWork::Action::ListFolders) {
        organizer.work = work;
        organizer.folder_page = 0;
        draw_move_targets(); overlay();
        return;
    }
    const bool rename = work->action == LibraryEditWork::Action::Rename;
    const auto name_status = rename ? work->items.front().status : work->destination_status;
    if ((rename || work->create_destination) && name_status != StoreStatus::Ok) {
        entry.name_issue = name_status == StoreStatus::NameInUse ? TextEntry::NameIssue::InUse : TextEntry::NameIssue::WriteFailed;
        draw_entry(); overlay();
        return;
    }
    organizer.work = work;
    entry = {};
    std::string relocated = detail_path;
    std::size_t failed = 0;
    for (const auto& item : work->items) {
        if (item.status != StoreStatus::Ok) ++failed;
        relocate_path(relocated, item);
    }
    organizer.relocated_detail = relocated;
    if (failed) { draw_organizer_result(); overlay(); return; }
    const auto count = std::to_string(work->items.size());
    message = rename ? std::string(tr("已重命名")) :
        work->action == LibraryEditWork::Action::Delete ? trf("已删除 {count} 项", {{"count", count}}) :
        work->items.empty() ? trf("已新建「{folder}」", {{"folder", basename(work->destination)}}) :
        trf("已移动 {count} 项到「{folder}」", {{"count", count}, {"folder", folder_label(work->destination)}});
    leave_organizer();
}

void ReaderApp::Impl::leave_organizer() {
    const bool from_details = organizer.from_details;
    const auto path = organizer.relocated_detail;
    organizer = {};
    library_resume_labels.reset();
    scan_library();
    if (from_details && !path.empty() && is_private_library_path(path) == is_private_library_path(folder)) inspect_book(path, true);
    else draw_library();
    overlay();
}

bool ReaderApp::Impl::organizer_back() {
    if (view == View::TextEntry && entry.is_library_name()) {
        entry = {};
        if (organizer.entry_from_targets) draw_move_targets();
        else if (organizer.from_details) draw_details();
        else draw_library();
    } else if (view == View::OrganizeResult) { leave_organizer(); return true; }
    else if (view == View::OrganizeMove && organizer.from_details) draw_details();
    else if (view == View::OrganizeMove || view == View::OrganizeDelete) draw_library();
    else if (view == View::Library && organizer.active) { close_organizer(); return true; }
    else return false;
    overlay();
    return true;
}

bool ReaderApp::Impl::organizer_control(int id) {
    if (id == DetailMove || id == DetailRename) {
        organizer = {};
        organizer.from_details = true;
        organizer.selected = {detail_path};
        id = id == DetailMove ? OrganizeMove : OrganizeRename;
    }
    if (view == View::Library && organizer.active && id >= EntryBase && id < TocBase) {
        const auto& path = library_listing.entries[static_cast<std::size_t>(id - EntryBase)].path;
        const auto found = std::find(organizer.selected.begin(), organizer.selected.end(), path);
        if (found == organizer.selected.end()) organizer.selected.push_back(path);
        else organizer.selected.erase(found);
        draw_library(false, true); overlay();
        return true;
    }
    if (view == View::OrganizeMove && (id == Prev || id == Next)) {
        if (id == Prev && organizer.folder_page) --organizer.folder_page;
        else if (id == Next && (organizer.folder_page + 1) * targets_per_screen < organizer.work->folders.size()) ++organizer.folder_page;
        else return true;
        draw_move_targets(); overlay();
        return true;
    }
    if (view == View::TextEntry && id >= OrganizeNameBase && static_cast<std::size_t>(id - OrganizeNameBase) < organizer.names.size()) {
        entry.value = organizer.names[static_cast<std::size_t>(id - OrganizeNameBase)];
        entry.name_issue = TextEntry::NameIssue::None;
        entry.field_dirty = true; flush_entry();
        return true;
    }
    if (view == View::OrganizeMove && id >= OrganizeFolderBase && static_cast<std::size_t>(id - OrganizeFolderBase) < organizer.work->folders.size()) {
        auto work = std::make_shared<LibraryEditWork>();
        work->action = LibraryEditWork::Action::Move;
        work->destination = organizer.work->folders[static_cast<std::size_t>(id - OrganizeFolderBase)].path;
        for (const auto& path : organizer.selected)
            if (parent_folder(path) != work->destination) work->items.push_back({path});
        begin_library_edit(std::move(work));
        return true;
    }
    switch (id) {
    case OrganizeOpen: open_organizer(); return true;
    case OrganizeAll: {
        const bool all = organizer.selected.size() == library_listing.entries.size();
        organizer.selected.clear();
        if (!all) for (const auto& item : library_listing.entries) organizer.selected.push_back(item.path);
        draw_library(false, true); overlay();
        return true;
    }
    case OrganizeMove: {
        auto work = std::make_shared<LibraryEditWork>();
        work->roots = settings.library_roots;
        if (passcode_state == passcode::State::Ready) work->roots.push_back(kPrivateLibraryRoot);
        begin_library_edit(std::move(work));
        return true;
    }
    case OrganizeNewFolder: open_name_entry(true); return true;
    case OrganizeRename: open_name_entry(false); return true;
    case OrganizeDelete: draw_organizer_deletion(); overlay(); return true;
    case OrganizeConfirm: {
        auto work = std::make_shared<LibraryEditWork>();
        work->action = LibraryEditWork::Action::Delete;
        for (const auto& path : organizer.selected) work->items.push_back({path});
        begin_library_edit(std::move(work));
        return true;
    }
    case OrganizeDone: leave_organizer(); return true;
    default: return false;
    }
}

}
