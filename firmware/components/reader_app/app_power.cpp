#include "app_impl.h"

namespace pico_page {
namespace {

constexpr int kSleepCoverLowBatteryPercent = 20;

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
        constexpr int power_settings_notice_top = 852;
        show_wait_notice(tr("设备内存不足"), view == View::PowerSettings ? power_settings_notice_top : footer_top);
        sleep_wait_restore_pending = bool(sleep_wait_footer);
        return true;
    }
    power_selected = PowerAction::None;
    power_save_failed = false;
    draw_power_menu(); overlay();
    return true;
}

void ReaderApp::Impl::power_icon(int id, float center_x, float center_y, float scale) {
    const float weight = 5.f * scale;
    const auto line = [&](std::initializer_list<std::pair<float, float>> points) {
        auto from = points.begin();
        for (auto to = from + 1; to != points.end(); ++from, ++to)
            stroke({{center_x + from->first * scale, center_y + from->second * scale},
                    {center_x + to->first * scale, center_y + to->second * scale}}, weight);
    };
    if (id == UpdateRestart) {
        line({{0, -44}, {0, 14}});
        line({{-22, -8}, {0, 14}, {22, -8}});
        line({{-40, 18}, {-40, 40}, {40, 40}, {40, 18}});
        return;
    }
    constexpr float pi = 3.14159265f;
    const bool restart = id == PowerRestart;
    if (restart) center_x -= 4 * scale;
    const float radius = 40 * scale, start = restart ? .108f * pi : -.25f * pi, sweep = restart ? 1.642f * pi : 1.5f * pi;
    const auto to_end = [&](float dx, float dy, float angle) {
        return std::hypot(dx - radius * std::cos(angle), dy - radius * std::sin(angle));
    };
    const int left = static_cast<int>(center_x), top = static_cast<int>(center_y), reach = static_cast<int>(radius + weight) + 1;
    for (int row = top - reach; row <= top + reach; ++row)
        for (int column = left - reach; column <= left + reach; ++column) {
            const float dx = column + .5f - center_x, dy = row + .5f - center_y;
            const float turned = std::fmod(std::atan2(dy, dx) - start + 4 * pi, 2 * pi);
            const float distance = turned <= sweep ? std::abs(std::hypot(dx, dy) - radius)
                : std::min(to_end(dx, dy, start), to_end(dx, dy, start + sweep));
            shade(column, row, weight / 2 + .5f - distance, 1);
        }
    if (restart) line({{28.3f, -28.3f}, {49, -9}, {22, -9}});
    if (restart) line({{49, -36}, {49, -9}});
    else line({{0, -49}, {0, -4}});
}

void ReaderApp::Impl::power_button(int id, const std::string& title, int x, int y) {
    constexpr int height = 288;
    outline(x, y, column_width, height);
    power_icon(id, x + column_width / 2.f, y + 122.f, 1.f);
    label_center(title, x + 12, y + 206, column_width - 24, 32, 1, true);
    hits.push_back({x, y, column_width, height, id});
}

void ReaderApp::Impl::draw_power_menu() {
    view = View::PowerMenu;
    hits.clear(); canvas.clear();
    if (power_save_failed) {
        header(tr("电源"), 0);
        const int bottom = headline(tr("本地保存未完成"), 140) + 24;
        paragraph(tr("继续可能丢失最后一段阅读进度。"), bottom + paragraph(message, bottom) + 12);
        actions({PowerCancel, tr("返回")},
                {PowerForce, power_selected == PowerAction::Restart ? tr("仍然重启") : tr("仍然关机")}, Emphasis::Left);
        return;
    }
    header(tr("电源"), PowerCancel, tr("返回"));
    constexpr int buttons_top = 392;
    power_button(PowerShutdown, tr("关机"), page_left, buttons_top);
    power_button(PowerRestart, tr("重启"), second_column, buttons_top);
    note(message.empty() ? tr("松开电源键后再选择。会先保存阅读位置，不等待同步。") : message, buttons_top + 320);
}

void ReaderApp::Impl::draw_power_state(int icon, const std::string& state, const std::string& detail, const std::string& more) {
    view = View::PowerOff;
    hits.clear(); canvas.clear();
    power_icon(icon, 342.f, 428.f, 1.6f);
    label_center(state, page_left, 556, page_width, 44, 1, true);
    label_center(detail, page_left, 628, page_width, 28);
    label_center(more, page_left, 676, page_width, 28);
}

void ReaderApp::Impl::draw_power_off(bool manual) {
    const auto saved = !power_reading ? std::string{} : power_progress_saved ? tr("阅读位置已保存") : tr("阅读位置没有完整保存");
    message = saved;
    if (manual) {
        const std::string hold = tr("请长按电源键强制关机"), unplug = tr("若连接 USB，请拔下电源线");
        message += "\n" + hold + "\n" + unplug;
        draw_power_state(PowerShutdown, tr("请手动关机"), hold, unplug);
        label_center(saved, page_left, 1140, page_width, 24, power_progress_saved ? muted : 1);
    } else if (power_selected == PowerAction::Restart) {
        draw_power_state(PowerRestart, tr("正在重启"), saved);
    } else {
        draw_power_state(PowerShutdown, tr("已关机"), saved);
        label_center(tr("长按电源键开机"), page_left, 1140, page_width, 24, muted);
    }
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
    request.sleep_overlay = settings.sleep_overlay;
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
    if (sleeping && settings.sleep_overlay) {
#ifdef ESP_PLATFORM
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 342U * 1216 + 768U * 1024 ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 342U * 1216) {
            custom_notice = tr("图片准备内存不足"); return;
        }
#endif
        request.lock_background = std::make_shared<graphics::Canvas>(canvas);
        if (sleep_wait_footer && view == sleep_wait_view)
            std::memcpy(request.lock_background->data() + 342 * wait_notice_top, sleep_wait_footer.get(), kSleepWaitFooterBytes);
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
        outline(x + 26, y + 32, 80, 107);
        outline(x + 34, y + 40, 18, 56);
        line(42, 46, 2, 44, 7);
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
    constexpr int style_actions[] = {SleepCover, SleepReading, SleepSimple, SleepCustom};
    const char* style_values[] = {"cover", "reading", "simple", "custom"};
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
    int y = 671;
    if (draft.sleep_screen == "custom")
        y = rows(543, {{SleepChoose, tr("图片"), "", draft.sleep_image.empty() ? std::string(tr("按文件名轮播")) : draft.sleep_image},
                       {SleepOverlay, tr("叠加当前画面"), "", "", draft.sleep_overlay ? Row::Trail::On : Row::Trail::Off},
                       {SleepPreview, tr("预览")}}) + 28;
    else note(draft.sleep_screen == "cover" ? tr("没有可用封面时，显示书名与作者。")
              : draft.sleep_screen == "reading" ? tr("保留当前正文，并显示休眠提示。") : tr("显示书名、阅读位置与唤醒提示。"), 567);
    label(tr("自动休眠"), page_left, y, 24, page_width, muted);
    stepper(y + 32, tr("无操作后"), draft.auto_sleep_minutes
                ? trf("{minutes} 分钟", {{"minutes", std::to_string(draft.auto_sleep_minutes)}}) : std::string(tr("关闭")),
            SleepLess, SleepMore, draft.auto_sleep_minutes > 0, draft.auto_sleep_minutes < 240);
    if (preview_notice.empty()) note(tr("按电源键唤醒；保存失败时不进入休眠。"), y + 132);
    else paragraph(preview_notice, y + 132, 24);
    rows(y + (draft.sleep_screen == "custom" ? 186 : 218), {{PowerMenu, tr("关机 / 重启")}});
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

void ReaderApp::Impl::draw_sleep_position(int y) {
    const auto chapter_title = chapter_label();
    const auto end = session.visible_record() ? confirmed_page_end : loaded_part(offset);
    const auto percent = " · " + std::to_string(book_percent_value(chapter_index, end, offset)) + "%";
    const int percent_width = text_width(percent, 24);
    const int chapter_width = std::min(text_width(body, chapter_title, 24), page_width - percent_width);
    const int left = (684 - chapter_width - percent_width) / 2;
    label(body, chapter_title, left, y, 24, chapter_width);
    label(percent, left + chapter_width, y, 24, percent_width);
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
    const bool low_battery = battery_percent && *battery_percent <= kSleepCoverLowBatteryPercent && !battery_charging;
    const auto hint = std::string(tr("已休眠")) + " · " + (low_battery ? tr("电量低，请充电")
        : sleep_onboarding ? tr("按电源键继续引导") : sleep_origin == Origin::Settings ? tr("按电源键返回设置")
        : sleep_origin == Origin::Library || !card_available ? tr("按电源键返回书库") : tr("按电源键继续阅读"));
    const auto& metadata = document.metadata();
    if (show_page && settings.sleep_screen == "reading") {
        if (!render_body(offset)) return;
        constexpr int strip_top = 1080;
        clear_below(strip_top);
        rule(strip_top, 1, 0, 684);
        label_center(hint, page_left, strip_top + 53, page_width, 24);
        view = View::Sleeping;
        return;
    }
    canvas.clear();
    if (settings.sleep_screen == "cover") {
        if (!show_book) {
            draw_title_plaque("Pico Page", 460);
        } else {
            constexpr int cover_left = (684 - sleep_cover_width) / 2, cover_top = 132;
            bool covered = bool(sleep_cover_image);
            if (covered) framed_cover(sleep_cover_image->pixels(), cover_left, cover_top, sleep_cover_width, sleep_cover_height);
            sleep_cover_image.reset();
            struct stat info{};
            if (!covered && !async_content && safe_existing(root, book_path) && stat((root + "/" + book_path).c_str(), &info) == 0) {
                const auto cover = cover_pixels(book_path, info, sleep_cover_width, sleep_cover_height, false);
                covered = !cover.empty();
                if (covered) framed_cover(cover, cover_left, cover_top, sleep_cover_width, sleep_cover_height);
            }
            const auto author = metadata.author.empty() ? std::string(tr("作者未知")) : metadata.author;
            constexpr int details_top = 820;
            if (covered) {
                auto& font = library_text_font();
                const int size = text_width(font, metadata.title, 44) > page_width ? 32 : 44;
                label_center(font, metadata.title, page_left, details_top, page_width, size, 1, true);
                label_center(font, author, page_left, details_top + 60, page_width, 24, muted);
            } else {
                title_slip(metadata.title, cover_left, cover_top, sleep_cover_width, sleep_cover_height, 52);
                label_center(library_text_font(), author, page_left, details_top + 8, page_width, 28, muted);
            }
            if (show_page) {
                const auto end = session.visible_record() ? confirmed_page_end : loaded_part(offset);
                progress_bar(222, 960, 240, book_percent_value(chapter_index, end, offset));
                draw_sleep_position(984);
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
