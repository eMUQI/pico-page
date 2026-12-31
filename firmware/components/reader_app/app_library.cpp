#include "app_impl.h"

#include <charconv>

namespace pico_page {
namespace {
constexpr RefreshRegion book_details_statistics_region{0, 492, 684, 88};
constexpr RefreshRegion reading_totals_region{0, 376, 684, 80};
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
            return {tr("没有检测到 TF 卡"), tr("书籍、设置和阅读进度都保存在 TF 卡上。"), {tr("插入 FAT32 格式的 TF 卡，不支持 exFAT"), tr("重启设备")}, PowerMenu, tr("关机 / 重启")};
        case CardIssue::NoFilesystem:
            return {tr("无法识别 TF 卡"), tr("需要 FAT32 格式，不支持 exFAT。容量较大的新卡通常是 exFAT，使用前要重新格式化。"),
                    {tr("关机后取出 TF 卡，在电脑上备份卡里的文件"), tr("把卡格式化为 FAT32，卡上的文件会全部清除"), tr("插回设备后开机")},
                    PowerMenu, tr("关机 / 重启")};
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
            return {tr("无法创建书库目录"), tr("TF 卡拒绝写入，可能处于只读状态。"), {trf("在电脑上检查这张卡，或手动创建 {path}", {{"path", name}})}, UsbStart, tr("USB 连接电脑")};
        return {tr("无法创建书库目录"), trf("创建 {path} 时出错。", {{"path", name}}), {tr("点下方「重试」"), tr("仍然失败时，在电脑上检查这张卡")}, LibraryRetry, tr("重试")};
    default:
        return {tr("无法读取书库目录"), trf("读取 {path} 时出错。", {{"path", path}}), {tr("点下方「重试」"), tr("仍然失败时，在电脑上检查这张卡")}, LibraryRetry, tr("重试")};
    }
}

void ReaderApp::Impl::draw_library_problem(const LibraryProblem& problem, int top) {
    int y = headline(problem.title, top) + 12;
    y = note(problem.summary, y) + 24;
    const bool numbered = problem.steps.size() > 1;
    for (std::size_t i = 0; i < problem.steps.size(); ++i) {
        const int left = numbered ? page_left + 40 : page_left, width = page_right - left;
        const int height = paragraph(problem.steps[i], 0, 28, 1, left, width, false), row = std::max(88, height + 36);
        if (numbered) label(std::to_string(i + 1), page_left, y + (row - height) / 2 + 4, 28, 32, muted);
        paragraph(problem.steps[i], y + (row - height) / 2, 28, 1, left, width);
        y += row;
        if (i + 1 < problem.steps.size()) rule(y - 2);
    }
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
        library_resume_labels.reset();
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

void ReaderApp::Impl::present_library_outline_when_due() {
    if (!library_outline_due || display.busy() || std::chrono::steady_clock::now() < *library_outline_due) return;
    library_outline_due.reset();
    if (!library_listing_pending()) return;
    draw_library_outline();
    present_overlay(std::exchange(library_full_clean_due, false));
}

bool ReaderApp::Impl::poll_library_scan(bool input_pending) {
    const bool library_visible = library_work_allowed();
    if (!cover_job || !cover_job->done()) present_library_outline_when_due();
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
            if (work.listing.status == LibraryScan::NoMemory && release_cover_images()) return true;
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

void ReaderApp::Impl::clear_library_labels(std::string_view path) {
    if (path.empty() || path == last_book) library_resume_labels.reset();
    const auto clear_label = [path](Entry& entry) {
        if (!path.empty() && path != entry.path) return;
        entry.described = false;
        entry.status.clear();
    };
    for (auto& entry : library_listing.entries) clear_label(entry);
    if (library_listing.omitted_entry) clear_label(*library_listing.omitted_entry);
}

ContentJob::CoverSource& ReaderApp::Impl::request_library_item(const std::string& path) {
    const auto found = std::find_if(visible_requests.begin(), visible_requests.end(),
                                    [&](const auto& item) { return item.path == path; });
    if (found != visible_requests.end()) return *found;
    return visible_requests.emplace_back(ContentJob::CoverSource{path, false});
}

void ReaderApp::Impl::describe(Entry &entry) {
    if (entry.described) return;
    if (!entry.directory && txt_name(entry.path)) read_txt_labels(entry.path, entry.title, entry.author);
    if (async_content) {
        const auto known = std::find_if(covers.begin(), covers.end(), [&](const auto& cover) { return cover.path == entry.path; });
        if (entry.title.empty() && known != covers.end()) {
            entry.title = known->title;
            entry.author = known->author;
        }
        if (cover_attempts < kCoverAttempts) {
            auto& request = request_library_item(entry.path);
            request.status = true;
            request.recently_opened = entry.recent_rank < RecentBook::limit;
        } else entry.status = entry.directory ? tr("文件夹") : tr("位置未知");
        return;
    }
    if (entry.directory) entry.status = folder_summary(root, entry.path, settings.language);
    else {
        LibraryItemDetails item;
        read_library_labels(store, root, entry.path, settings.language, true, false, entry.recent_rank < RecentBook::limit, item);
        read_book_names(store, root, entry.path, item);
        entry.status = std::move(item.status);
        entry.title = std::move(item.title);
        entry.author = std::move(item.author);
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
            remember_cover({entry.path, info.st_size, info.st_mtime, std::move(pixels)});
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

void ReaderApp::Impl::draw_first_use(int action_y) {
    int y = headline(tr("书库里还没有书"), 140) + 12;
    y = note(tr("选一种方式放入 EPUB 或 TXT。"), y) + 34;
    y = rows(y, {{UsbStart, tr("USB 连接电脑"), tr("电脑直接管理 TF 卡，退出时重启")},
                 {WifiUpload, tr("Wi-Fi 传书"), tr("经设备热点，手机扫码上传，不需要路由器")},
                 {0, tr("直接放入 TF 卡"), direct_copy_hint()}}, 124);
    note(std::string(tr("内置字体只含 3,500 个常用字，生僻字会显示为方框。官网 ")) + kProjectHome +
         tr(" 可下载完整的文楷字体，放入 TF 卡 Fonts/，重启后在「排版」中选择。"), y + 40);
    action({Help, tr("查看使用说明")}, action_y);
}

void ReaderApp::Impl::draw_library_header() {
    if (!folder.empty()) {
        auto& font = library_text_font();
        const auto slash = folder.find_last_of('/');
        const auto parent = slash == std::string::npos ? "" : folder.substr(0, slash);
        if (folder == kPrivateLibraryRoot) { header(folder_label(folder), Back, shelf_from_library ? tr("书库") : tr("隐私")); return; }
        const bool parent_is_root = folder_root || parent.empty() || parent == library_home_root || parent == kPrivateLibraryRoot;
        header(basename(folder), Back, !parent_is_root ? basename(parent) : parent == kPrivateLibraryRoot ? folder_label(parent) : std::string(tr("书库")),
               page_right, &font, parent_is_root ? nullptr : &font);
        return;
    }
    const auto statistics = statistics_entry(false), import = tr("传书"), settings_label = tr("设置");
    int width = text_width(settings_label, 28);
    if (card_available) width += text_width(statistics, 28) + text_width(import, 28) + 72;
    header(tr("书库"), 0, "", page_right - width - 24);
    int right = header_action(Settings, settings_label);
    if (!card_available) return;
    right = header_action(Import, import, right);
    header_action(StatisticsOpen, statistics, right);
}

void ReaderApp::Impl::draw_reading_totals() {
    if (!statistics_options.enabled) return;
    const std::pair<const char*, std::optional<std::uint64_t>> totals[] = {
        {tr("今日"), reading_totals ? std::optional(reading_totals->today_ms) : std::nullopt},
        {tr("本周"), reading_totals ? std::optional(reading_totals->week_ms) : std::nullopt},
        {tr("本月"), reading_totals ? std::optional(reading_totals->month_ms) : std::nullopt}};
    constexpr int lefts[] = {page_left, 216, 432}, widths[] = {164, 200, 216};
    for (int i = 0; i < 3; ++i) {
        const auto value = totals[i].second ? statistics_duration(*totals[i].second) : std::string("—");
        quantity(value, lefts[i], 382, 32, widths[i], false);
        label(totals[i].first, lefts[i], 420, 20, widths[i], muted);
    }
}

void ReaderApp::Impl::redraw_reading_totals() {
    reading_totals_redraw = false;
    if (!library_shows_resume() || (library_listing_dirty && library_listing_refresh != LibraryListingRefresh::ReorderVisible)) return;
    const auto& region = reading_totals_region;
    canvas.fill_rect(region.x, region.y, region.width, region.height, 15);
    draw_reading_totals();
    display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay, RefreshIntent::Content, region});
}

void ReaderApp::Impl::draw_library_resume(bool decode, bool& undecoded) {
    constexpr int top = 140, text_left = 216, width = page_right - text_left;
    auto& font = library_text_font();
    const auto path = has_book() ? book_path : last_book;
    std::string title, author, chapter_name, percent;
    if (has_book() && page.end > page.start) {
        chapter_name = chapter_label();
        percent = book_percent();
    } else {
        if (!library_resume_labels) {
            if (async_content) {
                if (cover_attempts < kCoverAttempts) request_library_item(path).position = true;
            } else {
                auto& item = library_resume_labels.emplace();
                read_library_labels(store, root, path, settings.language, false, true, false, item);
                read_book_names(store, root, path, item);
            }
        }
        if (library_resume_labels) {
            chapter_name = library_resume_labels->position;
            percent = library_resume_labels->percent;
        }
    }
    if (has_book()) {
        title = document.metadata().title;
        author = document.metadata().author;
    } else if (library_resume_labels) {
        title = library_resume_labels->title;
        author = library_resume_labels->author;
    }
    if (title.empty() || title == basename(path)) title = book_file_title(path);
    const auto cover = draw_cover(Entry{path, basename(path), false}, page_left, top, decode, detail_cover_width, detail_cover_height);
    undecoded = undecoded || cover == Cover::Undecoded;
    if (cover == Cover::None) title_cover(title, author, page_left, top, detail_cover_width, detail_cover_height);
    else outline(page_left, top, detail_cover_width, detail_cover_height);

    const auto date = recent_date(library_listing.resume_opened_at);
    label(date.empty() ? std::string(tr("继续阅读")) : tr("继续阅读") + std::string(" · ") + date, text_left, 138, 20, width, muted);
    draw_book_title(title, author.empty() ? tr("作者未知") : author, text_left, width - 28, author.empty());
    chevron(page_right - 12, 198);
    if (!percent.empty()) {
        const int percent_width = text_width(percent, 24);
        label(font, chapter_name, text_left, 298, 24, width - percent_width - 24);
        label_right(percent, page_right, 298, 24, percent_width);
        int value = 0;
        std::from_chars(percent.data(), percent.data() + percent.size(), value);
        progress_bar(text_left, 342, width, value);
    }
    draw_reading_totals();
    hits.push_back({0, 106, 684, statistics_options.enabled ? 264 : 270, Tools});
    if (statistics_options.enabled) hits.push_back({0, 370, 684, 92, StatisticsOpen});
}

void ReaderApp::Impl::draw_book_title(const std::string& title, const std::string& author, int left, int width, bool unknown_author) {
    auto& font = library_text_font();
    const bool one_line = text_width(font, title, 44) <= width;
    if (one_line) label(font, title, left, 172, 44, width, 1, true);
    else title_lines(font, title, left, 168, width, 32, true, 2);
    label(unknown_author ? ui : font, author, left, one_line ? 228 : 256, 24, width, muted);
}

std::string ReaderApp::Impl::library_caption(int width) {
    const auto folders = library_listing.folder_count;
    const auto books = library_listing.entries.size() - folders;
    const auto book_count = trf(library_shows_resume() || library_listing.omitted_entry ? "另有 {count} 本书" : "{count} 本书",
                                {{"count", std::to_string(books)}});
    if (!folders) return book_count;
    const auto folder_count = trf("{count} 个文件夹", {{"count", std::to_string(folders)}});
    if (!books) return folder_count;
    const auto both = folder_count + " · " + trf("{count} 本书", {{"count", std::to_string(books)}});
    return text_width(both, 24) <= width ? both : book_count;
}

void ReaderApp::Impl::draw_library_entries(int top, bool decode, bool& undecoded) {
    auto& font = library_text_font();
    const auto begin = library_begin(), end = std::min(begin + library_page_size(), library_listing.entries.size());
    const bool cards = library_grid && !organizer.active;
    for (std::size_t i = begin; i < end; ++i) {
        auto& entry = library_listing.entries[i];
        if (!cards || !entry.directory) describe(entry);
        const auto title = entry_title(entry);
        const int slot = static_cast<int>(i - begin), id = EntryBase + static_cast<int>(i);
        if (cards) {
            constexpr int column_step = 216, caption_offset = kCardCoverHeight + 5, folder_width = 90, folder_height = 70;
            const int x = page_left + slot % 3 * column_step, y = top + slot / 3 * library_card_pitch;
            hits.push_back({x - 18, y - 6, column_step, library_card_pitch - 8, id});
            if (entry.directory) {
                outline(x, y, kCardCoverWidth, kCardCoverHeight);
                folder_icon(x + (kCardCoverWidth - folder_width) / 2, y + (kCardCoverHeight - folder_height) / 2, folder_width, folder_height);
            } else {
                const auto cover = draw_cover(entry, x, y, decode, kCardCoverWidth, kCardCoverHeight);
                undecoded = undecoded || cover == Cover::Undecoded;
                if (cover == Cover::None) title_cover(title, entry.author, x, y, kCardCoverWidth, kCardCoverHeight);
                else outline(x, y, kCardCoverWidth, kCardCoverHeight);
            }
            const int status_width = entry.directory || entry.status == tr("未读") ? 0 : std::min(text_width(entry.status, 20), 88);
            label(font, title, x, y + caption_offset, 20, kCardCoverWidth - (status_width ? status_width + 12 : 0));
            if (status_width) label_right(entry.status, x + kCardCoverWidth, y + caption_offset, 20, status_width, muted);
            continue;
        }
        constexpr int text_left = 117;
        const int y = top + slot * library_row_pitch;
        int right = page_right;
        const auto date = !entry.directory && !organizer.active && library_listing.recent ? recent_date(entry.opened_at) : "";
        if (organizer.active) {
            check_mark(page_right - 32, y + 38, organizer_selected(entry.path));
            right -= 56;
        }
        if (entry.directory) {
            folder_icon(page_left, y + 18, kRowCoverWidth, 44);
            if (!organizer.active) {
                chevron(page_right - 12, y + 38);
                right -= 36;
            }
        } else {
            const auto cover = draw_cover(entry, page_left, y, decode, kRowCoverWidth, kRowCoverHeight);
            undecoded = undecoded || cover == Cover::Undecoded;
            if (cover == Cover::None) title_cover(title, entry.author, page_left, y, kRowCoverWidth, kRowCoverHeight);
            else outline(page_left, y, kRowCoverWidth, kRowCoverHeight);
            if (!organizer.active) right -= label_right(entry.status, page_right, y + (date.empty() ? 20 : 2), 24, 160) + 24;
        }
        label(font, title, text_left, y + 2, 28, right - text_left);
        const int date_width = date.empty() ? 0 : label_right(date, page_right, y + 44, 20, 200, muted) + 24;
        const auto subtitle = entry.directory ? entry.status : !entry.described && entry.title.empty() ? std::string() :
            entry.author.empty() ? std::string(tr("作者未知")) : entry.author;
        label(entry.directory || entry.author.empty() ? ui : font, subtitle, text_left, y + 44, 20,
              (organizer.active ? right : page_right - date_width) - text_left, muted);
        hits.push_back({0, y - 10, 684, library_row_pitch, id});
    }
}

void ReaderApp::Impl::draw_library_commands(int top, bool scanning) {
    const char* sort_label = library_sort == "recent" && (scanning || library_listing.recent) ? tr("最近阅读 ⇅") :
        library_sort == "name_desc" ? tr("文件名 ↓") : tr("文件名 ↑");
    std::vector<Tab> commands{{LibrarySort, sort_label}, {LibraryList, tr("列表"), !library_grid}, {LibraryGrid, tr("卡片"), library_grid}};
    if (is_private_library_path(folder)) commands.erase(commands.begin());
    if (!scanning && (!folder.empty() || !library_home_root.empty())) commands.insert(commands.begin(), {OrganizeOpen, tr("整理")});
    constexpr int command_gap = 24;
    int caption_width = page_width;
    for (const auto& command : commands) caption_width -= text_width(command.title, 24) + command_gap;
    strip(top, 76, scanning ? std::string() : library_caption(caption_width), commands, command_gap);
}

void ReaderApp::Impl::draw_library_outline() {
    hits.clear();
    canvas.clear();
    draw_library_header();
    bool undecoded = false;
    if (library_shows_resume()) draw_library_resume(false, undecoded);
    draw_library_commands(library_content_top(), true);
    footer_bar(tr("正在读取书库目录…"));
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
    hits.clear();
    if (library_listing_pending()) return;
    canvas.clear();
    if (organizer.active) {
        draw_organizer(decode, undecoded);
        finish_library_drawing(undecoded);
        return;
    }
    if (library_listing_dirty && card_available && library_listing_refresh != LibraryListingRefresh::ReorderVisible) {
        draw_library_outline();
        return;
    }
    draw_library_header();
    const auto notice_text = library_listing.status != LibraryScan::Complete ? library_scan_notice() : notice();
    const bool resume = library_shows_resume();
    if (resume) draw_library_resume(decode, undecoded);
    const int content_top = library_content_top();
    const int action_y = *notice_text.c_str() ? paged_action_top : action_top;
    if (!card_available || library_scan_failed()) {
        const auto problem = library_problem();
        draw_library_problem(problem, resume ? content_top + 24 : 140);
        action({problem.action, problem.action_label}, action_y);
    } else if (library_listing.entries.empty() && !library_listing.omitted_entry) {
        if (!resume && folder.empty()) draw_first_use(action_y);
        else if (folder == kPrivateLibraryRoot) draw_empty_private_shelf(140);
        else {
            const int y = headline(folder.empty() ? tr("书库里还没有书") : tr("这个文件夹是空的"), content_top + 24) + 12;
            note(folder.empty() ? trf("把 EPUB 或 TXT 放入{path}，或使用「传书」。", {{"path", library_location()}})
                                : tr("用「传书」把 EPUB 或 TXT 复制到 TF 卡，或返回上一级。"), y);
            action({Import, tr("传书")}, action_y);
        }
    } else {
        draw_library_commands(content_top, false);
        draw_library_entries(content_top + 100, decode, undecoded);
        footer_bar(notice_text, library_page, library_pages(), true);
    }
    if (library_listing.entries.empty() && *notice_text.c_str()) footer_bar(notice_text);
    finish_library_drawing(undecoded);
}

void ReaderApp::Impl::finish_library_drawing(bool undecoded) {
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
    const auto value = !detail_statistics_ms ? std::string{} : *detail_statistics_ms
        ? statistics_duration(*detail_statistics_ms) : std::string(tr("暂无记录"));
    const auto& region = book_details_statistics_region;
    rows(region.y, {{StatisticsOpenBook, statistics_entry(true), "", value}}, region.height);
    rule(region.y + region.height - 2);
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
    hits.clear(); canvas.clear(); header(tr("书籍详情"), Back, is_private_library_path(folder) ? tr("私密书架") : tr("书库"));
    auto& font = library_text_font();
    constexpr int cover_top = 140, text_left = 216, width = page_right - text_left;
    const auto title = detail_metadata.title.empty() || detail_metadata.title == basename(detail_path)
        ? book_file_title(detail_path) : detail_metadata.title;
    struct stat info{};
    std::vector<std::uint8_t> cover;
    if (async_content) { if (detail_cover) cover = detail_cover->pixels(); }
    else if (detail_error.empty() && stat((root + "/" + detail_path).c_str(), &info) == 0)
        cover = cover_pixels(detail_path, info, detail_cover_width, detail_cover_height, false);
    if (cover.empty()) title_cover(title, detail_metadata.author, page_left, cover_top, detail_cover_width, detail_cover_height);
    else framed_cover(cover, page_left, cover_top, detail_cover_width, detail_cover_height);

    const bool never_read = detail_progress.status == StoreStatus::Missing || detail_progress.status == StoreStatus::Cleared;
    const auto* listed = listed_entry(detail_path);
    const auto date = listed ? recent_date(listed->opened_at) : "";
    label(detail_progress.record ? date.empty() ? std::string(tr("在读")) : trf("上次阅读 {date}", {{"date", date}})
          : std::string(never_read ? tr("还没有读过") : detail_error.empty() ? tr("阅读记录无法验证") : ""),
          text_left, 138, 20, width, muted);
    draw_book_title(title, detail_metadata.author.empty() ? tr("作者未知") : detail_metadata.author, text_left, width,
                    detail_metadata.author.empty());
    if (detail_progress.record) {
        const auto recalled = store.recalled_position(detail_path, settings.language).second;
        const bool open_here = detail_path == book_path && detail_metadata.book_id == document.metadata().book_id && page.end > page.start;
        const auto percent = open_here ? book_percent() : recalled;
        const int percent_width = percent.empty() ? 0 : text_width(percent, 24);
        label(font, detail_position, text_left, 298, 24, width - percent_width - 24);
        if (percent_width) {
            label_right(percent, page_right, 298, 24, percent_width);
            int value = 0;
            std::from_chars(percent.data(), percent.data() + percent.size(), value);
            progress_bar(text_left, 342, width, value);
        }
    }
    const auto folder_path = detail_path.substr(0, detail_path.size() - basename(detail_path).size() - 1);
    const auto file_label = folder_label(folder_path) +
        (detail_size ? " · " + file_size(*detail_size) : std::string());
    if (detail_error.empty()) {
        action({DetailOpen, detail_progress.record ? tr("继续阅读") : tr("打开书籍")}, 380);
        draw_detail_statistics_row();
        const auto sync = txt_name(detail_path) ? tr("仅本地") :
            detail_path == book_path && detail_metadata.book_id == document.metadata().book_id ? sync_badge() : tr("打开书籍后检查");
        rows(580, {{0, tr("同步"), "", sync}, {0, tr("文件"), "", file_label}});
    } else {
        paragraph(trf("无法打开：{reason}。", {{"reason", reason(detail_error, tr("无法解析文件内容"))}}), 380);
        rows(668, {{0, tr("文件"), "", file_label}});
    }
    std::vector<Row> commands{{DetailMove, tr("移动到其他文件夹")}, {DetailRename, tr("重命名")}};
    if (detail_error.empty() && detail_progress.record) commands.push_back({DetailReset, tr("清除本地阅读进度")});
    commands.push_back({DetailDelete, tr("删除原书文件")});
    rows(792, commands);
    if (!notice().empty()) footer_bar(notice());
}

void ReaderApp::Impl::close_current_book() {
    cancel_sync();
    session.open("", "", writer);
    document.close(); book_path.clear(); release_author_fonts(); release(chapter); page = {};
    links.clear(); clear_page_history(); link_return.reset(); confirmed_link_return.reset();
    sync_return = confirmed_sync_return = false;
    last_recorded.clear();
}

void ReaderApp::Impl::begin_management(ContentJob::Kind kind) {
    if (kind == ContentJob::Kind::ManageBook && detail_path == book_path) close_current_book();
    abandon_content();
    if (counting_job) counting_job->cancel();
    counting_session.reset(); clear_prefetch();
    identities.clear();
    font_identity.clear(); font_scan.reset(); body_font_reload = true;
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
