#include "app_impl.h"

namespace pico_page {

std::string ReaderApp::Impl::load_update_state() {
    update_state = {};
    update_fresh = false;
    update_cache_hash.reset();
    std::string cached;
    if (!update_layout_supported || !card_available ||
        store.load_cache(update::state_cache, update::state_limit, cached) != StoreStatus::Ok) return {};
    update_cache_hash = std::hash<std::string>{}(cached);
    if (!update::decode_state(cached, update_state)) return {};
    const auto from = std::exchange(update_state.pending_from, {});
    auto to = std::exchange(update_state.pending_to, {});
    if (to.empty() || (running_version != from && running_version != to) ||
        (update_state.manifest && update_state.manifest->version != to)) return {};
    const auto order = update::compare_versions(to, from);
    if (!order || update::development_build(to) || (*order <= 0 && !update::development_build(from))) return {};
    return to;
}

bool ReaderApp::Impl::save_update_state() {
    if (!card_available) return false;
    {
        std::string cached;
        const auto status = store.load_cache(update::state_cache, update::state_limit, cached);
        if (status == StoreStatus::Ok) {
            if (std::hash<std::string>{}(cached) != update_cache_hash) return false;
        } else if (status != StoreStatus::Missing || update_cache_hash) return false;
    }
    const auto encoded = update::encode_state(update_state);
    if (encoded.empty()) return false;
    FilePublication publication;
    const auto status = store.save_cache(update::state_cache, encoded, {}, {}, &publication);
    if (publication == FilePublication::Removed) update_cache_hash.reset();
    if (publication == FilePublication::Renamed) update_cache_hash = std::hash<std::string>{}(encoded);
    return status == StoreStatus::Ok;
}

void ReaderApp::Impl::layout_notes(const update::Manifest* manifest, int first_top) {
    if (!note_lines.empty() && note_layout_language == settings.language && note_layout_first_top == first_top) return;
    note_layout_language = settings.language;
    note_layout_first_top = first_top;
    note_page = 0;
    note_lines.clear(); note_starts.clear();
    const auto* notes = manifest ? &update::select_release_notes(*manifest, settings.language) : nullptr;
    auto blocks = notes ? update::parse_notes(notes->markdown) : std::vector<update::NoteBlock>{};
    if (blocks.empty()) blocks.push_back({update::NoteBlock::Kind::Text, {{tr("这一版没有附更新说明。"), false}}});
    if (notes && notes->truncated) blocks.push_back({update::NoteBlock::Kind::Text, {{tr("日志过长，后面的内容未显示。"), false}}});
    for (const auto& block : blocks) {
        const bool heading = block.kind == update::NoteBlock::Kind::Heading;
        const bool item = block.kind == update::NoteBlock::Kind::Item;
        NoteLine line{{}, {}, 28, item ? 28 : 0, heading ? 28 : 8, item, heading, 0};
        ui.set_pixel_size(line.size);
        std::u32string scalars;
        std::vector<bool> bold;
        for (const auto& span : block.spans)
            for (auto scalar : decode_utf8(span.text)) { scalars.push_back(scalar); bold.push_back(heading || span.bold); }
        const int width = 612 - line.indent;
        const auto first = note_lines.size();
        int used = 0;
        for (std::size_t i = 0; i < scalars.size(); ++i) {
            const int advance = ui.advance(scalars[i]), run = run_width(ui, scalars, i);
            const bool closing = std::u32string_view(U"，。、；：！？）」』”’》").find(scalars[i]) != std::u32string_view::npos;
            if (used && !closing && (used + advance > width || (run <= width && used + run > width))) {
                const NoteLine next{{}, {}, line.size, line.indent, line.gap, false, line.heading, 0};
                note_lines.push_back(std::exchange(line, next));
                used = 0;
            }
            if (!used && note_lines.size() > first && scalars[i] == U' ') continue;
            line.text.push_back(scalars[i]); line.bold.push_back(bold[i]);
            used += advance;
        }
        note_lines.push_back(std::move(line));
        note_lines[first].block_rows = note_lines.size() - first;
    }
    int y = first_top;
    note_starts.push_back(0);
    for (std::size_t i = 0; i < note_lines.size(); ++i) {
        const auto& line = note_lines[i];
        const int height = note_line_height(line);
        const auto after = i + line.block_rows;
        const int block = static_cast<int>(line.block_rows) * height + (line.heading && after < note_lines.size()
            ? note_lines[after].gap + note_line_height(note_lines[after]) : 0);
        const bool top = i == note_starts.back();
        const int gap = line.block_rows && !top ? line.gap : 0;
        if (!top && y + gap + (line.block_rows && block <= notes_bottom - notes_top ? block : height) > notes_bottom) {
            note_starts.push_back(i);
            y = notes_top;
        } else y += gap;
        y += height;
    }
}

void ReaderApp::Impl::draw_update_home(update::Offer offer) {
    const auto& manifest = update_state.manifest;
    header(tr("固件更新"), Back, tr("设置"));
    std::string problem;
    const bool networks = !wifi_targets(problem).networks.empty();
    const bool enabled = wifi_enabled(), connectable = networks && enabled;
    const auto check = [&](const char* title) {
        return connectable ? ActionButton{UpdateCheck, title}
                           : ActionButton{WifiSettings, enabled ? tr("先设置 Wi-Fi") : tr("先打开 Wi-Fi")};
    };
    const auto current_label = std::string(update::development_build(running_version) ? tr("当前版本 · 开发构建") : tr("当前版本"));
    const bool nothing_offered = !manifest || offer == update::Offer::Current || offer == update::Offer::Skipped;
    if (update_check.stage != CheckStage::None && nothing_offered) {
        label(current_label + " " + running_version, page_left, 140, 24, page_width, muted);
        int y = headline(tr("这次没有检查成功"), 176) + 24;
        y += paragraph(update_check.body, y) + 32;
        const bool wifi = update_check.stage == CheckStage::Wifi, server = update_check.stage == CheckStage::Server;
        const auto shown = [&](CheckStage stage, const std::string& passed) {
            if (stage == update_check.stage) return update_check.note.empty() ? std::string(tr("未连接")) : update_check.note;
            return stage < update_check.stage ? passed : std::string(tr("未进行"));
        };
        y = rows(y, {{0, "Wi-Fi", "", shown(CheckStage::Wifi, update_check.ssid.empty() ? std::string(tr("已连接")) : update_check.ssid)},
                     {0, tr("互联网"), "", shown(CheckStage::Internet, tr("正常"))},
                     {0, tr("更新服务器"), "", shown(CheckStage::Server, tr("正常"))}}) + 28;
        if (manifest) {
            const auto at = update_checked_at();
            y = note(trf("上次成功检查{time} · 服务器版本 {version}", {{"time", at.empty() ? tr("时间未知") : " " + at}, {"version", manifest->version}}), y) + 12;
        }
        if (update_notice != update_check.body) paragraph(update_notice, y, 24);
        if (!connectable) action(check(tr("检查更新")));
        else if (wifi) actions({UpdateCheck, tr("重新检查")}, {WifiSettings, tr("Wi-Fi 设置")});
        else actions(server ? ActionButton{Back, tr("稍后")} : ActionButton{WifiSettings, tr("Wi-Fi 设置")},
                     {UpdateCheck, tr("重新检查")});
        return;
    }
    if (nothing_offered) {
        subject(current_label, running_version);
        const bool checked_now = update_fresh && offer == update::Offer::Current;
        std::string state = !manifest ? tr("尚未检查更新") : offer == update::Offer::Skipped ? tr("没有可安装的更新")
            : checked_now ? tr("已是最新版本") : tr("上次检查未发现新版本");
        if (manifest) {
            const auto at = update_checked_at();
            state += " · " + (checked_now && !at.empty() ? trf("检查于 {time}", {{"time", at}}) : update_checked());
        }
        int y = note(state, 252) + 12;
        if (offer == update::Offer::Skipped)
            y += paragraph(trf("已跳过 {version}。服务器发布更高的版本后可以更新。", {{"version", manifest->version}}), y) + 24;
        if (manifest && manifest->version == running_version) y = rows(y + 16, {{UpdateNotes, tr("本版更新日志")}});
        if (!update_notice.empty()) paragraph(update_notice, y + 28, 24);
        action(check(manifest ? tr("重新检查") : tr("检查更新")));
        return;
    }
    layout_notes(&*manifest, notes_first_top);
    int y = 0;
    const bool replaces_development = offer == update::Offer::Development;
    if (replaces_development) {
        subject(tr("当前版本 · 开发构建"), running_version);
        y = rows(276, {{0, tr("服务器版本"), "", manifest->version}, {UpdateNotes, tr("更新日志")}}) + 28;
        y += paragraph(tr("开发构建无法判断新旧。安装后会换成服务器上的发布版本，本机改动不保留。"), y) + 20;
    } else {
        subject(tr("新版本"), manifest->version);
        note(tr("当前 ") + running_version + (manifest->published_at.size() == 10 ? tr(" · 发布于 ") + manifest->published_at.substr(5) : "") +
             " · " + file_size(manifest->size), 252);
        constexpr int notes_row = 792;
        draw_note_lines(0, 332, notes_row - 48);
        y = rows(notes_row, {{UpdateNotes, tr("完整更新日志"), "",
            note_starts.size() > 1 ? trf("{count} 屏", {{"count", std::to_string(note_starts.size())}}) : std::string()}}) + 28;
    }
    const auto reason = offer == update::Offer::TooLarge ? trf("新固件 {size}，超过固件分区容量 {capacity}，无法安装。", {{"size", file_size(manifest->size)}, {"capacity", file_size(update::slot_bytes)}})
        : offer == update::Offer::OlderSchema ? std::string(tr("这个版本写入的数据格式比本机旧，不能安装。")) : update_block();
    const auto shown = update_notice.empty() ? reason : update_notice;
    if (!shown.empty()) paragraph(shown, y, 24);
    const auto install = update_install_action(offer);
    actions(check(tr("重新检查")), install, replaces_development ? Emphasis::None : Emphasis::Right);
    if (!install.enabled && update_installable(offer))
        hits.push_back({second_column, action_top, column_width, action_height, UpdateStart});
}

void ReaderApp::Impl::draw_update() {
    view = View::Update;
    if (!update_layout_supported) {
        hits.clear(); canvas.clear();
        header(tr("固件更新"), Back, tr("设置"));
        label(std::string(tr("当前版本")) + " " + running_version, page_left, 140, 24, page_width, muted);
        const int bottom = headline(tr("需要用电脑重装"), 176);
        paragraph(tr("当前分区布局无法使用联网更新。请备份 TF 卡，并用电脑访问 picopage.wulu.zone/install/ 完整重装固件。"), bottom + 24);
        return;
    }
    const auto& manifest = update_state.manifest;
    const auto offer = update_offer();
    if (update_page == UpdatePage::RecordFailed || update_page == UpdatePage::SkipFailed) {
        const bool skip = update_page == UpdatePage::SkipFailed;
        sheet(tr("更新记录未保存"), {skip
            ? tr("无法在 TF 卡上保存跳过的版本。下次开机可能再次提示。")
            : tr("无法清除 TF 卡上的安装记录。下次开机可能再次提示。")});
        actions({UpdateLater, tr("回到书库")}, {skip ? UpdateSkip : UpdateDismiss, tr("重试")});
        return;
    }
    if (update_page == UpdatePage::Result && running_version != update_to) {
        sheet(tr("无法确认更新结果"),
              {trf("TF 卡记录的目标版本是 {target}，当前运行的是 {current}。", {{"target", update_to}, {"current", running_version}})});
        actions({UpdateDismiss, tr("不跳过")}, {UpdateSkip, tr("跳过此版本")});
        return;
    }
    if (!manifest && update_page != UpdatePage::Checking && update_page != UpdatePage::Result) update_page = UpdatePage::Home;
    if (update_page == UpdatePage::Home && update_ready && manifest && manifest->version == update_to && update_installable(offer))
        update_page = UpdatePage::Ready;
    hits.clear(); canvas.clear();
    const auto megabytes = [](std::uint32_t bytes) {
        char value[16];
        std::snprintf(value, sizeof(value), "%.1f", bytes / 1048576.0);
        return std::string(value);
    };
    const auto steps = [&](const char* download, const char* verify, const char* restart) {
        rows(368, {{0, tr("下载"), "", download}, {0, tr("校验"), "", verify}, {0, tr("重启"), "", restart}});
    };
    const auto note_action_top = [&] { return note_starts.size() > 1 ? paged_action_top : action_top; };
    switch (update_page) {
    case UpdatePage::Result: {
        header(tr("当前版本"), 0);
        constexpr int first_top = 276;
        layout_notes(manifest ? &*manifest : nullptr, first_top);
        if (!note_page) subject(tr("与 TF 卡记录的目标版本一致"), running_version);
        draw_note_lines(note_page, note_page ? 140 : first_top);
        action({UpdateDismiss, tr("回到书库")}, note_action_top());
        footer_bar("", note_page, note_starts.size());
        return;
    }
    case UpdatePage::Notes: {
        header(tr("更新日志"), Back, tr("固件更新"));
        layout_notes(&*manifest, notes_first_top);
        label(manifest->version + (manifest->published_at.empty() ? "" : tr(" · 发布于 ") + manifest->published_at) + " · " +
              update_stage(manifest->version), page_left, 140, 24, page_width, muted);
        draw_note_lines(note_page, notes_top);
        if (update_installable(offer)) {
            const auto install = update_install_action(offer);
            action(install, note_action_top());
            if (!install.enabled) hits.push_back({page_left, note_action_top(), page_width, action_height, UpdateStart});
        }
        footer_bar("", note_page, note_starts.size());
        return;
    }
    case UpdatePage::Checking: {
        header(tr("固件更新"), 0);
        subject(tr("当前版本"), running_version);
        const auto phase = wifi_status.phase;
        const bool linked = phase == WifiPhase::Connected || phase == WifiPhase::Clock || phase == WifiPhase::Request;
        const bool requesting = phase == WifiPhase::Request;
        note(update_cancelling ? tr("正在取消") : tr("正在检查"), 252);
        const auto connected = wifi_status.ssid.empty() ? std::string(tr("已连接"))
            : trf("已连接{network}", {{"network", quoted_name(wifi_status.ssid)}});
        rows(324, {{0, "Wi-Fi", "", linked ? connected : std::string(tr("连接中…"))},
                   {0, tr("互联网"), "", requesting ? tr("正常") : linked ? tr("连接中…") : tr("等待")},
                   {0, tr("更新服务器"), "", requesting ? tr("读取中…") : tr("等待")}});
        action({UpdateCancel, update_cancelling ? tr("正在取消…") : tr("取消"), !update_cancelling});
        return;
    }
    case UpdatePage::Downloading: {
        header(tr("固件更新"), 0);
        const auto total = manifest->size, bytes = std::min(update_bytes, total);
        const int percent = static_cast<int>(100ull * bytes / total);
        const bool verifying = bytes >= total;
        subject_quantity(std::string(update_cancelling ? tr("正在取消") : verifying ? tr("正在校验") : tr("正在下载")) + " " + manifest->version,
                std::to_string(percent) + "%");
        progress_bar(page_left, 260, page_width, percent);
        note(megabytes(bytes) + " / " + file_size(total), 284);
        steps(verifying ? tr("完成") : tr("进行中"), verifying ? tr("进行中") : tr("等待"), tr("等待"));
        note(tr("下载期间不会休眠。可以取消，当前固件不受影响。"), 660);
        action({UpdateCancel, update_cancelling ? tr("正在取消…") : tr("取消下载"), !update_cancelling});
        return;
    }
    case UpdatePage::Failed: {
        header(tr("固件更新"), Back, tr("设置"));
        const char* title = tr("无法写入固件");
        std::string body = tr("设备无法写入更新分区。");
        switch (update_failure) {
        case UpdateFailure::Link: title = tr("没有连上 Wi-Fi"); body = update_notice; break;
        case UpdateFailure::Internet: title = tr("无法开始下载"); body = trf("已连接 Wi-Fi，但{error}。请确认这个网络可以上网。", {{"error", update_notice}}); break;
        case UpdateFailure::Network:
            if (update_bytes) { title = tr("下载中断"); body = trf("下载到 {size} MiB 时连接中断或超时。", {{"size", megabytes(update_bytes)}}); }
            else { title = tr("无法开始下载"); body = tr("没有连上固件下载服务器。"); }
            break;
        case UpdateFailure::Server: title = tr("下载服务器返回错误"); body = tr("没有取得固件文件，稍后再试。"); break;
        case UpdateFailure::Mismatch: title = tr("校验没有通过"); body = tr("下载的文件与服务器公布的不一致，已丢弃。"); break;
        case UpdateFailure::TooLarge: title = tr("固件超出容量"); body = trf("新固件 {size}，超过固件分区容量 {capacity}，无法安装。", {{"size", file_size(manifest->size)}, {"capacity", file_size(update::slot_bytes)}}); break;
        case UpdateFailure::WrongImage: title = tr("固件不兼容"); body = tr("下载的固件与设备或更新信息不匹配。"); break;
        case UpdateFailure::Activation:
            title = tr("无法切换启动分区");
            body = tr("未能启动安装，请重新下载后再试。");
            break;
        default: break;
        }
        const bool repeatable = update_failure != UpdateFailure::TooLarge && update_failure != UpdateFailure::WrongImage;
        label(std::string(tr("新版本")) + " " + manifest->version, page_left, 140, 24, page_width, muted);
        const int bottom = headline(title, 176);
        paragraph(trf("{error}仍在使用 {version}。", {{"error", body}, {"version", running_version}}), bottom + 24);
        if (repeatable) actions({UpdateLater, tr("稍后")}, {UpdateRetry, tr("重新下载")});
        else action({UpdateLater, tr("返回")});
        return;
    }
    case UpdatePage::Ready: {
        header(tr("固件更新"), 0);
        subject(tr("已下载并校验"), update_to);
        progress_bar(page_left, 260, page_width, 100);
        if (manifest) note(megabytes(manifest->size) + " / " + file_size(manifest->size), 284);
        steps(tr("完成"), tr("完成"), tr("等待"));
        const int bottom = note(tr("重启期间不要断电。重启前保存阅读位置，新固件启动后回到书库。"), 660) + 12;
        if (update_notice.empty()) note(tr("选「稍后」回到设置。设备关机或重启后需要重新下载。"), bottom);
        else paragraph(update_notice, bottom, 24);
        actions({UpdateLater, tr("稍后")}, {UpdateRestart, tr("重启并安装")});
        return;
    }
    default:
        draw_update_home(offer);
        if (update_page != UpdatePage::Schema) return;
        const bool progress = manifest->progress_schema > update::progress_schema;
        const bool config = manifest->config_schema > update::config_schema;
        sheet(progress && config ? tr("阅读进度和设置格式会变化") : progress ? tr("阅读进度格式会变化") : tr("设置文件格式会变化"),
              {trf("新版本按新格式保存。之后如果回到 {version}，新格式的{data}不会显示。", {{"version", running_version}, {"data", progress && config ? tr("阅读进度和设置") : progress ? tr("阅读进度") : tr("设置")}})},
              tr("详见本版更新日志的「兼容性」一节。"));
        actions({UpdateCancel, tr("取消")}, {UpdateConfirm, tr("我知道了，安装")});
    }
}

void ReaderApp::Impl::update_begin(UpdateOperation::Kind kind) {
    if (!update_layout_supported) return;
    std::string problem;
    auto targets = wifi_targets(problem);
    update_notice.clear();
    if (!wifi_enabled()) update_notice = tr("Wi-Fi 已关闭。请先在 Wi-Fi 设置中打开。");
    else if (active_network || portal_live || wifi_worker) update_notice = tr("请先结束当前任务。");
    else if (targets.networks.empty()) update_notice = problem;
    if (!update_notice.empty()) update_page = UpdatePage::Home;
    else {
        const bool download = kind == UpdateOperation::Kind::Download;
        update_hold = std::make_shared<std::atomic_bool>(false);
        update_request_id = ++update_sequence;
        UpdateOperation operation{kind, update_request_id, update::manifest_url, 0, {}, {}, std::move(targets), update_hold};
        if (download) {
            const auto& manifest = *update_state.manifest;
            operation.url = manifest.url; operation.size = manifest.size;
            operation.sha256 = manifest.sha256; operation.version = manifest.version;
            update_ready = false;
        }
        update_request = std::move(operation);
        update_cancelling = false; update_bytes = 0; update_step = 0;
        update_page = download ? UpdatePage::Downloading : UpdatePage::Checking;
    }
    draw_update(); overlay();
}

void ReaderApp::Impl::update_complete(std::uint64_t id, UpdateFailure failure, int status, const std::string& body, const std::string& detail,
                     LinkFailure link, const std::string& ssid) {
    if (!id || id != update_worker_id) return;
    update_worker_id = 0;
    const bool cancelled = std::exchange(update_cancelling, false) || failure == UpdateFailure::Cancelled || id != update_request_id;
    const bool download = update_page == UpdatePage::Downloading;
    const bool confirming = std::exchange(update_confirming, false);
    update_request_id = 0;
    network::release(update_hold);
    if (view != View::Update || (update_page != UpdatePage::Downloading && update_page != UpdatePage::Checking)) {
        if (update_page == UpdatePage::Downloading || update_page == UpdatePage::Checking) update_page = UpdatePage::Home;
        return;
    }
    update_notice.clear();
    update_page = UpdatePage::Home;
    if (cancelled) update_notice = download ? tr("已取消下载，当前固件没有变化。") : "";
    else if (failure == UpdateFailure::WrongLayout) update_layout_supported = false;
    else if (download && failure == UpdateFailure::None) {
        update_ready = true;
        update_to = update_state.manifest->version;
        update_page = UpdatePage::Ready;
    } else if (download) {
        update_failure = failure;
        update_notice = detail;
        update_page = UpdatePage::Failed;
    } else {
        update::Manifest manifest;
        std::string problem;
        update_check = {};
        if (failure == UpdateFailure::Link) {
            std::string ignored;
            const auto targets = wifi_targets(ignored).networks;
            const auto absent = targets.size() > 1 ? trf("已保存 {count} 个网络，附近一个也没找到。", {{"count", std::to_string(targets.size())}})
                                : targets.size() == 1 ? trf("附近没有找到「{network}」。", {{"network", targets.front().ssid}}) : std::string();
            update_check = {CheckStage::Wifi, "",
                link == LinkFailure::NotNearby ? tr("附近没有") : link == LinkFailure::Password ? tr("密码错误") : "",
                link == LinkFailure::NotNearby && !absent.empty() ? trf("{error}可以换个位置再试，或者添加新的网络。", {{"error", absent}}) : detail};
        } else if (failure == UpdateFailure::Internet) {
            update_check = {CheckStage::Internet, ssid, tr("失败"), trf("已连接{network}，但{error}。请确认这个网络可以上网，稍后再试。", {{"network", ssid.empty() ? std::string("Wi-Fi") : quoted_name(ssid)}, {"error", detail}})};
        } else if (failure != UpdateFailure::None || status != 200 || !update::parse_manifest(body, manifest, problem)) {
            update_check = {CheckStage::Server, ssid,
                failure != UpdateFailure::None ? tr("连接失败") : status != 200 ? "HTTP " + std::to_string(status) : tr("内容无效"),
                failure != UpdateFailure::None ? tr("已连接互联网，但无法连接更新服务器。稍后再试。")
                : status == 404 ? tr("更新服务器上还没有发布固件。")
                : status != 200 ? trf("更新服务器返回 HTTP {status}，暂时无法检查。稍后再试。", {{"status", std::to_string(status)}})
                : tr("更新服务器返回的内容无法识别。稍后再试。")};
        }
        if (update_check.stage != CheckStage::None) update_notice = update_check.body;
        else {
            const auto later = update::compare_versions(manifest.version, update_state.skipped);
            if (later && *later > 0) update_state.skipped.clear();
            const auto now = static_cast<std::int64_t>(std::time(nullptr));
            const auto& shown = update_state.manifest;
            const bool same = shown && shown->version == manifest.version && shown->sha256 == manifest.sha256 &&
                              shown->url == manifest.url && shown->size == manifest.size;
            update_state.manifest = std::move(manifest);
            update_fresh = true;
            update_state.checked_at = now >= provision::clock_floor ? now : 0;
            note_lines.clear(); note_page = 0;
            if (!save_update_state()) update_notice = tr("检查结果没有写入 TF 卡，下次需要重新检查。");
            if (confirming && !same) update_notice = tr("更新信息有变化，请确认后再安装。");
            const auto offer = update_offer();
            if (confirming && same && update_installable(offer) && update_block().empty()) {
                if (!update::requires_schema_confirmation(*update_state.manifest)) { update_begin(UpdateOperation::Kind::Download); return; }
                update_page = UpdatePage::Schema;
            }
        }
    }
    if (!display.busy()) { draw_update(); overlay(); }
}

bool ReaderApp::Impl::update_control(int id) {
    const auto offer = update_offer();
    const bool startable = update_installable(offer) && update_block().empty() && !update_waiting();
    switch (id) {
    case UpdateCheck:
        if (update_page == UpdatePage::Home && !update_waiting()) update_begin(UpdateOperation::Kind::Check);
        return true;
    case UpdateNotes:
        if (update_page != UpdatePage::Home || !update_state.manifest) return true;
        notes_return = update_page; update_page = UpdatePage::Notes; note_page = 0;
        break;
    case UpdateStart:
        if ((update_page != UpdatePage::Home && update_page != UpdatePage::Notes) || !update_installable(offer) ||
            update_waiting()) return true;
        if (!startable) break;
        if (!update_fresh) {
            std::string problem;
            if (!wifi_enabled() || wifi_targets(problem).networks.empty()) {
                control(WifiSettings);
                return true;
            }
            update_begin(UpdateOperation::Kind::Check);
            update_confirming = update_waiting();
            return true;
        }
        if (!update::requires_schema_confirmation(*update_state.manifest)) { update_begin(UpdateOperation::Kind::Download); return true; }
        update_page = UpdatePage::Schema;
        break;
    case UpdateConfirm:
        if (update_page == UpdatePage::Schema && startable && update_fresh) update_begin(UpdateOperation::Kind::Download);
        return true;
    case UpdateRetry:
        if (update_page != UpdatePage::Failed) return true;
        update_page = UpdatePage::Home; update_notice.clear();
        if (startable && update_fresh) { update_begin(UpdateOperation::Kind::Download); return true; }
        break;
    case UpdateCancel:
        if (update_page == UpdatePage::Schema) update_page = UpdatePage::Home;
        else if (update_page == UpdatePage::Checking || update_page == UpdatePage::Downloading) update_cancel();
        else return true;
        break;
    case UpdateRestart:
        if (!update_layout_supported || update_page != UpdatePage::Ready || !update_ready) return true;
        update_notice = update_battery_block();
        if (!update_notice.empty()) break;
        power_selected = PowerAction::Restart;
        power_request = {PowerAction::Restart, false, true};
        return true;
    case UpdateLater:
    case UpdateSkip:
    case UpdateDismiss: {
        if (id == UpdateLater) {
            if (update_page == UpdatePage::Failed) { update_page = UpdatePage::Home; update_notice.clear(); break; }
            if (update_page == UpdatePage::Ready) { update_notice.clear(); draw_settings(); overlay(); return true; }
            if (update_page != UpdatePage::RecordFailed && update_page != UpdatePage::SkipFailed) return true;
        } else {
            const bool skip = id == UpdateSkip;
            const auto failed_page = skip ? UpdatePage::SkipFailed : UpdatePage::RecordFailed;
            if (update_page != UpdatePage::Result && update_page != failed_page) return true;
            const auto previous_skip = update_state.skipped;
            if (skip) update_state.skipped = update_to;
            if (!save_update_state()) {
                update_state.skipped = previous_skip;
                update_page = failed_page;
                break;
            }
        }
        update_page = UpdatePage::Home;
        note_lines.clear(); note_page = 0;
        draw_library(); overlay();
        return true;
    }
    case Prev:
    case Next:
        if (update_page != UpdatePage::Notes && (update_page != UpdatePage::Result || running_version != update_to)) return true;
        if (id == Prev && note_page) --note_page;
        else if (id == Next && note_page + 1 < note_starts.size()) ++note_page;
        else return true;
        break;
    default:
        return false;
    }
    draw_update(); overlay();
    return true;
}

}
