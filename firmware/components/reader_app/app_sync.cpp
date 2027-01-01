#include "app_impl.h"
#include "clock_panel.h"

namespace pico_page {

void ReaderApp::Impl::draw_sync_settings() {
    if (!bookmark_io_ready()) return;
    view = View::SyncSettings;
    hits.clear(); canvas.clear();
    if (account_page == AccountPage::Verifying) {
        header(tr("KOReader 同步"), 0);
        int y = headline(tr("正在验证账户"), 140) + 24;
        y += paragraph(trf("网络：{network}", {{"network", network_label()}}), y) + 16;
        note(account.had_saved_config ? tr("取消后保留原来的账户。") : tr("取消后不保存账户。"), y);
        action({AccountCancel, tr("取消")});
        return;
    }
    header(tr("KOReader 同步"), Back, account_from_sync ? tr("同步") : tr("设置"));
    sync::Config next;
    const bool complete = account_config(next);
    const bool unchanged = account.had_saved_config && !account.changed;
    subject(tr("账户"), !unchanged ? tr("未保存") : account.check == AccountDraft::Check::Rejected ? tr("验证未通过")
            : account.check == AccountDraft::Check::Accepted ? tr("已验证") : tr("已保存"));
    int y = rows(276, {{AccountEndpoint, tr("服务地址"), "", server_name(next)},
                       {AccountUser, tr("账户"), "", account.username.empty() ? std::string(tr("未填写")) : account.username},
                       {AccountPassword, tr("密码"), "", !account.password.empty() ? tr("已填写") : !next.userkey.empty() ? tr("已保存") : tr("未填写")}}) + 48;
    std::vector<Row> manage;
    if (has_book() && unchanged && !txt_name(book_path))
        manage.push_back({Sync, trf("检查《{title}》的同步", {{"title", document.metadata().title}}), "", "", Row::Trail::Chevron, true, true});
    if (account.had_saved_config) manage.push_back({AccountRemove, tr("移除同步账户")});
    if (!manage.empty()) y = rows(y, manage) + 36;
    if (has_book() && txt_name(book_path)) y = note(tr("TXT 只保存本机进度，不支持 KOReader 接续。"), y) + 12;
    if (account_notice.empty()) note(tr("验证时需要联网。也可以在电脑上编辑 PicoPage/sync.toml。"), y);
    else paragraph(account_notice, y, 24);
    if (account_page == AccountPage::Remove) {
        sheet(tr("移除同步账户？"), {tr("设备会删除 PicoPage/sync.toml。阅读位置仍保存在 TF 卡，服务器上的记录不受影响。")});
        actions({Back, tr("取消")}, {AccountRemoveConfirm, tr("移除")}, Emphasis::Left);
        return;
    }
    action({AccountVerify, unchanged ? tr("重新验证") : tr("验证并保存账户"), complete});
}

void ReaderApp::Impl::verify_account() {
    sync::Config next;
    sync::HttpRequest request;
    std::string problem;
    if (!account_config(next) || !sync::build_auth_request(next, request, problem)) {
        account_notice = tr("服务地址必须以 https:// 开头，账户和密码不能为空。");
    } else if (!wifi_enabled()) account_notice = tr("Wi-Fi 已关闭。请先在 Wi-Fi 设置中打开。");
    else if (wifi_worker || portal_live || active_network) account_notice = tr("请先结束当前任务。");
    else {
        auto targets = wifi_targets(problem);
        if (targets.networks.empty()) account_notice = problem;
        else {
            account_check = next;
            account_hold = std::make_shared<std::atomic_bool>(false);
            active_network = ++network_sequence;
            network_cancel = std::make_shared<std::atomic_bool>(false);
            network_request = NetworkOperation{active_network, std::move(request), network_cancel, account_hold, std::move(targets)};
            account_page = AccountPage::Verifying;
            account_notice.clear();
        }
    }
    draw_sync_settings(); overlay();
}

void ReaderApp::Impl::draw_sync_positions(const SyncPosition& remote) {
    const auto column = [&](int x, const std::string& name, const std::string& percent, const std::string& place,
                            const std::string& detail) {
        label(name, x, 518, 24, column_width, muted);
        const bool number = !percent.empty() && percent.back() == '%' && percent.front() >= '0' && percent.front() <= '9';
        if (number) quantity(percent, x, 546, figure_size, column_width);
        else label(percent, x, 558, text_width(percent, 32) > column_width ? 24 : 32, column_width);
        if (!place.empty()) label(body, place, x, 618, 24, column_width);
        if (!detail.empty()) label(detail, x, 654, 20, column_width, muted);
    };
    const bool local_further = remote.detail.empty() ? false : further() < 0;
    column(page_left, tr("本机"), book_percent(), chapter_label(), std::string(tr("这台设备")) + " · " +
           (local_further ? tr("更靠后") : session.needs_save() ? tr("尚未保存") : tr("已保存")));
    column(second_column, tr("云端"), remote.position, remote.chapter, remote.detail);
}

void ReaderApp::Impl::sync_body(const Row& row, const std::string& hint, bool hint_is_result, const ActionButton& left,
                                const ActionButton& right) {
    constexpr int row_top = 706;
    rule(row_top - 2);
    const int bottom = rows(row_top, {row});
    if (hint_is_result) paragraph(hint, bottom + 18, 24);
    else note(hint, bottom + 18);
    if (left.label.empty()) action(right, panel_action_top);
    else actions(left, right, Emphasis::None, panel_action_top);
}

void ReaderApp::Impl::confirm_upload() {
    const bool replaces = sync_state == SyncState::Different || sync_state == SyncState::Unmapped;
    const auto local = local_position(), remote = remote_position();
    if (!panel_background(752, false)) return;
    view = View::Confirmation;
    if (!replaces) {
        sheet(tr("上传本机位置？"), {trf("将向服务器上传 {position}。", {{"position", local}})});
        actions({Back, tr("取消")}, {SyncConfirm, tr("上传")});
        return;
    }
    constexpr int comparison_height = 156, line_height = 52;
    int y = sheet(tr("用本机位置替换云端？"), {}, "", comparison_height) + 4;
    const auto line = [&](const std::string& name, const std::string& position) {
        label(name, page_left, y, 28, 88, muted);
        label(body, position, page_left + 96, y, 28, page_width - 96);
        y += line_height;
    };
    line(tr("本机"), local);
    line(tr("云端"), remote + (remote_device.empty() ? "" : " · " + remote_device));
    note(tr("将请求用本机位置替换服务器记录。"), y + 8);
    actions({Back, tr("取消")}, {SyncConfirm, tr("替换")}, Emphasis::Left);
}

void ReaderApp::Impl::draw_sync() {
    if (!bookmark_io_ready()) return;
    if (!has_book()) {
        view = View::Sync;
        hits.clear(); canvas.clear(); header(tr("同步"), Back, tr("书库"));
        headline(tr("请先打开一本 EPUB。"), 140);
        return;
    }
    if (!open_panel(Sync)) return;
    view = View::Sync;
    const bool progress = sync_subtab == SyncSubtab::Progress;
    const bool busy = active_network || content_loading || wifi_worker || network_worker_id;
    tab_strip({{busy ? 0 : SyncSubProgress, tr("阅读进度"), progress}, {busy ? 0 : SyncSubClock, tr("校准时间"), !progress}});

    const bool enabled = wifi_enabled();
    std::string network_problem;
    const auto targets = wifi_targets(network_problem);
    const bool saved_network = !targets.networks.empty();
    const auto name = network_label(saved_network && !targets.automatic ? targets.networks.front().ssid : "");
    const Row network{busy ? 0 : enabled && saved_network ? WifiModeOpen : WifiSettings, tr("网络"), "",
                      !enabled ? tr("Wi-Fi 已关闭") : saved_network ? name : tr("未保存网络")};
    if (progress) draw_sync_progress(network, enabled, saved_network, network_problem);
    else draw_sync_clock(network, std::time(nullptr), enabled, saved_network, network_problem, name);
}

void ReaderApp::Impl::draw_sync_clock(const Row& network, std::time_t now, bool enabled, bool saved_network,
                                      const std::string& network_problem, const std::string& network_name) {
    const bool clock_valid = clock_time::valid(now);
    const auto& timezone = *clock_time::timezone(settings.timezone_offset_minutes);
    label(tr("当前时间"), page_left, 518, 24, page_width, muted);
    quantity(clock_valid ? reading_footer::clock(now, timezone.offset_minutes) : tr("尚未校准"), page_left, 546, figure_size, page_width);
    auto detail = clock_valid ? clock_panel::local_date(now, timezone.offset_minutes) + " · " + std::string(timezone.label)
                              : std::string(timezone.label);
    const auto last = clock_panel::last_calibration(now, last_clock_sync_at, settings.language, timezone);
    const auto calibration = std::string(tr("上次校准")) + " " + last.value + (last.detail.empty() ? "" : " · " + last.detail);
    label(detail, page_left, 618, 24, page_width, muted);
    label(calibration, page_left, 655, 24, page_width, muted);

    const ActionButton settings_action{WifiSettings, tr("Wi-Fi 设置")}, settings_disabled{0, settings_action.label, false};
    const auto hint = [&](const std::string& usual) { return clock_notice.empty() ? usual : clock_notice; };
    if (clock_running()) {
        if (network::live(wifi_hold))
            sync_body(network, trf("正在经「{network}」获取网络时间…", {{"network", network_name}}), true, {}, {WifiClockCancel, tr("取消校准")});
        else sync_body(network, tr("正在结束校准，等待网络释放…"), true, {}, {0, tr("结束中"), false});
    } else if (wifi_worker || active_network || network_worker_id || content_loading) {
        sync_body(network, tr("请先结束当前任务。"), true, settings_disabled, {0, tr("立即校准"), false});
    } else if (!saved_network) {
        sync_body(network, hint(network_problem), !clock_notice.empty(), {}, settings_action);
    } else if (!enabled) {
        sync_body(network, hint(tr("Wi-Fi 已关闭。可打开无线并校准。")), !clock_notice.empty(), settings_action,
                  {SyncClockEnable, tr("打开 Wi-Fi 并校准")});
    } else {
        sync_body(network, hint(tr("离线时钟会逐渐偏移，临时联网校准后自动断开。")), !clock_notice.empty(), settings_action,
                  {WifiClock, clock_feedback == ClockFeedback::Failed ? tr("重试") : tr("立即校准")});
    }
}

void ReaderApp::Impl::draw_sync_progress(const Row& network, bool enabled, bool saved_network, const std::string& network_problem) {
    const auto finish = [&](const SyncPosition& remote, const std::string& usual, const ActionButton& left,
                            const ActionButton& right, const Row* row = nullptr) {
        draw_sync_positions(remote);
        sync_body(row ? *row : network, sync_status.empty() ? usual : sync_status, !sync_status.empty(), left, right);
    };
    const ActionButton account_action{SyncAccount, tr("同步账户")}, wifi_action{WifiSettings, tr("Wi-Fi 设置")};
    const ActionButton upload_action{SyncUpload, tr("上传本机位置…")}, continue_action{Back, tr("继续阅读")};
    const SyncPosition unchecked{tr("未检查"), "", ""};
    const bool worker_busy = wifi_worker || network_worker_id;
    if (txt_name(book_path)) {
        finish({tr("不支持"), "", ""}, tr("TXT 仅保存本机阅读位置，不支持 KOReader 同步。"), {}, {Back, tr("完成"), !worker_busy});
        return;
    }
    if (!badge_configured) {
        finish({tr("未设置"), "", ""}, worker_busy ? tr("请先结束当前任务。") : tr("尚未设置 KOReader 同步账户，设置后可跨设备接续。"),
               {}, {SyncAccount, tr("设置同步账户"), !worker_busy});
        return;
    }
    if (active_network || content_loading) {
        const bool syncing = sync_state == SyncState::Uploading || sync_state == SyncState::Confirming;
        draw_sync_positions({syncing ? tr("正在同步…") : content_loading ? tr("准备中…") : tr("检查中…"), "", ""});
        sync_body(network, syncing ? tr("已发出的上传在取消后仍可能生效。") : tr("取消后保留本机位置。"), false,
                  {}, {SyncCancel, tr("取消同步")});
        if (content_loading) loading_cancel = hits.back();
        return;
    }
    if (worker_busy) {
        finish(unchecked, tr("请先结束当前任务。"), {0, account_action.label, false}, {0, tr("检查云端进度"), false});
        return;
    }
    if (sync_state == SyncState::Different && remote_anchor) {
        const Row upload_row{SyncUpload, tr("上传本机位置…")};
        auto detail = remote_device.empty() ? std::string(tr("其他设备")) : remote_device;
        if (further() > 0) detail += tr(" · 更靠后");
        finish({remote_book_percent(), remote_chapter_label(), detail}, tr("点选要继续的位置。留在这里不会上传，下次检查仍会提示。"),
               {SyncStay, tr("留在这里")}, {SyncJump, tr("跳到这里")}, &upload_row);
        return;
    }
    if (!saved_network) { finish(unchecked, network_problem, {}, wifi_action); return; }
    if (!enabled) {
        finish(unchecked, tr("Wi-Fi 已关闭。可打开无线并检查云端进度。"), account_action, {SyncEnable, tr("打开 Wi-Fi 并检查")});
        return;
    }
    const SyncPosition matching{book_percent(), chapter_label(), tr("与本机相同")};
    const SyncPosition missing{tr("无记录"), "", tr("没有阅读位置")};
    const bool retry = sync_state == SyncState::Unchecked && needs_confirmation(badge_config);
    switch (retry ? SyncState::Uncertain : sync_state) {
    case SyncState::NoRecord:
        finish(missing, tr("云端无记录。可上传本机位置供其他设备接续。"), {SyncCheck, tr("再次检查")}, upload_action);
        break;
    case SyncState::MissingUpload:
        finish(missing, tr("云端尚无这本书的阅读进度，本机位置未改变。"), upload_action, continue_action);
        break;
    case SyncState::Same:
        finish(matching, tr("两端位置一致，不需要操作。"), account_action, {SyncCheck, tr("再次检查")});
        break;
    case SyncState::Unmapped:
        finish({remote_anchor ? remote_book_percent() : remote_fraction >= 0 ? percent_text(remote_fraction) : std::string(tr("位置未知")),
                remote_anchor ? remote_chapter_label() : std::string(), remote_device},
               tr("找不到云端位置对应的段落，未跳转。两端的书可能是不同版本。"), upload_action, continue_action);
        break;
    case SyncState::Uploaded:
        finish(matching, tr("已同步"), account_action, continue_action);
        break;
    case SyncState::Uncertain:
        finish({tr("同步未完成"), "", ""}, tr("暂时无法确认同步结果，请稍后重试。"), account_action, {SyncCheck, tr("重试")});
        break;
    case SyncState::Unauthorized:
        finish(unchecked, tr("账户或密码不正确，服务器拒绝了请求。"), {Back, tr("完成")}, {SyncAccount, tr("同步账户设置")});
        break;
    case SyncState::Failed:
        finish(unchecked, tr("没有取得云端位置。"), account_action, {SyncCheck, tr("重试")});
        break;
    case SyncState::LinkFailed:
        finish(unchecked, tr("没有连上 Wi-Fi。"), sync_link_pinned ? ActionButton{SyncOnceAuto, tr("本次改用自动")} : wifi_action,
               {SyncCheck, tr("重试")});
        break;
    case SyncState::ConfigChanged:
        finish(unchecked, tr("同步账户已更改，请重新检查。"), account_action, {SyncCheck, tr("检查云端进度")});
        break;
    default:
        finish(unchecked, tr("先读取云端位置，再决定是否上传。"), account_action, {SyncCheck, tr("检查云端进度")});
    }
}

void ReaderApp::Impl::start_clock_sync() {
    std::string problem;
    if (wifi_worker || active_network || network_worker_id || content_loading || portal_live)
        problem = tr("请先结束当前任务。");
    else if (!wifi_enabled()) problem = tr("请先打开 Wi-Fi。");
    else {
        auto targets = wifi_targets(problem);
        if (!targets.networks.empty()) {
            network::release(sync_hold);
            start_wifi(WifiOperation::Kind::Clock, std::move(targets), wifi_hold);
        }
    }
    clock_feedback = problem.empty() ? ClockFeedback::Idle : ClockFeedback::Failed;
    clock_notice = std::move(problem);
    draw_sync(); overlay();
}

void ReaderApp::Impl::check_sync(bool automatic) {
    if ((view != View::Sync && view != View::Confirmation) || sync_subtab != SyncSubtab::Progress || wifi_worker ||
        active_network || network_worker_id || content_loading || portal_live || txt_name(book_path)) return;
    cancel_sync();
    sync_status.clear();
    std::string detail;
    refresh_badge_config();
    if (wifi_enabled() && sync::load_config(root, sync_config, detail)) start_sync_query(automatic);
    draw_sync();
    overlay();
}

void ReaderApp::Impl::start_sync_query(bool automatic) {
    std::string detail;
    sync::HttpRequest request;
    if (!sync::build_get_request(sync_config, document.metadata().partial_md5, request, detail)) {
        sync_state = SyncState::Failed;
        sync_status = tr("无法生成同步请求，请检查同步账户。");
    } else {
        auto targets = wifi_targets(detail, automatic);
        if (targets.networks.empty()) {
            sync_state = SyncState::LinkFailed; sync_link_pinned = false;
            sync_status = detail;
        } else {
            sync_link_pinned = !targets.automatic;
            sync_link_name = targets.automatic ? "" : targets.networks.front().ssid;
            if (!network::live(sync_hold)) sync_hold = std::make_shared<std::atomic_bool>(false);
            if (needs_confirmation(sync_config)) sync_state = SyncState::Confirming;
            active_network = ++network_sequence;
            network_cancel = std::make_shared<std::atomic_bool>(false);
            network_request = NetworkOperation{active_network, std::move(request), network_cancel, sync_hold, std::move(targets)};
        }
    }
}

void ReaderApp::Impl::upload() {
    if (!sync_checked || !persist() || !session.saved_record()) {
        sync_status = tr("当前进度尚未保存，无法上传。");
        draw_sync();
        overlay();
        return;
    }
    std::string detail;
    sync::Config current;
    if (!sync::load_config(root, current, detail) || !same_account(current, sync_config)) {
        cancel_sync();
        sync_state = SyncState::ConfigChanged;
        draw_sync();
        overlay();
        return;
    }
    const auto record = *session.saved_record();
    if (async_content) { begin_mapping(ContentJob::Kind::MapUpload); return; }
    std::string xpointer;
    double progress_fraction = 0;
    if (!sync::map_upload_position(document, record.anchor, sync_config.dom_version,
                                   xpointer, progress_fraction, detail)) {
        upload_mapping_failed(detail);
        draw_sync();
        overlay();
        return;
    }
    send_upload(record, xpointer, progress_fraction);
}

void ReaderApp::Impl::send_upload(const ReadingRecord& record, const std::string& xpointer, double progress_fraction) {
    if (!network::live(sync_hold)) { check_sync(); return; }
    if (!wifi_enabled()) { cancel_sync(); draw_sync(); overlay(); return; }
    constexpr std::uint64_t scale = 10000;
    const auto page_number = session.visible_record() == record
        ? counted_page(chapter_index, confirmed_page_end.part, offset) : 0;
    const auto page_count = page_number ? total_pages() : 0;
    progress_fraction = page_count ? static_cast<double>(page_number * scale / page_count) / scale
                                   : std::floor(progress_fraction * scale) / scale;
    std::string detail;
    sync::HttpRequest request;
    const auto& book = document.metadata();
    sync::UploadMetadata metadata;
    if (!is_private_library_path(book_path)) {
        const std::string_view path = book_path;
        const auto slash = path.rfind('/');
        const auto filename = slash == std::string_view::npos ? path : path.substr(slash + 1);
        if (book.title != filename) metadata.title = book.title;
        metadata.authors = book.author;
        metadata.language = book.language;
    }
    if (!sync::build_put_request(sync_config, book.partial_md5, xpointer, progress_fraction,
                                record, request, detail, metadata)) {
        sync_status = tr("无法生成同步请求，请检查同步账户。");
        draw_sync();
        overlay();
        return;
    }
    auto targets = wifi_targets(detail, !sync_link_pinned);
    outgoing_upload = UploadSnapshot{record, xpointer};
    sync_state = SyncState::Uploading;
    sync_checked = false;
    remote_anchor.reset();
    remote_place.reset();
    remote_device.clear();
    remote_fraction = -1;
    active_network = ++network_sequence;
    network_cancel = std::make_shared<std::atomic_bool>(false);
    network_request = NetworkOperation{active_network, std::move(request), network_cancel, sync_hold, std::move(targets)};
    sync_status.clear();
    draw_sync();
    overlay();
}

void ReaderApp::Impl::network_complete(std::uint64_t id, int status, const std::string &bytes,
                      const std::string &failure, LinkFailure link) {
    if (id != active_network || !active_network)
        return;
    if (account_check) { account_complete(status, failure, link); return; }
    const bool uploading = sync_state == SyncState::Uploading;
    const bool confirming = sync_state == SyncState::Confirming;
    const bool read_back = uploading && link == LinkFailure::None && sync::should_read_back_upload(status);
    if (read_back) remember_upload();
    else outgoing_upload.reset();
    active_network = 0;
    if (view != View::Sync) {
        cancel_sync();
        return;
    }
    sync::Config current;
    std::string detail;
    sync_status.clear();
    if (!sync::load_config(root, current, detail) || !same_account(current, sync_config)) {
        cancel_sync();
        sync_state = SyncState::ConfigChanged;
    } else if (read_back) {
        start_sync_query(!sync_link_pinned);
        if (active_network) return;
    } else if (status == 401 || status == 403) {
        sync_state = SyncState::Unauthorized;
    } else if (link != LinkFailure::None) {
        sync_state = confirming ? SyncState::Uncertain : SyncState::LinkFailed;
        if (!confirming)
            sync_status = sync_link_pinned && link == LinkFailure::NotNearby
                ? trf("指定的「{network}」不在附近，没有连接其他网络。", {{"network", sync_link_name}}) : failure;
    } else if (uploading) {
        sync_state = SyncState::Failed;
        sync_status = tr("服务器拒绝了上传，请稍后重试。");
    } else if (!failure.empty()) {
        sync_state = confirming ? SyncState::Uncertain : SyncState::Failed;
        if (!confirming) sync_status = tr("没有连上同步服务器。");
    } else {
        const auto remote = sync::parse_remote(status, bytes, document.metadata().partial_md5);
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
        const char* remote_status = remote.status == sync::RemoteStatus::Found ? "Found" :
            remote.status == sync::RemoteStatus::NoRecord ? "NoRecord" :
            remote.status == sync::RemoteStatus::Unauthorized ? "Unauthorized" : "Error";
        ESP_LOGI("reader_sync", "http_status=%d remote_status=%s", status, remote_status);
#endif
        if (remote.status == sync::RemoteStatus::NoRecord) {
            clear_sync_acknowledgement();
            sync_checked = true;
            sync_state = confirming ? SyncState::MissingUpload : SyncState::NoRecord;
            if (confirming) unconfirmed_upload.reset();
        } else if (remote.status == sync::RemoteStatus::Found) {
            sync_checked = true;
            remote_fraction = remote.progress_fraction;
            remote_device = remote.device;
            if (confirming && remote.progress == unconfirmed_upload->xpointer && session.saved_record() &&
                unconfirmed_upload->record == *session.saved_record()) {
                accept_remote_mapping(unconfirmed_upload->record.anchor, {}, {});
            } else if (async_content) {
                if (!confirming) sync_state = SyncState::Comparing;
                begin_mapping(ContentJob::Kind::MapDownload, remote.progress);
                return;
            } else {
                Anchor candidate;
                sync::PartPosition place;
                sync::from_xpointer(document, remote.progress, sync_config.dom_version, candidate, detail, {}, &place);
                accept_remote_mapping(candidate, place, detail);
            }
        } else {
            sync_state = confirming ? SyncState::Uncertain : SyncState::Failed;
            if (sync_state == SyncState::Failed)
                sync_status = status != 200 ? trf("同步服务返回 HTTP {status}，没有取得云端位置。", {{"status", std::to_string(status)}})
                                            : tr("同步服务返回的内容无法识别，没有取得云端位置。");
        }
    }
    if (!sync_checked) network::release(sync_hold);
    draw_sync();
    overlay();
}

}
