#include "app_impl.h"

namespace pico_page {

void ReaderApp::Impl::transfer_icon(bool wifi, int x, int y) {
    if (!wifi) {
        stroke({{x + 0.f, y + 28.f}, {x + 12.f, y + 28.f}});
        stroke({{x + 34.f, y + 20.f}, {x + 46.f, y + 20.f}, {x + 46.f, y + 36.f}, {x + 34.f, y + 36.f}});
        outline(x + 12, y + 15, 23, 26);
        return;
    }
    const float center_x = x + 24.f, center_y = y + 48.f;
    for (int row = 0; row < 56; ++row)
        for (int column = 0; column < 48; ++column) {
            const float dx = x + column + .5f - center_x, dy = y + row + .5f - center_y;
            if (dy > -std::abs(dx) * .9f) continue;
            const float distance = std::hypot(dx, dy);
            for (float radius : {13.f, 24.f, 35.f}) shade(x + column, y + row, 1.75f - std::abs(distance - radius), 1);
        }
    disc(center_x, center_y, 3.5f);
}

void ReaderApp::Impl::draw_import() {
    if (!bookmark_io_ready()) return;
    view = View::Import;
    hits.clear();
    canvas.clear();
    header(tr("传书"), Back, tr("书库"));
    const auto section = [&](bool wifi, int y, const std::string& title, const std::string& description) {
        transfer_icon(wifi, page_left, y);
        label(title, page_left + 68, y + 8, 32, page_width - 68, 1, true);
        return note(description, y + 76) + 24;
    };
    action({UsbStart, tr("开启 USB 传输")},
           section(false, 140, tr("用数据线"), tr("连接电脑，直接管理 TF 卡。传输时暂停阅读，退出时会重启。")));

    std::vector<provision::SavedWifi> networks;
    std::optional<provision::SavedWifi> pinned;
    std::string detail;
    const bool readable = provision::load_networks(root, networks, detail) &&
        provision::load_selected_network(root, pinned, detail);
    constexpr int wifi_top = 484;
    if (!wifi_enabled()) {
        action({WifiSettings, tr("Wi-Fi 设置")}, section(true, wifi_top, tr("用 Wi-Fi"), tr("Wi-Fi 已关闭。打开后可以传书和同步。")));
    } else {
        const bool saved = readable && !networks.empty();
        const int buttons_top = section(true, wifi_top, tr("用 Wi-Fi"), saved
            ? tr("手机扫码上传。经设备热点不需要路由器。") : tr("手机扫码上传，不需要路由器。"));
        int y = buttons_top + action_height;
        if (saved) {
            const auto* target = pinned ? &*pinned : networks.size() == 1 ? &networks.front() : nullptr;
            auto station = target ? trf("经{network}", {{"network", quoted_name(target->ssid)}}) : std::string(tr("经已保存的网络"));
            if (target && text_width(station, 28) > column_width - 24) station = tr("经已保存的网络");
            actions({WifiUpload, tr("经设备热点")}, {WifiUploadStation, station}, Emphasis::None, buttons_top);
        } else action({WifiUpload, tr("开启 Wi-Fi 传书")}, buttons_top);
        y = rows(y + 64, {{WifiSettings, tr("Wi-Fi 设置"), "", !readable ? std::string(tr("配置无效"))
            : networks.empty() ? std::string(tr("未添加网络")) : network_label()}});
        note(!readable ? tr("PicoPage/network.toml 无效") : saved ? tr("经已保存的网络传书时，手机也要连着同一个网络，传书时仍能上网。")
             : tr("添加网络后，传书时手机仍能上网。"), y + 16);
    }
    footer_bar(notice());
}

void ReaderApp::Impl::upload_summary(int y) {
    portal_summary_line = y;
    rule(y);
    if (portal_closing) { paragraph(tr("正在结束…"), y + 28, 24); return; }
    const bool receiving = portal.phase == PortalPhase::Receiving;
    if (portal.saved_books > 0) {
        label(receiving ? std::string(tr("正在接收 / 保存…"))
                        : trf("已保存 {count} 个文件", {{"count", std::to_string(portal.saved_books)}}), page_left, y + 28, 28, page_width, 1, true);
        note(std::string(tr("最近：")) + portal.latest_book + tr("。逐个结果见浏览器。"), y + 72);
        return;
    }
    const int bottom = y + 28 + paragraph(receiving ? tr("正在接收 / 保存…") : tr("等待手机上传。"), y + 28, 24);
    note(portal.network.empty() ? tr("iPhone 提示无互联网时，选择「不连接互联网使用」，再用浏览器打开上述地址。")
                                : tr("逐个结果见浏览器。结束后书库和字体列表会更新。"), bottom + 6);
}

void ReaderApp::Impl::draw_portal() {
    view = View::Portal;
    hits.clear();
    canvas.clear();
    const auto scheme = portal.url.find("://");
    const auto address = scheme == std::string::npos ? portal.url : portal.url.substr(scheme + 3);
    const bool ready = !portal.url.empty();
    int right = page_right;
    if (ready && !portal_closing) {
        const auto state = portal.network.empty() ? std::string(tr("设备热点已开启"))
            : trf("已连接{network}", {{"network", quoted_name(portal.network)}});
        const int width = std::min(text_width(state, 24), 340), left = page_right - 28 - width;
        header(tr("Wi-Fi 传书"), 0, "", left - 24);
        label(state, left, 36, 24, width, muted);
        chevron(page_right - 12, 52);
        hits.push_back({left - 24, 0, 684 - left + 24, 104, WifiSettings});
        right = left - 24;
    } else header(tr("Wi-Fi 传书"), 0, "", right);
    constexpr int code_size = 261;
    using Details = std::vector<std::pair<std::string, std::string>>;
    const Details page_details{{tr("或在浏览器输入"), address}, {tr("可上传"), tr("书籍、字体、锁屏图片")}};
    const auto code_beside_details = [&](int y, const std::string& code, const Details& details) {
        graphics::draw_qr(canvas, code, page_left, y, code_size);
        for (const auto& [name, value] : details) {
            label(name, second_column, y - 5, 20, column_width, muted);
            int size = 28;
            while (size > 20 && text_width(value, size) > column_width) size -= 2;
            label(value, second_column, y + 25, size, column_width);
            y += 88;
        }
    };
    if (!ready) {
        const int bottom = headline(portal_closing ? tr("正在结束…") : portal_station ? tr("正在连接已保存的 Wi-Fi…") : tr("正在开启设备热点…"), 140);
        if (portal_closing && portal.saved_books > 0)
            paragraph(trf("已保存 {count} 个文件", {{"count", std::to_string(portal.saved_books)}}), bottom + 24);
    } else if (!portal.network.empty()) {
        const int bottom = headline(tr("用手机扫码打开传书页"), 140);
        const int code_top = note(trf("手机或电脑需连着「{network}」。", {{"network", portal.network}}), bottom + 12) + 48;
        code_beside_details(code_top, portal.url, page_details);
        upload_summary(code_top + code_size + 48);
    } else {
        const auto step_title = [&](int y, const char* number, const char* title) {
            label(number, page_left, y, 28, 24, muted);
            label(title, page_left + 36, y, 28, page_width - 36, 1, true);
        };
        constexpr int code_offset = 72, second_step = 140 + code_offset + code_size + 48;
        code_beside_details(140 + code_offset, provision::wifi_qr({portal.access_ssid, portal.access_password}),
                            {{tr("热点名称"), portal.access_ssid}, {tr("密码"), portal.access_password}});
        step_title(140, "1", tr("扫码连接设备热点"));
        code_beside_details(second_step + code_offset, portal.url, page_details);
        step_title(second_step, "2", tr("连接后扫码打开传书页"));
        upload_summary(second_step + code_offset + code_size + 40);
    }
    if (!portal_closing) action({PortalStop, ready ? tr("结束传书") : tr("取消")});
}

void ReaderApp::Impl::draw_usb() {
    view = View::UsbTransfer;
    hits.clear();
    canvas.clear();
    header(tr("USB 文件传输"), 0);
    const bool preparing = !usb_active && message == tr("正在准备 USB 文件传输。");
    int y = headline(preparing ? message.c_str() : usb_active ? tr("传输已开启") : tr("传输未开启"), 140) + 24;
    if (usb_active) {
        y += paragraph(tr("用数据线连接电脑后，TF 卡会显示为可移动磁盘。传输期间设备暂停阅读和同步。"), y) + 16;
        y += paragraph(tr("电脑显示磁盘通常需要 10 至 15 秒，卡越大等得越久。"), y) + 16;
        y += paragraph(tr("完成后先在电脑上安全弹出，再退出并重启。"), y) + 24;
    }
    if (!message.empty() && !preparing) y += paragraph(message, y, usb_active ? 24 : 28) + 12;
    if (statistics_lost_on_handoff) paragraph(tr("部分阅读时长未保存"), y, 24);
    if (!usb_active && !preparing) { action({UsbExitConfirm, tr("退出并重启")}); return; }
    if (!usb_confirm) { action({UsbExit, tr("退出传输")}); return; }
    sheet(tr("退出 USB 传输？"), {tr("请先在电脑上安全弹出设备。确认后设备会重启，并回到书库。")});
    actions({UsbCancel, tr("取消")}, {UsbExitConfirm, tr("退出并重启")});
}

}
