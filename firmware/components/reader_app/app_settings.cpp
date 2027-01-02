#include "app_impl.h"
#include "clock_panel.h"

namespace pico_page {

void ReaderApp::Impl::load_library_font(const std::string& path) {
    if (controlled_storage && !body_font_reload && body.valid() && !font_fallback && effective_font == path && effective_weight == "regular") {
        library_font.close();
        library_font_path = path; library_uses_body = true; library_font_reload = false;
        return;
    }
    if (library_font_path == path && controlled_storage && !library_font_reload && !library_uses_body &&
        !library_font.has_io_error()) return;
    library_uses_body = false; library_font_reload = false;
    library_font_path = path;
    if (!library_font.open(root + "/" + path)) library_font.close();
}

bool ReaderApp::Impl::open_body_file(const std::string& path) {
    if (!body.open(path)) return false;
    body.cache_reading_tables([](std::size_t bytes) {
#ifdef ESP_PLATFORM
        return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= bytes + 1536U * 1024 &&
               heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= bytes;
#else
        static_cast<void>(bytes);
        return true;
#endif
    });
    return true;
}

void ReaderApp::Impl::load_fonts(const ReaderSettings *preview) {
    const auto &selected = preview ? *preview : settings;
    const bool author_weight = selected.original_epub && !txt_name(book_path);
    const std::string weight = author_weight ? "regular" : selected.font_weight;
    const auto resolved = author_weight ? selected.font : weight_font(selected);
    weight_unavailable = weight == "light" && !light_available(selected);
    const auto tag = weight == "bold" ? "-Bold." : weight == "medium" ? "-Medium." : weight == "light" ? "-Light." : "-Regular.";
    const bool native_weight = resolved.find(tag) != std::string::npos;
    const bool weighted_base = resolved.find("-Bold.") != std::string::npos || resolved.find("-Medium.") != std::string::npos || resolved.find("-Light.") != std::string::npos;
    weight_unavailable = weight_unavailable || (weight != "regular" && !native_weight && weighted_base);
    body.set_synthetic_weight(native_weight || weight_unavailable ? 0 : weight == "bold" ? 2 : weight == "medium" ? 1 : 0);
    if (!body_font_reload && effective_font == resolved && body.valid() && controlled_storage) {
        if (effective_weight != weight) { clear_body_cache(); clear_prefetch(); }
        effective_weight = weight;
        if (!library_font_path.empty()) load_library_font(library_font_path);
        return;
    }
    const bool replacing_failed_font = !preview && has_book() && !body_font_reload && !effective_font.empty() && !body.valid();
    clear_body_cache();
    clear_prefetch();
    font_identity.clear();
    font_scan.reset();
    font_fallback = false;
    builtin_body = false;
    if (!open_body_file(root + "/" + resolved)) {
        if (!open_body_file(root + "/Fonts/LXGWWenKai-Regular.ttf")) {
            body.open_fallback();
            builtin_body = true;
        }
        font_fallback = true;
    }
    effective_font = resolved; body_font_reload = false;
    effective_weight = weight;
    if (replacing_failed_font) {
        clear_page_history();
        reset_pages();
    }
    if (!library_font_path.empty()) load_library_font(library_font_path);
}

void ReaderApp::Impl::draw_font_picker() {
    canvas.fill_rect(0, panel_top, 684, 1216 - panel_top, 15);
    rule(panel_top, 1, 0, 684);
    panel_title(tr("排版"), tr("选择字体"), trf("共 {count} 款", {{"count", std::to_string(fonts.size())}}), FontCancel);
    const auto pages = std::max<std::size_t>(1, (fonts.size() + fonts_per_screen - 1) / fonts_per_screen);
    font_picker_page = std::min(font_picker_page, pages - 1);
    std::vector<Choice> shown;
    const auto begin = font_picker_page * fonts_per_screen;
    for (auto index = begin; index < std::min(fonts.size(), begin + fonts_per_screen); ++index) {
        const auto& path = fonts[index];
        auto name = font_name(path);
        if (name != basename(path)) {
            if (path.find("-Light.") != std::string::npos) name += tr(" · 细");
            else if (path.find("-Medium.") != std::string::npos) name += tr(" · 中粗");
            else if (path.find("-Bold.") != std::string::npos) name += tr(" · 粗");
        }
        shown.push_back({FontEntryBase + static_cast<int>(index), std::move(name), "", path == draft.font});
    }
    choices(panel_list_top, shown, 86);
    panel_pages(font_picker_page, pages, 1006, 72);
    const bool usable = !font_fallback && !weight_unavailable;
    actions({FontCancel, tr("取消")}, {FontAccept, tr("选用此字体"), usable});
}

void ReaderApp::Impl::font_picker_control(int id) {
    if (id == FontCancel || id == Back) cancel_font_picker();
    else if (id == FontAccept) {
        if (font_fallback || weight_unavailable) return;
        font_picker_open = false;
        draw_typography();
    } else if (id == Prev || id == Next) {
        const auto pages = (fonts.size() + fonts_per_screen - 1) / fonts_per_screen;
        if (id == Prev && font_picker_page) --font_picker_page;
        else if (id == Next && font_picker_page + 1 < pages) ++font_picker_page;
        else return;
        hits.clear();
        draw_font_picker();
    } else if (id >= FontEntryBase && id < FontAccept) {
        const auto index = static_cast<std::size_t>(id - FontEntryBase);
        if (index >= fonts.size() || draft.font == fonts[index]) return;
        draft.font = fonts[index];
        draft.font_weight = "regular";
        reset_overrides = false;
        draw_typography();
    } else return;
    overlay();
}


void ReaderApp::Impl::prepare_typography_preview() {
    typography_preview.reset();
    typography_preview_failed = false;
    const bool reload = async_content && !confirmed_page_loaded();
    if (!reload && draft.original_epub == settings.original_epub) { draw_typography(); return; }

    Anchor anchor;
    auto preview_index = chapter_index;
    if (reload) {
        const auto record = session.visible_record() ? session.visible_record() : session.saved_record();
        if (record) anchor = record->anchor;
        typography_preview_failed = !record || !document.chapter_index_for(anchor.resource, preview_index);
    } else typography_preview_failed = !chapter.anchor_at(static_cast<std::uint32_t>(offset), anchor);
    if (typography_preview_failed) {
        draw_typography(false);
        return;
    }
    if (!async_content) {
        Chapter preview;
        std::uint32_t position = 0;
        std::string detail;
        TypographyPreview prepared;
        prepared.chapter_index = preview_index;
        const auto holds = [&](const Chapter& candidate) { return candidate.offset_for(anchor, position); };
        if (find_content(store, document, chapter_index, preview, detail,
                         draft.original_epub ? ChapterLoad::Original : ChapterLoad::Reading, holds, {}, &prepared.cache)) {
            prepared.fonts = prepare_embedded_fonts(store, document, preview, prepared.fonts_stable);
            prepared.chapter = std::move(preview);
            typography_preview = std::move(prepared);
            typography_preview_offset = position;
        } else typography_preview_failed = true;
        draw_typography();
        return;
    }
    auto reader = std::move(chapter_session);
    const auto reader_bytes = chapter_stream_bytes;
    abandon_content();
    yield_counting_session();
    release_counting();
    chapter_session = reader ? std::move(reader) : std::make_shared<ChapterSession>();
    chapter_stream_bytes = reader_bytes;
    ContentJob::Request request;
    request.kind = ContentJob::Kind::Chapter; request.target = ContentJob::Target::Anchor;
    request.root = root; request.path = root + "/" + book_path; request.identity = document.metadata();
    request.book_index = verified_reader_index();
    request.chapter = preview_index; request.anchor = std::move(anchor);
    request.chapter_session = chapter_session;
    request.layout.original_epub = draft.original_epub; request.preview = true;
    request.generation = foreground_generation;
    pending_content = std::move(request);
    loading(tr("正在准备排版预览…"));
    clear_body_cache();
    release_cover_images();
    trim_glyph_caches_for_free_memory(2U * 1024 * 1024);
}

void ReaderApp::Impl::draw_typography(bool prepare_images) {
    view = View::Typography;
    hits.clear();
    canvas.clear();
    load_fonts(&draft);
    const auto spec = reading_layout(draft, link_return.has_value());
    const bool mode_changed = draft.original_epub != settings.original_epub;
    const bool preview_ready = !typography_preview_failed && (!mode_changed || typography_preview.has_value());
    const Chapter& source = typography_preview ? typography_preview->chapter : chapter;
    auto start = typography_preview ? typography_preview_offset : offset;
    if (preview_ready && spec.original_epub) start = restore_readable_offset(source, start);
    const bool reuse_body = preview_ready && !typography_preview && body_reusable(start, spec);
    const auto preview = reuse_body ? page : !preview_ready ? graphics::Page{} : plan_page(source, start, spec);
    bool valid_preview = preview_ready && preview.error.empty() && preview.end > preview.start;
    if (reuse_body) {
        canvas = *body_canvas;
    } else if (!preview_ready) {
        text(typography_preview_failed ? tr("排版预览无法准备") : tr("排版预览尚未就绪"), 36, 96, 28);
    } else if (!prepare_images && !preview.images.empty()) {
        text(tr("预览暂不可用"), 36, 96, 28);
    } else if (async_content && !image_prepared && preview.error.empty() && !preview.images.empty()) {
        begin_image(start, preview, true);
        label_center(tr("正在准备图片…"), page_left, 140, page_width, 26, muted);
        loading_cancel = {};
        if (!font_picker_open) {
            button(Dismiss, tr("取消"), 262, 206, 160, 64, false, 24);
            loading_cancel = hits.back();
        }
    } else {
        valid_preview = valid_preview && draw_page_content(preview, spec, false, &fonts_for(source));
        if (!valid_preview) text(tr("预览暂不可用"), 36, 96, 28);
    }
    const auto preview_notice = font_fallback ? tr("所选字体不可用，预览使用替代字体。")
        : weight_unavailable ? tr(kWeightUnavailableNotice)
        : preview_ready && spec.original_epub && source.author_style_fallback ? tr("原书样式不可用，本段使用基本排版") : "";
    const int preview_bottom = *preview_notice ? panel_top - 56 : panel_top;
    for (const auto& line : preview.lines)
        if (line.top < preview_bottom && line.bottom > preview_bottom)
            canvas.fill_rect(0, line.top, 684, preview_bottom - line.top, 15);
    canvas.fill_rect(0, preview_bottom, 684, 1216 - preview_bottom, 15);
    if (*preview_notice) label(preview_notice, page_left, panel_top - 46, 24, page_width, muted);
    if (font_picker_open) { draw_font_picker(); return; }

    const bool changed = typography_changed(), txt = txt_name(book_path);
    rule(panel_top, 1, 0, 684);
    constexpr int status_top = 420, status_hit_top = panel_top + 2, status_height = 76;
    int right = page_right;
    const auto text_action = [&](int id, const std::string& title) {
        const int width = text_width(title, 24), left = right - width;
        label(title, left, status_top, 24, width);
        const int hit_right = right == page_right ? 684 : right + 18;
        hits.push_back({left - 18, status_hit_top, hit_right - left + 18, status_height, id});
        right = left - 36;
    };
    if (changed) text_action(Back, tr("放弃修改"));
    text_action(Defaults, tr("恢复默认"));
    label(changed ? tr("预览 · 尚未应用") : tr("当前排版 · 此书"), page_left, status_top, 24, right - page_left, muted);

    constexpr int half = column_width, second = second_column, style_top = 478, style_height = 64;
    if (txt) {
        radio(TxtKeepLineBreaks, tr("保留换行"), page_left, style_top, half, style_height, !draft.txt_reflow);
        radio(TxtReflowParagraphs, tr("重排段落"), second, style_top, half, style_height, draft.txt_reflow);
    } else {
        radio(EpubLayoutOriginal, tr("原书排版"), page_left, style_top, half, style_height, draft.original_epub);
        radio(EpubLayoutUnified, tr("统一排版"), second, style_top, half, style_height, !draft.original_epub);
    }

    constexpr int cells_top = 556, cell_height = 100;
    const auto cell_frame = [&](int x, int row, int width, const std::string& name, bool ruled) {
        const int y = cells_top + row * cell_height;
        label(name, x, y + 10, 20, width, muted);
        if (ruled) rule(y + cell_height - 2, hairline, x, width);
        return y;
    };
    const auto step_cell = [&](int x, int row, const std::string& name, const std::string& value,
                               int less_id, int more_id, bool can_less, bool can_more, bool ruled = true) {
        const int y = cell_frame(x, row, half, name, ruled), middle = y + 68;
        step_glyph(false, x + 12, middle, can_less);
        step_glyph(true, x + half - 12, middle, can_more);
        label_center(value, x + 36, middle - 18, half - 72, 28);
        const int split = x + half / 2, hit_left = x == page_left ? 0 : x - 12, hit_right = x == page_left ? second - 12 : 684;
        if (can_less) hits.push_back({hit_left, y, split - hit_left, cell_height, less_id});
        if (can_more) hits.push_back({split, y, hit_right - split, cell_height, more_id});
    };
    const auto open_cell = [&](int x, int row, int width, int id, const std::string& name, const std::string& value,
                               bool ruled = true) {
        const int y = cell_frame(x, row, width, name, ruled), middle = y + 68;
        label(value, x, middle - 18, 28, width - 24);
        chevron(x + width - 12, middle);
        hits.push_back({x - 12, y, width + 24, cell_height, id});
    };
    const auto fullscreen = draft.fullscreen_reading ? tr("开") : tr("关");
    open_cell(page_left, 0, half, FontChoice, tr("字体"), font_name(draft.font));
    step_cell(second, 0, tr("字号"), std::to_string(draft.font_size_px) + " px", FontSizeLess, FontSizeMore,
              draft.font_size_px > font_size_px_range.minimum, draft.font_size_px < font_size_px_range.maximum);
    const auto margin_cell = [&](int x, int row) {
        step_cell(x, row, tr("页边距"), std::to_string(draft.margin_x_px) + " px", MarginLess, MarginMore,
                  draft.margin_x_px > margin_px_range.minimum, draft.margin_x_px < margin_px_range.maximum);
    };
    if (spec.original_epub) {
        const int adjustment = draft.original_weight_adjustment;
        step_cell(page_left, 1, tr("字重"), adjustment < 0 ? tr("稍细") : adjustment > 0 ? tr("稍粗") : tr("按原书"),
                  OriginalWeightLess, OriginalWeightMore, adjustment > -1, adjustment < 1);
        margin_cell(second, 1);
        open_cell(page_left, 2, half, FullscreenToggle, tr("全屏阅读"), fullscreen, false);
        note(tr("行距、段距和首行缩进按原书。"), cells_top + 3 * cell_height + 16);
    } else {
        const bool lightest = draft.font_weight == (light_available(draft) ? "light" : "regular");
        step_cell(page_left, 1, tr("字重"), weight_name(draft.font_weight), FontWeightLess, FontWeightMore,
                  !lightest, draft.font_weight != "bold");
        step_cell(second, 1, tr("行距"), decimal(draft.line_height), LineHeightLess, LineHeightMore,
                  hundredths(draft.line_height) > line_height_percent_range.minimum,
                  hundredths(draft.line_height) < line_height_percent_range.maximum);
        margin_cell(page_left, 2);
        step_cell(second, 2, tr("段距"), decimal(draft.paragraph_gap_lines) + tr(" 行"), GapLess, GapMore,
                  hundredths(draft.paragraph_gap_lines) > gap_percent_range.minimum,
                  hundredths(draft.paragraph_gap_lines) < gap_percent_range.maximum);
        step_cell(page_left, 3, tr("首行缩进"), std::to_string(draft.indent_chars) + tr(" 字"), IndentLess, IndentMore,
                  draft.indent_chars > 0, draft.indent_chars < 2, false);
        constexpr int narrow = 126, third = page_right - narrow;
        open_cell(second, 3, narrow, FullscreenToggle, tr("全屏"), fullscreen, false);
        open_cell(third, 3, narrow, AlignmentToggle, tr("对齐"), draft.justify ? tr("两端") : tr("左"), false);
    }

    const bool faces_usable = !font_fallback && !weight_unavailable;
    const bool layout_mode_changed = mode_changed || draft.txt_reflow != settings.txt_reflow;
    const bool appliable = faces_usable && valid_preview;
    const auto apply_button = [&](int id, const std::string& title, int x, bool enabled, bool filled) {
        if (enabled) button(id, title, x, panel_action_top, half, action_height, filled);
        else disabled_button(title, x, panel_action_top, half, action_height);
    };
    apply_button(Scope, tr("设为阅读默认"), page_left, appliable && !layout_mode_changed, false);
    apply_button(Apply, appliable ? tr("应用到此书") : tr("无法应用"), second, appliable && changed, true);
    draw_toolbar(Typography);
}

int ReaderApp::Impl::draw_refresh_choices(int y, int height) {
    const auto& preset = edit_snapshot.config.settings.refresh_preset;
    return choices(y, {{RefreshClear, tr("清晰"), tr("每页执行全刷，减少残影"), preset == "clear"},
                       {RefreshBalanced, tr("均衡"), tr("灰阶更新，定期全刷"), preset == "balanced"},
                       {RefreshFast, tr("快速"), tr("优先响应速度，可能更易留痕"), preset == "fast"}}, height);
}

std::vector<Row> ReaderApp::Impl::refresh_rows() const {
    const auto& values = edit_snapshot.config.settings;
    const bool every_page = values.refresh_preset == "clear";
    Row interval{every_page ? 0 : RefreshInterval, tr("自动全刷间隔"), "",
                 every_page ? std::string(tr("每页")) : refresh_interval_label(values)};
    std::string effect;
    for (const auto& option : page_effect_choices) if (option.effect == page_effect) effect = tr(option.title);
    return {std::move(interval), {PageEffects, tr("翻页效果"), "", std::move(effect)}};
}

void ReaderApp::Impl::draw_reading_settings() {
    view = View::Refresh;
    hits.clear(); canvas.clear(); header(tr("阅读"), Back, tr("设置"));
    const auto &values = edit_snapshot.config.settings;
    rows(112, {{has_book() ? Typography : 0, tr("默认排版"), typography_summary(values),
                has_book() ? "" : tr("打开书后调整")}}, 112);
    label(tr("刷新"), page_left, 268, 24, page_width, muted);
    draw_refresh_choices(300, 112);
    auto items = refresh_rows();
    items.push_back({DictionaryOpen, tr("离线词典"), "", settings.dictionary_enabled.empty() ? std::string(tr("未启用"))
        : trf("已启用 {count} 套", {{"count", std::to_string(settings.dictionary_enabled.size())}})});
    items.push_back({KeysOpen, tr("按键"), "", values.keys == KeySettings{} ? tr("默认") : tr("已自定义")});
    const int edges_top = rows(652, items, 80);
    rule(edges_top - 2);
    rows(edges_top, {{FineTextEdges, tr("精细字形"), tr("文字更柔和，翻页稍慢"), "",
                      values.fine_text_edges ? Row::Trail::On : Row::Trail::Off}}, 108);
    action({FullRefresh, tr("立即全刷")});
}

const char* ReaderApp::Impl::key_name(KeyBinding binding) const {
    switch (binding) {
    case KeyBinding::K1: case KeyBinding::K1Hold: return tr("左键");
    case KeyBinding::K2: return tr("中键");
    case KeyBinding::K3: case KeyBinding::K3Hold: return tr("右键");
    }
    return "";
}

const char* ReaderApp::Impl::key_action_name(KeyAction action, bool hold) const {
    switch (action) {
    case KeyAction::Previous: return tr("上一页");
    case KeyAction::Next: return tr("下一页");
    case KeyAction::Refresh: return tr("全刷");
    case KeyAction::Toolbar: return tr("工具栏");
    case KeyAction::Back: return tr("返回");
    case KeyAction::Home: return tr("回到主页");
    case KeyAction::None: return hold ? tr("不设置") : tr("无动作");
    case KeyAction::Sleep: return tr("锁屏");
    }
    return "";
}

void ReaderApp::Impl::draw_key_settings() {
    view = View::KeySettings;
    hits.clear(); canvas.clear(); header(tr("按键"), Back, tr("阅读"));
    const auto& keys = edit_snapshot.config.settings.keys;
    const auto row = [&](KeyBinding binding) {
        const auto name = key_action_name(keys[binding], is_hold(binding));
        return Row{KeyBindingBase + static_cast<int>(binding), key_name(binding), "",
                   keys.invalid(binding) ? trf("配置无效 · {default}", {{"default", name}}) : std::string(name)};
    };
    label(tr("短按"), page_left, 128, 24, page_width, muted);
    rows(160, {row(KeyBinding::K1), row(KeyBinding::K2), row(KeyBinding::K3)});
    label(tr("长按"), page_left, 472, 24, page_width, muted);
    const int bottom = rows(504, {row(KeyBinding::K1Hold), {0, tr("中键"), "", tr("全刷")}, row(KeyBinding::K3Hold)});
    const int end = note(tr("长按中键固定为全刷，随时可以清理残影。"), bottom + 32);
    if (!message.empty()) note(notice(), end + 24);
    if (keys != KeySettings{}) action({KeysReset, tr("恢复默认")});
}

void ReaderApp::Impl::draw_key_choice() {
    view = View::KeyChoice;
    hits.clear(); canvas.clear();
    const bool hold = is_hold(editing_key);
    header(trf(hold ? "长按{key}" : "短按{key}", {{"key", key_name(editing_key)}}), Back, tr("按键"));
    const auto selected = edit_snapshot.config.settings.keys[editing_key];
    const auto item = [&](KeyAction action, const char* description) {
        return Choice{KeyActionBase + static_cast<int>(action), key_action_name(action, hold),
                      description, selected == action};
    };
    const auto tools = item(KeyAction::Toolbar, tr("正文中打开，再按一次收起"));
    const auto back = item(KeyAction::Back, tr("退回上一级，正文中回到书库"));
    const auto home = item(KeyAction::Home, tr("直接回到书库首页"));
    if (hold) {
        choices(112, {item(KeyAction::None, tr("松手时执行短按动作")), tools, back, home,
                      item(KeyAction::Sleep, tr("进入休眠，按电源键唤醒"))}, 124);
    } else {
        choices(112, {item(KeyAction::Previous, tr("正文向前翻页，列表向前翻屏")),
                      item(KeyAction::Next, tr("正文向后翻页，列表向后翻屏")),
                      item(KeyAction::Refresh, tr("清理残影，不翻页也不离开当前页")), tools, back, home,
                      item(KeyAction::None, tr("防止握持时误触"))}, 124);
    }
    footer_bar(notice());
}

void ReaderApp::Impl::key_settings_control(int id) {
    if (id == KeysOpen) {
        message.clear();
        draw_key_settings();
    } else if (id >= KeyBindingBase && id < KeyBindingBase + static_cast<int>(key_bindings.size())) {
        editing_key = key_bindings[id - KeyBindingBase];
        draw_key_choice();
    } else {
        auto values = edit_snapshot.config.settings;
        if (id == KeysReset) values.keys = {};
        else {
            const auto action = static_cast<KeyAction>(id - KeyActionBase);
            if (!valid_key_action(editing_key, action)) return;
            values.keys[editing_key] = action;
            values.keys.set_invalid(editing_key, false);
        }
        if (values.keys == edit_snapshot.config.settings.keys || !bookmark_io_ready()) return;
        std::string detail;
        if (store.apply_settings(edit_snapshot, values, false, detail) == StoreStatus::Ok) {
            settings.keys = values.keys;
            message.clear();
            if (!begin_settings_edit(true)) return;
        } else message = tr("按键设置未保存，仍按原设置生效。请检查 TF 卡后重试。");
        if (id == KeysReset) draw_key_settings();
        else draw_key_choice();
    }
    overlay();
}

void ReaderApp::Impl::draw_settings() {
    if (!bookmark_io_ready()) return;
    view = View::Settings;
    hits.clear(); canvas.clear(); header(tr("设置"), Back, tr("书库"));
    if (!card_available) {
        rows(116, {{Help, tr("使用说明")}, {PowerMenu, tr("关机 / 重启")}});
        footer_bar(library_problem().title);
        return;
    }
    const auto cfg = store.load_settings();
    const auto &values = cfg.settings;
    sync::Config account;
    std::string detail;
    const bool configured = sync::load_config(root, account, detail);
    std::uint64_t card_total = 0, card_free = 0;
    const bool measured = store.card_space(card_total, card_free);
    constexpr int group_gap = 24;
    int y = 104;
    const auto group = [&](const std::vector<Row>& items) { y = rows(y, items) + group_gap; };
    group({{Refresh, tr("阅读"), "", font_name(values.font) + " " + std::to_string(values.font_size_px) + " · " + refresh_name(values)},
           {InputSettings, tr("书库"), "", values.library_view == "grid" ? tr("卡片") : tr("列表")}});
    group({{WifiSettings, "Wi-Fi", "", wifi_enabled() ? wifi_summary() : std::string(tr("已关闭"))},
           {SyncSettings, tr("KOReader 同步"), "", configured ? account.username : tr("未配置")}});
    const auto timezone = clock_time::timezone(settings.timezone_offset_minutes);
    group({{PowerSettings, tr("电源与休眠"), "", values.auto_sleep_minutes
                ? trf("{minutes} 分钟", {{"minutes", std::to_string(values.auto_sleep_minutes)}}) : std::string(tr("不自动休眠"))},
           {PrivacySettings, tr("隐私"), "", passcode_record.lock_screen ? tr("锁屏已开启") : ""},
           {LanguageTimezoneSettings, tr("语言与时区"), "",
            std::string(i18n::language_name(settings.language)) + " · " + std::string(timezone->label)},
           {StorageSettings, tr("存储"), "", measured ? trf("可用 {size}", {{"size", file_size(card_free)}}) : std::string(tr("可用空间未知"))}});
    const auto offer = update_offer();
    const auto status = !update_layout_supported ? std::string(tr("需要重装"))
        : update_check.stage != CheckStage::None ? std::string(tr("检查失败"))
        : !update_state.manifest ? std::string(tr("检查更新"))
        : offer == update::Offer::Skipped ? std::string(tr("已跳过"))
        : offer == update::Offer::Current ? std::string(tr("已是最新"))
        : offer == update::Offer::Development ? std::string(tr("开发构建")) : tr("新版本 ") + update_state.manifest->version;
    rows(y, {{UpdateOpen, tr("固件更新"), "", status}, {Help, tr("使用说明")}, {About, tr("关于")}});
    if (session.needs_save()) {
        footer_bar(tr("进度尚未保存 · 点此重试"));
        hits.insert(hits.begin(), {0, footer_zone, 684, 1216 - footer_zone, SaveRetry});
    } else footer_bar(cfg.diagnostics.empty() ? notice() : settings_file_problem(cfg.diagnostics) + tr("，请检查后重新打开。"));
}

bool ReaderApp::Impl::save_language(const SettingsSnapshot& snapshot, i18n::Language language, bool onboarding_pending) {
    auto values = snapshot.config.settings;
    values.language = language;
    const bool first_onboarding = onboarding_pending && !values.onboarding_done;
    if (first_onboarding) {
        values.onboarding_in_progress = true;
        switch (language) {
        case i18n::Language::SimplifiedChinese:
        case i18n::Language::TraditionalChinese: values.timezone_offset_minutes = clock_time::default_offset_minutes; break;
        case i18n::Language::English: values.timezone_offset_minutes = 0; break;
        case i18n::Language::Vietnamese: values.timezone_offset_minutes = 7 * 60; break;
        }
    }
    std::string detail;
    if (store.apply_settings(snapshot, values, false, detail) != StoreStatus::Ok) {
        message = view == View::Onboarding ? tr("语言设置未保存，请检查 TF 卡后重试。") :
            tr("语言设置未保存，请检查 TF 卡后重新打开设置。");
        return false;
    }
    if (first_onboarding) adopt_timezone_offset(values.timezone_offset_minutes);
    settings.language = values.language;
    settings.onboarding_in_progress = values.onboarding_in_progress;
    clear_library_labels();
    message.clear(); cover_notice.clear();
    return true;
}

void ReaderApp::Impl::draw_language_timezone_settings() {
    view = View::LanguageTimezoneSettings;
    hits.clear(); canvas.clear(); header(tr("语言与时区"), Back, tr("设置"));
    const auto timezone = clock_time::timezone(settings.timezone_offset_minutes);
    const auto now = statistics_now().unix_seconds.value_or(0);
    const auto city = tr(timezone->city_key.data());
    const auto description = clock_time::valid(now)
        ? trf("{city} · 现在 {time}", {{"city", city}, {"time", clock_panel::local_date(now, timezone->offset_minutes) + " " +
            reading_footer::clock(now, timezone->offset_minutes)}})
        : trf("{city} · 时间尚未校准", {{"city", city}});
    rows(112, {{LanguageSettings, tr("界面语言"), tr("只更改界面，书籍保持原文"), i18n::language_name(settings.language)},
               {TimezoneSettings, tr("时区"), description, std::string(timezone->label)}}, 124);
    footer_bar(notice());
}

void ReaderApp::Impl::draw_language_settings() {
    view = View::LanguageSettings;
    hits.clear(); canvas.clear();
    header(tr("语言"), Back, tr("语言与时区"));
    draw_language_choices();
    footer_bar(notice());
}

void ReaderApp::Impl::open_timezone_settings() {
    if (!begin_settings_edit(true)) return;
    const auto timezone = clock_time::timezone(settings.timezone_offset_minutes);
    timezone_screen = static_cast<std::size_t>(timezone - clock_time::timezones.data()) / timezones_per_screen;
    draw_timezone_settings();
    overlay();
}

void ReaderApp::Impl::draw_timezone_settings() {
    view = View::TimezoneSettings;
    hits.clear(); canvas.clear();
    header(tr("时区"), Back, tr("语言与时区"));
    const auto current = clock_time::timezone(settings.timezone_offset_minutes);
    const auto now = statistics_now().unix_seconds.value_or(0);
    const bool calibrated = clock_time::valid(now);
    constexpr int row_height = 124, time_width = 160;
    const auto start = timezone_screen * timezones_per_screen;
    const auto end = std::min(start + timezones_per_screen, clock_time::timezones.size());
    int y = 120;
    for (std::size_t index = start; index < end; ++index, y += row_height) {
        const auto& timezone = clock_time::timezones[index];
        if (calibrated)
            label_right(reading_footer::clock(now, timezone.offset_minutes), page_right, y + row_height / 2 - 16, 24, time_width, muted);
        radio(TimezoneChoiceBase + static_cast<int>(index), std::string(timezone.label), page_left, y,
              page_width - time_width, row_height, &timezone == current, tr(timezone.city_key.data()));
        hits.back().w = 684 - hits.back().x;
        if (index + 1 < end) rule(y + row_height - 2);
    }
    footer_bar(notice(), timezone_screen, timezone_screens);
}

void ReaderApp::Impl::save_timezone(int offset_minutes) {
    if (offset_minutes == settings.timezone_offset_minutes || !bookmark_io_ready()) return;
    auto values = edit_snapshot.config.settings;
    values.timezone_offset_minutes = offset_minutes;
    std::string detail;
    if (store.apply_settings(edit_snapshot, values, false, detail) != StoreStatus::Ok) {
        message = tr("时区未保存，请检查 TF 卡后重试。");
    } else {
        adopt_timezone_offset(offset_minutes);
        message.clear();
        if (!begin_settings_edit(true)) return;
    }
    draw_timezone_settings();
    overlay();
}

void ReaderApp::Impl::draw_input_settings() {
    if (!bookmark_io_ready()) return;
    view = View::InputSettings;
    hits.clear(); canvas.clear(); header(tr("书库"), Back, tr("设置"));
    const auto values = store.load_settings().settings;
    label(tr("默认视图"), page_left, 140, 24, page_width, muted);
    constexpr int preview_top = 188, preview_height = 212;
    const auto view_choice = [&](int id, const char* name, int x, bool selected) {
        outline(x, preview_top, column_width, preview_height);
        if (id == LibraryViewList)
            for (int row = 0; row < 4; ++row) {
                const int y = preview_top + 24 + row * 44;
                outline(x + 24, y, 24, 32);
                canvas.fill_rect(x + 66, y + 8, 134 - row * 14, 4, 7);
                canvas.fill_rect(x + 66, y + 22, 64 + row * 8, 4, 7);
            }
        else
            for (int cell = 0; cell < 6; ++cell)
                outline(x + 24 + cell % 3 * 88, preview_top + 24 + cell / 3 * 88, 64, 72);
        const int width = text_width(name, 28), left = x + (column_width - width - 48) / 2;
        radio_mark(left, 444, selected);
        label(name, left + 48, 426, 28, width);
        hits.push_back({x == page_left ? 0 : 342, preview_top - 12, 342, 300, id});
    };
    view_choice(LibraryViewList, tr("列表"), page_left, values.library_view != "grid");
    view_choice(LibraryViewGrid, tr("卡片"), second_column, values.library_view == "grid");
    label(tr("文件夹 · 最近阅读排序时生效"), page_left, 532, 24, page_width, muted);
    choices(564, {{LibraryFoldersFirst, tr("置顶"), "", values.library_folders == "first"},
                  {LibraryFoldersRecent, tr("跟随最近"), "", values.library_folders != "first"}}, 88);
    footer_bar(notice());
}

void ReaderApp::Impl::help_regions(int x, int y, int width, int height) {
    const int left = width * 205 / 684, right = width * 479 / 684, foot = height * footer_top / 1216;
    const int device = width * reading_footer::device_left / 684;
    const std::array<Hit, 5> zones{{{x, y, left, foot, HelpPrevious},
        {x + left, y, right - left, foot, HelpTools}, {x + right, y, width - right, foot, HelpNext},
        {x, y + foot, device, height - foot, HelpPosition}, {x + device, y + foot, width - device, height - foot, HelpDevice}}};
    draw_turn_regions(x, y, width, foot, help_zone, 9);
    for (const auto& zone : zones) {
        const bool hidden = help_page == 3 && ((zone.id == HelpPosition && help_position == 4) ||
            (zone.id == HelpDevice && help_device == 2));
        if (zone.id >= HelpPosition)
            canvas.fill_rect(zone.x, zone.y, zone.w, zone.h, zone.id == help_zone && !hidden ? 1 : 15);
        hits.push_back(zone);
    }
    canvas.fill_rect(x, y + foot, width, 2, 9);
    canvas.fill_rect(x + device, y + foot, 2, height - foot, 9);
    if (width < 684) outline(x, y, width, height);
}

void ReaderApp::Impl::draw_help() {
    view = View::Help;
    hits.clear(); canvas.clear();
    if (help_page == 3) { draw_help_demo(); return; }
    if (help_page == help_contents) {
        header(tr("使用说明"), Back, help_from_settings ? tr("设置") : tr("书库"));
        int y = 112;
        for (std::size_t index = 0; index < kHelpPages.size(); ++index, y += help_row_height) {
            label(std::to_string(index + 1), page_left, y + 22, 24, 52, muted);
            label(tr(kHelpPages[index].title), page_left + 56, y + 20, 28, page_width - 92);
            chevron(page_right - 12, y + help_row_height / 2);
            if (index + 1 < kHelpPages.size()) rule(y + help_row_height - 2);
            hits.push_back({0, y, 684, help_row_height, HelpPageBase + static_cast<int>(index)});
        }
        footer_bar(notice());
        return;
    }
    const auto& content = kHelpPages[help_page];
    header(tr(content.title), Back, tr("使用说明"));
    if (help_page == 2) { draw_help_demo(); return; }
    const auto body_text = [&](const char* source) {
        const std::string_view body = source;
        if (body.find("{left}") != body.npos)
            return trf(source, {{"left", key_action_name(settings.keys[KeyBinding::K1])},
                                {"middle", key_action_name(settings.keys[KeyBinding::K2])},
                                {"right", key_action_name(settings.keys[KeyBinding::K3])}});
        if (body.find("{press}") != body.npos) return trf(source, {{"press", refresh_press()}});
        return std::string(tr(source));
    };
    const int bottom = help_page == 0 ? 1030 : help_page == 1 ? 1086 : 1128;
    const auto lay_out = [&](int size, int line, int gap, bool draw) {
        int y = 136;
        for (const auto& section : content.sections) {
            if (draw) label(tr(section.title), page_left, y, 28, page_width, 1, true);
            y += 44;
            y += wrapped(body_text(section.body), page_left, y, page_width, size, draw, 1, line) + gap;
        }
        return y - gap;
    };
    constexpr struct { int size, line, gap; } densities[] = {{28, 44, 32}, {28, 40, 24}, {24, 38, 24}, {24, 34, 16}};
    for (const auto& density : densities)
        if (lay_out(density.size, density.line, density.gap, false) <= bottom || &density == &densities[3]) {
            lay_out(density.size, density.line, density.gap, true);
            break;
        }
    if (help_page == 0) rows(1044, {{OnboardingReplay, tr("重新观看开机引导")}});
    if (help_page == 1) note(tr("下一屏可直接点按试一试"), 1094);
    footer_bar("", help_page, kHelpPages.size());
}

void ReaderApp::Impl::draw_help_demo() {
    if (help_page == 3) {
        help_regions(0, 0, 684, 1216);
        const char* names[] = {tr("上一页"), tr("打开工具"), tr("下一页")};
        for (int i = 0; i < 3; ++i) {
            const int x = i == 0 ? 0 : i == 1 ? 205 : 479, width = i == 1 ? 274 : 205;
            const bool selected = help_zone == HelpPrevious + i;
            label_center(names[i], x, 384, width, 28, selected ? 15 : 1);
        }
        constexpr int card_top = 600, card_height = 188;
        canvas.fill_rect(page_left, card_top, page_width, card_height, 15);
        outline(page_left, card_top, page_width, card_height);
        label_center(tr("点按示例 · 不改变阅读位置"), page_left, card_top + 28, page_width, 28, 1, true);
        label_center(tr("点任一区域，查看对应操作"), page_left, card_top + 80, page_width, 24, muted);
        label_center(tr("左右轻扫离开示例"), page_left, card_top + 120, page_width, 24, muted);
        const char* positions[] = {tr("第 12 / 340 页"), "3.53%", tr("第 2 / 10 章"), tr("第一章 从一页开始"), ""};
        label(positions[help_position], page_left, 1156, 24, 476, help_zone == HelpPosition ? 15 : 1);
        const char* devices[] = {"84%", "12:00", ""};
        label_center(devices[help_device], 540, 1156, 144, 24, help_zone == HelpDevice ? 15 : 1);
        return;
    }
    help_regions(page_left, 140, 274, 486);
    const char* zones[] = {tr("左侧：上一页"), tr("中部：打开工具"), tr("右侧：下一页"), tr("页脚左：切换位置"), tr("页脚右：切换状态")};
    constexpr int zone_left = second_column, zone_width = column_width, zone_height = 97;
    for (int i = 0; i < 5; ++i) {
        const int id = HelpPrevious + i, y = 140 + i * zone_height;
        const bool selected = help_zone == id;
        if (selected) current_mark(y + zone_height / 2, zone_left - 24);
        label(zones[i], zone_left, y + zone_height / 2 - 16, 24, zone_width, 1, selected);
        if (i < 4) rule(y + zone_height - 2, hairline, zone_left, zone_width);
        hits.push_back({zone_left - 34, y, 684 - zone_left + 34, zone_height, id});
    }
    note(tr("点示意图或说明，查看对应区域"), 646);
    constexpr int keys_top = 716, keys_height = 84;
    const int key_pitch = std::max(96, text_width(key_name(KeyBinding::K2), 28) + 40);
    rule(keys_top + keys_height - 2);
    for (int i = 0; i < 3; ++i) {
        const auto name = key_name(key_bindings[i]);
        const int x = page_left + i * key_pitch, width = text_width(name, 28);
        const bool selected = help_key == HelpKey1 + i;
        label(name, x, keys_top + 23, 28, width + 4, 1, selected);
        if (selected) rule(keys_top + keys_height - 2, 1, x, width);
        hits.push_back({i ? x - 24 : 0, keys_top, i ? key_pitch : page_left + key_pitch - 24, keys_height, HelpKey1 + i});
    }
    const auto tap = settings.keys[key_bindings[help_key - HelpKey1]];
    const auto hold = help_key == HelpKey2 ? KeyAction::Refresh :
        settings.keys[help_key == HelpKey1 ? KeyBinding::K1Hold : KeyBinding::K3Hold];
    const int bottom = 824 + paragraph(trf("短按：{tap}。长按：{hold}。", {
        {"tap", key_action_name(tap)}, {"hold", key_action_name(hold, true)}}), 824);
    note(hold == KeyAction::None ? tr("未设置长按时，松手执行短按动作。") :
         tr("长按触发后，松手不再执行短按动作。"), bottom + 8);
    footer_bar("", help_page, kHelpPages.size());
}

void ReaderApp::Impl::begin_storage(bool clear_cache) {
    abandon_content();
    if (counting_job) counting_job->cancel();
    counting_session.reset(); font_scan.reset();
    clear_prefetch();
    if (clear_cache) {
        release_author_fonts();
        invalidate_library_metadata(); clear_library_labels(); dictionary_session.reset();
        custom_prepare_finished = false; custom_prepare_attempts = 0; custom_sleep_image.reset();
    }
    storage_usage = {};
    storage_usage.roots = settings.library_roots;
    message.clear();
    ContentJob::Request request;
    request.kind = clear_cache ? ContentJob::Kind::ClearCache : ContentJob::Kind::StorageScan;
    request.root = root; request.generation = foreground_generation;
    pending_content = std::move(request);
    draw_storage();
    loading(clear_cache ? tr("正在清理缓存…") : tr("正在统计存储空间…"));
}

void ReaderApp::Impl::draw_storage() {
    view = View::StorageSettings;
    hits.clear(); canvas.clear(); header(tr("存储"), Back, tr("设置"));
    const auto& roots = storage_usage.roots;
    const auto size = [this](const std::optional<std::uint64_t> &bytes) { return bytes ? file_size(*bytes) : std::string(tr("未知")); };
    subject_quantity(tr("可用空间"), size(storage_usage.available));
    rows(276, {{0, tr("书籍原文件"), "", size(storage_usage.books)}, {0, tr("缓存（可重建）"), "", size(storage_usage.cache)}});
    label(tr("文件位置"), page_left, 500, 24, page_width, muted);
    rows(532, {{0, tr("书籍与文章"), "", roots.size() == 1 ? roots.front() + "/" : tr("多个目录（见设置文件）")},
               {0, tr("自行添加的字体"), "", "Fonts/"},
               {0, tr("设备设置"), "", "PicoPage/settings.toml"},
               {0, tr("阅读进度"), "", tr("原书旁的 .picopage/")}});
    if (!notice().empty()) paragraph(message, 932, 24);
    else note(tr("清理会保留书籍、设置和阅读进度。清理后首次开书或查词可能较慢。"), 932);
    action({ClearCache, tr("清理全部缓存")});
}

}
