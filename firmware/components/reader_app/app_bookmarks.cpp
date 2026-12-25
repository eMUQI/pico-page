#include "app_impl.h"

namespace pico_page {

void ReaderApp::Impl::toggle_bookmark() {
    const auto &visible = session.visible_record();
    if (!card_available || view != View::Tools || !has_book() || !visible || bookmark_job) return;
    if (!bookmarks_usable() && bookmarks.status != StoreStatus::IdentityMismatch) {
        message = bookmarks.status == StoreStatus::UnsupportedVersion
                      ? tr("书签文件版本较新，无法修改；原文件未修改")
                      : tr("书签文件无法读取，暂不能修改；原文件未修改");
        draw_tools(); overlay(); return;
    }
    ContentJob::Request request;
    request.kind = ContentJob::Kind::SaveBookmarks;
    request.root = root; request.relative_path = book_path; request.identity = document.metadata();
    request.content_revision = revision_for(book_path, document.metadata());
    request.bookmark_base = bookmarks;
    request.bookmarks = bookmarks_usable() ? bookmarks.bookmarks : std::vector<Bookmark>{};
    request.bookmark_next = bookmarks_usable() ? bookmarks.next_sequence : 1;
    const auto present = page_bookmarks();
    bookmark_adding = present.empty();
    auto &list = request.bookmarks;
    if (bookmark_adding) {
        if (list.size() >= kMaxBookmarks) {
            message = tr("书签已达 ") + std::to_string(kMaxBookmarks) + tr(" 个，请先删除不需要的书签");
            draw_tools(); overlay(); return;
        }
        Bookmark bookmark;
        bookmark.sequence = request.bookmark_next++;
        bookmark.anchor = visible->anchor;
        bookmark.chapter = snippet(decode_utf8(chapter_label()), 40);
        const auto start = std::min(page.start, chapter.text.size());
        bookmark.excerpt = snippet(std::u32string_view(chapter.text).substr(start, std::min<std::size_t>(page.end, chapter.text.size()) - start), 40);
        bookmark.percent = book_percent_value(page.start, page.end);
        list.push_back(std::move(bookmark));
    } else {
        for (auto i = present.rbegin(); i != present.rend(); ++i) list.erase(list.begin() + static_cast<std::ptrdiff_t>(*i));
    }
    bookmark_job = std::make_unique<ContentJob>(std::move(request));
    if (!async_content) {
        auto &job = *bookmark_job;
        FileStore direct(root);
        job.result.bookmark_status = direct.save_bookmarks(book_path, job.request.identity.book_id, job.request.content_revision,
                                                           *job.request.bookmark_base, job.request.bookmarks, job.request.bookmark_next,
                                                           job.result.bookmarks);
        if (job.result.bookmark_status == StoreStatus::ExternalChange)
            job.result.bookmarks = direct.load_bookmarks(book_path, job.request.identity.book_id, job.request.content_revision);
        finish_bookmark(true);
        return;
    }
    if (counting_job) counting_job->cancel();
    message = bookmark_adding ? tr("正在保存书签…") : tr("正在删除书签…");
    draw_tools(); overlay();
    poll_bookmark();
}

bool ReaderApp::Impl::finish_bookmark(bool redraw) {
    auto job = std::move(bookmark_job);
    const auto status = job->result.bookmark_status;
    if (job->request.relative_path != book_path || job->request.identity.book_id != document.metadata().book_id)
        return status == StoreStatus::Ok;
    if (status == StoreStatus::Ok) bookmark_drain_failed = false;
    if (status == StoreStatus::Ok || status == StoreStatus::ExternalChange) {
        bookmarks = std::move(job->result.bookmarks);
        ++bookmark_version;
    }
    if (status == StoreStatus::Ok) message = bookmark_adding ? tr("已加书签") : tr("已删除本页书签");
    else if (status == StoreStatus::ExternalChange) message = tr("书签文件已在别处修改，已重新读取，请核对当前书签");
    else message = bookmark_adding ? tr("书签未保存，请检查 TF 卡后重试") : tr("书签未删除，请检查 TF 卡后重试");
    if (redraw) {
        if (view == View::Tools) { draw_tools(); overlay(); }
        else if (view == View::Contents && status == StoreStatus::Ok) { draw_contents(); overlay(); }
        else if (view == View::Reading && !image_viewing && render_body(offset)) overlay();
        else if (status != StoreStatus::Ok) bookmark_error = message;
    }
    return status == StoreStatus::Ok;
}

void ReaderApp::Impl::toast(const std::string& message, int top, const ActionButton& follow_up) {
    clear_below(top);
    rule(top, hairline, 0, 684);
    int right = page_right;
    if (follow_up.id) {
        const int width = text_width(follow_up.label, 24), left = page_right - 24 - width;
        label(follow_up.label, left, top + 33, 24, width);
        chevron(page_right - 12, top + 49);
        hits.push_back({left - 24, top, 684 - left + 24, toast_height, follow_up.id});
        right = left - 24;
    }
    const int width = right - page_left;
    const int text_height = title_lines(message, page_left, 0, width, 24, false, 2, 1, false);
    title_lines(message, page_left, top + 2 + (toast_height - 2 - text_height) / 2, width, 24);
}

void ReaderApp::Impl::draw_tools() {
    typography_preview.reset();
    if (async_content && !confirmed_page_loaded()) { recover_body(); return; }
    tools_save_pending = session.needs_save();
    view = View::Tools;
    hits.clear();
    load_fonts();
    if (!render_body(offset)) return;
    for (const auto &line : page.lines)
        if ((line.top < 104 && line.bottom > 104) || (line.top < toolbar_top && line.bottom > toolbar_top))
            canvas.fill_rect(0, line.top, 684, line.bottom - line.top + 1, 15);
    reading_header();
    if (!notice().empty())
        toast(message, toolbar_top - toast_height,
              message == tr("已加书签") ? ActionButton{ContentsBookmarks, tr("查看书签")} : ActionButton{});
    draw_toolbar(0);
    hits.push_back({0, 104, 684, toolbar_top - 104, Dismiss});
}

bool ReaderApp::Impl::open_panel(int current, bool closes_outside) {
    if (!panel_background(panel_top)) return false;
    rule(panel_top, 1, 0, 684);
    if (current) draw_toolbar(current);
    if (closes_outside) hits.push_back({0, 104, 684, panel_top - 104, Back});
    return true;
}

void ReaderApp::Impl::panel_pages(std::size_t index, std::size_t total, int top, int height) {
    if (total < 2) return;
    rule(top);
    const int text_top = top + (height - 32) / 2, middle = top + height / 2;
    label_center(std::to_string(index + 1) + " / " + std::to_string(total), 242, text_top, 200, 24);
    if (index) {
        chevron(page_left, middle, false);
        label(tr("上一屏"), page_left + 24, text_top, 24, 180);
        hits.push_back({0, top, 242, height, Prev});
    }
    if (index + 1 < total) {
        chevron(page_right - 12, middle);
        label_right(tr("下一屏"), page_right - 24, text_top, 24, 180);
        hits.push_back({442, top, 242, height, Next});
    }
}

void ReaderApp::Impl::draw_bookmarks() {
    const auto &items = bookmarks.bookmarks;
    const auto problem = bookmark_problem();
    if (!problem.empty() || items.empty()) {
        note(problem.empty() ? tr("还没有书签。打开工具栏后，点右上角的「加书签」，可标记当前页。") : problem, panel_list_top + 32);
        return;
    }
    const auto pages = (items.size() + bookmarks_per_screen - 1) / bookmarks_per_screen;
    bookmark_page = std::min(bookmark_page, pages - 1);
    const auto present = page_bookmarks();
    int y = panel_list_top;
    const auto end = std::min(items.size(), (bookmark_page + 1) * bookmarks_per_screen);
    for (auto i = bookmark_page * bookmarks_per_screen; i < end; ++i) {
        const auto &item = items[i];
        const bool current = std::find(present.begin(), present.end(), i) != present.end();
        const auto position = current ? std::string(tr("本页")) : item.percent >= 0 ? std::to_string(item.percent) + "%" : std::string();
        const int width = label_right(position, page_right, y + 26, 24, 160, muted);
        const bool titled = !item.chapter.empty(), quoted = !item.excerpt.empty();
        label(titled ? body : ui, titled ? item.chapter : tr("书签 ") + std::to_string(item.sequence),
              page_left, y + 24, 28, page_width - width - 24, 1, current);
        label(quoted ? body : ui, quoted ? item.excerpt : tr("（本页没有文字）"), page_left, y + 66, 24, page_width, muted);
        if (current) current_mark(y + 42);
        if (i + 1 < end) rule(y + bookmark_row - 2);
        hits.push_back({0, y, 684, bookmark_row, BookmarkBase + static_cast<int>(i)});
        y += bookmark_row;
    }
    panel_pages(bookmark_page, pages);
}

void ReaderApp::Impl::draw_contents_jump() {
    canvas.fill_rect(0, panel_top, 684, 1216 - panel_top, 15);
    rule(panel_top, 1, 0, 684);
    hits.erase(std::remove_if(hits.begin(), hits.end(), [](const Hit& hit) { return hit.y >= panel_top; }), hits.end());
    const auto preview = contents_jump_preview();
    const auto count = contents_jump_toc_count();
    panel_title(tr("目录"), tr("快速跳转"), count ? trf("共 {count} 项", {{"count", std::to_string(count)}}) : "", ContentsJumpBack);

    constexpr int mode_top = 492, mode_height = 72, second = second_column, half = column_width;
    if (count) {
        radio(ContentsJumpChapter, tr("按目录序号"), page_left, mode_top, half, mode_height, !contents_jump_percent);
        radio(ContentsJumpPercent, tr("按百分比"), second, mode_top, half, mode_height, contents_jump_percent);
    } else label(tr("本书未提供目录，将按全书进度跳转"), page_left, mode_top + 20, 24, page_width, muted);

    constexpr int input_top = 572, input_height = 88, input_middle = input_top + input_height / 2;
    constexpr int plus_center = 636, minus_center = 548;
    const bool has_input = !contents_jump_input.empty();
    const std::string unit = contents_jump_percent ? "%" : "";
    const auto minimum = std::to_string(preview.minimum) + unit, maximum = std::to_string(preview.maximum) + unit;
    const auto readout = has_input ? contents_jump_input + unit
                                   : trf("输入 {min} – {max}", {{"min", minimum}, {"max", maximum}});
    const int readout_size = has_input ? 32 : 28;
    const int readout_width = std::min(text_width(readout, readout_size), 440);
    label(readout, page_left, input_middle - (readout_size + 8) / 2, readout_size, readout_width, has_input ? 1 : unavailable);
    canvas.fill_rect(page_left + readout_width + 4, input_middle - 20, 3, 40, 1);
    step_glyph(false, minus_center, input_middle, preview.can_step_down);
    step_glyph(true, plus_center, input_middle, preview.can_step_up);
    if (preview.can_step_down) hits.push_back({504, input_top, 88, input_height, ContentsJumpMinus});
    if (preview.can_step_up) hits.push_back({592, input_top, 92, input_height, ContentsJumpPlus});
    rule(input_top + input_height - 2, 1);

    constexpr int preview_top = 672;
    std::string target, detail;
    graphics::Font* target_font = &ui;
    if (preview.out_of_range) {
        target = trf("超出范围，请输入 {min} – {max}", {{"min", minimum}, {"max", maximum}});
        detail = tr("点「退格」修改");
    } else if (!has_input) {
        target = chapter_label();
        if (count || !txt_name(book_path)) target_font = &body;
        detail = preview.current_toc
            ? trf("当前 · 第 {number} 项", {{"number", std::to_string(*preview.current_toc + 1)}})
            : tr("当前 · ") + std::to_string(preview.current_percent) + "%";
    } else if (preview.target_toc) {
        const auto ordinal = *preview.target_toc + 1;
        const auto current = preview.current_toc ? *preview.current_toc + 1 : 0;
        target = document.toc()[*preview.target_toc].label;
        target_font = &body;
        detail = ordinal == current ? tr("当前所在章节")
            : ordinal > current ? trf("向后 {count} 项", {{"count", std::to_string(ordinal - current)}})
                                : trf("向前 {count} 项", {{"count", std::to_string(current - ordinal)}});
        if (preview.target_percent >= 0) detail = std::to_string(preview.target_percent) + "% · " + detail;
    } else if (preview.target_position) {
        target = trf("全书约 {percent} 处", {{"percent", std::to_string(preview.target_percent) + "%"}});
        detail = tr("当前 · ") + std::to_string(preview.current_percent) + "%";
    } else target = tr("目标位置不在正文中");
    const int detail_width = detail.empty() ? 0 : label_right(detail, page_right, preview_top + 2, 24, 320, muted) + 24;
    label(*target_font, target, page_left, preview_top, 28, page_width - detail_width);

    constexpr int pad_top = 732, key_width = 204, key_height = 84;
    constexpr int keys[] = {ContentsJumpDigit1, ContentsJumpDigit2, ContentsJumpDigit3,
                            ContentsJumpDigit4, ContentsJumpDigit5, ContentsJumpDigit6,
                            ContentsJumpDigit7, ContentsJumpDigit8, ContentsJumpDigit9,
                            ContentsJumpClear, ContentsJumpDigit0, ContentsJumpBackspace};
    for (int index = 0; index < 12; ++index) {
        const int row = index / 3, column = index % 3, action_id = keys[index];
        const int x = page_left + column * key_width, y = pad_top + row * key_height;
        if (!column && row) rule(y - 1, 14);
        const bool digit = action_id >= ContentsJumpDigit0 && action_id <= ContentsJumpDigit9;
        const bool enabled = digit || has_input;
        const auto key = digit ? std::to_string(action_id - ContentsJumpDigit0)
                               : std::string(action_id == ContentsJumpClear ? tr("清空") : tr("退格"));
        const int size = digit ? 34 : 24;
        label_center(key, x, y + (key_height - size - 8) / 2, key_width, size, enabled ? 1 : unavailable);
        const int hit_left = column ? x : 0, hit_right = column == 2 ? 684 : x + key_width;
        if (enabled) hits.push_back({hit_left, y, hit_right - hit_left, key_height, action_id});
    }
    const ActionButton jump{ContentsJumpGo, preview.same_position ? tr("已在当前位置")
        : contents_jump_percent ? tr("跳到此位置") : tr("跳到此章"), preview.can_jump};
    if (count) actions({ContentsJumpLocate, tr("在目录中查看"), preview.target_toc.has_value()}, jump);
    else action(jump);
}

void ReaderApp::Impl::draw_contents() {
    view = View::Contents;
    if (contents_jump_open) {
        if (open_panel(0, false)) draw_contents_jump();
        return;
    }
    if (!open_panel(Contents)) return;
    const auto bookmark_title = bookmarks_usable() && !bookmarks.bookmarks.empty()
        ? trf("书签 {count}", {{"count", std::to_string(bookmarks.bookmarks.size())}}) : std::string(tr("书签"));
    tab_strip({{ContentsToc, tr("章节"), !contents_bookmarks}, {ContentsBookmarks, bookmark_title, contents_bookmarks}},
              contents_bookmarks ? Tab{} : Tab{ContentsJumpOpen, tr("快速跳转")});
    if (contents_bookmarks) { draw_bookmarks(); return; }
    const auto &toc = document.toc();
    toc_visible.clear();
    toc_starts = {0};
    if (!contents_jump_toc_count()) {
        note(tr("本书未提供目录。可点按右上角「快速跳转」按全书进度定位，或收起面板继续阅读。"), panel_list_top + 32);
        toc_page = 0;
        toc_locate_current = false;
        return;
    }
    const auto current = current_toc();
    const auto focus = contents_jump_located.value_or(toc_locate_current ? current : toc.size());
    const auto target_label = !contents_jump_located ? std::string{} : contents_jump_located_percent < 0 ? tr("目标")
        : trf("目标 · {percent}", {{"percent", std::to_string(contents_jump_located_percent) + "%"}});
    constexpr int indent_step = 40, toggle_left = 560;
    const auto indent = [&](std::size_t index) { return std::min<int>(toc[index].depth, 3) * indent_step; };
    const auto position = [&](std::size_t index) -> std::string {
        if (index != current && contents_jump_located == index) return target_label;
        if (index == current) return book_percent();
        const int percent = toc_percent(index);
        return percent < 0 ? "" : std::to_string(percent) + "%";
    };
    const auto title_width = [&](std::size_t index) {
        const int right = toc_parent(index) ? toggle_left : page_right;
        return right - page_left - indent(index) - std::max(72, text_width(position(index), 24)) - 24;
    };
    const auto title_size = [&](std::size_t index) { return toc[index].depth ? 24 : 28; };
    const auto title_height = [&](std::size_t index) {
        return title_lines(body, toc[index].label, 0, 0, title_width(index), title_size(index), false, 2, 1, false);
    };
    constexpr int minimum_row = 86;
    const auto row_height = [&](std::size_t index) { return std::max(minimum_row, title_height(index) + 28); };
    int used = 0;
    for (std::size_t i = 0; i < toc.size(); ++i) {
        const int height = row_height(i);
        if (used && used + height > panel_list_height) { toc_starts.push_back(toc_visible.size()); used = 0; }
        if (i == focus) toc_page = toc_starts.size() - 1;
        toc_visible.push_back(i);
        used += height;
        if (toc_collapsed.count(i)) {
            const auto depth = toc[i].depth;
            while (i + 1 < toc.size() && toc[i+1].depth > depth) ++i;
        }
    }
    toc_locate_current = false;
    toc_page = std::min(toc_page, toc_starts.size() - 1);
    const auto begin = toc_starts[toc_page];
    const auto end = toc_page + 1 < toc_starts.size() ? toc_starts[toc_page+1] : toc_visible.size();
    int y = panel_list_top;
    for (std::size_t row = begin; row < end; ++row) {
        const auto i = toc_visible[row];
        const auto &item = toc[i];
        const int height = row_height(i), middle = y + height / 2;
        const bool is_current = i == current, parent = toc_parent(i), located = !is_current && contents_jump_located == i;
        if (is_current) current_mark(middle);
        if (located) chevron(12, middle);
        title_lines(body, item.label, page_left + indent(i), y + (height - title_height(i)) / 2, title_width(i),
                    title_size(i), is_current || located, 2);
        label_right(position(i), parent ? toggle_left : page_right, middle - 16, 24, 240, located ? 1 : muted);
        if (parent) {
            std::size_t children = 0;
            for (auto j = i + 1; j < toc.size() && toc[j].depth > item.depth; ++j) ++children;
            const float tip = 640.f;
            if (toc_collapsed.count(i)) stroke({{tip - 6, middle - 9.f}, {tip + 2, static_cast<float>(middle)}, {tip - 6, middle + 9.f}});
            else stroke({{tip - 11, middle - 4.f}, {tip - 2, middle + 5.f}, {tip + 7, middle - 4.f}});
            label_right(std::to_string(children), 620, middle - 14, 20, 44, muted);
            hits.push_back({toggle_left + 12, y, 684 - toggle_left - 12, height, TocToggleBase + static_cast<int>(i)});
        }
        if (row + 1 < end) rule(y + height - 2);
        hits.push_back({0, y, parent ? toggle_left + 12 : 684, height, TocBase + static_cast<int>(i)});
        y += height;
    }
    panel_pages(toc_page, toc_starts.size());
}

}
