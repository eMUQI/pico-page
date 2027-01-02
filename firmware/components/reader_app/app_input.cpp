#include "app_impl.h"

namespace pico_page {

void ReaderApp::Impl::error(const std::string &text_in, const std::string &retry, bool repeatable) {
    reset_dictionary_contact();
    reset_contents_jump();
    sleep_wait_footer.reset();
    sleep_wait_restore_pending = false;
    if (view != View::Error) error_onboarding_help = view == View::Onboarding && onboarding_from_help;
    error_origin = origin_for(view);
    image_viewing = false;
    viewer_original.reset();
    image_contrast_level = 0;
    const std::string detail = text_in;
#ifdef ESP_PLATFORM
    ESP_LOGW("reader_app", "Error shown: %s", detail.c_str());
#endif
    abandon_content();
    if (drawing_error) return;
    drawing_error = true;
    if (card_available && session.needs_save() && !save_failed)
        persist();
    if (clock_running()) {
        clock_from_sync = false;
        network::release(wifi_hold);
    }
    cancel_sync();
    return_points = confirmed_return_points;
    message = detail;
    retry_path = repeatable ? retry : "";
    std::size_t split = std::string::npos, mark = 0;
    for (const char *separator : {"。", "，", "："}) {
        const auto found = detail.find(separator);
        if (found < split) { split = found; mark = std::strlen(separator); }
    }
    if (settings.language == i18n::Language::English || settings.language == i18n::Language::Vietnamese) {
        for (const char *separator : {". ", ", ", ": "}) {
            const auto found = detail.find(separator);
            if (found < split) { split = found; mark = std::strlen(separator); }
        }
    }
    const auto title = detail.substr(0, split);
    auto explanation = split == std::string::npos ? std::string() : detail.substr(split + mark);
    const auto ends_with = [&](std::string_view mark) {
        return explanation.size() >= mark.size() && explanation.compare(explanation.size() - mark.size(), mark.size(), mark) == 0;
    };
    if (!explanation.empty() && !ends_with("。") && !ends_with("？") && !ends_with(".") && !ends_with("?"))
        explanation += settings.language == i18n::Language::English || settings.language == i18n::Language::Vietnamese ? "." : "。";
    std::uint32_t visible_offset;
    const bool available = session.visible_record() && chapter.offset_for(session.visible_record()->anchor, visible_offset);
    const bool retained = !locked && error_origin == Origin::Reading && (!async_content || available) && !foreground_job && card_available && has_book() && session.visible_record() &&
                          body.valid() && restore_confirmed_position() && panel_background(752, false);
    view = View::Error;
    hits.clear();
    const bool unsaved = card_available && session.needs_save();
    const bool resumes = error_origin == Origin::Reading && has_book() && (session.visible_record() || session.saved_record());
    const auto leave = return_label(error_origin);
    const ActionButton leave_action{Back, leave};
    const ActionButton recovery = unsaved ? ActionButton{SaveRetry, tr("重试保存")} : ActionButton{Retry, tr("重试")};
    std::vector<std::string> body_text;
    if (!explanation.empty()) body_text.push_back(explanation);
    if (retained) {
        sheet(title, body_text, unsaved || body_text.empty() ? tr("保留最后确认的位置。") : "");
    } else {
        canvas.clear();
        header(retry.empty() ? tr("暂时无法继续") : tr("无法打开"), unsaved || resumes ? 0 : Back,
               error_onboarding_help ? tr("使用说明") : error_origin == Origin::Settings ? tr("设置") : tr("书库"));
        int y = headline(title, 140) + 24;
        for (const auto& value : body_text) y += paragraph(value, y) + 16;
        if (!retry.empty()) note(retry, y);
    }
    if (unsaved || !retry_path.empty()) actions(leave_action, recovery);
    else action(leave_action);
    drawing_error = false;
    if (!display.busy()) overlay();
}

void ReaderApp::Impl::back() {
    if (view == View::KeyChoice) { message.clear(); draw_key_settings(); overlay(); return; }
    if (view == View::KeySettings) { message.clear(); draw_reading_settings(); overlay(); return; }
    if (view == View::Passcode) { if (!locked) { message.clear(); return_to_shelf_origin(); } return; }
    if (view == View::PrivacySettings) { message.clear(); draw_settings(); overlay(); return; }
    if (view == View::Statistics) { statistics_back(); return; }
    if (view == View::Dictionary) {
        if (dictionary_choosing) cancel_dictionary_sources(); else close_dictionary();
        return;
    }
    if (view == View::DictionarySettings) { leave_dictionary_settings(); return; }
    if (view == View::NetworkClosing) return;
    if (network_worker_id && active_network) { wait_network(Back); return; }
    if (view == View::Typography && font_picker_open) { cancel_font_picker(); overlay(); return; }
    if (organizer_back()) return;
    if (view == View::TextEntry) {
        const auto field = entry.field;
        entry = {};
        if (field == TextEntry::Field::WifiPassword && join_manual) {
            join_draft.password.clear();
            open_entry(TextEntry::Field::WifiName, join_draft.ssid);
            return;
        }
        if (field == TextEntry::Field::WifiPassword || field == TextEntry::Field::WifiName) {
            leave_join(join_origin);
            draw_wifi();
        } else draw_sync_settings();
        overlay();
        return;
    }
    if (view == View::Update) {
        if (update_page == UpdatePage::Notes) { update_page = notes_return; draw_update(); overlay(); return; }
        if (update_page != UpdatePage::Home && update_page != UpdatePage::Failed) return;
        update_page = UpdatePage::Home; update_notice.clear();
        draw_settings(); overlay(); return;
    }
    if (view == View::WifiSettings) {
        if (portal_live) { draw_portal(); overlay(); return; }
        if (clock_running()) network::release(wifi_hold);
        if (wifi_page == WifiPage::Joining || wifi_page == WifiPage::JoinFailed || wifi_page == WifiPage::Joined)
            return;
        if (wifi_page != wifi_entry_page) {
            if (wifi_page == WifiPage::Add) {
                network::release(wifi_hold);
                if (wifi_worker && wifi_kind == WifiOperation::Kind::Scan) { wifi_worker = 0; wifi_request.reset(); }
            }
            wifi_page = wifi_page == WifiPage::Detail ? WifiPage::Saved
                      : wifi_page == WifiPage::Forget ? WifiPage::Detail : WifiPage::Home;
            draw_wifi(); overlay(); return;
        }
        wifi_page = wifi_entry_page = WifiPage::Home;
        if (std::exchange(wifi_from_sync, false)) { draw_sync(); overlay(); return; }
        if (std::exchange(wifi_from_transfer, false)) { draw_import(); overlay(); return; }
    }
    if (view == View::SyncSettings) {
        if (account_page == AccountPage::Remove) { account_page = AccountPage::Form; draw_sync_settings(); overlay(); return; }
        if (account_page == AccountPage::Verifying) { cancel_account(); draw_sync_settings(); overlay(); return; }
        std::fill(account.password.begin(), account.password.end(), '\0');
        account.password.clear();
        if (std::exchange(account_from_sync, false) && has_book()) {
            refresh_badge_config(); cancel_sync(); sync_status.clear(); draw_sync(); overlay(); return;
        }
    }
    if (view == View::LockScreens || view == View::LockScreenPreview) { draw_power(); overlay(); return; }
    if (view == View::Help && help_page != help_contents) {
        help_page = help_contents; draw_help(); overlay(); return;
    }
    if (view == View::PowerMenu) { close_power_menu(); return; }
    if (view == View::Portal) return;
    if (view == View::BookManagement) { management.reset(); draw_details(); overlay(); return; }
    if (usb_prepared) {
        if (usb_confirm) { usb_confirm = false; draw_usb(); overlay(); }
        return;
    }
    if (view == View::RefreshConfirm || view == View::RefreshInterval || view == View::PageEffects) {
        draw_refresh(); overlay(); return;
    }
    if (view == View::LanguageSettings || view == View::TimezoneSettings) {
        draw_language_timezone_settings(); overlay(); return;
    }
    if (view == View::Help && !help_from_settings) { draw_library(); overlay(); return; }
    if (view == View::Help || view == View::About || view == View::WifiSettings || view == View::PowerSettings || view == View::StorageSettings || view == View::InputSettings || view == View::LanguageTimezoneSettings ||
        view == View::SyncSettings ||
        (view == View::Refresh && refresh_from_settings)) {
        draw_settings(); overlay(); return;
    }
    if (view == View::Sync || view == View::Confirmation) {
        if (clock_running()) {
            clock_from_sync = false;
            network::release(wifi_hold);
        }
        cancel_sync();
        if (has_book())
            recover_body();
        else {
            draw_library();
            overlay();
        }
        return;
    }
    if (view == View::Library && folder == kPrivateLibraryRoot) { leave_private_shelf(); return_to_shelf_origin(); return; }
    if (view == View::Library) {
        if (!folder.empty()) {
            auto p = folder.find_last_of('/');
            const auto parent = p == std::string::npos ? "" : folder.substr(0, p);
            folder = folder_root || parent == library_home_root ? "" : parent;
            library_page = 0;
            scan_library(LibraryScanMode::Navigate);
            draw_library();
            overlay();
        }
        return;
    }
    if (view == View::Tools || view == View::Contents || view == View::Typography ||
        view == View::Refresh) {
        reset_contents_jump();
        show_current_page();
        return;
    }
    if (view == View::Error) {
        return_to_origin(error_origin);
        return;
    }
    draw_library();
    overlay();
}

void ReaderApp::Impl::wifi_control(int id) {
    const auto index = [&](int base) { return static_cast<std::size_t>(id - base); };
    std::string detail;
    if (id >= WifiNearbyBase) {
        if (view != View::WifiSettings || wifi_page != WifiPage::Add || index(WifiNearbyBase) >= wifi_nearby.size()) return;
        const auto& found = wifi_nearby[index(WifiNearbyBase)];
        join_draft = {found.ssid, ""};
        join_manual = false; join_open = found.open; join_secured = !found.open; join_origin = WifiPage::Add;
        if (join_open) join_wifi();
        else open_entry(TextEntry::Field::WifiPassword, "");
        return;
    }
    if (id >= WifiModeBase) {
        if (view != View::WifiSettings || wifi_page != WifiPage::Mode || index(WifiModeBase) >= wifi_saved.size()) return;
        wifi_notice = provision::save_selected_network(root, wifi_saved[index(WifiModeBase)].ssid, detail)
            ? "" : tr("连接方式未保存，请检查 TF 卡。");
        draw_wifi(); overlay(); return;
    }
    if (id >= WifiSavedBase) {
        if (view != View::WifiSettings || wifi_page != WifiPage::Saved || index(WifiSavedBase) >= wifi_saved.size()) return;
        wifi_choice = wifi_saved[index(WifiSavedBase)].ssid;
        wifi_page = WifiPage::Detail;
        draw_wifi(); overlay(); return;
    }
    switch (id) {
    case WifiConnect: connect_wifi(); return;
    case WifiClock:
        if (view == View::Sync) { start_clock_sync(); return; }
        if (wifi_free(true)) {
            auto targets = wifi_targets(detail);
            if (targets.networks.empty()) wifi_notice = detail;
            else start_wifi(WifiOperation::Kind::Clock, std::move(targets), wifi_hold);
        }
        break;
    case WifiClockCancel:
        if (!clock_running() || !network::live(wifi_hold)) return;
        network::release(wifi_hold);
        if (view == View::Sync) { draw_sync(); overlay(); return; }
        wifi_notice = tr("正在结束校准…");
        break;
    case WifiDisconnect:
        if (clock_running()) network::release(wifi_hold);
        network::release(manual_hold); cancel_sync();
        if (wifi_status.phase != WifiPhase::Offline) { wifi_status.phase = WifiPhase::Closing; wifi_notice = tr("正在结束…"); }
        else wifi_notice.clear();
        break;
    case WifiManage: wifi_page = WifiPage::Saved; wifi_notice.clear(); break;
    case WifiModeOpen: wifi_page = WifiPage::Mode; wifi_notice.clear(); break;
    case WifiModeAuto:
        wifi_notice = pinned_wifi_ssid.empty() || provision::save_selected_network(root, "", detail)
            ? "" : tr("连接方式未保存，请检查 TF 卡。");
        break;
    case WifiAdd:
    case WifiRescan: scan_wifi(); return;
    case WifiManualName:
        network::release(wifi_hold);
        if (wifi_worker && wifi_kind == WifiOperation::Kind::Scan) { wifi_worker = 0; wifi_request.reset(); }
        join_draft = {};
        join_manual = true; join_open = join_secured = false; join_origin = WifiPage::Add;
        open_entry(TextEntry::Field::WifiName, "");
        return;
    case WifiUpdatePassword:
        if (!wifi_free()) break;
        join_draft = {wifi_choice, ""};
        join_manual = false; join_open = join_secured = false; join_origin = WifiPage::Detail;
        open_entry(TextEntry::Field::WifiPassword, "");
        return;
    case WifiForget: wifi_page = WifiPage::Forget; break;
    case WifiForgetConfirm:
        wifi_page = WifiPage::Detail;
        if (wifi_worker || network::live(manual_hold) || wifi_online()) wifi_notice = tr("请先断开 Wi-Fi，再忘记网络。");
        else if (!provision::save_network_edit(root, {wifi_choice, ""}, true, 0, detail)) wifi_notice = tr("忘记网络失败，请检查 TF 卡。");
        else {
            wifi_notice = wifi_choice == pinned_wifi_ssid ? tr("网络已忘记，连接方式已改回自动。") : tr("网络已忘记。");
            wifi_choice.clear();
            wifi_page = WifiPage::Saved;
        }
        break;
    case WifiJoinCancel:
        network::release(wifi_hold);
        wifi_worker = 0; wifi_request.reset();
        if (!join_open) { open_entry(TextEntry::Field::WifiPassword, join_draft.password); return; }
        leave_join(join_origin);
        break;
    case WifiJoinRetry: join_wifi(); return;
    case WifiJoinEdit: open_entry(TextEntry::Field::WifiPassword, join_draft.password); return;
    case WifiJoinList: leave_join(join_origin == WifiPage::Detail ? WifiPage::Saved : WifiPage::Add); break;
    case WifiJoinDone: leave_join(WifiPage::Home); wifi_notice.clear(); break;
    case SyncEnable:
    case SyncClockEnable: {
        if (view != View::Sync || active_network || wifi_worker || network_worker_id || content_loading ||
            !bookmark_io_ready()) return;
        const auto snapshot = store.settings_snapshot();
        auto values = snapshot.global_settings;
        values.wifi_enabled = true;
        if (store.apply_settings(snapshot, values, false, detail) != StoreStatus::Ok) {
            auto& notice = id == SyncClockEnable ? clock_notice : sync_status;
            notice = tr("Wi-Fi 开关未保存，请检查 TF 卡。");
            draw_sync(); overlay(); return;
        }
        settings.wifi_enabled = true;
        if (id == SyncClockEnable) start_clock_sync();
        else check_sync();
        return;
    }
    case SyncSubProgress:
    case SyncSubClock: {
        if (view != View::Sync || active_network || wifi_worker || network_worker_id || content_loading) return;
        const auto next = id == SyncSubProgress ? SyncSubtab::Progress : SyncSubtab::Clock;
        if (next == sync_subtab) return;
        sync_subtab = next;
        draw_sync(); overlay(); return;
    }
    case SyncOnceAuto: check_sync(true); return;
    case SyncStay:
        cancel_sync();
        if (has_book()) recover_body();
        return;
    case SyncAccount:
        cancel_sync();
        account_from_sync = true;
        open_account();
        draw_sync_settings(); overlay(); return;
    case AccountEndpoint: open_entry(TextEntry::Field::Endpoint, account.endpoint); return;
    case AccountUser: open_entry(TextEntry::Field::Username, account.username); return;
    case AccountPassword: open_entry(TextEntry::Field::Password, account.password); return;
    case AccountVerify: verify_account(); return;
    case AccountCancel: cancel_account(); draw_sync_settings(); overlay(); return;
    case AccountRemove: account_page = AccountPage::Remove; draw_sync_settings(); overlay(); return;
    case AccountRemoveConfirm: {
        if (!bookmark_io_ready()) return;
        const auto removed = store.remove_private("sync.toml");
        cancel_sync();
        open_account();
        refresh_badge_config();
        account_notice = removed == StoreStatus::Ok || removed == StoreStatus::Missing ? tr("同步账户已移除。") : tr("同步账户未移除，请检查 TF 卡。");
        draw_sync_settings(); overlay(); return;
    }
    case EntryClear:
        entry.name_issue = TextEntry::NameIssue::None;
        entry.value.clear(); entry.field_dirty = true; flush_entry(); return;
    case EntryMask: entry.masked = !entry.masked; entry.field_dirty = true; flush_entry(); return;
    case EntryDefault: entry.value = provision::default_endpoint; entry.field_dirty = true; flush_entry(); return;
    default: return;
    }
    draw_wifi(); overlay();
}

void ReaderApp::Impl::reset_contents_jump() {
    contents_jump_open = contents_jump_percent = false;
    contents_jump_accepts_queued_keys = false;
    contents_jump_input.clear();
    contents_jump_current.reset();
    contents_jump_located.reset();
    contents_jump_epub_index.reset();
    contents_jump_current_percent = 0;
    contents_jump_located_percent = -1;
}

int ReaderApp::Impl::contents_jump_entry_percent(std::size_t index) const {
    if (const auto percent = toc_percent(index); percent >= 0) return percent;
    const auto& toc = document.toc();
    std::size_t first = 0;
    while (toc[first].resource != toc[index].resource) ++first;
    return toc_percent(first);
}

bool ReaderApp::Impl::at_toc_target(std::size_t index) const {
    const auto& entry = document.toc()[index];
    if (entry.resource != chapter.resource) return false;
    const auto& headings = document.metadata().txt_headings;
    if (index < headings.size()) {
        const auto& heading = headings[index];
        return heading.part == chapter.part && readable_offset(heading.offset) == offset;
    }
    std::uint32_t start = 0;
    const bool in_part = entry.fragment.empty() ? chapter.part == 0 : chapter.fragment_offset(entry.fragment, start);
    return in_part && readable_offset(start) == offset;
}

ReaderApp::Impl::ContentsJumpPreview ReaderApp::Impl::contents_jump_preview() const {
    ContentsJumpPreview preview;
    preview.current_toc = contents_jump_current;
    preview.current_percent = contents_jump_current_percent;
    const auto count = contents_jump_toc_count();
    preview.minimum = contents_jump_percent ? 0 : 1;
    preview.maximum = contents_jump_percent ? 100 : count;
    auto& value = preview.value;
    if (contents_jump_input.empty()) {
        if (contents_jump_percent) value = preview.current_percent;
        else if (preview.current_toc) value = *preview.current_toc + 1;
    } else
        for (const char digit : contents_jump_input) value = value * 10 + (digit - '0');
    preview.out_of_range = !contents_jump_input.empty() && (value < preview.minimum || value > preview.maximum);
    if (preview.out_of_range) {
        preview.can_step_up = value < preview.minimum;
        preview.can_step_down = value > preview.maximum;
        return preview;
    }
    preview.can_step_down = value > preview.minimum;
    preview.can_step_up = value < preview.maximum;
    if (contents_jump_input.empty()) return preview;

    if (!contents_jump_percent) {
        preview.target_toc = chapter_jump::toc_index(count, value);
        if (!preview.target_toc) return preview;
        const auto index = *preview.target_toc;
        preview.target_percent = contents_jump_entry_percent(index);
        preview.same_position = at_toc_target(index);
        preview.can_jump = !preview.same_position;
        return preview;
    }

    const auto& spine = document.spine();
    if (spine.empty()) return preview;
    preview.target_percent = static_cast<int>(value);
    preview.target_position = txt_name(book_path)
        ? chapter_jump::txt_position(spine.front().bytes, document.metadata().txt_offsets, value)
        : chapter_jump::epub_position(spine, pages_complete ? &chapter_pages : nullptr, value);
    if (!preview.target_position) return preview;
    const auto& target = *preview.target_position;
    const auto& headings = document.metadata().txt_headings;
    if (contents_jump_epub_index)
        preview.target_toc = contents_jump_epub_index->containing_entry(target.index);
    else if (!headings.empty())
        preview.target_toc = chapter_jump::containing_txt_heading(headings, spine.front().bytes, target);
    if (target.index == chapter_index) {
        switch (target.kind) {
        case chapter_jump::PositionKind::Start:
            preview.same_position = target.part == chapter.part && readable_offset(target.offset) == offset;
            break;
        case chapter_jump::PositionKind::End:
            preview.same_position = chapter.last_part && readable_offset(page.end) == chapter.text.size();
            break;
        case chapter_jump::PositionKind::SourceByte:
            break;
        }
    }
    preview.can_jump = !preview.same_position;
    return preview;
}

void ReaderApp::Impl::contents_jump_control(int id) {
    if (view != View::Contents || contents_bookmarks) return;
    const auto count = contents_jump_toc_count();
    if (id == ContentsJumpOpen) {
        if (contents_jump_open) return;
        reset_contents_jump();
        contents_jump_open = true;
        contents_jump_percent = count == 0;
        const auto current = count ? current_toc() : 0;
        if (current < count) contents_jump_current = current;
        contents_jump_current_percent = book_percent_value(page.start, page.end);
    } else if (!contents_jump_open) return;
    else if (id == ContentsJumpBack) reset_contents_jump();
    else if (id == ContentsJumpChapter || id == ContentsJumpPercent) {
        const bool percent = id == ContentsJumpPercent;
        if (percent == contents_jump_percent || (!percent && !count)) return;
        contents_jump_percent = percent;
        if (percent && count && document.metadata().txt_headings.empty() && !contents_jump_epub_index)
            contents_jump_epub_index.emplace(document.toc(), document.spine());
        contents_jump_input.clear();
        contents_jump_accepts_queued_keys = false;
    } else if (id >= ContentsJumpDigit0 && id <= ContentsJumpDigit9) {
        const auto limit = contents_jump_percent ? 3U : std::max<std::size_t>(4, std::to_string(count).size());
        if (contents_jump_input.size() >= limit) return;
        const auto digit = static_cast<char>('0' + id - ContentsJumpDigit0);
        if (contents_jump_percent && contents_jump_input == "0") contents_jump_input.front() = digit;
        else contents_jump_input.push_back(digit);
        contents_jump_accepts_queued_keys = true;
    } else if (id == ContentsJumpClear || id == ContentsJumpBackspace) {
        if (contents_jump_input.empty()) return;
        if (id == ContentsJumpClear) contents_jump_input.clear();
        else contents_jump_input.pop_back();
    } else {
        const auto preview = contents_jump_preview();
        if (id == ContentsJumpLocate) {
            if (!preview.target_toc) return;
            const auto index = *preview.target_toc;
            const auto& toc = document.toc();
            auto depth = toc[index].depth;
            for (auto cursor = index; cursor && depth;) {
                --cursor;
                if (toc[cursor].depth >= depth) continue;
                toc_collapsed.erase(cursor);
                depth = toc[cursor].depth;
            }
            reset_contents_jump();
            contents_jump_located = index;
            contents_jump_located_percent = contents_jump_entry_percent(index);
        } else if (id == ContentsJumpGo) {
            if (!preview.can_jump || !session.visible_record()) return;
            reset_contents_jump();
            if (preview.target_position) jump_to_position(*preview.target_position);
            else jump_to_toc(*preview.target_toc, true);
            return;
        } else {
            const bool down = id == ContentsJumpMinus;
            if (down ? !preview.can_step_down : !preview.can_step_up) return;
            const auto stepped = down ? preview.value - 1 : preview.value + 1;
            contents_jump_input = std::to_string(std::clamp(stepped, preview.minimum, preview.maximum));
        }
    }
    if (contents_jump_open) draw_contents_jump();
    else draw_contents();
    overlay();
}

void ReaderApp::Impl::jump_to_toc(std::size_t index, bool reversible) {
    const auto& item = document.toc()[index];
    std::size_t target;
    if (!document.chapter_index_for(item.resource, target)) {
        error(tr("目录目标不在正文中"));
        return;
    }
    if (reversible && session.visible_record()) {
        remember_return_point(true);
        clear_page_history();
    } else return_points.clear();
    const auto& txt_headings = document.metadata().txt_headings;
    if (index < txt_headings.size()) {
        const auto& heading = txt_headings[index];
        clear_page_history();
        if (async_content) begin_chapter(target, heading.part, ContentJob::Target::Start, heading.offset);
        else if (load_chapter(target, heading.part)) show_page(heading.offset);
    } else if (async_content) {
        clear_page_history();
        begin_chapter(target, 0, ContentJob::Target::Fragment, 0, PageTurnOrigin::Middle, {}, item.fragment);
    } else {
        std::uint32_t position = 0;
        if (seek_fragment(target, item.fragment, position, tr("目录项指向的位置不存在"))) show_fragment_jump(position);
    }
}

void ReaderApp::Impl::jump_to_position(const chapter_jump::Position& position) {
    remember_return_point(true);
    clear_page_history();
    using Kind = chapter_jump::PositionKind;
    if (async_content) {
        const auto target = position.kind == Kind::End ? ContentJob::Target::End :
            position.kind == Kind::SourceByte ? ContentJob::Target::SourceByte : ContentJob::Target::Start;
        begin_chapter(position.index, position.part, target, position.offset);
        return;
    }
    if (position.kind == Kind::SourceByte) {
        std::uint32_t offset = 0;
        if (load_with(position.index, [&](Chapter& loaded, std::string& detail) {
                return document.load_chapter_at_byte(position.index, position.part, position.offset,
                    loaded, offset, detail, reading_detail());
            })) show_source_byte_jump(offset);
    } else if (load_chapter(position.index, position.part)) {
        if (position.kind == Kind::End) show_page_before(chapter.text.size(), PageTurnOrigin::Middle);
        else show_page(position.offset);
    }
}

void ReaderApp::Impl::show_source_byte_jump(std::size_t start) {
    const auto target_offset = settings.original_epub ? restore_readable_offset(chapter, start) : readable_offset(start);
    Anchor target;
    if (has_return_bar() && chapter.anchor_at(static_cast<std::uint32_t>(target_offset), target) &&
        target == return_points.back().anchor)
        return_points = confirmed_return_points;
    show_page(start);
}

void ReaderApp::Impl::show_fragment_jump(std::size_t start) {
    if (return_points.size() > 1) {
        const auto previous = return_points.end() - 2;
        const auto target = readable_offset(start);
        std::uint32_t previous_start = 0;
        if (chapter.offset_for(previous->anchor, previous_start) && target >= previous_start && target < previous->page_end) {
            return_points.erase(previous, return_points.end());
            show_page(previous_start);
            return;
        }
    }
    if (has_return_bar() && (return_points.back().expires_on_page_turn ||
                             starts_section(chapter, start, settings.original_epub))) {
        return_points.erase(return_points.begin(), return_points.end() - 1);
        return_points.back().expires_on_page_turn = true;
    }
    show_page(start);
}

void ReaderApp::Impl::remember_return_point(bool expires_on_page_turn) {
    if (expires_on_page_turn) return_points.clear();
    if (!session.visible_record()) return;
    if (return_points.size() == max_return_points) return_points.erase(return_points.begin());
    return_points.push_back({session.visible_record()->anchor, page.end, expires_on_page_turn});
}

void ReaderApp::Impl::control(int id, PageTurnOrigin turn_origin) {
    if (counting_job && counting_job->request.statistics &&
        (id == ManageConfirm || id == DetailDelete || id == DetailReset || id == OrganizeConfirm || view == View::OrganizeMove || id == Library || id == LibraryHome || id == SaveRetry ||
         (view != View::Reading && (save_job || bookmark_job)))) {
        statistics_waiting_control = std::make_pair(view, id);
        return;
    }
    if (id == StatisticsOpen || id == StatisticsOpenBook) { open_statistics(id == StatisticsOpenBook); return; }
    if (organizer_control(id)) return;
    if (id >= KeysOpen && id <= KeysReset) { key_settings_control(id); return; }
    if (id == DictionaryOpen) { open_dictionary_settings(); return; }
    if (view == View::Typography && font_picker_open && id != FullRefresh && id != LibraryHome) {
        font_picker_control(id); return;
    }
    if (view == View::Update && update_control(id)) return;
    if (id == UpdateOpen) { update_open(); return; }
    if (id == SleepPreview) { preview_lock_screen(); return; }
    if (id == SleepChoose || id == SleepRefresh) { list_lock_screens(); return; }
    if (id == SleepRotation) {
        draft.sleep_image.clear();
        if (save_power_settings()) { draw_lock_screens(); overlay(); }
        return;
    }
    if (view == View::LockScreens && id >= LockScreenBase && id < LockScreenBase + 256) {
        const auto index = static_cast<std::size_t>(id - LockScreenBase);
        if (index < lock_screens.size()) {
            draft.sleep_image = lock_screens[index];
            if (save_power_settings()) { draw_lock_screens(); overlay(); }
        }
        return;
    }
    if (view == View::NetworkClosing) {
        if (id == ContinueOffline) {
            network_after_cancel = 0;
            return_to_origin(origin_for(view));
        }
        return;
    }
    if (id == Sync && view == View::Sync) return;
    if (network_worker_id && active_network && id != FullRefresh) { wait_network(id); return; }
    if (view == View::Sync && (id == Contents || id == Typography || id == Refresh)) {
        if (clock_running()) {
            clock_from_sync = false;
            network::release(wifi_hold);
        }
        cancel_sync();
    }
    if (usb_prepared && id != UsbExit && id != UsbExitConfirm && id != UsbCancel)
        return;
    if (id >= ContentsJumpOpen && id <= ContentsJumpDigit9) { contents_jump_control(id); return; }
    if (view == View::Contents && contents_jump_open && (id == Prev || id == Next)) return;
    if (id == WifiSettings || (id == WifiModeOpen && view == View::Sync)) {
        wifi_from_sync = view == View::Sync;
        wifi_from_transfer = view == View::Import || view == View::Portal;
        if (!portal_live) cancel_sync();
        wifi_page = wifi_entry_page = id == WifiModeOpen ? WifiPage::Mode : WifiPage::Home;
        wifi_choice.clear();
        draw_wifi(); overlay(); return;
    }
    if (portal_live && (view == View::Portal || view == View::WifiSettings) && id != Back && id != FullRefresh) {
        if (id == PortalStop && !portal_closing) {
            portal_open_wifi = view == View::WifiSettings;
            portal_action = PortalAction::Stop;
            portal_closing = true;
            draw_portal(); overlay();
        }
        return;
    }
    if (id == WifiUpload || id == WifiUploadStation) {
        if (!wifi_enabled()) {
            if (view == View::Library) { draw_import(); overlay(); return; }
            wifi_page = wifi_entry_page = WifiPage::Home; draw_wifi(); overlay(); return;
        }
        ++portal_generation;
        portal_requested = true;
        portal_request_view = view;
        portal_action = id == WifiUpload ? PortalAction::Upload : PortalAction::UploadStation;
        return;
    }
    if (id == UsbStart) {
        usb_request_view = view;
        usb_action = UsbTransferAction::Start;
        return;
    }
    if (id == UsbExit || id == UsbCancel) {
        usb_confirm = id == UsbExit;
        draw_usb(); overlay(); return;
    }
    if (id == UsbExitConfirm) {
        usb_action = UsbTransferAction::Exit;
        draw_restarting({}); overlay(); return;
    }
    if (id >= HelpPageBase && id < HelpPageBase + static_cast<int>(kHelpPages.size())) {
        help_page = static_cast<std::size_t>(id - HelpPageBase);
        draw_help(); overlay(); return;
    }
    if (id >= TimezoneChoiceBase &&
        id < TimezoneChoiceBase + static_cast<int>(clock_time::timezones.size())) {
        if (view == View::TimezoneSettings)
            save_timezone(clock_time::timezones[static_cast<std::size_t>(id - TimezoneChoiceBase)].offset_minutes);
        return;
    }
    if (id >= WifiConnect && id < SleepCustom) { wifi_control(id); return; }
    if (id >= BookmarkBase && id < WifiConnect) {
        const auto index = static_cast<std::size_t>(id - BookmarkBase);
        if (view != View::Contents || !bookmarks_usable() || index >= bookmarks.bookmarks.size()) return;
        reset_contents_jump();
        const auto target = bookmarks.bookmarks[index].anchor;
        return_points.clear();
        if (async_content) { clear_page_history(); begin_seek(target); return; }
        std::uint32_t position;
        if (!seek(target, position, tr("书签位置无法恢复，原书内容可能已更改"))) return;
        clear_page_history();
        show_page(position);
        return;
    }
    if (id >= DetailBase && id < BookmarkBase) {
        const auto index = static_cast<std::size_t>(id - DetailBase);
        if (index < library_listing.entries.size() && !library_listing.entries[index].directory) {
            inspect_book(library_listing.entries[index].path); if (!display.busy()) overlay();
        }
        return;
    }
    if (id >= TocToggleBase && id < LinkBase) {
        const auto index = static_cast<std::size_t>(id - TocToggleBase);
        if (index < document.toc().size() && toc_parent(index)) {
            if (!toc_collapsed.erase(index)) toc_collapsed.insert(index);
            draw_contents(); overlay();
        }
        return;
    }
    if (id >= LinkBase && id < DetailBase) {
        const auto i = static_cast<std::size_t>(id - LinkBase);
        if (i >= chapter.links.size())
            return;
        const auto link = chapter.links[i];
        if (link.external) {
            message = tr("外部链接无法在阅读器中打开");
            draw_tools();
            overlay();
            return;
        }
        std::size_t index;
        if (!document.chapter_index_for(link.resource, index)) {
            error(tr("链接目标不在正文中"));
            return;
        }
        if (!session.visible_record())
            return;
        const auto& toc = document.toc();
        remember_return_point(false);
        return_points.back().expires_on_page_turn = std::any_of(toc.begin(), toc.end(), [&](const auto& entry) {
            return entry.resource == link.resource && entry.fragment == link.fragment;
        });
        clear_page_history();
        if (async_content) {
            begin_chapter(index, 0, ContentJob::Target::Fragment, 0, PageTurnOrigin::Middle, {}, link.fragment);
            return;
        }
        std::uint32_t target = 0;
        if (seek_fragment(index, link.fragment, target, tr("链接指向的位置不存在")))
            show_fragment_jump(target);
        return;
    }
    if (id >= TocBase && id < TocToggleBase) {
        const auto index = static_cast<std::size_t>(id - TocBase);
        if (view != View::Contents || contents_jump_open || index >= contents_jump_toc_count()) return;
        const bool reversible = contents_jump_located == index && !at_toc_target(index);
        reset_contents_jump();
        jump_to_toc(index, reversible);
        return;
    }
    if (id >= EntryBase && id < TocBase) {
        const auto i = static_cast<std::size_t>(id - EntryBase);
        if (i >= library_listing.entries.size())
            return;
        const auto entry = library_listing.entries[i];
        if (entry.directory) {
            folder = entry.path;
            library_page = 0;
            scan_library(LibraryScanMode::Navigate);
            draw_library();
            overlay();
        } else if (async_content) open(entry.path);
        else
            defer(tr("正在打开书籍…"), [this, path = entry.path] { open(path); });
        return;
    }
    if (id >= PrivacySettings && id <= PrivacyChange) { privacy_control(id); return; }
    if (const auto language = language_for_action(id); view == View::LanguageSettings && language) {
        if (!bookmark_io_ready()) return;
        if (*language == settings.language && *language == edit_snapshot.config.settings.language) return;
        const bool saved = save_language(edit_snapshot, *language);
        if (saved && !begin_settings_edit(true)) return;
        draw_language_settings();
        overlay();
        return;
    }
    switch (id) {
    case OnboardingReplay:
        start_onboarding(true); break;
    case Help:
        help_from_settings = view == View::Settings;
        message.clear(); help_page = help_contents; draw_help();
        break;
    case About:
        message.clear(); draw_about();
        break;
    case LinkReturn: {
        if (!has_return_bar())
            return;
        const auto target = return_points.back().anchor;
        return_points.pop_back();
        if (async_content) { clear_page_history(); begin_seek(target); return; }
        std::uint32_t target_offset;
        if (!seek(target, target_offset, tr("原位置无法恢复")))
            return;
        clear_page_history();
        show_page(target_offset);
        return;
    }
    case PowerMenu:
        request_power_menu(); return;
    case PowerShutdown:
    case PowerRestart:
        if (view == View::PowerMenu && !power_save_failed) {
            power_selected = id == PowerRestart ? PowerAction::Restart : PowerAction::Shutdown;
            power_request = {power_selected, false};
        }
        return;
    case PowerForce:
        if (view == View::PowerMenu && power_save_failed)
            power_request = {power_selected, true};
        return;
    case PowerCancel:
        close_power_menu(); return;
    case BookmarkToggle:
        toggle_bookmark(); return;
    case ContentsToc:
    case ContentsBookmarks:
        if (view != View::Contents && (view != View::Tools || id != ContentsBookmarks)) return;
        reset_contents_jump();
        contents_bookmarks = id == ContentsBookmarks;
        if (contents_bookmarks) {
            const auto present = page_bookmarks();
            bookmark_page = present.empty() ? 0 : present.front() / bookmarks_per_screen;
        } else toc_locate_current = true;
        draw_contents(); overlay(); return;
    case Back:
        back();
        return;
    case Dismiss:
        if (view == View::Tools)
            show_page(offset);
        else {
            draw_library();
            overlay();
        }
        return;
    case LibraryRetry:
        scan_library();
        draw_library();
        break;
    case Retry:
        if (!retry_path.empty()) open(retry_path);
        return;
    case SyncCancel:
        sync_cancelled();
        draw_sync();
        break;
    case LibraryHome:
    case Library: {
        if (!persist()) {
            error(message);
            return;
        }
        remember_position();
        save_pages();
        cancel_chapter_prefetch();
        chapter_session_in_library = controlled_storage && has_original_next_part() &&
            chapter_stream_bytes <= maximum_library_chapter_stream_bytes;
        if (id == LibraryHome) close_private_book();
        const bool change_folder = id == LibraryHome && !folder.empty();
        if (change_folder) folder.clear();
        if (id == LibraryHome || library_resume() || library_listing.recent) library_page = 0;
        scan_library(change_folder ? LibraryScanMode::Navigate : LibraryScanMode::ReturnFromReading);
        draw_library();
        overlay(true);
        return;
    }
    case Tools:
        chapter_session_in_library = false;
        if (has_book()) {
            if (session.visible_record() || session.saved_record())
                recover_body();
            else
                open(book_path);
        } else if (!last_book.empty()) {
            if (async_content) open(last_book);
            else defer(tr("正在打开书籍…"), [this] { open(last_book); });
        }
        return;
    case Contents: {
        reset_contents_jump();
        load_fonts();
        toc_page = 0;
        toc_collapsed.clear();
        const auto current = current_toc();
        const auto &toc = document.toc();
        for (std::size_t i = 0; i < toc.size(); ++i) {
            if (!toc_parent(i)) continue;
            auto end = i + 1;
            while (end < toc.size() && toc[end].depth > toc[i].depth) ++end;
            if (current <= i || current >= end) toc_collapsed.insert(i);
        }
        toc_locate_current = true;
        draw_contents();
        break;
    }
    case Typography:
        typography_from_settings = origin_for(view) == Origin::Settings;
        if (!begin_settings_edit())
            return;
        reset_contents_jump();
        draft = edit_snapshot.config.settings;
        font_picker_open = false;
        reset_overrides = false;
        book_scope = true;
        prepare_typography_preview();
        if (content_loading) return;
        break;
    case Refresh:
        refresh_from_settings = view == View::Settings;
        if (!begin_settings_edit(refresh_from_settings))
            return;
        reset_contents_jump();
        draw_refresh();
        break;
    case LibraryFoldersFirst:
    case LibraryFoldersRecent: {
        if (!bookmark_io_ready()) return;
        const auto snapshot = store.settings_snapshot();
        auto values = snapshot.config.settings;
        const std::string folders = id == LibraryFoldersFirst ? "first" : "recent";
        if (values.library_folders == folders) return;
        values.library_folders = folders;
        std::string detail;
        if (store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok) {
            library_page = 0;
            message.clear();
            scan_library(LibraryScanMode::ReuseEntries);
        } else message = tr("文件夹排序未保存，请检查 TF 卡或设置文件");
        draw_input_settings(); break;
    }
    case LibrarySort: {
        if (!bookmark_io_ready()) return;
        const auto snapshot = store.settings_snapshot();
        auto values = snapshot.config.settings;
        values.library_sort = library_sort == "recent" ? "name" : library_sort == "name" ? "name_desc" : "recent";
        std::string detail;
        if (store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok) {
            library_sort = values.library_sort; settings.library_sort = library_sort;
            library_page = 0;
            message.clear();
            scan_library(LibraryScanMode::ReuseEntries);
        } else message = tr("排序未保存，请检查 TF 卡或设置文件");
        draw_library(); break;
    }
    case LibraryList:
    case LibraryGrid:
        library_grid = id == LibraryGrid;
        library_page = 0;
        draw_library();
        break;
    case DetailReset:
    case DetailDelete:
        if (!persist()) { error(message); return; }
        management = std::make_shared<BookManagementWork>();
        management->delete_original = id == DetailDelete;
        begin_management(ContentJob::Kind::PrepareManagement);
        return;
    case ManageConfirm:
        if (bookmark_io_ready()) begin_management(ContentJob::Kind::ManageBook);
        return;
    case DetailOpen:
        if (async_content) { open(detail_path); return; }
        defer(tr("正在打开书籍…"), [this] { open(detail_path); });
        return;
    case FineTextEdges: {
        auto values = edit_snapshot.config.settings;
        values.fine_text_edges = !values.fine_text_edges;
        if (!store_refresh(values)) return;
        adopt_settings(store.load_settings(book_path).settings);
        clear_body_cache();
        clear_prefetch();
        draw_reading_settings();
        break;
    }
    case PageEffects:
        draw_page_effects();
        break;
    case EffectOff: case EffectRipple: case EffectDiagonal: case EffectTouchPosition: {
        const auto effect = page_effect_choices[id - EffectOff].effect;
        if (effect == page_effect) return;
        page_effect = effect;
        draw_page_effects();
        break;
    }
    case RefreshAccept:
        apply_refresh(RefreshFast);
        return;
    case RefreshInterval:
        draft = edit_snapshot.config.settings;
        draw_interval();
        break;
    case IntervalLess:
    case IntervalMore:
    case IntervalLessTen:
    case IntervalMoreTen: {
        auto &interval = draft.refresh_preset == "fast" ? draft.fast_full_refresh_pages : draft.balanced_full_refresh_pages;
        const int step = id == IntervalMoreTen ? 10 : id == IntervalLessTen ? -10 : id == IntervalMore ? 1 : -1;
        interval = std::clamp(interval + step, 0, ReaderSettings::max_full_refresh_pages);
        save_interval();
        return;
    }
    case PowerSettings:
        if (!begin_settings_edit(true)) return;
        draft = edit_snapshot.config.settings;
        draw_power();
        break;
    case SleepCover:
    case SleepFramedCover:
    case SleepReading:
    case SleepSimple:
    case SleepCustom: {
        const char* style = id == SleepCover ? "cover" : id == SleepFramedCover ? "framed_cover" : id == SleepReading ? "reading" : id == SleepSimple ? "simple" : "custom";
        if (draft.sleep_screen == style) return;
        draft.sleep_screen = style;
        if (!save_power_settings()) return;
        draw_power();
        break;
    }
    case SleepOverlay:
        draft.sleep_overlay = !draft.sleep_overlay;
        if (!save_power_settings()) return;
        draw_power();
        break;
    case SleepLess:
    case SleepMore:
        draft.auto_sleep_minutes = std::clamp(draft.auto_sleep_minutes + (id == SleepMore ? 5 : -5), 0, 240);
        if (!save_power_settings()) return;
        draw_power();
        break;
    case LanguageTimezoneSettings:
        draw_language_timezone_settings();
        break;
    case LanguageSettings:
        if (!begin_settings_edit(true)) return;
        draw_language_settings();
        break;
    case TimezoneSettings:
        open_timezone_settings();
        return;
    case StorageSettings:
        begin_storage();
        return;
    case ClearCache:
        begin_storage(true);
        return;
    case InputSettings:
        message.clear();
        draw_input_settings();
        break;
    case SyncSettings:
        if (view == View::WifiSettings) leave_join(WifiPage::Home);
        account_from_sync = false;
        open_account();
        draw_sync_settings();
        break;
    case LibraryViewList:
    case LibraryViewGrid: {
        if (!begin_settings_edit(true)) return;
        auto values = edit_snapshot.config.settings;
        const std::string previous = values.library_view == "grid" ? tr("卡片") : tr("列表");
        const std::string chosen = id == LibraryViewGrid ? "grid" : "list";
        if (values.library_view == chosen) return;
        values.library_view = chosen;
        if (!bookmark_io_ready()) return;
        std::string detail;
        if (store.apply_settings(edit_snapshot, values, false, detail) == StoreStatus::Ok) {
            settings.library_view = values.library_view;
            library_grid = values.library_view == "grid";
            library_page = 0;
            message.clear();
        } else
            message = tr("视图未保存，仍用「") + previous + tr("」。请检查 TF 卡。");
        draw_input_settings();
        break;
    }
    case WifiToggle: {
        if (!begin_settings_edit(true)) return;
        auto values = edit_snapshot.global_settings;
        values.wifi_enabled = !values.wifi_enabled;
        std::string detail;
        if (store.apply_settings(edit_snapshot, values, false, detail) != StoreStatus::Ok)
            wifi_notice = tr("Wi-Fi 开关未保存，仍按原设置生效。请检查 TF 卡。");
        else {
            settings.wifi_enabled = values.wifi_enabled;
            if (!values.wifi_enabled) {
                cancel_sync(); network::release(manual_hold); network::release(wifi_hold);
                if (wifi_status.phase != WifiPhase::Offline) wifi_status.phase = WifiPhase::Closing;
            }
            wifi_notice.clear();
        }
        draw_wifi();
        break;
    }
    case Settings:
        if (chapter_session_in_library) release_chapter_session();
        draw_settings();
        break;
    case Import:
        if (chapter_session_in_library) release_chapter_session();
        draw_import();
        break;
    case Sync:
        if (!bookmark_io_ready()) return;
        reset_contents_jump();
        refresh_badge_config();
        cancel_sync();
        sync_status.clear();
        clock_notice.clear();
        clock_feedback = ClockFeedback::Idle;
        sync_subtab = !txt_name(book_path) && badge_configured ? SyncSubtab::Progress : SyncSubtab::Clock;
        draw_sync();
        break;
    case SyncCheck:
        check_sync();
        return;
    case SyncUpload:
        if (!network::live(sync_hold)) { check_sync(); return; }
        confirm_upload();
        overlay();
        return;
    case SyncConfirm:
        if (!network::live(sync_hold)) { check_sync(); return; }
        upload();
        return;
    case SyncJump: {
        if (!remote_anchor)
            return;
        sync::Config current;
        std::string detail;
        if (!sync::load_config(root, current, detail) || !same_account(current, sync_config)) {
            cancel_sync();
            sync_state = SyncState::ConfigChanged;
            draw_sync();
            overlay();
            return;
        }
        const auto target = *remote_anchor;
        if (async_content) {
            cancel_sync();
            remember_return_point(true);
            clear_page_history(); begin_seek(target); return;
        }
        std::uint32_t start;
        if (!seek(target, start, tr("云端位置无法恢复")))
            return;
        cancel_sync();
        remember_return_point(true);
        clear_page_history();
        show_page(start);
        return;
    }
    case ResumeDetails:
        inspect_book(has_book() ? book_path : last_book); if (!display.busy()) overlay(); return;
    case HelpPrevious: case HelpTools: case HelpNext: case HelpPosition: case HelpDevice:
        help_zone = id;
        if (id == HelpPosition) help_position = (help_position + 1) % 5;
        if (id == HelpDevice) help_device = (help_device + 1) % 3;
        draw_help(); break;
    case HelpKey1: case HelpKey2: case HelpKey3:
        help_key = id; draw_help(); break;
    case FullRefresh:
        force_refresh();
        return;
    case Prev:
    case Next:
        if (view == View::LockScreens) {
            if (id == Prev && lock_screen_page) --lock_screen_page;
            else if (id == Next) ++lock_screen_page;
            draw_lock_screens();
        } else if (view == View::TimezoneSettings) {
            if (id == Prev && timezone_screen) --timezone_screen;
            else if (id == Next && timezone_screen + 1 < timezone_screens) ++timezone_screen;
            else return;
            draw_timezone_settings();
        } else if (view == View::Help) {
            if (help_page == help_contents) return;
            if (id == Prev && help_page) --help_page;
            else if (id == Next && help_page + 1 < kHelpPages.size()) ++help_page;
            else return;
            draw_help();
        } else if (view == View::Library) {
            if (id == Prev && library_page)
                --library_page;
            else if (id == Next && library_page + 1 < library_pages())
                ++library_page;
            else return;
            draw_library();
        } else if (view == View::WifiSettings) {
            if (wifi_page != WifiPage::Add ||
                std::none_of(hits.begin(), hits.end(), [id](const Hit& hit) { return hit.id == id; })) return;
            if (id == Prev && wifi_add_page) --wifi_add_page;
            else if (id == Next) ++wifi_add_page;
            draw_wifi();
        } else if (view == View::Contents && contents_bookmarks) {
            if (id == Prev && bookmark_page) --bookmark_page;
            else if (id == Next) ++bookmark_page;
            draw_contents();
        } else if (view == View::Contents) {
            if (id == Prev && toc_page)
                --toc_page;
            else if (id == Next && toc_page + 1 < toc_starts.size())
                ++toc_page;
            else return;
            reset_contents_jump();
            draw_contents();
        } else {
            turn(id == Next, turn_origin);
            return;
        }
        break;
    case FontChoice:
        font_entry = draft.font;
        font_entry_weight = draft.font_weight;
        font_entry_reset = reset_overrides;
        {
            auto at = std::find(fonts.begin(), fonts.end(), draft.font);
            if (at == fonts.end()) {
                if (fonts.size() < kMaxFontChoices) fonts.push_back(draft.font);
                else fonts.back() = draft.font;
                at = fonts.end() - 1;
            }
            font_picker_page = static_cast<std::size_t>(at - fonts.begin()) / fonts_per_screen;
        }
        font_picker_open = true;
        draw_typography();
        break;
    case Scope:
        book_scope = false;
        apply_typography();
        return;
    case FullscreenToggle:
        draft.fullscreen_reading = !draft.fullscreen_reading;
        reset_overrides = false;
        draw_typography();
        break;
    case AlignmentToggle:
        draft.justify = !draft.justify;
        reset_overrides = false;
        draw_typography();
        break;
    case OriginalWeightLess:
    case OriginalWeightMore:
        draft.original_weight_adjustment += id == OriginalWeightMore ? 1 : -1;
        reset_overrides = false;
        draw_typography();
        break;
    case EpubLayoutUnified:
    case EpubLayoutOriginal:
        if (txt_name(book_path) || draft.original_epub == (id == EpubLayoutOriginal)) return;
        draft.original_epub = id == EpubLayoutOriginal;
        reset_overrides = false;
        prepare_typography_preview();
        if (content_loading) return;
        break;
    case TxtKeepLineBreaks:
    case TxtReflowParagraphs:
        if (!txt_name(book_path) || draft.txt_reflow == (id == TxtReflowParagraphs)) return;
        draft.txt_reflow = id == TxtReflowParagraphs;
        reset_overrides = false;
        draw_typography();
        break;
    case Defaults: {
        const bool original = draft.original_epub;
        draft = edit_snapshot.global_settings;
        draft.original_epub = original;
        reset_overrides = original == settings.original_epub && edit_snapshot.has_typography_overrides;
        draw_typography();
        break;
    }
    case FontSizeLess:
    case FontSizeMore:
    case FontWeightLess:
    case FontWeightMore:
    case LineHeightLess:
    case LineHeightMore:
    case MarginLess:
    case MarginMore:
    case GapLess:
    case GapMore:
    case IndentLess:
    case IndentMore: {
        reset_overrides = false;
        const bool more = id == FontSizeMore || id == FontWeightMore || id == LineHeightMore ||
                          id == MarginMore || id == GapMore || id == IndentMore;
        const int direction = more ? 1 : -1;
        const int parameter = id == FontSizeLess || id == FontSizeMore ? FontSize
            : id == FontWeightLess || id == FontWeightMore ? FontWeight
            : id == LineHeightLess || id == LineHeightMore ? LineHeight
            : id == MarginLess || id == MarginMore ? Margin
            : id == GapLess || id == GapMore ? Gap : Indent;
        if (parameter == FontWeight) {
            const std::array<std::string, 4> weights{{"light", "regular", "medium", "bold"}};
            const auto at = std::find(weights.begin(), weights.end(), draft.font_weight);
            const int first = light_available(draft) ? 0 : 1;
            draft.font_weight = weights[std::clamp(static_cast<int>(at - weights.begin()) + direction, first, 3)];
        } else if (parameter == Gap)
            draft.paragraph_gap_lines = gap_percent_range.adjust(hundredths(draft.paragraph_gap_lines), direction) / 100.;
        else if (parameter == Indent)
            draft.indent_chars = std::clamp(draft.indent_chars + direction, 0, 2);
        else if (parameter == FontSize)
            draft.font_size_px = font_size_px_range.adjust(draft.font_size_px, direction);
        else if (parameter == LineHeight)
            draft.line_height = line_height_percent_range.adjust(hundredths(draft.line_height), direction) / 100.;
        else
            draft.margin_x_px = margin_px_range.adjust(draft.margin_x_px, direction);
        if (draft.font_weight == "light" && !light_available(draft)) draft.font_weight = "regular";
        draw_typography();
        break;
    }
    case Apply:
        if (!typography_changed()) return;
        apply_typography();
        return;
    case RefreshClear:
    case RefreshBalanced:
    case RefreshFast:
        if (id == RefreshFast && edit_snapshot.config.settings.refresh_preset != "fast") {
            draw_refresh_confirm(); overlay(); return;
        }
        apply_refresh(id);
        return;
    case SaveRetry: {
        const auto origin = origin_for(view);
        if (!persist()) { error(message); return; }
        message = tr("进度已保存");
        return_to_origin(origin);
        return;
    }
    default:
        return;
    }
    overlay();
}

Context ReaderApp::Impl::input_context() const {
    if (view == View::Sleeping || view == View::PowerOff || sleep_destination_captured)
        return Context::Sleeping;
    if (locked || view == View::Passcode) return Context::Confirmation;
    if (view == View::Onboarding || view == View::Update) return Context::Transfer;
    if (content_loading || usb_prepared || view == View::PowerMenu ||
        view == View::NetworkClosing || view == View::UsbTransfer || view == View::Portal ||
        view == View::Loading || view == View::Confirmation || view == View::RefreshConfirm ||
        view == View::TextEntry || view == View::BookManagement || view == View::OrganizeDelete ||
        (view == View::Contents && contents_jump_open) ||
        (view == View::SyncSettings && account_page != AccountPage::Form) ||
        (view == View::WifiSettings && (wifi_page == WifiPage::Forget || wifi_page == WifiPage::Joining)) ||
        (view == View::Statistics && (statistics_page == StatisticsPage::ClearBook ||
                                     statistics_page == StatisticsPage::ClearAll)))
        return Context::Confirmation;
    switch (view) {
    case View::Reading: return image_viewing ? Context::Tools : Context::Reading;
    case View::Library: return folder.empty() && !organizer.active ? Context::LibraryRoot : Context::Library;
    case View::Tools: return Context::Tools;
    case View::Contents:
    case View::Dictionary: return Context::Contents;
    case View::Typography: return font_picker_open ? Context::Contents : Context::Typography;
    case View::Refresh:
    case View::RefreshInterval:
    case View::PageEffects: return refresh_from_settings ? Context::Other : Context::Tools;
    case View::Sync:
        if (sync_state == SyncState::Different || sync_state == SyncState::Unmapped) return Context::Conflict;
        return has_book() ? Context::Tools : Context::Other;
    case View::Statistics:
        return statistics_page == StatisticsPage::Year || statistics_page == StatisticsPage::Month ||
               statistics_page == StatisticsPage::Day || statistics_page == StatisticsPage::Books
            ? Context::List : Context::Other;
    case View::WifiSettings: return wifi_page == WifiPage::Add ? Context::List : Context::Other;
    case View::Help: return help_page == help_contents ? Context::Other : Context::List;
    case View::OrganizeMove:
    case View::LockScreens:
    case View::TimezoneSettings:
    case View::DictionarySettings: return Context::List;
    default: return Context::Other;
    }
}

static bool inward_swipe(Input direction, int start_x, int width) {
    constexpr int edge_width_divisor = 8;
    const int edge_width = width / edge_width_divisor;
    if (start_x < 0 || start_x >= width) return false;
    return (direction == Input::Previous && start_x < edge_width) ||
           (direction == Input::Next && start_x >= width - edge_width);
}

Action ReaderApp::Impl::input_action(const AppInput& input) const {
    if (input.touch) return Action::None;
    const auto context = input_context();
    auto source = input.event.input;
    if (inward_swipe(source, input.x, canvas.width())) {
        if (view == View::Onboarding && onboarding_step != OnboardingStep::Practice) return Action::None;
        if (context == Context::Other || context == Context::Tools || context == Context::Typography)
            source = Input::SwipeBack;
    }
    const auto action = map_input(context, source, settings.keys, input.long_press);
    if ((action == Action::OpenTools || action == Action::Close || action == Action::Back || action == Action::Home) &&
        (portal_requested || portal_live || active_network || network_worker_id || wifi_worker || update_waiting()))
        return Action::None;
    return action;
}

void ReaderApp::Impl::navigate(Action action) {
    if (action == Action::OpenTools) {
        draw_tools();
        overlay();
    } else if (action == Action::Close) {
        if (image_viewing) { close_image_viewer(); return; }
        if (view == View::Dictionary) { close_dictionary(); return; }
        if (view == View::Sync) { back(); return; }
        font_picker_open = false;
        typography_preview.reset();
        reset_contents_jump();
        show_current_page();
    } else if (action == Action::Back) {
        if (view == View::Reading) control(has_return_bar() ? LinkReturn : Library);
        else if (view == View::Library && folder.empty() && !organizer.active) control(Tools);
        else back();
    } else if (action == Action::Home) {
        const bool from_reading = origin_for(view) == Origin::Reading;
        if (view == View::Statistics) {
            if (statistics_mutating()) return;
            cancel_statistics_query();
            statistics_browse = {};
            statistics_report.reset();
        }
        if (view == View::Dictionary || view == View::DictionarySettings) release_dictionary_lookup();
        if (view == View::Sync || view == View::SyncSettings) {
            std::fill(account.password.begin(), account.password.end(), '\0');
            account.password.clear();
            account_from_sync = false;
            cancel_sync();
        }
        if (view == View::WifiSettings) {
            wifi_from_sync = wifi_from_transfer = false;
            wifi_entry_page = WifiPage::Home;
            leave_join(WifiPage::Home);
        }
        font_picker_open = false;
        typography_preview.reset();
        image_viewing = false;
        viewer_original.reset();
        reset_contents_jump();
        const bool organizing = organizer.active;
        organizer = {};
        if (from_reading || session.needs_save()) {
            control(LibraryHome);
            return;
        }
        close_private_book();
        const bool rescan = !folder.empty() || view == View::OrganizeResult;
        folder.clear();
        library_page = 0;
        if (rescan) scan_library(LibraryScanMode::Navigate);
        else if (organizing) app_detail::update_library_resume_omission(library_listing, has_book() ? book_path : last_book, library_resume());
        draw_library();
        overlay();
    }
}

Action ReaderApp::Impl::queued_page_turn(const AppInput& input) const {
    if (view != View::Reading || !turned || content_loading || image_viewing || display.busy())
        return Action::None;
    if (input.touch) {
        if (input.long_press || input.y >= reading_touch_bottom()) return Action::None;
        if (input.x < 205) return Action::PreviousPage;
        if (input.x >= 479) return Action::NextPage;
        return Action::None;
    }
    const auto action = input_action(input);
    return action == Action::PreviousPage || action == Action::NextPage ? action : Action::None;
}

void ReaderApp::Impl::input(const AppInput &input) {
    const bool accepted = router.accept(input.event);
    if (dictionary_contact_input(input, accepted)) return;
    if (accepted && view == View::TextEntry && key_input(input)) return;
    if (accepted && view == View::Passcode && passcode_key(input)) return;
    if (!accepted || display.busy() || view == View::Sleeping || view == View::PowerOff)
        return;
    const auto action = input_action(input);
    if (!input.touch) {
        if (action == Action::None || (input.queued && queued_page_turn(input) == Action::None)) return;
        if (action == Action::Sleep) { sleep_requested_by_key = true; return; }
    }
    if (view != View::Onboarding && view != View::Statistics && view != View::Dictionary && view != View::DictionarySettings) {
        if (async_content) {
            if (counting_job) {
                const auto& work = counting_job->request.statistics;
                if (view == View::BookDetails && !detail_statistics_ms && work &&
                    work->kind == StatisticsWork::Kind::DetailSummary && work->request == detail_generation &&
                    work->mount == statistics_mount) detail_statistics_due = true;
                counting_job->cancel();
            }
        } else release_counting();
    }
    if (action == Action::ForceRefresh) { turned = false; force_refresh(); return; }
    if (view == View::Onboarding) { onboarding_input(input, action); return; }
    const auto touched_control = [&]() -> std::optional<int> {
        for (const auto& hit : hits) {
            if (!hit.contains(input.x, input.y)) continue;
            const int id = hit.id;
            const bool require_inside = view == View::PowerMenu ||
                (id >= ContentsJumpOpen && id <= ContentsJumpDigit9) ||
                id == ManageConfirm || id == OrganizeConfirm || id == StatisticsConfirm || id == SyncConfirm ||
                id == AccountRemoveConfirm || id == WifiForgetConfirm || id == UsbExitConfirm ||
                id == UpdateStart || id == UpdateConfirm || id == UpdateRetry || id == UpdateRestart ||
                id == UpdateSkip || id == UpdateDismiss;
            if (require_inside && input.touch_bounds) {
                const auto& bounds = *input.touch_bounds;
                if (!hit.contains(bounds.min_x, bounds.min_y) || !hit.contains(bounds.max_x, bounds.max_y))
                    return std::nullopt;
            }
            return id;
        }
        return std::nullopt;
    };
    if (view == View::Statistics || view == View::Dictionary || view == View::DictionarySettings) {
        if (input.queued) return;
        if (!input.touch && action != Action::PreviousPage && action != Action::NextPage) {
            navigate(action);
            return;
        }
        const auto id = input.touch ? touched_control() :
            std::optional<int>(action == Action::PreviousPage ? Prev : Next);
        if (id && view == View::Statistics) statistics_control(*id);
        else if (id) dictionary_control(*id, input.touch && input.long_press);
        return;
    }
    if (content_loading) {
        if (!input.queued && input.touch && (loading_cancel.contains(input.x, input.y) ||
                 (font_picker_open && std::any_of(hits.begin(), hits.end(), [&](const Hit& hit) {
                     return hit.id == FontCancel && hit.contains(input.x, input.y);
                 })))) {
            const auto& request = pending_content ? *pending_content : foreground_job->request;
            const auto kind = request.kind;
            if (request.library_edit) { cancel_library_edit(); return; }
            if (request.management) {
                if (!request.management->leave_checking(BookManagementWork::Phase::Cancelled)) return;
                abandon_content();
                draw_details(); overlay(); return;
            }
            const bool preview = request.preview;
            const bool mapping = kind == ContentJob::Kind::MapUpload || kind == ContentJob::Kind::MapDownload;
            const bool resume_reading = kind == ContentJob::Kind::Chapter && !preview && (has_return_bar() || !confirmed_return_points.empty());
            abandon_content();
            if (kind == ContentJob::Kind::StorageScan || kind == ContentJob::Kind::ClearCache) {
                storage_usage.books.reset(); storage_usage.cache.reset(); storage_usage.available.reset();
                message = kind == ContentJob::Kind::ClearCache ? tr("已取消清理，部分缓存可能已删除") : tr("已取消统计");
                draw_storage(); overlay(); return;
            }
            if (kind == ContentJob::Kind::ImageViewer) { close_image_viewer(); return; }
            return_points = confirmed_return_points;
            if (resume_reading) { recover_body(); return; }
            if (kind == ContentJob::Kind::LockScreenList || kind == ContentJob::Kind::LockScreenPreview) draw_power();
            else if (mapping) { sync_cancelled(); draw_sync(); }
            else if (preview && font_picker_open) cancel_font_picker();
            else if (preview) {
                typography_preview.reset();
                draw_tools();
            }
            else draw_library();
            overlay();
        }
        return;
    }
    if (image_viewing && view == View::Reading) {
        if (!input.touch) navigate(action);
        else if (!input.queued && input.y < viewer_toolbar_height) {
            if (input.x >= viewer_action_left) {
                image_contrast_level = (image_contrast_level + 1) % (viewer_contrast_levels + 1);
                draw_image_viewer(true);
            } else close_image_viewer();
        }
        return;
    }
    const bool preserve_prefetch = view == View::Reading &&
        (action == Action::NextPage ||
         (input.touch && input.x >= 479 && input.y < reading_touch_bottom()));
    if (!preserve_prefetch) clear_prefetch();
    const auto turn_origin = [&] {
        if (!input.touch && input.event.input != Input::Previous && input.event.input != Input::Next)
            return PageTurnOrigin::Middle;
        if (input.y < 0 || input.y >= canvas.height()) return PageTurnOrigin::Middle;
        const int body_height = reading_touch_bottom();
        if (input.y * 10 < body_height * 3) return PageTurnOrigin::Top;
        if (input.y * 10 < body_height * 7) return PageTurnOrigin::Middle;
        return PageTurnOrigin::Bottom;
    };
    const bool queued_jump_key = input.queued && input.touch && view == View::Contents &&
        contents_jump_open && contents_jump_accepts_queued_keys;
    if (input.queued && !queued_jump_key) {
        const auto page_turn = queued_page_turn(input);
        if (page_turn != Action::None) turn(page_turn == Action::NextPage, turn_origin());
        return;
    }
    turned = false;
    if (view != View::Import && view != View::WifiSettings && view != View::Portal &&
        std::exchange(notice_shown, false)) {
        message.clear(); cover_notice.clear();
    }
    if (input.touch) {
        if (view == View::Reading) {
            if (!hits.empty() && input.y >= reading_touch_bottom() - toast_height && input.y < reading_touch_bottom()) {
                if (const auto id = touched_control()) control(*id);
                return;
            }
            if (!settings.fullscreen_reading && input.y >= footer_top) {
                const bool device = input.x >= reading_footer::device_left;
                if (input.touch_bounds &&
                    (input.touch_bounds->min_y < footer_top ||
                     (input.touch_bounds->min_x >= reading_footer::device_left) != device ||
                     (input.touch_bounds->max_x >= reading_footer::device_left) != device)) return;
                if (device) {
                    switch (footer_device) {
                    case reading_footer::Device::Battery: footer_device = reading_footer::Device::Clock; break;
                    case reading_footer::Device::Clock: footer_device = reading_footer::Device::Hidden; break;
                    case reading_footer::Device::Hidden: footer_device = reading_footer::Device::Battery; break;
                    }
                } else {
                    switch (footer_position) {
                    case reading_footer::Position::Pages: footer_position = reading_footer::Position::Percent; break;
                    case reading_footer::Position::Chapters: footer_position = reading_footer::Position::ChapterName; break;
                    case reading_footer::Position::ChapterName: footer_position = reading_footer::Position::Hidden; break;
                    case reading_footer::Position::Hidden: footer_position = reading_footer::Position::Pages; break;
                    case reading_footer::Position::Percent: footer_position = reading_footer::Position::Chapters; break;
                    }
                }
                footer();
                display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay,
                                 RefreshIntent::Content, RefreshRegion{0, footer_top, 684, 1216 - footer_top}});
                return;
            }
            if (input.long_press && !image_at(input.x, input.y) && graphics::text_hit(page, input.x, input.y)) {
                begin_dictionary(input.x, input.y); return;
            }
            for (const auto &link : links)
                if (link.contains(input.x, input.y)) {
                    control(link.id);
                    return;
                }
            if (input.long_press)
                if (const auto* box = image_at(input.x, input.y)) {
                    begin_image_viewer(*box);
                    return;
                }
            if (input.x < 205)
                turn(false, turn_origin());
            else if (input.x >= 479)
                turn(true, turn_origin());
            else {
                draw_tools();
                overlay();
            }
        } else if (input.long_press && opens_private_shelf(input.x, input.y)) {
            control(PrivacyShelf);
        } else if (const auto action = touched_control()) {
            int id = *action;
            if (queued_jump_key && (id < ContentsJumpClear || id > ContentsJumpDigit9)) return;
            if (input.long_press && view == View::Library && id == Tools) id = ResumeDetails;
            if (input.long_press && view == View::Library && !organizer.active && id >= EntryBase && id < TocBase &&
                !library_listing.entries[static_cast<std::size_t>(id - EntryBase)].directory)
                id += DetailBase - EntryBase;
            control(id);
        }
        return;
    }
    if (action == Action::PreviousPage || action == Action::NextPage)
        control(action == Action::PreviousPage ? Prev : Next, turn_origin());
    else navigate(action);
}

}
