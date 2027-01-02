#include "app_impl.h"
#include "default_sleep_cover.h"

#include <memory>
#include <new>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

namespace pico_page {
namespace {

constexpr int kSleepCoverWidth = 684, kSleepCoverHeight = 1040;

bool draw_default_sleep_cover(graphics::Canvas& canvas) {
    if (canvas.width() != kSleepCoverWidth || canvas.height() < kSleepCoverHeight) return false;
    std::unique_ptr<tinfl_decompressor> decoder(new (std::nothrow) tinfl_decompressor);
    if (!decoder) return false;
    tinfl_init(decoder.get());
    const std::size_t cover_bytes = std::size_t(canvas.stride()) * kSleepCoverHeight;
    std::size_t input_bytes = sizeof(kDefaultSleepCover);
    std::size_t output_bytes = cover_bytes;
    auto* pixels = canvas.data();
    const auto status = tinfl_decompress(decoder.get(), kDefaultSleepCover, &input_bytes,
        pixels, pixels, &output_bytes, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (status == TINFL_STATUS_DONE && input_bytes == sizeof(kDefaultSleepCover) && output_bytes == cover_bytes)
        return true;
    canvas.clear();
    return false;
}

}

bool ReaderApp::Impl::capture_power_return() {
    const auto bytes = canvas.pixels().size();
#ifdef ESP_PLATFORM
    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const auto required = bytes + 64U * 1024;
    trim_glyph_caches_for_free_memory(required);
    if (heap_caps_get_free_size(caps) < required) return false;
#endif
    auto& snapshot = power_return.emplace();
    for (const auto count : {std::size_t{1}, snapshot.blocks.size()}) {
        if (bytes % count != 0) break;
        const auto block_bytes = bytes / count;
        for (std::size_t i = 0; i < count; ++i) {
            auto& block = snapshot.blocks[i];
#ifdef ESP_PLATFORM
            block.reset(heap_caps_malloc(block_bytes, caps));
#else
            const auto limit = host_work::power_canvas_block_limit;
            if (limit < 0 || (count > 1 && i < static_cast<std::size_t>(limit)))
                block.reset(std::malloc(block_bytes));
            if (block) ++host_work::power_canvas_live_blocks;
#endif
            if (!block) break;
            std::memcpy(block.get(), canvas.data() + i * block_bytes, block_bytes);
            ++snapshot.block_count;
        }
        if (snapshot.block_count == count) {
            snapshot.hits = std::move(hits);
            snapshot.message = std::move(message);
            power_return_view = view;
            return true;
        }
    }
    power_return.reset();
    return false;
}

bool ReaderApp::Impl::request_power_menu() {
    if (display.busy() || active_network || update_waiting() || content_loading || foreground_job ||
        usb_prepared || view == View::Portal || view == View::NetworkClosing ||
        (portal_live && view == View::WifiSettings) || (view == View::Typography && font_picker_open)) return false;
    if (counting_job && (counting_job->request.kind == ContentJob::Kind::SleepCover ||
                         counting_job->request.kind == ContentJob::Kind::LockScreen)) {
        counting_job->cancel();
        power_menu_wait = view;
        return true;
    }
    drain_save(); cancel_covers(); clear_prefetch(); stop_counting_job();
    if (!capture_power_return()) {
        show_wait_notice(tr("设备内存不足"));
        sleep_wait_restore_pending = bool(sleep_wait_footer);
        return true;
    }
    power_selected = PowerAction::None;
    power_save_failed = false;
    draw_power_menu(); overlay();
    return true;
}

void ReaderApp::Impl::draw_power_menu() {
    view = View::PowerMenu;
    hits.clear(); canvas.clear();
    header(tr("电源"), 0);
    if (power_save_failed) {
        const int bottom = headline(tr("本地保存未完成"), 140) + 24;
        paragraph(tr("继续可能丢失最后一段阅读进度。"), bottom + paragraph(message, bottom) + 12);
        actions({PowerCancel, tr("返回")},
                {PowerForce, power_selected == PowerAction::Restart ? tr("仍然重启") : tr("仍然关机")}, Emphasis::Left);
        return;
    }
    const int bottom = headline(tr("关机或重启"), 140);
    note(message.empty() ? tr("松开电源键后再选择。会先保存阅读位置，不等待同步。") : message, bottom + 16);
    constexpr int choices_top = 368, choice_pitch = action_height + 32;
    action({PowerShutdown, tr("关机")}, choices_top);
    action({PowerRestart, tr("重启")}, choices_top + choice_pitch);
    action({PowerCancel, tr("取消")});
}

void ReaderApp::Impl::draw_power_state(const std::string& state, const std::vector<std::pair<std::string, std::string>>& facts) {
    constexpr int title_middle = 172, facts_bottom = 1084, fact_height = 88;
    view = View::PowerOff;
    message.clear(); hits.clear(); canvas.clear();
    int size = 80;
    while (size > 56 && text_width(state, size) > page_width) size -= 8;
    const int title_top = top_for_middle(ui, size, title_middle, true);
    title_lines(state, page_left, title_top, page_width, size, true, 1);
    int ink_left = 0;
    const auto blank = [&](int column) {
        for (int row = 0; row < 2 * title_middle; ++row) if (canvas.pixel(column, row) < 8) return false;
        return true;
    };
    while (ink_left < page_right && blank(ink_left)) ++ink_left;
    canvas.clear();
    title_lines(state, 2 * page_left - ink_left, title_top, page_width, size, true, 1);
    int y = facts_bottom - fact_height * static_cast<int>(facts.size());
    for (const auto& [name, value] : facts) {
        rule(y, &name == &facts.front().first ? 1 : hairline);
        const int value_width = label_right(value, page_right, y + 27, 28, page_width - text_width(name, 28) - 24);
        label(name, page_left, y + 27, 28, page_width - value_width - 24, muted);
        y += fact_height;
        message += name + " " + value + "\n";
    }
    if (!facts.empty()) rule(facts_bottom, 1);
}

void ReaderApp::Impl::draw_restarting(std::vector<std::pair<std::string, std::string>> facts) {
    facts.emplace_back(tr("大约需要"), tr("6 秒"));
    draw_power_state(tr("正在重启"), facts);
}

void ReaderApp::Impl::draw_power_off(bool manual) {
    std::vector<std::pair<std::string, std::string>> facts;
    if (power_reading) facts.emplace_back(tr("阅读位置"), power_progress_saved ? tr("已保存") : tr("没有完整保存"));
    if (manual) {
        facts.emplace_back(tr("强制关机"), tr("长按电源键"));
        facts.emplace_back(tr("连接 USB 时"), tr("拔下电源线"));
        draw_power_state(tr("请手动关机"), facts);
    } else if (power_selected == PowerAction::Restart) {
        draw_restarting(std::move(facts));
    } else {
        facts.emplace_back(tr("开机"), tr("长按电源键"));
        draw_power_state(tr("已关机"), facts);
    }
}

void ReaderApp::Impl::track_battery_level() {
    if (!battery_charging && !battery_percent) return;
    int level = 100;
    if (!battery_charging)
        for (const int threshold : {low_battery_percent, 10, 5}) if (*battery_percent <= threshold) level = threshold;
    if (level < battery_level) battery_notice_pending = true;
    if (level == 100) battery_notice_pending = !battery_notice.empty() && message == battery_notice;
    battery_level = level;
}

bool ReaderApp::Impl::save_for_power(std::string& unsaved) {
    if (!persist()) {
        unsaved = session.needs_save() ? tr("阅读位置") : tr("书签");
        return false;
    }
    if (!power_reading) return true;
    std::string detail;
    if (!is_private_library_path(book_path) && store.save_last_book(book_path, detail) != StoreStatus::Ok) {
        unsaved = tr("最近阅读记录");
        return false;
    }
    last_recorded = book_path;
    recent_save_failed = false;
    return true;
}

void ReaderApp::Impl::release_power_work() {
    cancel_sync();
    drain_save(); abandon_content(); take_foreground_job();
    stop_covers(); clear_prefetch(); stop_counting_job();
}

bool ReaderApp::Impl::prepare_battery_shutdown() {
    view_lost_to_sleep.reset();
    if (display.busy() || usb_prepared || view == View::PowerOff || !statistics_worker_idle()) return false;
    cancel_sync();
    abandon_content();
    if (counting_job) counting_job->cancel();
    for (const auto* job : {&foreground_job, &cover_job, &counting_job, &save_job, &bookmark_job})
        if (*job && (*job)->started() && !(*job)->done()) return false;
    release_power_work();
    power_reading = has_book() && session.visible_record() && card_available;
    if (view == View::Sleeping) power_progress_saved = !session.needs_save();
    else {
        std::string unsaved;
        power_progress_saved = save_for_power(unsaved);
        if (power_progress_saved && !flush_statistics_for_handoff()) return false;
        remember_position();
    }
    sleep_wait_footer.reset();
    sleep_wait_restore_pending = false;
    power_menu_wait.reset();
    power_return.reset();
    power_request = {};
    std::vector<std::pair<std::string, std::string>> facts;
    if (power_reading) facts.emplace_back(tr("阅读位置"), power_progress_saved ? tr("已保存") : tr("没有完整保存"));
    facts.emplace_back(tr("充电后开机"), tr("长按电源键"));
    draw_power_state(tr("电量过低"), facts);
    overlay(true);
    return true;
}

void ReaderApp::Impl::close_power_menu() {
    if (!power_return) return;
    const auto block_bytes = canvas.pixels().size() / power_return->block_count;
    for (std::size_t i = 0; i < power_return->block_count; ++i)
        std::memcpy(canvas.data() + i * block_bytes, power_return->blocks[i].get(), block_bytes);
    hits = std::move(power_return->hits);
    message = std::move(power_return->message);
    power_return.reset();
    view = power_return_view;
    power_selected = PowerAction::None;
    power_save_failed = false; power_request = {};
    if (view == View::Library) draw_library();
    overlay();
}

void ReaderApp::Impl::prepare_custom_sleep(bool sleeping) {
    ContentJob::Request request;
    request.kind = ContentJob::Kind::LockScreen; request.root = root;
    request.sleep_image = settings.sleep_image; request.generation = counting_generation;
    request.sleep_overlay = sleep_overlays_page();
    request.lock_screen_prepare = !sleeping; request.preview = sleeping;
    request.lock_screen_shown = custom_rotation_shown;
    if (!sleeping) {
        ++custom_prepare_attempts;
        custom_retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
    if (sleeping) {
        if (!custom_sleep_deadline) custom_sleep_deadline = std::chrono::steady_clock::now() + kLockScreenPrepareBudget;
        request.lock_screen_deadline = *custom_sleep_deadline;
        custom_sleep_attempted = true; custom_sleep_image.reset(); custom_notice.clear();
        custom_notice_pending = false; custom_rotation_name.clear();
        if (std::chrono::steady_clock::now() >= *custom_sleep_deadline) { custom_notice = tr("休眠图片准备超时"); return; }
    }
    if (sleeping && request.sleep_overlay) {
#ifdef ESP_PLATFORM
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 342U * 1216 + 768U * 1024 ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 342U * 1216) {
            custom_notice = tr("图片准备内存不足"); return;
        }
#endif
        request.lock_background = std::make_shared<graphics::Canvas>(canvas);
        if (sleep_wait_footer && view == sleep_wait_view)
            std::memcpy(request.lock_background->data() + 342 * wait_notice_top, sleep_wait_footer.get(), wait_notice_bytes());
        if (view == View::Reading) {
            const int top = reading_status_top();
            request.lock_background->fill_rect(0, top, 684, 1216 - top, 15);
        }
    }
    counting_job = std::make_unique<ContentJob>(std::move(request));
    if (!counting_job->start()) {
        counting_job.reset();
        if (sleeping) custom_notice = tr("休眠图片暂时无法准备");
    }
}

void ReaderApp::Impl::sleep_thumbnail(int style, int x, int y) {
    constexpr int width = 132, height = 235;
    outline(x, y, width, height);
    const auto line = [&](int left, int top, int length, int weight, std::uint8_t gray) {
        canvas.fill_rect(x + left, y + top, length, weight, gray);
    };
    if (style == SleepCover) {
        constexpr int strip_height = 34;
        canvas.fill_rect(x + 2, y + 2, width - 4, height - 2 - strip_height, 12);
        canvas.fill_rect(x, y + height - strip_height, width, strip_height, 1);
        line(18, 24, 56, 6, 1);
        line(18, 40, 32, 4, 5);
        line(12, height - 24, 36, 4, 15);
        line(12, height - 13, 24, 3, 9);
        line(70, height - 24, 36, 4, 15);
        line(70, height - 13, 24, 3, 9);
    } else if (style == SleepFramedCover) {
        outline(x + 26, y + 32, 80, 107);
        line(36, 44, 40, 4, 1);
        line(36, 124, 20, 3, 9);
        line(46, 156, 40, 4, 1);
        line(52, 170, 28, 3, 9);
    } else if (style == SleepReading) {
        for (int row = 0; row < 10; ++row) line(18, 24 + row * 17, row == 9 ? 60 : row % 5 ? 96 : 82, 4, 7);
        line(2, 206, width - 4, 2, 1);
        line(46, 218, 40, 3, 9);
    } else if (style == SleepSimple) {
        outline(x + 51, y + 56, 30, 84);
        line(65, 68, 2, 60, 7);
        line(46, 156, 40, 4, 1);
        line(52, 170, 28, 3, 9);
    } else {
        canvas.fill_rect(x + 2, y + 2, width - 4, height - 4, 14);
        disc(x + 92.f, y + 62.f, 14.f, 15);
        for (int column = 2; column < width - 2; ++column) {
            const auto ridge = [&](float base, float swing, float pitch, float shift, std::uint8_t gray) {
                const int top = static_cast<int>(base - swing * std::sin((column + shift) / pitch));
                canvas.fill_rect(x + column, y + top, 1, height - 2 - top, gray);
            };
            ridge(124, 18, 21, 4, 11);
            ridge(158, 14, 27, 60, 8);
            ridge(192, 10, 24, 20, 4);
        }
    }
}

void ReaderApp::Impl::stepper(int y, const std::string& title, const std::string& value, int less_id, int more_id,
                              bool can_less, bool can_more) {
    constexpr int height = 96, less_center = 412, more_center = 636, value_left = 456, value_width = 136;
    const int middle = y + height / 2;
    label(title, page_left, middle - 18, 28, 320);
    step_glyph(false, less_center, middle, can_less);
    label_center(value, value_left, middle - 18, value_width, text_width(value, 28) > value_width ? 24 : 28);
    step_glyph(true, more_center, middle, can_more);
    if (can_less) hits.push_back({less_center - 44, y, 88, height, less_id});
    if (can_more) hits.push_back({more_center - 44, y, 684 - more_center + 44, height, more_id});
}

void ReaderApp::Impl::draw_power(const std::string& preview_notice) {
    view = View::PowerSettings;
    hits.clear(); canvas.clear(); header(tr("电源与休眠"), Back, tr("设置"));
    label(tr("休眠画面"), page_left, 140, 24, page_width, muted);
    const bool filled_cover_chosen = draft.sleep_screen == "cover";
    const bool cover_chosen = draft.sleep_screen == "framed_cover" || filled_cover_chosen;
    const int style_actions[] = {filled_cover_chosen ? SleepCover : SleepFramedCover, SleepReading, SleepSimple, SleepCustom};
    const char* style_values[] = {filled_cover_chosen ? "cover" : "framed_cover", "reading", "simple", "custom"};
    const char* style_labels[] = {tr("书籍封面"), tr("保留正文"), tr("简洁屏保"), tr("自定义图片")};
    constexpr int pitch = 160, thumbnail_top = 188, thumbnail_width = 132;
    for (int i = 0; i < 4; ++i) {
        const int x = page_left + i * pitch;
        const bool selected = draft.sleep_screen == style_values[i];
        sleep_thumbnail(style_actions[i], x, thumbnail_top);
        radio_mark(x + thumbnail_width / 2 - 16, 455, selected);
        const int size = text_width(style_labels[i], 24) > pitch - 8 ? 20 : 24;
        label_center(style_labels[i], x - 14, 483, pitch, size);
        const int hit_left = i ? x - 14 : 0, hit_right = i == 3 ? 684 : x + pitch - 14;
        hits.push_back({hit_left, thumbnail_top - 8, hit_right - hit_left, 344, style_actions[i]});
    }
    const bool custom = draft.sleep_screen == "custom", describes_style = !custom && !cover_chosen;
    const std::string restriction = settings.sleep_hide_book ? tr("「隐私」已隐藏书籍，休眠时不显示封面、书名和正文。") :
        !lock_required() ? "" :
        draft.sleep_screen == "reading" ? tr("已开启锁屏密码，休眠时不保留正文，改用简洁屏保。") :
        custom && draft.sleep_overlay ? tr("已开启锁屏密码，休眠时不叠加当前画面。") : "";
    int y = 671;
    if (custom)
        y = rows(543, {{SleepChoose, tr("图片"), "", draft.sleep_image.empty() ? std::string(tr("按文件名轮播")) : draft.sleep_image},
                       {SleepOverlay, tr("叠加当前画面"), "", "", draft.sleep_overlay ? Row::Trail::On : Row::Trail::Off},
                       {SleepPreview, tr("预览")}}) + 28;
    else if (cover_chosen) {
        radio(SleepFramedCover, tr("封面与进度"), page_left, 543, column_width, 88, !filled_cover_chosen);
        radio(SleepCover, tr("铺满屏幕"), second_column, 543, column_width, 88, filled_cover_chosen);
    } else note(!restriction.empty() ? restriction : draft.sleep_screen == "reading" ? tr("保留当前正文，并显示休眠提示。") : tr("显示书名、阅读位置与唤醒提示。"), 567);
    label(tr("自动休眠"), page_left, y, 24, page_width, muted);
    stepper(y + 32, tr("无操作后"), draft.auto_sleep_minutes
                ? trf("{minutes} 分钟", {{"minutes", std::to_string(draft.auto_sleep_minutes)}}) : std::string(tr("关闭")),
            SleepLess, SleepMore, draft.auto_sleep_minutes > 0, draft.auto_sleep_minutes < 240);
    if (!preview_notice.empty()) paragraph(preview_notice, y + 132, 24);
    else note(describes_style || restriction.empty() ? std::string(tr("按电源键唤醒；保存失败时不进入休眠。")) : restriction, y + 132);
    rows(y + (custom ? 186 : 218), {{PowerMenu, tr("关机 / 重启")}});
}

bool ReaderApp::Impl::save_power_settings() {
    if (!bookmark_io_ready()) return false;
    std::string detail;
    if (store.apply_settings(edit_snapshot, draft, false, detail) != StoreStatus::Ok) {
        error(trf("休眠设置未保存。{reason}。", {{"reason", reason(detail)}}));
        return false;
    }
    const bool picture_changed = settings.sleep_screen != draft.sleep_screen || settings.sleep_image != draft.sleep_image ||
                                 settings.sleep_overlay != draft.sleep_overlay;
    settings.auto_sleep_minutes = draft.auto_sleep_minutes;
    settings.sleep_screen = draft.sleep_screen;
    settings.sleep_image = draft.sleep_image;
    settings.sleep_overlay = draft.sleep_overlay;
    edit_snapshot = store.settings_snapshot();
    draft = edit_snapshot.config.settings;
    if (picture_changed) {
        custom_prepare_finished = custom_sleep_attempted = false; custom_prepare_attempts = 0;
        custom_notice.clear(); custom_notice_pending = false;
        custom_sleep_image.reset();
    }
    return true;
}

int ReaderApp::Impl::draw_title_plaque(const std::string& title, int middle) {
    constexpr int size = 60, pitch = 76, padding = 24, maximum_rows = 8;
    auto& font = library_text_font();
    auto scalars = decode_utf8(title);
    if (scalars.empty() || scalars.front() < 0x2e80) {
        const int text_height = title_lines(font, title, page_left, 0, page_width, 44, true, 3, 1, false, true);
        const int top = middle - text_height / 2;
        rule(top - 40, 1, 222, 240);
        title_lines(font, title, page_left, top, page_width, 44, true, 3, 1, true, true);
        rule(top + text_height + 38, 1, 222, 240);
        return top + text_height + 40;
    }
    const FontSizeRestore restore(font, &font == &body);
    if (!font.set_pixel_size(size)) return middle;
    const std::size_t columns = scalars.size() > maximum_rows ? 2 : 1;
    if (scalars.size() > columns * maximum_rows) {
        scalars.resize(columns * maximum_rows);
        scalars.back() = U'…';
    }
    const std::size_t per_column = (scalars.size() + columns - 1) / columns;
    const int width = static_cast<int>(columns) * pitch + padding, height = static_cast<int>(per_column) * pitch + 2 * padding;
    const int left = (684 - width) / 2, top = middle - height / 2;
    outline(left, top, width, height);
    for (std::size_t i = 0; i < scalars.size(); ++i) {
        const int column = static_cast<int>(i / per_column), row = static_cast<int>(i % per_column);
        const int cell_left = left + width - padding / 2 - (column + 1) * pitch;
        const int baseline = top_for_middle(font, size, top + padding + row * pitch + pitch / 2, true) + font.metrics().ascender;
        font.draw(canvas, scalars[i], cell_left + (pitch - font.advance(scalars[i])) / 2, baseline, 1, true);
    }
    return top + height;
}

int ReaderApp::Impl::sleep_position_percent() {
    const auto end = session.visible_record() ? confirmed_page_end : loaded_part(offset);
    return book_percent_value(chapter_index, end, offset);
}

void ReaderApp::Impl::draw_sleep_position(int y) {
    const auto chapter_title = chapter_label();
    const auto percent = " · " + std::to_string(sleep_position_percent()) + "%";
    const int percent_width = text_width(percent, 24);
    const int chapter_width = std::min(text_width(body, chapter_title, 24), page_width - percent_width);
    const int left = (684 - chapter_width - percent_width) / 2;
    label(body, chapter_title, left, y, 24, chapter_width);
    label(percent, left + chapter_width, y, 24, percent_width);
}

void ReaderApp::Impl::draw_sleep_cover_strip(const std::string& hint, bool with_position) {
    constexpr int strip_top = kSleepCoverHeight, first_row = strip_top + 44, second_row = strip_top + 98;
    canvas.fill_rect(0, strip_top, 684, 1216 - strip_top, 1);
    label(tr("已休眠"), page_left, first_row, 28, column_width, 15, true);
    label(hint, page_left, second_row, text_width(hint, 24) > column_width ? 20 : 24, column_width, 15);
    if (!with_position) return;
    label(body, chapter_label(), second_column, first_row + 2, 24, column_width, 15);
    label(trf("已读 {percent}", {{"percent", std::to_string(sleep_position_percent()) + "%"}}),
          second_column, second_row, 24, column_width, 15);
}

void ReaderApp::Impl::draw_sleep() {
    sleep_wait_footer.reset();
    sleep_wait_restore_pending = false;
    hits.clear();
    if (card_available) load_fonts();
    const bool show_book = sleep_screen_shows_book();
    const bool show_page = show_book && (!async_content || confirmed_page_loaded());
    if (show_page && !restore_confirmed_position()) return;
    if (settings.sleep_screen == "custom" && custom_sleep_image) {
        canvas = *custom_sleep_image;
        custom_sleep_image.reset();
        view = View::Sleeping;
        return;
    }
    const bool low_battery = battery_low();
    const auto hint = std::string(tr("已休眠")) + " · " + (low_battery ? tr("电量低，请充电")
        : sleep_onboarding ? tr("按电源键继续引导") : sleep_origin == Origin::Settings ? tr("按电源键返回设置")
        : sleep_origin == Origin::Library || !card_available ? tr("按电源键返回书库") : is_private_library_path(book_path) ? tr("按电源键唤醒") : tr("按电源键继续阅读"));
    const auto& metadata = document.metadata();
    if (show_page && settings.sleep_screen == "reading" && sleep_keeps_page()) {
        if (!render_body(offset)) return;
        constexpr int strip_top = 1080;
        clear_below(strip_top);
        rule(strip_top, 1, 0, 684);
        label_center(hint, page_left, strip_top + 53, page_width, 24);
        view = View::Sleeping;
        return;
    }
    canvas.clear();
    if (sleep_uses_cover()) {
        const auto layout = sleep_cover_layout();
        const auto finish_filled_cover = [&](bool with_position) {
            draw_sleep_cover_strip(low_battery ? tr("电量低，请充电") : tr("按电源键唤醒"), with_position);
            view = View::Sleeping;
        };
        if (!show_book) {
            if (!draw_default_sleep_cover(canvas)) draw_title_plaque("Pico Page", 460);
            else if (layout.crop) { finish_filled_cover(false); return; }
        } else {
            constexpr int framed_width = 480, framed_height = 640, cover_left = (684 - framed_width) / 2, cover_top = 132;
            const auto draw_cover = [&](const std::vector<std::uint8_t>& pixels) {
                if (layout.crop) blit(pixels, 0, 0, layout.width, layout.height);
                else framed_cover(pixels, cover_left, cover_top, layout.width, layout.height);
            };
            bool covered = bool(sleep_cover_image);
            if (covered) draw_cover(sleep_cover_image->pixels());
            sleep_cover_image.reset();
            struct stat info{};
            if (!covered && !async_content && safe_existing(root, book_path) && stat((root + "/" + book_path).c_str(), &info) == 0) {
                const auto cover = cover_pixels(book_path, info, layout.width, layout.height, layout.crop);
                covered = !cover.empty();
                if (covered) draw_cover(cover);
            }
            if (covered && layout.crop) { finish_filled_cover(show_page); return; }
            constexpr int details_top = 820;
            int position_top = 960;
            if (covered) {
                const auto author = metadata.author.empty() ? std::string(tr("作者未知")) : metadata.author;
                auto& font = library_text_font();
                const int size = text_width(font, metadata.title, 44) > page_width ? 32 : 44;
                label_center(font, metadata.title, page_left, details_top, page_width, size, 1, true);
                label_center(font, author, page_left, details_top + 60, page_width, 24, muted);
            } else {
                title_cover(metadata.title, metadata.author, cover_left, cover_top, framed_width, framed_height);
                position_top = details_top + 12;
            }
            if (show_page) {
                progress_bar(222, position_top, 240, sleep_position_percent());
                draw_sleep_position(position_top + 24);
            }
        }
    } else {
        const int bottom = draw_title_plaque(show_book ? metadata.title : "Pico Page", 460);
        if (show_page) draw_sleep_position(bottom + 48);
    }
    label_center(hint, page_left, 1140, page_width, 24, low_battery ? 1 : muted);
    view = View::Sleeping;
}

}
