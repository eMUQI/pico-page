#include "app_impl.h"
#include "clock_panel.h"

namespace pico_page {

Row ReaderApp::Impl::wifi_clock_row() const {
    const bool enabled = wifi_enabled(), calibrating = clock_running();
    const auto now = std::time(nullptr);
    const bool clock_valid = clock_time::valid(now);
    const auto offset_minutes = settings.timezone_offset_minutes;
    const auto tz = clock_time::timezone(offset_minutes)->label;
    const bool can_calibrate = enabled && !wifi_saved.empty() && !wifi_worker && !active_network;
    Row time{0, tr("时间"), "", clock_valid ? reading_footer::clock(now, offset_minutes) : tr("尚未校准"), Row::Trail::None};
    if (calibrating) {
        const bool cancellable = network::live(wifi_hold);
        time.id = cancellable ? WifiClockCancel : 0;
        time.command = cancellable ? tr("取消") : tr("结束中");
    } else if (can_calibrate) {
        time.id = WifiClock;
        time.command = tr("校准");
    }
    time.description = calibrating ? trf("{tz} · 正在获取网络时间", {{"tz", tz}})
        : !enabled ? trf("{tz} · 打开 Wi-Fi 后可校准", {{"tz", tz}})
        : wifi_saved.empty() ? trf("{tz} · 添加 Wi-Fi 后可校准", {{"tz", tz}})
        : trf("{tz} · 联网时自动校准", {{"tz", tz}});
    if (!calibrating && enabled && !wifi_saved.empty() && clock_valid && clock_time::valid(last_clock_sync_at)) {
        const auto last = last_clock_sync_at;
        const auto last_time = clock_panel::local_date(last, offset_minutes) + " " + reading_footer::clock(last, offset_minutes);
        time.description = trf("{tz} · 上次 {time}", {{"tz", tz}, {"time", last_time}});
    }
    return time;
}

void ReaderApp::Impl::draw_wifi() {
    if (!portal_live && !bookmark_io_ready()) return;
    view = View::WifiSettings;
    hits.clear(); canvas.clear();
    if (portal_live) {
        header("Wi-Fi", Back, tr("传书"));
        const int bottom = headline(wifi_summary(), 140);
        paragraph(tr("查看状态不会结束传书。更换网络或关闭 Wi-Fi 前，请先结束传书。"), bottom + 24);
        action({PortalStop, portal_closing ? tr("正在结束…") : tr("结束传书"), !portal_closing});
        return;
    }
    std::string detail;
    std::optional<provision::SavedWifi> pinned;
    const bool readable = provision::load_networks(root, wifi_saved, detail) &&
        provision::load_selected_network(root, pinned, detail);
    pinned_wifi_ssid = pinned ? pinned->ssid : "";
    const bool full = wifi_saved.size() >= provision::saved_limit;
    const auto known = [&](const std::string& ssid) {
        return std::any_of(wifi_saved.begin(), wifi_saved.end(), [&](const auto& wifi) { return wifi.ssid == ssid; });
    };
    const auto notice_text = !wifi_notice.empty() ? wifi_notice : !readable ? tr("网络配置无效，请检查 PicoPage/network.toml。")
        : std::string(tr(wifi_status.detail.c_str()));
    const auto saved_count = std::to_string(wifi_saved.size());
    const auto explain = [&](int y, const std::string& usual) {
        if (!notice_text.empty()) paragraph(notice_text, y, 24);
        else if (!usual.empty()) note(usual, y);
    };
    switch (wifi_page) {
    case WifiPage::Home: {
        header("Wi-Fi", Back, wifi_from_sync ? tr("同步") : wifi_from_transfer ? tr("传书") : tr("设置"));
        const bool enabled = wifi_enabled(), online = wifi_online();
        if (online && (!portal_live || portal_station)) subject(tr("已连接"), wifi_status.ssid);
        else subject(!enabled ? std::string(tr("同步和经已保存网络传书不会联网"))
                     : !pinned_wifi_ssid.empty() ? trf("只连「{network}」", {{"network", pinned_wifi_ssid}})
                     : std::string(tr("自动连接信号最强的已保存网络")), wifi_summary());
        std::vector<Row> items{{WifiToggle, "Wi-Fi", "", "", enabled ? Row::Trail::On : Row::Trail::Off}};
        if (enabled) {
            items.push_back({WifiModeOpen, tr("连接方式"), "", pinned_wifi_ssid.empty() ? tr("自动") : tr("指定")});
            items.push_back({WifiManage, tr("已保存网络"), "", trf("{count} 个", {{"count", saved_count}})});
            items.push_back({WifiAdd, tr("添加网络")});
        }
        const int time_top = rows(276, items) + 48;
        const int bottom = rows(time_top, {wifi_clock_row()}, 112);
        explain(bottom + 40, enabled && !online ? tr("同步和传书会自动联网，用完断开。立即连接后保持在线，直到断开或休眠。") : "");
        if (!enabled) break;
        const bool connected = online || wifi_status.phase == WifiPhase::Connecting ||
            (wifi_worker && wifi_kind == WifiOperation::Kind::Connect);
        if (connected) action({WifiDisconnect, tr("断开")});
        else action({WifiConnect, tr("立即连接"), !wifi_saved.empty()});
        break;
    }
    case WifiPage::Mode: {
        header(tr("连接方式"), Back, wifi_entry_page == WifiPage::Mode ? tr("同步") : "Wi-Fi");
        std::vector<Choice> items{{WifiModeAuto, tr("自动"), tr("信号最强的已保存网络，连不上时试下一个"), pinned_wifi_ssid.empty()}};
        for (std::size_t i = 0; i < wifi_saved.size(); ++i)
            items.push_back({WifiModeBase + static_cast<int>(i), wifi_saved[i].ssid, tr("只连这个网络"),
                             wifi_saved[i].ssid == pinned_wifi_ssid});
        const int bottom = choices(112, items, 112) + 36;
        explain(bottom, wifi_saved.empty() ? tr("还没有已保存的网络。") : tr("指定后只连这个网络。它被忘记后回到自动。"));
        break;
    }
    case WifiPage::Saved: {
        header(tr("已保存网络"), Back, "Wi-Fi");
        std::vector<Row> items;
        for (std::size_t i = 0; i < wifi_saved.size(); ++i)
            items.push_back({WifiSavedBase + static_cast<int>(i), wifi_saved[i].ssid, "",
                             wifi_saved[i].ssid == pinned_wifi_ssid ? tr("指定") : ""});
        const int bottom = rows(112, items, 96) + 24;
        explain(bottom, trf("已保存 {count} 个，最多 {limit} 个", {{"count", saved_count}, {"limit", std::to_string(provision::saved_limit)}}));
        if (!full) action({WifiAdd, tr("添加网络")});
        break;
    }
    case WifiPage::Detail:
    case WifiPage::Forget: {
        header(tr("网络"), Back, tr("已保存网络"));
        const bool specified = wifi_choice == pinned_wifi_ssid;
        subject(specified ? tr("指定网络") : tr("已保存"), wifi_choice);
        const int bottom = rows(276, {{WifiUpdatePassword, tr("更新密码")}, {WifiForget, tr("忘记网络")}});
        explain(bottom + 28, "");
        if (wifi_page == WifiPage::Detail) break;
        sheet(trf("忘记「{network}」？", {{"network", wifi_choice}}),
              {specified ? tr("已保存的密码会删除。连接方式将改回自动连接。") : tr("已保存的密码会删除。")});
        actions({Back, tr("取消")}, {WifiForgetConfirm, tr("忘记网络")}, Emphasis::Left);
        break;
    }
    case WifiPage::Add: {
        header(tr("添加网络"), Back, "Wi-Fi");
        const bool scanning = wifi_worker && wifi_kind == WifiOperation::Kind::Scan;
        label(full ? trf("已保存 {count} 个，需先忘记一个", {{"count", saved_count}}) : std::string(tr("附近的 2.4 GHz 网络")),
              page_left, 140, 24, page_width, muted);
        static constexpr std::size_t per_screen = 6;
        const auto screens = std::max<std::size_t>(1, (wifi_nearby.size() + per_screen - 1) / per_screen);
        wifi_add_page = std::min(wifi_add_page, screens - 1);
        if (scanning || (wifi_nearby.empty() && wifi_scanned)) {
            headline(scanning ? tr("正在扫描…") : tr("没有发现网络"), 176);
        }
        std::vector<Row> items;
        const auto first = wifi_add_page * per_screen;
        for (std::size_t i = first; i < std::min(wifi_nearby.size(), first + per_screen); ++i) {
            const auto& found = wifi_nearby[i];
            const bool saved = known(found.ssid);
            items.push_back({WifiNearbyBase + static_cast<int>(i), found.ssid, "",
                             saved ? tr("已保存") : found.open ? tr("开放网络") : tr("需要密码"), Row::Trail::Chevron, saved || !full});
        }
        rows(180, items);
        const int bottom = rows(756, {{WifiManualName, tr("手动输入网络名称"), "", "", Row::Trail::Chevron, !full}});
        explain(bottom + 20, scanning ? "" : tr("没看到？网络可能只有 5 GHz，或手机热点还没打开。"));
        if (!scanning) action({WifiRescan, tr("重新扫描")}, screens > 1 ? 1012 : action_top);
        footer_bar("", wifi_add_page, screens);
        break;
    }
    case WifiPage::Joining: {
        header(tr("连接 Wi-Fi"), 0);
        int y = headline(trf("正在连接「{network}」", {{"network", join_draft.ssid}}), 140) + 24;
        y += paragraph(tr("连接成功后才会保存这个网络。"), y) + 16;
        note(join_open ? tr("取消后回到网络列表。") : tr("取消后回到密码输入，已输入的内容保留。"), y);
        action({WifiJoinCancel, tr("取消")});
        break;
    }
    case WifiPage::JoinFailed: {
        header(tr("连接 Wi-Fi"), 0);
        const bool password = join_failure == LinkFailure::Password && !join_open;
        const auto title = trf(join_unsaved ? "没能保存「{network}」" : "无法连接「{network}」", {{"network", join_draft.ssid}});
        const auto cause = password ? std::string(tr("密码可能不正确。")) : join_error.rfind(title, 0) == 0 ? "" : join_error;
        int y = headline(title, 140) + 24;
        y += paragraph(join_unsaved ? std::string(tr("已经连上这个网络，但无法写入 TF 卡。下次开机不会自动连接。"))
                       : cause.empty() ? std::string(tr("网络没有保存。")) : trf("{error}网络没有保存。", {{"error", cause}}), y) + 16;
        if (password) note(tr("密码区分大小写。可点「显示」逐位核对。"), y);
        actions({WifiJoinList, join_origin == WifiPage::Detail ? tr("返回已保存网络") : tr("返回网络列表")},
                {password ? WifiJoinEdit : WifiJoinRetry, password ? tr("重新输入密码") : tr("重试")});
        break;
    }
    case WifiPage::Joined: {
        header(tr("连接 Wi-Fi"), 0);
        int y = headline(trf("已连接「{network}」", {{"network", join_draft.ssid}}), 140) + 24;
        y += paragraph(trf("网络已保存，现在共 {count} 个。", {{"count", saved_count}}), y) + 40;
        auto time = wifi_clock_row();
        if (join_clock == ClockFeedback::Success)
            time = Row{0, tr("时间已校准"), std::string(clock_time::timezone(settings.timezone_offset_minutes)->label),
                       time.value, Row::Trail::None};
        else if (join_clock == ClockFeedback::Failed) time.description = tr("没有取得网络时间");
        std::vector<Row> items{std::move(time)};
        if (!badge_configured) items.push_back({SyncSettings, tr("设置 KOReader 同步"), tr("还没有设置")});
        y = rows(y, items, 112) + 40;
        if (!clock_running() && !wifi_notice.empty()) paragraph(wifi_notice, y, 24);
        action({WifiJoinDone, tr("完成")});
        break;
    }
    }
}

std::vector<ReaderApp::Impl::Key> ReaderApp::Impl::keyboard() const {
    static constexpr const char* rows[3][3] = {{"qwertyuiop", "asdfghjkl", "zxcvbnm"},
                                               {"1234567890", "-/:;()$&@\"", ".,?!'_%"},
                                               {"[]{}#^*+=\\", "|~<>`", ""}};
    static constexpr int pitch = 64, height = 104, left = 22, first = keyboard_top + 2, side_width = 150;
    std::vector<Key> keys;
    const auto characters = [&](const char* values, int y) {
        int x = left + (10 - static_cast<int>(std::strlen(values))) * pitch / 2;
        for (; *values; ++values, x += pitch) {
            const char value = entry.shift && entry.layer == TextEntry::Layer::Letters ? static_cast<char>(*values - 32) : *values;
            keys.push_back({std::string(1, value), std::string(1, value), KeyKind::Character, x, y, pitch, height});
        }
    };
    const auto row = rows[static_cast<std::size_t>(entry.layer)];
    const bool letters = entry.layer == TextEntry::Layer::Letters, digits = entry.layer == TextEntry::Layer::Digits;
    const int third = first + 2 * height, fourth = first + 3 * height;
    characters(row[0], first);
    characters(row[1], first + height);
    if (letters) keys.push_back({entry.shift ? tr("小写") : tr("大写"), "", KeyKind::Shift, 0, third, 118, height});
    else keys.push_back({digits ? "#+=" : "123", "", digits ? KeyKind::Symbols : KeyKind::Digits, 0, third, 118, height});
    characters(row[2], third);
    keys.push_back({tr("退格"), "", KeyKind::Backspace, 566, third, 118, height});
    keys.push_back({letters ? "123" : "abc", "", letters ? KeyKind::Digits : KeyKind::Letters, 0, fourth, 128, height});
    if (entry_url() && letters) {
        keys.push_back({"https://", "https://", KeyKind::Character, 128, fourth, 134, height});
        int x = 262;
        for (const char* value : {".", "/", ":"}) {
            keys.push_back({value, value, KeyKind::Character, x, fourth, pitch, height});
            x += pitch;
        }
    } else keys.push_back({tr("空格"), " ", KeyKind::Character, side_width, fourth, 300, height});
    keys.push_back({entry.field == TextEntry::Field::WifiPassword ? tr("连接") : entry.field == TextEntry::Field::WifiName ? tr("下一步") : tr("完成"),
                    "", KeyKind::Enter, 478, fourth + 8, 170, 88});
    return keys;
}

void ReaderApp::Impl::draw_entry() {
    view = View::TextEntry;
    hits.clear(); canvas.clear();
    if (entry.is_library_name()) { draw_name_entry(); return; }
    const bool wifi = entry.field == TextEntry::Field::WifiPassword || entry.field == TextEntry::Field::WifiName;
    std::string title, prompt, hint;
    switch (entry.field) {
    case TextEntry::Field::WifiPassword:
        title = tr("输入密码"); prompt = trf("「{network}」的密码", {{"network", join_draft.ssid}});
        hint = entry.value.empty() ? (join_secured ? tr("区分大小写，至少 8 位。") : tr("区分大小写，至少 8 位；开放网络留空。"))
             : entry.value.size() < 8 ? trf("还差 {count} 位才能连接。", {{"count", std::to_string(8 - entry.value.size())}})
             : !entry_ready() ? tr("64 位的密码只能是十六进制密钥，否则最多 63 位。") : tr("区分大小写。");
        break;
    case TextEntry::Field::WifiName:
        title = tr("网络名称"); prompt = tr("第 1 步，共 2 步"); hint = tr("区分大小写。下一步填写密码；开放网络留空。");
        break;
    case TextEntry::Field::Endpoint:
        title = tr("服务地址"); prompt = tr("KOReader 同步服务地址"); hint = tr("自建服务填写完整地址，含端口。");
        break;
    case TextEntry::Field::Username: title = tr("账户"); prompt = tr("KOReader 同步账户"); hint = tr("区分大小写。"); break;
    default: title = tr("密码"); prompt = tr("KOReader 同步密码"); hint = tr("设备只保存密码的 MD5，与 KOReader 相同。");
    }
    if (entry.value.size() >= entry_limit() && entry_ready()) hint = tr("已到长度上限。");
    header(title, Back, wifi ? tr("网络") : tr("同步"));
    label(prompt, page_left, 140, 24, page_width, muted);
    draw_entry_field(184);
    constexpr int tools_top = 276, tools_height = 72, gap = 44;
    int right = page_right;
    const auto tool = [&](int id, const std::string& name) {
        const int width = text_width(name, 24), left = right - width;
        label(name, left, tools_top + 20, 24, width);
        const int hit_right = right == page_right ? 684 : right + gap / 2;
        hits.push_back({left - gap / 2, tools_top, hit_right - left + gap / 2, tools_height, id});
        right = left - gap;
    };
    tool(EntryClear, tr("清空"));
    if (entry_secret()) tool(EntryMask, entry.masked ? tr("显示") : tr("隐藏"));
    else if (entry_url()) tool(EntryDefault, tr("恢复默认"));
    note(hint, 364);
    draw_keyboard();
}

void ReaderApp::Impl::draw_entry_field(int y, const std::string& suffix) {
    constexpr int height = 80, size = 32, dot_radius = 6, dot_pitch = 22;
    auto& font = entry.is_library_name() ? library_text_font() : ui;
    const FontSizeRestore restore(font, &font == &body);
    const int middle = y + height / 2 - 1, suffix_width = suffix.empty() ? 0 : text_width(font, suffix, size);
    const int limit = page_width - suffix_width - 12;
    const auto shown = decode_utf8(entry.value);
    if (!font.set_pixel_size(size)) return;
    const auto advance = [&](std::size_t index) { return entry.masked ? dot_pitch : font.advance(shown[index]); };
    std::size_t begin = shown.size();
    for (int used = 0; begin > 0 && used + advance(begin - 1) <= limit; --begin) used += advance(begin - 1);
    int x = page_left;
    const int top = top_for_middle(font, size, middle);
    font.set_pixel_size(size);
    const int baseline = top + font.metrics().ascender;
    for (std::size_t i = begin; i < shown.size(); ++i) {
        if (entry.masked) disc(x + dot_radius, middle, dot_radius);
        else font.draw(canvas, shown[i], x, baseline, 1, false);
        x += advance(i);
    }
    canvas.fill_rect(x + 3, middle - 20, 3, 40, 1);
    if (entry.is_library_name() && entry.value.empty()) {
        const auto placeholder = tr("输入名称");
        label(placeholder, x + 12, middle - 20, size, limit, muted);
        x = page_right - suffix_width - 12;
    }
    if (!suffix.empty()) label(font, suffix, x + 12, middle - 20, size, suffix_width, muted);
    rule(y + height - 2, 1);
}

void ReaderApp::Impl::draw_keyboard() {
    canvas.fill_rect(0, keyboard_top, 684, 1216 - keyboard_top, 15);
    rule(keyboard_top, 1, 0, 684);
    for (int row = 1; row < 4; ++row) rule(keyboard_top + 1 + row * 104, 14);
    for (const auto& key : keyboard()) {
        const bool single = key.kind == KeyKind::Character && key.text.size() == 1 && key.text != " ";
        const int size = single ? 32 : key.kind == KeyKind::Enter ? 28 : 24;
        const int top = key.y + (key.h - size - 8) / 2;
        if (key.kind == KeyKind::Enter) {
            const bool ready = entry_ready();
            if (ready) canvas.fill_rect(key.x, key.y, key.w, key.h, 1);
            button_label(key.label, key.x, key.y, key.w, key.h, size, ready ? 15 : unavailable, ready);
        } else if (!key.x) label(key.label, page_left, top, size, key.w - 8);
        else if (key.kind == KeyKind::Backspace) label_right(key.label, page_right, top, size, key.w - page_left);
        else label_center(key.label, key.x, top, key.w, size);
    }
    entry.field_dirty = entry.keys_dirty = false;
    entry.enter_key_drawn_enabled = entry_ready();
}

bool ReaderApp::Impl::key_input(const AppInput& input) {
    if (!input.touch) return false;
    const auto keys = keyboard();
    const auto inside = [](const Key& key, int x, int y) {
        const bool enter = key.kind == KeyKind::Enter;
        const int right = enter ? 684 : key.x + key.w, vertical_padding = enter ? 8 : 0;
        return x >= key.x && x < right && y >= key.y - vertical_padding && y < key.y + key.h + vertical_padding;
    };
    const auto found = std::find_if(keys.begin(), keys.end(), [&](const Key& key) { return inside(key, input.x, input.y); });
    if (found == keys.end()) return false;
    if (input.touch_bounds && (!inside(*found, input.touch_bounds->min_x, input.touch_bounds->min_y) ||
                               !inside(*found, input.touch_bounds->max_x, input.touch_bounds->max_y))) return true;
    const auto& key = *found;
    switch (key.kind) {
    case KeyKind::Character:
        if (entry.value.size() + key.text.size() > entry_limit()) {
            if (entry.is_library_name()) {
                if (entry.name_issue == TextEntry::NameIssue::InputRejected || entry.value.size() > entry_limit()) return true;
                entry.name_issue = TextEntry::NameIssue::InputRejected;
            }
            entry.field_dirty = true;
            break;
        }
        entry.name_issue = TextEntry::NameIssue::None;
        entry.value += key.text;
        entry.field_dirty = true;
        if (entry.shift) { entry.shift = false; entry.keys_dirty = true; }
        break;
    case KeyKind::Backspace:
        if (entry.value.empty()) break;
        entry.name_issue = TextEntry::NameIssue::None;
        while (entry.value.size() > 1 && (static_cast<unsigned char>(entry.value.back()) & 0xC0) == 0x80) entry.value.pop_back();
        entry.value.pop_back();
        entry.field_dirty = true;
        break;
    case KeyKind::Shift: entry.shift = !entry.shift; entry.keys_dirty = true; break;
    case KeyKind::Letters: entry.layer = TextEntry::Layer::Letters; entry.keys_dirty = true; break;
    case KeyKind::Digits: entry.layer = TextEntry::Layer::Digits; entry.shift = false; entry.keys_dirty = true; break;
    case KeyKind::Symbols: entry.layer = TextEntry::Layer::Symbols; entry.keys_dirty = true; break;
    case KeyKind::Enter:
        if (!display.busy()) entry_done();
        return true;
    }
    if (entry.keys_dirty && !display.busy()) flush_entry();
    return true;
}

void ReaderApp::Impl::entry_done() {
    const auto field = entry.field;
    if (!entry_ready()) return;
    auto value = entry.value;
    switch (field) {
    case TextEntry::Field::FolderName:
    case TextEntry::Field::FileName: name_entry_done(); return;
    case TextEntry::Field::WifiName:
        join_draft.ssid = value;
        open_entry(TextEntry::Field::WifiPassword, join_draft.password);
        return;
    case TextEntry::Field::WifiPassword:
        join_draft.password = value;
        join_wifi();
        return;
    case TextEntry::Field::Endpoint:
    case TextEntry::Field::Username: {
        if (entry_url()) {
            if (value.empty()) value = provision::default_endpoint;
            while (value.size() > 8 && value.back() == '/') value.pop_back();
        }
        auto& current = entry_url() ? account.endpoint : account.username;
        if (value != current) {
            std::fill(account.password.begin(), account.password.end(), '\0');
            account.password.clear();
            account.changed = true;
            current = std::move(value);
        }
        break;
    }
    default:
        account.changed = account.changed || !value.empty();
        account.password = value;
    }
    entry = {};
    draw_sync_settings(); overlay();
}

}
