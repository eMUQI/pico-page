#include "app_impl.h"
#include "onboarding_font.h"

namespace pico_page {

namespace {
constexpr const char* kPracticePages[] = {
    "清晨，窗外下起了小雨。她把椅子挪到窗边，翻开那本读了一半的书。雨声很轻，纸上的字也显得安静。",
    "读到一半，她停下来，想起前面某一章的情节。往回翻几页，答案就在那里，和记忆里的稍有不同。",
    "雨停的时候，书也读到了最后一页。她合上书，想了想明天要读什么。",
};
constexpr int kPracticePageCount = sizeof(kPracticePages) / sizeof(kPracticePages[0]);
constexpr const char* kToolPurposes[] = {
    "跳到任意章节。", "调整字号、行距、边距和字体。", "与 KOReader 同步阅读位置。", "设置多久全刷一次屏幕。", "立即全刷，清除残影。",
};
}

void ReaderApp::Impl::start_onboarding(bool from_help) {
    onboarding_from_help = from_help;
    message.clear();
    onboarding_step = OnboardingStep::Language;
    ui.open_fallback();
    draw_onboarding();
}

void ReaderApp::Impl::start_practice() {
    onboarding_step = OnboardingStep::Practice;
    onboarding_task = OnboardingTask::Next;
    onboarding_page = 0;
    onboarding_tool = 0;
    onboarding_tools_open = false;
}

void ReaderApp::Impl::finish_onboarding() {
    if (onboarding_from_help) {
        help_page = help_contents;
        draw_help();
    } else {
        if (card_available) {
            const auto snapshot = store.settings_snapshot();
            auto values = snapshot.config.settings;
            values.onboarding_done = true;
            values.onboarding_in_progress = false;
            std::string detail;
            if (store.apply_settings(snapshot, values, false, detail) == StoreStatus::Ok) {
                settings.onboarding_done = true;
                settings.onboarding_in_progress = false;
            }
        }
        draw_library();
    }
    overlay();
}

void ReaderApp::Impl::draw_turn_regions(int x, int y, int width, int height, int selected, std::uint8_t divider) {
    const int edges[] = {0, width * 205 / 684, width * 479 / 684, width};
    for (int i = 0; i < 3; ++i) {
        const int left = x + edges[i], w = edges[i + 1] - edges[i];
        canvas.fill_rect(left, y, w, height, selected == HelpPrevious + i ? 1 : 15);
        if (i) canvas.line(left, y, left, y + height - 1, divider, 2);
    }
}

void ReaderApp::Impl::draw_onboarding() {
    view = View::Onboarding;
    hits.clear(); canvas.clear();
    const std::string finish = onboarding_from_help ? tr("返回使用说明") : tr("进入书库");
    if (onboarding_step == OnboardingStep::Language) {
        header(tr("选择语言 / Language"), onboarding_from_help ? Back : 0, tr("使用说明"));
        const int description_bottom = draw_language_choices();
        if (!message.empty()) paragraph(message, description_bottom + 24, 24);
        action({OnboardingNext, tr("继续")});
        return;
    }
    if (onboarding_step == OnboardingStep::Card) {
        const auto problem = library_problem();
        header("", Back, tr("语言"));
        draw_library_problem(problem, 140);
        actions({OnboardingNext, tr("先学操作")}, {problem.action, problem.action_label});
        return;
    }
    if (onboarding_step == OnboardingStep::Welcome) {
        chevron(page_left, 52, false);
        label(tr("语言"), page_left + 24, 34, 28, 200);
        hits.push_back({0, 0, 228, 104, Back});
        label(tr("欢迎使用"), page_left, 308, 24, page_width, muted);
        label("Pico Page", page_left, 344, 76, page_width, 1, true);
        graphics::Font subtitle;
        const bool styled = subtitle.open_memory(kOnboardingFont, sizeof(kOnboardingFont));
        title_lines(styled ? subtitle : ui, tr("花一分钟，学会翻页和打开工具。"), page_left, 448, page_width, 32, false, 2);
        const char* lessons[] = {tr("翻页"), tr("打开工具"), tr("日常使用")};
        for (int i = 0; i < 3; ++i) {
            label(std::to_string(i + 1), page_left, 584 + i * 64, 28, 30, muted);
            label(lessons[i], page_left + 40, 584 + i * 64, 28, page_width - 40);
        }
        action({OnboardingStart, tr("开始")}, action_top - 112);
        label_center(onboarding_from_help ? finish : tr("跳过，直接进入书库"), page_left, action_top + 26, page_width, 28);
        hits.push_back({page_left, action_top, page_width, action_height, OnboardingFinish});
        return;
    }
    const bool practice = onboarding_step == OnboardingStep::Practice;
    label(practice ? "1 / 3" : onboarding_step == OnboardingStep::Tools ? "2 / 3" : "3 / 3", page_left, 34, 28, 120);
    rule(102, 1, 0, 684);
    if (practice) {
        draw_practice(finish);
        return;
    }
    if (onboarding_step == OnboardingStep::Daily) {
        const std::pair<const char*, const char*> reminders[] = {
            {tr("休眠与关机"), tr("短按电源键休眠，再按一次唤醒。长按可关机或重启。")},
            {tr("取放 TF 卡"), tr("设备不支持热插拔。先关机再取卡，插回后再开机。书籍、设置和阅读进度都在卡上。")},
            {tr("用 USB 传书"), tr("传完后，先在电脑上安全弹出 TF 卡，再在设备上退出并重启。弹出前不要拔线。")},
        };
        int y = headline(tr("日常使用"), 136) + 36;
        for (std::size_t i = 0; i < std::size(reminders); ++i) {
            if (i) { rule(y); y += 30; }
            y += paragraph(reminders[i].first, y, 28);
            y = note(reminders[i].second, y + 4) + 28;
        }
        note(tr("更多操作见「设置」里的「使用说明」。"), y + 24);
        action({OnboardingFinish, finish});
        return;
    }
    header_action(OnboardingFinish, onboarding_from_help ? finish : tr("跳过"));
    const int intro_bottom = note(tr("点屏幕中间打开工具栏，点工具栏以外的地方收起。"), headline(tr("工具栏里有什么"), 136) + 12);
    const int ids[] = {Contents, Typography, Sync, Refresh};
    const char* names[] = {tr("目录"), tr("排版"), tr("同步"), tr("刷新")};
    const char* descriptions[] = {tr("跳到任意章节"), tr("字号、行距、边距、字体"), tr("在其他设备上接着读"), tr("屏幕有残影时用")};
    constexpr int row_height = 104, icon_width = 40, gap = 28;
    int name_width = 96;
    for (const auto* name : names) name_width = std::max(name_width, text_width(name, 28));
    const int list_top = std::max(304, intro_bottom + 24), description_left = page_left + icon_width + name_width + 2 * gap;
    for (int i = 0; i < 4; ++i) {
        const int y = list_top + i * row_height, middle = y + row_height / 2;
        tool_icon(ids[i], page_left + icon_width / 2, middle);
        label(names[i], page_left + icon_width + gap, middle - 18, 28, name_width);
        const int height = title_lines(descriptions[i], description_left, y, page_right - description_left, 24, false, 2, muted, false);
        title_lines(descriptions[i], description_left, middle - height / 2, page_right - description_left, 24, false, 2, muted);
        if (i < 3) rule(y + row_height - 2);
    }
    action({OnboardingNext, tr("下一步")});
}

void ReaderApp::Impl::draw_practice(const std::string& finish) {
    header_action(OnboardingFinish, onboarding_from_help ? finish : tr("跳过"));
    std::string title, hint;
    if (onboarding_tools_open && onboarding_tool) {
        const auto index = std::find(std::begin(kToolbarIds), std::end(kToolbarIds), onboarding_tool) - std::begin(kToolbarIds);
        title = tr(kToolbarLabels[index]);
        hint = trf("{purpose}练习中不会打开。", {{"purpose", tr(kToolPurposes[index])}});
    } else if (onboarding_tools_open) {
        title = tr("收起工具栏"); hint = tr("点工具栏以外的任意位置。");
    } else switch (onboarding_task) {
    case OnboardingTask::Next: title = tr("翻到下一页"); hint = tr("点屏幕右侧，或向左滑。"); break;
    case OnboardingTask::Previous: title = tr("翻回上一页"); hint = tr("点屏幕左侧，或向右滑。"); break;
    case OnboardingTask::OpenTools: title = tr("打开工具栏"); hint = tr("点屏幕中间。目录、排版和同步都在工具栏里。"); break;
    default: title = tr("练习完成"); hint = tr("可以继续练习，或点「下一步」。"); break;
    }
    note(hint, headline(title, 136) + 12);
    wrapped("\u3000\u3000" + std::string(tr(kPracticePages[onboarding_page])), page_left, 304, page_width, 32, true, 1, 54);
    if (onboarding_task <= OnboardingTask::OpenTools && !onboarding_tools_open) {
        constexpr int top = 960, height = 104, edges[] = {0, 205, 479, 684};
        const char* names[] = {tr("上一页"), tr("工具栏"), tr("下一页")};
        const int active = onboarding_task == OnboardingTask::Next ? 2 : onboarding_task == OnboardingTask::Previous ? 0 : 1;
        rule(top, hairline, 0, 684);
        for (int i = 0; i < 3; ++i) {
            if (i) canvas.fill_rect(edges[i], 560, 2, top - 560, hairline);
            const std::uint8_t gray = i == active ? 1 : muted;
            const int arrow_width = i == 1 ? 0 : 24, name_width = text_width(names[i], 24);
            const int left = edges[i] + (edges[i + 1] - edges[i] - name_width - arrow_width) / 2;
            label(names[i], left + (i == 0 ? arrow_width : 0), top + height / 2 - 16, 24, name_width + 2, gray, i == active);
            if (i == 0) chevron(left, top + height / 2, false, gray);
            if (i == 2) chevron(left + name_width + 12, top + height / 2, true, gray);
            if (i == active) rule(top, 1, edges[i], edges[i + 1] - edges[i]);
        }
    }
    const bool last = onboarding_page + 1 == kPracticePageCount;
    if (onboarding_tools_open) draw_toolbar(onboarding_tool);
    else if (onboarding_task == OnboardingTask::Done) action({OnboardingNext, tr("下一步")});
    else {
        label_center(last ? std::string(tr("最后一页，再往后翻进入下一步")) :
                     trf("第 {page} / {total} 页", {{"page", std::to_string(onboarding_page + 1)}, {"total", std::to_string(kPracticePageCount)}}),
                     0, 1088, 684, 24, muted);
        for (const auto binding : {KeyBinding::K1, KeyBinding::K2, KeyBinding::K3}) {
            const auto action = settings.keys[binding];
            if (action != KeyAction::Previous && action != KeyAction::Next && action != KeyAction::Refresh) continue;
            const int x = static_cast<int>(binding) * 228;
            label_center(key_name(binding), x, 1132, 228, 24, muted);
            label_center(key_action_name(action), x, 1168, 228, 24, muted);
        }
    }
}

void ReaderApp::Impl::onboarding_input(const AppInput& input, Action action) {
    if (input.queued) return;
    int hit_id = 0;
    if (input.touch)
        for (const auto& hit : hits) if (hit.contains(input.x, input.y)) { hit_id = hit.id; break; }
    if (onboarding_step == OnboardingStep::Language) {
        if (const auto language = language_for_action(hit_id)) {
            if (!card_available) {
                if (onboarding_from_help) message = tr("语言设置未保存，请检查 TF 卡后重试。");
                else {
                    if (*language == settings.language) return;
                    settings.language = *language;
                    clear_library_labels();
                    message.clear();
                }
                draw_onboarding(); overlay(); return;
            }
            const auto snapshot = store.settings_snapshot();
            if (*language == settings.language && *language == snapshot.config.settings.language) return;
            save_language(snapshot, *language, !onboarding_from_help);
            draw_onboarding(); overlay(); return;
        }
    }
    if (hit_id == OnboardingFinish) { finish_onboarding(); return; }
    if (onboarding_step == OnboardingStep::Language) {
        if (onboarding_from_help && hit_id == Back) { finish_onboarding(); return; }
        if (hit_id != OnboardingNext && action != Action::NextPage) return;
        message.clear();
        onboarding_step = card_available || onboarding_from_help ? OnboardingStep::Welcome : OnboardingStep::Card;
    } else if (onboarding_step == OnboardingStep::Card) {
        if (hit_id == PowerMenu) { request_power_menu(); return; }
        if (hit_id == Back || action == Action::PreviousPage) onboarding_step = OnboardingStep::Language;
        else if (hit_id == OnboardingNext || action == Action::NextPage) onboarding_step = OnboardingStep::Welcome;
        else return;
    } else if (onboarding_step == OnboardingStep::Welcome) {
        if (hit_id == Back || action == Action::PreviousPage) onboarding_step = OnboardingStep::Language;
        else if (hit_id == OnboardingStart || action == Action::NextPage) start_practice();
        else return;
    } else if (onboarding_step == OnboardingStep::Tools) {
        if (hit_id != OnboardingNext && action != Action::NextPage) return;
        onboarding_step = OnboardingStep::Daily;
    } else if (onboarding_step == OnboardingStep::Daily) {
        if (action == Action::NextPage) finish_onboarding();
        return;
    } else if (hit_id == OnboardingNext) {
        onboarding_step = OnboardingStep::Tools;
    } else if (onboarding_tools_open) {
        if (!input.touch || (!hit_id && input.y < 104) || (hit_id && hit_id == onboarding_tool)) return;
        onboarding_tool = hit_id;
        if (!hit_id) {
            onboarding_tools_open = false;
            if (onboarding_task == OnboardingTask::CloseTools) onboarding_task = OnboardingTask::Done;
        }
    } else {
        auto turn = action;
        if (input.touch && input.y >= 104)
            turn = input.x < 205 ? Action::PreviousPage : input.x >= 479 ? Action::NextPage : Action::OpenTools;
        if (turn == Action::OpenTools) {
            onboarding_tools_open = true;
            if (onboarding_task == OnboardingTask::OpenTools) onboarding_task = OnboardingTask::CloseTools;
        } else if (turn == Action::NextPage) {
            if (onboarding_page + 1 == kPracticePageCount) onboarding_step = OnboardingStep::Tools;
            else ++onboarding_page;
            if (onboarding_task == OnboardingTask::Next) onboarding_task = OnboardingTask::Previous;
        } else if (turn == Action::PreviousPage && onboarding_page > 0) {
            --onboarding_page;
            if (onboarding_task == OnboardingTask::Previous) onboarding_task = OnboardingTask::OpenTools;
        } else return;
    }
    draw_onboarding(); overlay();
}
}
