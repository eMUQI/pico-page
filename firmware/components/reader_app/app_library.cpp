#include "app_impl.h"

namespace pico_page {
namespace {
constexpr RefreshRegion book_details_statistics_region{0, 760, 684, 96};
}

const char* ReaderApp::Impl::library_scan_notice() const {
    switch (library_listing.status) {
    case LibraryScan::Limited: return tr("当前目录仅显示前 512 项，请分目录存放");
    case LibraryScan::Partial: return tr("部分文件读取失败，列表可能不完整");
    default: return "";
    }
}

ReaderApp::Impl::LibraryProblem ReaderApp::Impl::library_problem() const {
    if (!card_available) {
        switch (card_issue) {
        case CardIssue::NotInserted:
            return {tr("没有检测到 TF 卡"), tr("书籍、设置和阅读进度都保存在 TF 卡上。"), {tr("插入 TF 卡"), tr("重启设备")}, PowerMenu, tr("关机 / 重启")};
        case CardIssue::NoFilesystem:
            return {tr("无法识别 TF 卡"), tr("卡上没有可识别的文件系统。"), {tr("在电脑上检查这张卡"), tr("插回设备后重启")}, PowerMenu, tr("关机 / 重启")};
        case CardIssue::Unreadable:
            return {tr("TF 卡无法读取"), tr("重启后设备才能重新读取 TF 卡。"), {tr("取出 TF 卡，重新插好"), tr("重启设备"), tr("仍然无法读取时，在电脑上检查这张卡")},
                    PowerMenu, tr("关机 / 重启")};
        case CardIssue::Removed: break;
        }
        return {tr("TF 卡已移除"), tr("重启后设备才能重新读取 TF 卡。"), {tr("插回 TF 卡"), tr("重启设备")}, PowerMenu, tr("关机 / 重启")};
    }
    const auto path = (folder.empty() ? library_home_root : folder) + "/";
    const auto name = std::string(ReaderSettings::default_library_root) + "/";
    switch (library_listing.status) {
    case LibraryScan::Missing:
        if (!folder.empty()) return {tr("文件夹已不存在"), trf("{path} 可能已被移动或删除。", {{"path", path}}), {}, Back, tr("返回上一级")};
        return {tr("找不到书库目录"), trf("设置文件指定的 {path} 不存在。", {{"path", path}}),
                {tr("在电脑上创建这个文件夹，或修改 PicoPage/settings.toml 中的 library.roots")}, UsbStart, tr("USB 连接电脑")};
    case LibraryScan::NotDirectory:
        return {tr("无法打开书库目录"), trf("{path} 是一个文件，不是文件夹。", {{"path", path.substr(0, path.size() - 1)}}),
                {tr("在电脑上重命名或移走这个文件")}, UsbStart, tr("USB 连接电脑")};
    case LibraryScan::NoMemory:
        return {tr("无法读取书库目录"), tr("设备内存不足"), {}, LibraryRetry, tr("重试")};
    case LibraryScan::CreateFailed:
        if (library_listing.create_full)
            return {tr("TF 卡已满"), trf("无法创建书库目录 {path}。", {{"path", name}}), {tr("在电脑上删除不需要的文件")}, UsbStart, tr("USB 连接电脑")};
        if (library_listing.create_denied)
            return {tr("无法创建书库目录"), tr("TF 卡拒绝写入，可能处于只读状态。"), {trf("在电脑上检查这张卡，或手动创建 {path}", {{"path", name}})}, 0, ""};
        return {tr("无法创建书库目录"), trf("创建 {path} 时出错。", {{"path", name}}), {tr("点下方「重试」"), tr("仍然失败时，在电脑上检查这张卡")}, LibraryRetry, tr("重试")};
    default:
        return {tr("无法读取书库目录"), trf("读取 {path} 时出错。", {{"path", path}}), {tr("点下方「重试」"), tr("仍然失败时，在电脑上检查这张卡")}, LibraryRetry, tr("重试")};
    }
}

void ReaderApp::Impl::draw_library_problem(int top) {
    const auto problem = library_problem();
    const int title_top = top == 104 ? 160 : top + 40;
    text(problem.title, 36, title_top, 40, 612, 1, true);
    int y = title_top + 62 + wrapped(problem.summary, 36, title_top + 62, 612, 26, true, 3) + 30;
    if (!problem.steps.empty()) canvas.line(24, y, 660, y, 1, 2);
    const bool numbered = problem.steps.size() > 1;
    const int step_left = numbered ? 88 : 36, step_width = 648 - step_left;
    for (std::size_t i = 0; i < problem.steps.size(); ++i) {
        const int height = std::max(88, wrapped(problem.steps[i], 0, 0, step_width, 26, false) + 48);
        if (numbered) text(std::to_string(i + 1), 36, y + 24, 26, 40, 1, true);
        wrapped(problem.steps[i], step_left, y + 24, step_width, 26);
        y += height;
        canvas.line(36, y - 1, 647, y - 1, 12, 2);
    }
    if (problem.action) button(problem.action, problem.action_label, 24, y + kSectionGap, 636, 96, false, 30);
}

void ReaderApp::Impl::adopt_library_listing(LibraryListing listing, const ReaderSettings& options) {
    library_listing = std::move(listing);
    library_listing_dirty = false;
    library_listing_refresh = LibraryListingRefresh::Scan;
    const auto& roots = options.library_roots;
    library_home_root = roots.size() == 1 ? roots.front() : "";
    folder_root = std::find(roots.begin(), roots.end(), folder) != roots.end();
    load_library_font(options.font);
    library_sort = options.library_sort;
    library_page = std::min(library_page, library_pages() - 1);
    const auto* fallback = tr("最近阅读记录无法读取，暂按书名排序");
    if (library_listing.history_error) message = fallback;
    else if (message == fallback) message.clear();
    if (library_listing.status != LibraryScan::Complete) message = library_scan_notice();
}

void ReaderApp::Impl::scan_library(LibraryScanMode mode) {
    if (message == library_scan_notice() || message == tr("最近阅读记录无法读取，暂按书名排序")) message.clear();
    const bool returning = mode == LibraryScanMode::ReturnFromReading;
    const bool reuse_entries = (returning || mode == LibraryScanMode::ReuseEntries) && controlled_storage &&
        (!library_listing_dirty || library_listing_refresh != LibraryListingRefresh::Scan) &&
        (library_listing.status == LibraryScan::Complete || library_listing.status == LibraryScan::Limited);
    library_listing_refresh = !reuse_entries ? LibraryListingRefresh::Scan :
        returning ? LibraryListingRefresh::ReorderVisible : LibraryListingRefresh::Reorder;
    library_reorder_retried = false;
    if (reuse_entries && library_listing.history_error && library_sort == "recent")
        message = tr("最近阅读记录无法读取，暂按书名排序");
    if (reuse_entries || (mode == LibraryScanMode::Navigate && async_content && controlled_storage && card_available)) {
        cancel_covers();
        library_resume_position.reset();
    } else {
        invalidate_library_metadata();
    }
    if (!reuse_entries) library_listing = {};
    folder_root = std::find(settings.library_roots.begin(), settings.library_roots.end(), folder) != settings.library_roots.end();
    library_listing_dirty = card_available;
    if (!card_available) return;
    const auto& resume = has_book() ? book_path : last_book;
    if (async_content) {
        if (library_listing_refresh == LibraryListingRefresh::ReorderVisible) {
            app_detail::update_library_resume_omission(library_listing, resume, library_resume());
            library_listing.resume_opened_at = 0;
            const auto current = std::find_if(library_listing.entries.begin(), library_listing.entries.end(),
                                              [&](const auto& entry) { return entry.path == resume; });
            if (current != library_listing.entries.end()) {
                current->described = false;
                if (library_grid) {
                    current->status.clear();
                    current->opened_at = 0;
                }
            }
            library_page = std::min(library_page, library_pages() - 1);
        }
        return;
    }
    const auto options = store.load_settings().settings;
    adopt_library_listing(scan_library_directory(store, root, options, folder, resume,
        {}, reuse_entries ? &library_listing : nullptr), options);
}

bool ReaderApp::Impl::poll_library_scan(bool input_pending) {
    const bool library_visible = library_work_allowed();
    if (cover_job && cover_job->request.library_scan) {
        if (!library_visible) cancel_covers();
        if (!cover_job->done()) return true;
        const bool current = library_visible && cover_job->request.generation == cover_generation;
        if (current && (display.busy() || input_pending)) return true;
        auto job = std::move(cover_job);
        if (current) {
            auto& work = *job->request.library_scan;
            if (work.reuse_listing) {
                const bool preserve_status = library_listing_refresh == LibraryListingRefresh::ReorderVisible && !library_grid;
                app_detail::order_library_listing(library_listing, work.settings, folder, work.resume, work.history, preserve_status);
                work.listing = std::move(library_listing);
            }
            if (work.listing.status == LibraryScan::NoMemory && !covers.empty()) {
                covers.clear();
                return true;
            }
            adopt_library_listing(std::move(work.listing), work.settings);
            draw_library(); overlay();
        }
        return true;
    }
    if (!library_visible || !library_listing_dirty || cover_job) return false;
    if (input_pending || display.busy() || save_job || bookmark_job || foreground_job || pending_content || counting_job)
        return true;
    if (!async_content) {
        draw_library(); overlay();
        return true;
    }
    ContentJob::Request request;
    request.kind = ContentJob::Kind::LibraryScan;
    request.root = root;
    request.relative_path = folder;
    request.generation = cover_generation;
    request.library_scan = std::make_shared<LibraryScanWork>();
    auto& work = *request.library_scan;
    work.resume = has_book() ? book_path : last_book;
    work.reuse_listing = library_listing_refresh != LibraryListingRefresh::Scan;
    cover_job = std::make_unique<ContentJob>(std::move(request));
    if (!cover_job->start()) {
        const auto failure = cover_job->start_failure();
        cover_job.reset();
        if (library_listing_refresh == LibraryListingRefresh::ReorderVisible) {
            if (!std::exchange(library_reorder_retried, true)) return true;
            library_listing_dirty = false;
            library_listing_refresh = LibraryListingRefresh::Scan;
            return true;
        }
        library_listing = {};
        library_listing.status = failure == ContentJob::StartFailure::InternalMemory ?
            LibraryScan::NoMemory : LibraryScan::Unavailable;
        library_listing_dirty = false;
        library_listing_refresh = LibraryListingRefresh::Scan;
        draw_library(); overlay();
    }
    return true;
}

ContentJob::CoverSource& ReaderApp::Impl::request_library_item(const std::string& path) {
    const auto found = std::find_if(visible_requests.begin(), visible_requests.end(),
                                    [&](const auto& item) { return item.path == path; });
    if (found != visible_requests.end()) return *found;
    return visible_requests.emplace_back(ContentJob::CoverSource{path, false});
}

void ReaderApp::Impl::describe(Entry &entry) {
    if (entry.described) return;
    if (entry.directory) {
        entry.status = tr("文件夹");
    } else if (async_content) {
        if (cover_attempts < kCoverAttempts) {
            auto& request = request_library_item(entry.path);
            request.status = true;
            request.recently_opened = entry.recent_rank < RecentBook::limit;
        } else entry.status = tr("位置未知");
        return;
    } else {
        LibraryItemDetails item;
        read_library_labels(store, root, entry.path, settings.language, true, false, entry.recent_rank < RecentBook::limit, item);
        entry.status = std::move(item.status);
    }
    entry.described = true;
}

ReaderApp::Impl::Cover ReaderApp::Impl::draw_cover(const Entry &entry, int x, int y, bool decode,
                                                   int width, int height) {
    if (entry.directory || txt_name(entry.path)) return Cover::None;
    auto found = std::find_if(covers.begin(), covers.end(), [&](const auto &cover) {
        return cover.path == entry.path;
    });
    if (async_content) {
        if (found == covers.end()) {
            if (cover_attempts >= kCoverAttempts) return Cover::None;
            request_library_item(entry.path).cover = true;
            return Cover::Undecoded;
        }
    } else {
        struct stat info{};
        if (!safe_existing(root, entry.path, &info)) return Cover::None;
        if (found != covers.end() && (found->size != info.st_size || found->modified != info.st_mtime)) {
            covers.erase(found);
            found = covers.end();
        }
        if (found == covers.end()) {
            const auto cached = cover_entry(entry.path, info, kLibraryCoverWidth, kLibraryCoverHeight, true);
            std::vector<std::uint8_t> pixels;
            if (!cached_cover(cached, pixels)) {
                if (!decode) return Cover::Undecoded;
                auto decoded = decode_cover(entry.path, cached, kLibraryCoverWidth, kLibraryCoverHeight, true);
                if (!decoded) return Cover::None;
                pixels = std::move(*decoded);
            }
            if (std::all_of(pixels.begin(), pixels.end(), [](auto byte) { return byte == 0xff; })) pixels = {};
            if (covers.size() == kCoverSlots) covers.erase(covers.begin());
            covers.push_back({entry.path, info.st_size, info.st_mtime, std::move(pixels)});
            found = covers.end() - 1;
        }
    }
    std::rotate(found, found + 1, covers.end());
    const auto& pixels = covers.back().pixels;
    if (pixels.empty()) return Cover::None;
    if (width == kLibraryCoverWidth && height == kLibraryCoverHeight)
        blit(pixels, x, y, width, height);
    else blit_reduced(pixels, kLibraryCoverWidth, kLibraryCoverHeight, x, y, width, height);
    return Cover::Drawn;
}

void ReaderApp::Impl::draw_library(bool decode, bool keep_cover_attempts) {
    if (!chapter_session_in_library || !card_available) release_chapter_session();
    if (async_content) {
        if (!controlled_storage && !keep_cover_attempts) invalidate_library_metadata();
        else cancel_covers();
    }
    if (!keep_cover_attempts) {
        cover_attempts = 0; cover_retry_after = {};
        cover_notice.clear();
    }
    decode = decode || display.busy();
    bool undecoded = false;
    view = View::Library;
    if (!async_content && library_listing_dirty && library_work_allowed()) scan_library();
    auto& font = library_text_font();
    hits.clear();
    canvas.clear();
    if (folder.empty()) header(tr("书库"), 0, "", card_available ? 212 : 388);
    else {
        const auto slash = folder.find_last_of('/');
        const auto parent = slash == std::string::npos ? "" : folder.substr(0, slash);
        const bool parent_is_library = folder_root || parent.empty() || parent == library_home_root;
        header(basename(folder), Back, parent_is_library ? tr("书库") : basename(parent), 388, &font,
               parent_is_library ? nullptr : &font);
        hits.back() = {0, 0, 396, 104, Back};
    }
    if (folder.empty() && card_available) {
        canvas.line(224, 0, 224, 102, 1, 2);
        center(statistics_entry(false), 224, 32, 172, 26);
        hits.push_back({224, 0, 172, 104, StatisticsOpen});
    }
    if (card_available) {
        canvas.line(396, 0, 396, 102, 1, 2);
        center(tr("导入"), 396, 32, 144, 26);
        hits.push_back({396, 0, 144, 104, Import});
    }
    canvas.line(540, 0, 540, 102, 1, 2);
    center(tr("设置"), 540, 32, 144, 26);
    hits.push_back({540, 0, 144, 104, Settings});
    if (library_listing_dirty && card_available && library_listing_refresh != LibraryListingRefresh::ReorderVisible) {
        footer_bar(tr("正在读取书库目录…"));
        return;
    }
    int top = 104;
    if (card_available && library_resume()) {
        constexpr int resume_top = 128, resume_height = 206;
        std::string position;
        if (has_book() && page.end > page.start) position = chapter_label() + " · " + book_percent();
        else if (!has_book()) {
            if (async_content) {
                if (library_resume_position) position = *library_resume_position;
                else if (cover_attempts < kCoverAttempts) request_library_item(last_book).position = true;
            } else {
                const auto recalled = store.recalled_position(last_book, settings.language);
                if (!recalled.second.empty()) position = recalled.first + " · " + recalled.second;
            }
        }
        outline(24, resume_top, 636, resume_height, 3);
        text(tr("继续阅读"), 48, 146, 22, 520, 3);
        const auto recent = has_book() ? book_path : last_book;
        const auto cover = draw_cover(Entry{recent, basename(recent), false}, 48, 184, decode,
                                      kContinueCoverWidth, kContinueCoverHeight);
        undecoded = undecoded || cover == Cover::Undecoded;
        if (cover == Cover::Drawn) outline(47, 183, kContinueCoverWidth + 2, kContinueCoverHeight + 2);
        const int left = cover == Cover::Drawn ? 168 : 48;
        const int width = cover == Cover::Drawn ? 420 : 540;
        title_lines(font, has_book() ? document.metadata().title : basename(last_book), left, 182, width, 30, true);
        const auto date = library_listing.recent ? recent_date(library_listing.resume_opened_at) : "";
        if (!date.empty()) position += (position.empty() ? "" : " · ") + date;
        text(position.empty() ? ui : font, position.empty() ? tr("打开后恢复已保存的位置") : position, left, 288, 22, width, 3);
        text("›", 620, top_for_middle(ui, 28, resume_top + resume_height / 2), 28, 30);
        hits.push_back({24, resume_top, 636, resume_height, Tools});
        top = resume_top + resume_height + 20;
    }
    if (library_listing.entries.empty() && !library_listing.omitted_entry) {
        if (card_available && !library_scan_failed() && folder.empty() && top == 104) {
            draw_first_use();
            footer_bar(library_listing.status == LibraryScan::Complete ? notice() : library_scan_notice());
            return;
        }
        const int y = top + 120;
        if (!card_available || library_scan_failed()) {
            draw_library_problem(top);
        } else {
            text(folder.empty() ? tr("书库里还没有书") : tr("这个文件夹是空的"), 36, y, 40, 612, 1, true);
            const int height = wrapped(folder.empty() ? trf("把 EPUB 或 TXT 放入{path}，或使用「导入」。", {{"path", library_location()}})
                                                      : tr("用「导入」把 EPUB 或 TXT 复制到 TF 卡，或返回上一级。"), 36, y + 76, 612, 28);
            button(Import, tr("导入"), 24, y + 104 + height, 636, 96);
        }
        footer_bar(library_listing.status == LibraryScan::Complete ? notice() : library_scan_notice());
        schedule_library_details();
        return;
    }
    const auto size = library_page_size(), begin = library_begin();
    const auto end = std::min(begin + size, library_listing.entries.size());
    const auto folders = library_listing.folder_count;
    const auto books = library_listing.entries.size() - folders;
    const bool show_book_count = books || library_listing.omitted_entry;
    const bool mixed_count = folders && show_book_count;
    std::string count;
    if (show_book_count)
        count = library_listing.omitted_entry
            ? (mixed_count ? trf("另有 {count} 本", {{"count", std::to_string(books)}})
                           : trf("另有 {count} 本书", {{"count", std::to_string(books)}}))
            : (mixed_count ? trf("{count} 本", {{"count", std::to_string(books)}})
                           : trf("{count} 本书", {{"count", std::to_string(books)}}));
    if (folders)
        count += (count.empty() ? "" : " · ") + trf("{count} 个文件夹", {{"count", std::to_string(folders)}});
    constexpr int controls_height = 88, controls_label_size = 22;
    const int controls_middle = top + controls_height / 2;
    const int count_size = mixed_count ? 20 : controls_label_size;
    if (text_width(count, count_size) > 252) {
        const int count_height = title_lines(count, 0, 0, 252, count_size, false, 2, 3, false);
        title_lines(count, 36, top + (controls_height - count_height) / 2, 252, count_size, false, 2, 3);
    } else {
        text(count, 36, top_for_middle(ui, count_size, controls_middle), count_size, 252, 3);
    }
    constexpr int controls_button_height = 60;
    const int controls_button_top = controls_middle - controls_button_height / 2;
    const auto controls_begin = hits.size();
    const char* sort_label = library_sort == "recent" ? (library_listing.recent ? tr("最近阅读 ⇅") : tr("书名（回退）")) :
        library_sort == "name_desc" ? tr("书名 ↓") : tr("书名 ↑");
    button(LibrarySort, sort_label, 300, controls_button_top, 164, controls_button_height, false, controls_label_size);
    button(LibraryList, tr("列表"), 476, controls_button_top, 92, controls_button_height, !library_grid, controls_label_size);
    button(LibraryGrid, tr("卡片"), 568, controls_button_top, 92, controls_button_height, library_grid, controls_label_size);
    for (auto i = controls_begin; i < hits.size(); ++i) {
        hits[i].y = top;
        hits[i].h = controls_height;
    }
    canvas.line(0, top + controls_height, 683, top + controls_height, 1, 2);
    for (std::size_t i = begin; i < end; ++i) {
        auto &entry = library_listing.entries[i];
        describe(entry);
        const auto label = entry_title(entry);
        if (library_grid) {
            const int x = 36 + static_cast<int>((i - begin) % 3) * 214;
            const int y = top + 112 + static_cast<int>((i - begin) / 3) * 320;
            if (entry.directory) {
                canvas.fill_rect(x, y, 84, 2, 1);
                canvas.fill_rect(x, y, 2, 22, 1);
                canvas.fill_rect(x + 82, y, 2, 22, 1);
                outline(x, y + 22, kLibraryCoverWidth, kLibraryCoverHeight - 22);
                title_lines(font, label, x + 18, y + 162, 148, 28, true);
            } else {
                const auto cover = draw_cover(entry, x, y, decode);
                undecoded = undecoded || cover == Cover::Undecoded;
                if (cover != Cover::Drawn) {
                    title_lines(font, label, x + 18, y + 20, 148, 28, true, 4);
                    canvas.fill_rect(x + 18, y + 228, 48, 2, 1);
                }
                outline(x, y, kLibraryCoverWidth, kLibraryCoverHeight);
            }
            text(entry.status, x, y + 264, 22, kLibraryCoverWidth, 3);
            hits.push_back({x, y, kLibraryCoverWidth, 296, EntryBase + static_cast<int>(i)});
        } else {
            constexpr int row_height = library_list_row_height, content_right = 648;
            constexpr int list_top_gap = 10;
            const int y = top + controls_height + list_top_gap + static_cast<int>(i - begin) * row_height;
            const int row_middle = y + row_height / 2;
            constexpr int divider_width = 2;
            const int cover_top = row_middle - (kRowCoverHeight + divider_width) / 2;
            const auto cover = entry.directory ? Cover::None : draw_cover(entry, 37, cover_top, decode,
                                                                            kRowCoverWidth, kRowCoverHeight);
            undecoded = undecoded || cover == Cover::Undecoded;
            const bool has_cover_slot = cover != Cover::None;
            if (has_cover_slot) outline(36, cover_top - 1, kRowCoverWidth + 2, kRowCoverHeight + 2);
            const int left = has_cover_slot ? 118 : 36;
            const auto date = library_listing.recent ? recent_date(entry.opened_at) : "";
            const auto status = entry.directory ? entry.status + " ›" : entry.status;
            const int status_size = date.empty() ? 22 : 20;
            const int status_width = std::min(text_width(status, status_size), 200);
            const int date_width = std::min(text_width(date, 22), 200);
            const int title_width = content_right - 20 - left - std::max(status_width, date_width);
            const int single_line_top = top_for_middle(font, 28, row_middle);
            const int title_top = text_width(font, label, 28) <= title_width ? single_line_top : single_line_top - 18;
            title_lines(font, label, left, title_top, title_width, 28);
            if (!date.empty()) {
                text(date, content_right - date_width, top_for_middle(ui, 22, row_middle - 18), 22, date_width, 3);
            }
            text(status, content_right - status_width, top_for_middle(ui, status_size, row_middle + (date.empty() ? 0 : 18)),
                 status_size, status_width, 3);
            canvas.line(36, y + row_height - 1, content_right, y + row_height - 1, 12, divider_width);
            hits.push_back({24, y, 636, row_height, EntryBase + static_cast<int>(i)});
        }
    }
    footer_bar(library_listing.status != LibraryScan::Complete ? library_scan_notice() : notice(),
               library_page, library_pages());
    if (async_content) schedule_library_details();
    else if (undecoded)
        deferred = [this] {
            if (view != View::Library) return;
            draw_library(true);
            overlay();
        };
}

void ReaderApp::Impl::schedule_library_details() {
    if (visible_requests.empty()) return;
    auto& request = pending_covers.emplace();
    request.kind = ContentJob::Kind::LibraryCovers;
    request.root = root;
    request.generation = cover_generation;
    request.covers = std::move(visible_requests);
    request.library_language = settings.language;
    request.return_cached_library_covers_first = cover_attempts == 0;
}

void ReaderApp::Impl::set_detail_position(const EpubDocument& source, std::optional<std::size_t> entry) {
    if (entry && *entry < source.toc().size()) detail_position = source.toc()[*entry].label;
    else if (source.txt_part_for_anchor(detail_progress.record->anchor)) detail_position = tr("正文");
    if (detail_position.empty()) detail_position = tr("已保存阅读位置");
}

void ReaderApp::Impl::inspect_book(const std::string &path, bool keep_message) {
    if (!keep_message) message.clear();
    ++detail_generation;
    detail_statistics_ms.reset();
    detail_statistics_due = true;
    detail_path = path; detail_metadata = {}; detail_progress = {}; detail_cover.reset();
    detail_position.clear(); detail_error.clear(); detail_size.reset();
    if (async_content && safe_existing(root, path)) {
        abandon_content(); invalidate_counting(); release_counting();
        begin_open(path, ContentJob::Kind::Inspect); return;
    }
    struct stat st{};
    if (!safe_existing(root, path) || stat((root + "/" + path).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        detail_error = tr("原文件不可用，请检查 TF 卡。");
    } else {
        detail_size = st.st_size;
        EpubDocument inspected;
        if (inspected.open(root + "/" + path, detail_error)) {
            detail_metadata = inspected.metadata();
            detail_progress = store.load_progress(path, detail_metadata.book_id, revision_for(path, detail_metadata));
            if (detail_progress.record)
                set_detail_position(inspected, chapter_jump::saved_entry(inspected, detail_progress.record->anchor));
        }
    }
    draw_details();
}

void ReaderApp::Impl::draw_detail_statistics_row() {
    const bool no_records = detail_statistics_ms && !*detail_statistics_ms;
    const auto value = no_records ? std::string(tr("暂无记录")) :
        detail_statistics_ms ? statistics_duration(*detail_statistics_ms) : std::string{};
    value_row(StatisticsOpenBook, statistics_entry(true), "", value,
              book_details_statistics_region.y, book_details_statistics_region.height,
              false, true, false, true, no_records ? 3 : 1);
}

void ReaderApp::Impl::redraw_detail_statistics_row() {
    detail_statistics_redraw = false;
    const auto& region = book_details_statistics_region;
    canvas.fill_rect(region.x, region.y, region.width, region.height, 15);
    hits.erase(std::remove_if(hits.begin(), hits.end(), [](const Hit& hit) {
        return hit.id == StatisticsOpenBook;
    }), hits.end());
    draw_detail_statistics_row();
    display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay,
                     RefreshIntent::Content, region});
}

void ReaderApp::Impl::draw_details() {
    view = View::BookDetails;
    detail_statistics_redraw = false;
    hits.clear(); canvas.clear(); header(tr("书籍详情"), Back, tr("书库"));
    auto& font = library_text_font();
    const auto title = detail_metadata.title.empty() ? basename(detail_path) : detail_metadata.title;
    struct stat info{};
    std::vector<std::uint8_t> cover;
    if (async_content) { if (detail_cover) cover = detail_cover->pixels(); }
    else if (detail_error.empty() && stat((root + "/" + detail_path).c_str(), &info) == 0)
        cover = cover_pixels(detail_path, info, 120, 160, false);
    const bool covered = !cover.empty();
    if (covered) blit(cover, 36, 140, 120, 160);
    const int title_x = covered ? 180 : 36, title_width = covered ? 468 : 612;
    int size = 32;
    while (size > 22 && wrapped(font, title, 0, 0, title_width, size, false) > 160) size -= 2;
    title_lines(font, title, title_x, 140, title_width, size, true, 4);
    text(detail_metadata.author.empty() ? ui : font, detail_metadata.author.empty() ? tr("作者未知") : detail_metadata.author, 36, 324, 24, 612, 3);
    canvas.line(24, 378, 660, 378, 1, 2);
    const auto info_row = [&](const char* label, const std::string& value, graphics::Font& value_font, int middle) {
        constexpr int label_left = 36, value_left = 186, content_right = 648, size = 24;
        text(label, label_left, top_for_middle(ui, size, middle), size, value_left - label_left - 20, 3);
        text(value_font, value, value_left, top_for_middle(value_font, size, middle), size, content_right - value_left);
    };
    const auto progress = detail_progress.record ? detail_position :
        (detail_progress.status == StoreStatus::Missing || detail_progress.status == StoreStatus::Cleared)
        ? tr("尚无本地阅读记录") : tr("阅读记录无法验证");
    const auto sync = txt_name(detail_path) ? tr("仅本地") :
        detail_path == book_path && detail_metadata.book_id == document.metadata().book_id ? sync_badge() : tr("打开书籍后检查");
    info_row(tr("进度"), progress, detail_progress.record ? font : ui, 430);
    info_row(tr("同步"), sync, ui, 500);
    info_row(tr("原书占用"), detail_size ? file_size(*detail_size) : tr("未知"), ui, 570);
    if (detail_error.empty()) button(DetailOpen, detail_progress.record ? tr("继续阅读") : tr("打开书籍"), 36, 630, 612, 96, true);
    else wrapped(trf("无法打开：{reason}。", {{"reason", reason(detail_error, tr("无法解析文件内容"))}}), 36, 620, 612, 24);
    canvas.line(0, 756, 683, 756, 1, 3);
    if (detail_error.empty()) draw_detail_statistics_row();
    if (detail_error.empty()) button(DetailReset, tr("清除本地阅读进度"), 36, 884, 612, 96);
    button(DetailDelete, tr("删除原书文件"), 36, 996, 612, 96);
    footer_bar(notice());
}

void ReaderApp::Impl::begin_management(ContentJob::Kind kind) {
    if (kind == ContentJob::Kind::ManageBook && detail_path == book_path) {
        cancel_sync();
        session.open("", "", writer);
        document.close(); book_path.clear(); release_author_fonts(); release(chapter); page = {};
        links.clear(); clear_page_history(); link_return.reset(); confirmed_link_return.reset();
        sync_return = confirmed_sync_return = false;
        last_recorded.clear();
    }
    abandon_content();
    if (counting_job) counting_job->cancel();
    counting_session.reset(); clear_prefetch();
    identities.clear();
    font_identity.clear(); font_scan.reset(); effective_font.clear();
    ContentJob::Request request;
    request.kind = kind;
    request.generation = foreground_generation;
    request.root = root; request.relative_path = detail_path;
    request.identity.book_id = detail_metadata.book_id;
    request.content_revision = revision_for(detail_path, detail_metadata);
    request.management = std::move(management);
    pending_content = std::move(request);
    loading(tr("正在校验"));
}

void ReaderApp::Impl::finish_management(const ContentJob::Request& request) {
    const auto result = request.management->status;
    if (request.kind == ContentJob::Kind::PrepareManagement) {
        if (result != StoreStatus::Ok) {
            error(result == StoreStatus::ExternalChange ? tr("原书已变化，请重新打开详情。") :
                  tr("无法读取文件状态，请检查 TF 卡后重新打开详情。"));
            return;
        }
        management = request.management;
        draw_management(); overlay(); return;
    }
    if (result != StoreStatus::Ok) {
        error(result == StoreStatus::ExternalChange ? tr("文件已被外部修改，操作未执行。请重新打开书籍详情。") :
              tr("操作未完成，请检查 TF 卡并重新打开详情核实文件状态。"));
        return;
    }
    if (acknowledged_record && acknowledged_record->book_id == detail_metadata.book_id) acknowledged_record.reset();
    if (unconfirmed_upload && unconfirmed_upload->record.book_id == detail_metadata.book_id) unconfirmed_upload.reset();
    covers.erase(std::remove_if(covers.begin(), covers.end(), [&](const auto& cover) { return cover.path == detail_path; }), covers.end());
    if (request.management->delete_original) {
        if (last_book == detail_path) last_book.clear();
        message = tr("原书已删除，阅读记录保留");
        scan_library(); draw_library();
    } else {
        store.save_cache(FileStore::position_cache_name(detail_path), "");
        clear_library_labels(detail_path);
        message = tr("本地进度已清除，云端记录未修改");
        inspect_book(detail_path, true);
    }
    overlay();
}

}
