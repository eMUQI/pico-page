#include "app_impl.h"

namespace pico_page {

bool ReaderApp::Impl::lock_required() const {
    return card_available && (passcode_state == passcode::State::Unreadable || passcode_record.lock_screen);
}

bool ReaderApp::Impl::in_private_shelf() const {
    return is_private_library_path(folder) || is_private_library_path(book_path);
}

bool ReaderApp::Impl::opens_private_shelf(int x, int y) {
    constexpr int touch_margin = 18;
    return view == View::Library && folder.empty() && !organizer.active && !hits.empty() && card_available &&
           passcode_state == passcode::State::Ready &&
           Hit{0, 0, page_left + text_width(tr("书库"), 32) + touch_margin, 104, 0}.contains(x, y);
}

bool ReaderApp::Impl::sleep_keeps_page() const {
    return !settings.sleep_hide_book && !lock_required() && !in_private_shelf();
}

void ReaderApp::Impl::draw_privacy() {
    view = View::PrivacySettings;
    hits.clear(); canvas.clear(); header(tr("隐私"), Back, tr("设置"));
    constexpr int rows_top = 112, option_height = 124, row_height = 88, notes_gap = 40;
    const auto toggle = [](bool on) { return on ? Row::Trail::On : Row::Trail::Off; };
    int y = rows(rows_top, {{PrivacyHideBook, tr("休眠画面隐藏书籍"), tr("不显示封面、书名、正文和阅读位置"), "", toggle(settings.sleep_hide_book)},
                            {PrivacyLock, tr("锁屏密码"), tr("开机和唤醒后，输入 4 位数字"), "", toggle(passcode_record.lock_screen)},
                            {PrivacyShelf, tr("私密书架"), tr("不出现在书库、最近阅读和统计中")}}, option_height);
    if (passcode_state == passcode::State::Ready) {
        rule(y - 2);
        y = rows(y, {{PrivacyChange, tr("修改密码")}}, row_height);
    }
    y += notes_gap;
    y = note(tr("用来防止旁人随手翻看，不加密书籍。取出 TF 卡后，仍可读到卡上的全部内容。"), y) + 20;
    note(tr("忘记密码时，在电脑上删除 TF 卡中的 PicoPage/lock.toml。"), y);
    footer_bar(notice());
}

void ReaderApp::Impl::privacy_control(int id) {
    message.clear();
    switch (id) {
    case PrivacyHideBook: {
        if (!begin_settings_edit(true)) return;
        auto values = edit_snapshot.config.settings;
        values.sleep_hide_book = !values.sleep_hide_book;
        std::string detail;
        if (store.apply_settings(edit_snapshot, values, false, detail) == StoreStatus::Ok)
            settings.sleep_hide_book = values.sleep_hide_book;
        else message = tr("隐私设置未保存，请检查 TF 卡后重试");
        draw_privacy();
        break;
    }
    case PrivacyLock: ask_passcode(passcode_record.lock_screen ? PasscodeStep::DisableLock : PasscodeStep::EnableLock); break;
    case PrivacyShelf: ask_passcode(PasscodeStep::OpenShelf); break;
    case PrivacyChange: ask_passcode(PasscodeStep::Change); break;
    default: draw_privacy(); break;
    }
    overlay();
}

void ReaderApp::Impl::ask_passcode(PasscodeStep goal) {
    passcode_entry = {};
    passcode_entry.goal = goal;
    if (goal == PasscodeStep::Unlock) locked = true;
    else shelf_from_library = view == View::Library;
    passcode_entry.step = passcode_state == passcode::State::Missing ? PasscodeStep::Choose : goal;
    if (passcode_entry.step == PasscodeStep::Choose) passcode_entry.notice = tr("用于锁屏和私密书架");
    draw_passcode();
}

void ReaderApp::Impl::draw_unreadable_passcode() {
    header(tr("锁屏密码"), 0);
    int y = headline(tr("无法读取密码文件"), 140) + 12;
    y = note(tr("设备暂时不能使用，书籍和阅读进度不受影响。"), y) + 24;
    const char* steps[] = {tr("取出 TF 卡，在电脑上打开"), tr("删除 PicoPage 中以 lock.toml 开头的文件"),
                           tr("插回 TF 卡，重启后重新设置密码")};
    int number = 0;
    for (const auto* step : steps) {
        const int left = page_left + 40, width = page_right - left;
        const int height = paragraph(step, 0, 28, 1, left, width, false), row = std::max(88, height + 36);
        label(std::to_string(++number), page_left, y + (row - height) / 2 + 4, 28, 32, muted);
        paragraph(step, y + (row - height) / 2, 28, 1, left, width);
        y += row;
        if (number < static_cast<int>(std::size(steps))) rule(y - 2);
    }
    action({PowerMenu, tr("关机 / 重启")});
}

void ReaderApp::Impl::draw_passcode() {
    view = View::Passcode;
    hits.clear(); canvas.clear();
    passcode_entry.dirty = false;
    if (passcode_state == passcode::State::Unreadable) { draw_unreadable_passcode(); return; }

    const auto step = passcode_entry.step, goal = passcode_entry.goal;
    const bool choosing = step == PasscodeStep::Choose || step == PasscodeStep::Repeat;
    passcode_entry.waiting = !choosing && passcode_attempts.blocked(passcode::Attempts::Clock::now());
    const bool waiting = passcode_entry.waiting;
    if (step != PasscodeStep::Unlock && shelf_from_library) header("", Back);
    else if (step != PasscodeStep::Unlock)
        header(goal == PasscodeStep::Change ? tr("修改密码") : choosing ? tr("设置密码") :
               goal == PasscodeStep::OpenShelf ? tr("私密书架") : tr("锁屏密码"), Back, tr("隐私"));

    const std::string title = waiting ? trf("{seconds} 秒后再试", {{"seconds", std::to_string(passcode::Attempts::wait.count())}}) :
        step == PasscodeStep::Repeat ? tr("再输入一次") :
        step != PasscodeStep::Choose ? tr("输入密码") :
        goal == PasscodeStep::Change ? tr("输入新密码") : tr("输入 4 位数字");
    const std::string notice_text = waiting
        ? trf("已连续输错 {count} 次。忘记密码时，请查看官网使用指南。", {{"count", std::to_string(passcode::Attempts::limit)}})
        : passcode_entry.notice;
    constexpr float dot_radius = 14.5f;
    constexpr int title_top = 290, dot_pitch = 72;
    const std::uint8_t ink = waiting ? unavailable : 1;
    int y = title_top + title_lines(title, page_left, title_top, page_width, 44, true, 2, 1, true, true) + 56;
    for (std::size_t i = 0; i < passcode::digit_count; ++i) {
        const float x = 342 + (static_cast<float>(i) - (passcode::digit_count - 1) / 2.f) * dot_pitch;
        if (i < passcode_entry.digits.size()) disc(x, y, dot_radius, ink);
        else ring(x, y, dot_radius, 2.5f, ink);
    }
    y += 48;
    if (!notice_text.empty()) title_lines(notice_text, page_left, y, page_width, 24, false, 3, muted, true, true);

    constexpr int columns = 3, key_width = 180, key_step = 216, key_height = 104, touch_width = 684 / columns;
    rule(keyboard_top, 1, 0, 684);
    for (int row = 1; row < 4; ++row) rule(keyboard_top + 1 + row * key_height);
    const auto key = [&](int cell, int id, const std::string& name, int size) {
        const int column = cell % columns, top = keyboard_top + 2 + cell / columns * key_height;
        label_center(name, page_left + column * key_step, top + (key_height - size - 8) / 2, key_width, size, ink);
        if (!waiting) hits.push_back({column * touch_width, top, touch_width, key_height, id});
    };
    for (int digit = 1; digit <= 9; ++digit) key(digit - 1, PasscodeDigitBase + digit, std::to_string(digit), 32);
    key(10, PasscodeDigitBase, "0", 32);
    key(11, PasscodeBackspace, tr("退格"), 24);
}

bool ReaderApp::Impl::passcode_key(const AppInput& input) {
    if (!input.touch || content_loading || sleep_destination_captured) return false;
    const auto found = std::find_if(hits.begin(), hits.end(), [&](const Hit& hit) { return hit.contains(input.x, input.y); });
    if (found == hits.end() || found->id < PasscodeBackspace || found->id > PasscodeDigitBase + 9) return false;
    if (const auto& bounds = input.touch_bounds; bounds &&
        (!found->contains(bounds->min_x, bounds->min_y) || !found->contains(bounds->max_x, bounds->max_y))) return true;
    auto& digits = passcode_entry.digits;
    if (digits.size() == passcode::digit_count) return true;
    if (found->id == PasscodeBackspace) {
        if (digits.empty()) return true;
        digits.pop_back();
    } else digits += static_cast<char>('0' + found->id - PasscodeDigitBase);
    passcode_entry.dirty = true;
    return true;
}

void ReaderApp::Impl::flush_passcode() {
    if (view != View::Passcode || display.busy() || content_loading || sleep_destination_captured) return;
    if (passcode_entry.waiting) {
        if (passcode_attempts.blocked(passcode::Attempts::Clock::now())) return;
        passcode_entry.notice = "";
        draw_passcode(); overlay();
    } else if (passcode_entry.digits.size() == passcode::digit_count) submit_passcode();
    else if (passcode_entry.dirty) {
        draw_passcode();
        display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay, RefreshIntent::Content,
                         RefreshRegion{0, 104, 684, keyboard_top - 104}});
    }
}

void ReaderApp::Impl::submit_passcode() {
    if (!locked && !bookmark_io_ready()) return;
    const auto digits = std::exchange(passcode_entry.digits, std::string());
    auto& step = passcode_entry.step;
    const auto goal = passcode_entry.goal;
    passcode_entry.notice = "";
    if (step == PasscodeStep::Choose) {
        passcode_entry.chosen = digits;
        step = PasscodeStep::Repeat;
    } else if (step == PasscodeStep::Repeat) {
        const auto chosen = std::exchange(passcode_entry.chosen, std::string());
        if (chosen == digits) {
            passcode::Record record;
            const bool lock_screen = goal == PasscodeStep::EnableLock || passcode_record.lock_screen;
            const bool saved = passcode::create(digits, lock_screen, record) && store_passcode(record);
            finish_passcode(saved);
            return;
        }
        step = PasscodeStep::Choose;
        passcode_entry.notice = tr("两次输入不一致，请重新设置");
    } else if (!passcode::matches(passcode_record, digits)) {
        passcode_attempts.fail(passcode::Attempts::Clock::now());
        passcode_entry.notice = tr("密码不正确，请重新输入");
    } else {
        passcode_attempts.succeed();
        if (goal == PasscodeStep::Unlock) { finish_unlock(); return; }
        if (goal != PasscodeStep::Change) {
            auto record = passcode_record;
            record.lock_screen = goal == PasscodeStep::EnableLock || (goal == PasscodeStep::OpenShelf && record.lock_screen);
            finish_passcode(record.lock_screen == passcode_record.lock_screen || store_passcode(record));
            return;
        }
        step = PasscodeStep::Choose;
    }
    draw_passcode(); overlay();
}

bool ReaderApp::Impl::store_passcode(const passcode::Record& record) {
    std::string detail;
    const bool saved = passcode::save(root, record, detail);
#ifdef ESP_PLATFORM
    if (!saved) ESP_LOGW("reader_app", "Passcode not saved: %s", detail.c_str());
#endif
    if (saved) { passcode_record = record; passcode_state = passcode::State::Ready; }
    return saved;
}

void ReaderApp::Impl::finish_passcode(bool saved) {
    message = saved ? "" : tr("密码设置未保存，请检查 TF 卡后重试");
    int error_number = 0;
    if (saved) store.create_top_level_directory(kPrivateLibraryRoot, error_number);
    if (saved && passcode_entry.goal == PasscodeStep::OpenShelf) {
        folder = kPrivateLibraryRoot;
        library_page = 0;
        scan_library(LibraryScanMode::Navigate);
        draw_library();
    } else draw_privacy();
    overlay();
}

void ReaderApp::Impl::close_private_book() {
    if (!is_private_library_path(book_path)) return;
    message.clear();
    abandon_content();
    if (counting_job) counting_job->cancel();
    close_current_book();
    chapter_session_in_library = false;
    release_chapter_session();
    counting_session.reset();
    clear_prefetch();
    clear_body_cache();
}

void ReaderApp::Impl::leave_private_shelf() {
    message.clear();
    close_private_book();
    if (!is_private_library_path(folder)) return;
    folder.clear();
    library_page = 0;
    scan_library(LibraryScanMode::Navigate);
}

void ReaderApp::Impl::return_to_shelf_origin() {
    if (shelf_from_library) draw_library();
    else draw_privacy();
    overlay();
}

void ReaderApp::Impl::draw_empty_private_shelf(int top) {
    int y = headline(tr("这里还没有书"), top) + 12;
    y = note(tr("放进来的书不出现在书库、最近阅读和统计中。"), y) + 34;
    y = rows(y, {{0, tr("从书库移入"), tr("在书库点「整理」，选中书后移动到「私密书架」")},
                 {0, tr("从电脑放入"), tr("把书复制到 TF 卡的 Private/ 文件夹")}}, 124);
    note(tr("下次在书库长按左上角的「书库」，也能打开这里。"), y + 40);
}

void ReaderApp::Impl::show_home() {
    draw_library();
    update_boot();
    if (home_first_boot && view == View::Library) start_onboarding(false);
}

void ReaderApp::Impl::capture_sleep_destination() {
    if (!locked) {
        sleep_onboarding = view == View::Onboarding;
        sleep_origin = origin_for(view);
    }
    sleep_destination_captured = true;
}

void ReaderApp::Impl::finish_unlock() {
    locked = false;
    if (std::exchange(home_pending, false)) { show_home(); overlay(true); }
    else resume_after_sleep();
}

void ReaderApp::Impl::resume_after_sleep() {
    if (sleep_onboarding) { draw_onboarding(); overlay(true); }
    else if (card_available && sleep_origin == Origin::Reading && has_book()) {
        if (async_content) { statistics_resume_open = true; open(book_path); }
        else recover_body();
    } else return_to_origin(sleep_origin, true);
}

}
