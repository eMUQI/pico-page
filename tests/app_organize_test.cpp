#include "app_test_support.h"

namespace pico_page::app_test {
namespace {

int folder_row(const ReaderApp& app, int index) {
    return app.control_bounds_for_test(Control::OrganizeFolderBase + index) ? Control::OrganizeFolderBase + index : 0;
}

void clear_name(ReaderApp& app, Driver& driver) {
    driver.tap(Control::EntryClear);
    app.poll_background(); driver.present();
}

void type(ReaderApp& app, Driver& driver, std::string_view text) {
    for (const char c : text) driver.type_key(std::string(1, c));
    app.poll_background(); driver.present();
}

void organize_test(const fs::path& root, const fs::path& fixtures, bool async) {
    const auto books = root / "Books";
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\n");
    fs::create_directories(books / "empty");
    write(books / "full/inside.txt", "inside");
    write(books / "a.txt", std::string(6000, 'a') + "\n");
    write(books / "b.txt", "b\n");
    write(books / "b.txt.picopage/keep.json", "{}");
    fs::copy_file(fixtures / "valid.epub", books / "c.epub");
    write(books / "taken.epub", "other");
    ReaderApp app(root.string(), "organize-test", true, async); Driver driver{app};
    const FileStore store(root.string());
    const auto settle = [&] { if (app.pending_frame()) driver.present(); driver.complete_content(); };
    assert(app.initialize()); driver.present();
    opened(app, "Books/a.txt"); driver.present();
    driver.key(Input::K3); driver.present(); app.save_progress(); settle();
    const auto record = app.saved_record();
    const auto progress = read(books / "a.txt.picopage/progress.json");
    assert(record && !progress.empty());
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();
    assert(app.view() == View::Library);

    constexpr int a = Control::EntryBase + 2, b = Control::EntryBase + 3;
    driver.tap(Control::OrganizeOpen); driver.present(); settle();
    shot("organize", app);
    for (const int command : {Control::OrganizeMove, Control::OrganizeRename, Control::OrganizeDelete})
        assert(!app.control_bounds_for_test(command));
    assert(!can_hold(app, a) && !app.control_bounds_for_test(Control::Tools));
    driver.tap(a); driver.present();
    assert(app.view() == View::Library && app.control_bounds_for_test(Control::OrganizeRename));
    driver.tap(b); driver.present();
    assert(app.control_bounds_for_test(Control::OrganizeMove) && !app.control_bounds_for_test(Control::OrganizeRename));

    driver.tap(Control::OrganizeMove); driver.present(); settle();
    assert(app.view() == View::OrganizeMove);
    shot("organize-move", app);
    assert(!folder_row(app, 0) && folder_row(app, 1) && folder_row(app, 2) && !folder_row(app, 3));
    driver.tap(Control::Back); driver.present();
    assert(app.view() == View::Library && fs::exists(books / "a.txt") && app.control_bounds_for_test(Control::OrganizeMove));
    for (int i = 0; i < 10; ++i) fs::create_directories(books / "full" / std::to_string(i));
    driver.tap(Control::OrganizeMove); driver.present(); settle();
    assert(app.control_bounds_for_test(Control::Next) && folder_row(app, 1));
    driver.key(Input::K1); assert(!app.pending_frame());
    driver.key(Input::K3); driver.present();
    assert(app.control_bounds_for_test(Control::Prev) && !folder_row(app, 1));
    driver.swipe(true); assert(!app.pending_frame());
    driver.refresh();
    driver.swipe(false); driver.present();
    assert(folder_row(app, 1));
    driver.swipe(true); driver.present();
    assert(!folder_row(app, 1));
    driver.key(Input::K1); driver.present();
    assert(folder_row(app, 1));
    driver.tap(Control::OrganizeNewFolder); driver.present();
    type(app, driver, "full");
    driver.type_key("\n"); settle();
    assert(app.view() == View::TextEntry && fs::exists(books / "a.txt"));
    driver.tap(Control::Back); driver.present();
    assert(app.view() == View::OrganizeMove && folder_row(app, 1) && folder_row(app, 2));
    driver.tap(folder_row(app, 1)); settle();
    assert(app.view() == View::Library && app.status() == "已移动 2 项到「empty」");
    assert(!fs::exists(books / "a.txt") && !fs::exists(books / "a.txt.picopage"));
    assert(read(books / "empty/a.txt.picopage/progress.json") == progress && fs::exists(books / "empty/b.txt.picopage/keep.json"));
    std::string detail;
    assert(store.load_last_book(detail) == std::optional<std::string>("Books/empty/a.txt"));
    driver.tap(Control::Tools); driver.present(); settle();
    assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor == record->anchor);
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();

    constexpr int c_after_move = Control::EntryBase + 2;
    driver.tap(Control::OrganizeOpen); driver.present(); settle();
    driver.tap(c_after_move); driver.present();
    driver.tap(Control::OrganizeRename); driver.present();
    assert(app.view() == View::TextEntry);
    shot("organize-rename", app);
    clear_name(app, driver); type(app, driver, "taken");
    driver.type_key("\n"); settle();
    assert(app.view() == View::TextEntry && fs::exists(books / "c.epub") && read(books / "taken.epub") == "other");
    shot("organize-rename-taken", app);
    clear_name(app, driver); type(app, driver, "renamed");
    driver.type_key("\n"); settle();
    assert(app.view() == View::Library && app.status() == "已重命名");
    assert(!fs::exists(books / "c.epub") && fs::exists(books / "renamed.epub"));

    const auto organize = [&](std::initializer_list<int> entries) {
        driver.tap(Control::OrganizeOpen); driver.present(); settle();
        for (const int entry : entries) { driver.tap(entry); driver.present(); }
    };
    organize({Control::EntryBase + 1, Control::EntryBase + 3});
    driver.tap(Control::OrganizeDelete); driver.present();
    assert(app.view() == View::OrganizeDelete);
    shot("organize-delete", app);
    driver.key(Input::K3); driver.swipe(false);
    assert(!app.pending_frame() && app.view() == View::OrganizeDelete);
    const auto confirm = app.control_bounds_for_test(Control::OrganizeConfirm);
    assert(confirm);
    driver.drag(confirm->x + 2, confirm->y + 40, {confirm->x - 40, confirm->y + 40, confirm->x + 2, confirm->y + 40});
    assert(app.view() == View::OrganizeDelete && !app.content_busy());
    driver.tap(Control::Back); driver.present();
    assert(app.view() == View::Library && app.control_bounds_for_test(Control::OrganizeDelete) && fs::exists(books / "taken.epub"));
    driver.tap(Control::OrganizeDelete); driver.present(); driver.tap(Control::OrganizeConfirm); settle();
    assert(app.view() == View::OrganizeResult && !fs::exists(books / "taken.epub") && fs::exists(books / "full/inside.txt"));
    shot("organize-result", app);
    driver.tap(Control::OrganizeDone); settle();
    assert(app.view() == View::Library && app.control_bounds_for_test(Control::OrganizeOpen));

    organize({Control::EntryBase + 2});
    driver.tap(Control::OrganizeNewFolder); driver.present();
    assert(app.view() == View::TextEntry);
    shot("organize-new-folder", app);
    const auto empty = app.canvas().pixels();
    type(app, driver, std::string(kMaxLibraryNameBytes, 'a'));
    const auto at_limit = app.canvas().pixels();
    type(app, driver, "b");
    assert(app.canvas().pixels() != at_limit);
    driver.type_key("b"); app.poll_background();
    assert(!app.pending_frame());
    driver.type_key("\b"); app.poll_background(); driver.present();
    driver.type_key("空格"); app.poll_background(); driver.present();
    type(app, driver, "b");
    driver.type_key("\n"); assert(!app.pending_frame() && !app.content_busy());
    driver.type_key("\b"); app.poll_background(); driver.present();
    type(app, driver, "a");
    assert(app.canvas().pixels() == at_limit);
    clear_name(app, driver);
    assert(app.canvas().pixels() == empty);
    type(app, driver, "novel");
    driver.type_key("\n"); settle();
    assert(app.view() == View::Library && fs::exists(books / "novel/renamed.epub") && !fs::exists(books / "renamed.epub"));

    opened(app, "Books/novel/renamed.epub"); driver.present(); settle();
    driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();
    driver.hold(Control::Tools); driver.present(); settle();
    assert(app.view() == View::BookDetails);
    driver.tap(Control::DetailMove); driver.present(); settle();
    assert(app.view() == View::OrganizeMove);
    driver.tap(folder_row(app, 0)); settle();
    assert(app.view() == View::BookDetails && app.status() == "已移动 1 项到「书库」" && fs::exists(books / "renamed.epub"));
}

void interrupted_edit_test(const fs::path& parent) {
    enum class Interrupted { Move, Delete, Rename };
    for (const auto interrupted : {Interrupted::Move, Interrupted::Delete, Interrupted::Rename}) {
        const auto root = parent / std::to_string(static_cast<int>(interrupted)), books = root / "Books";
        write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\n");
        fs::create_directories(books / "target");
        write(books / "a.txt", std::string(6000, 'a') + "\n");
        write(books / "b.txt", "b\n");
        ReaderApp app(root.string(), "organize-test", true, true); Driver driver{app};
        const auto settle = [&] { if (app.pending_frame()) driver.present(); driver.complete_content(); };
        const auto interrupt = [&](ContentJob::Kind kind, int control) {
            ContentJob::delay_starts_for_test(kind, std::chrono::milliseconds(200));
            driver.tap(control);
            if (app.pending_frame()) app.complete_frame(true);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
            while (std::chrono::steady_clock::now() < deadline) {
                app.poll_background();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            assert(app.content_busy() && sleep_frame(app)); driver.present();
            ContentJob::delay_starts_for_test(kind, {});
            app.wake(); driver.present(); settle();
        };
        assert(app.initialize()); driver.present();
        opened(app, "Books/a.txt"); driver.present();
        driver.key(Input::K3); driver.present(); app.save_progress(); settle();
        const auto record = app.saved_record();
        driver.tap(342, 500); driver.present(); driver.tap(Control::Library); driver.present(); settle();
        if (interrupted == Interrupted::Delete) {
            driver.hold(Control::Tools); driver.present(); settle();
            driver.tap(Control::DetailDelete); driver.present(); settle();
            interrupt(ContentJob::Kind::ManageBook, Control::ManageConfirm);
            assert(!fs::exists(books / "a.txt") && app.view() == View::Library);
            assert(!app.control_bounds_for_test(Control::Tools));
            continue;
        }
        driver.tap(Control::OrganizeOpen); driver.present(); settle();
        driver.tap(Control::EntryBase + 1); driver.present();
        if (interrupted == Interrupted::Rename) {
            driver.tap(Control::OrganizeRename); driver.present();
            assert(app.view() == View::TextEntry && sleep_frame(app)); driver.present();
            app.wake(); driver.present(); settle();
            assert(app.view() == View::Library && fs::exists(books / "a.txt"));
            continue;
        }
        driver.tap(Control::OrganizeMove); driver.present(); settle();
        interrupt(ContentJob::Kind::EditLibrary, folder_row(app, 1));
        assert(fs::exists(books / "target/a.txt") && !fs::exists(books / "a.txt"));
        assert(app.view() == View::Library && app.control_bounds_for_test(Control::OrganizeOpen));
        driver.tap(Control::Tools); driver.present(); settle();
        assert(app.view() == View::Reading && app.saved_record() && app.saved_record()->anchor == record->anchor);
    }
}

void book_end_test(const fs::path& root, bool async) {
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n");
    write(root / "Books/short.txt", "only page\n");
    ReaderApp app(root.string(), "book-end-test", true, async); Driver driver{app};
    assert(app.initialize()); driver.present();
    opened(app, "Books/short.txt"); driver.present(); driver.complete_content();
    app.save_progress(); driver.complete_content();
    const auto saved = app.saved_record();
    const auto body = app.canvas().pixels();
    driver.key(Input::K3); driver.present();
    assert(app.view() == View::Reading && app.canvas().pixels() != body && app.control_bounds_for_test(Control::Library));
    shot("book-end", app);
    driver.key(Input::K3); assert(app.view() == View::Reading);
    if (app.pending_frame()) driver.present();
    assert(app.saved_record() == saved && !app.save_due());
    driver.tap(Control::Library); driver.present(); driver.complete_content();
    assert(app.view() == View::Library);
}


void rare_name_test(const fs::path& root, const fs::path& font) {
    fs::create_directories(root / "Books"); fs::create_directories(root / "Fonts");
    fs::copy_file(font, root / "Fonts/LXGWWenKai-Regular.ttf");
    write(root / "PicoPage/settings.toml", "schema_version=1\n[onboarding]\ndone=true\n[library]\nsort='name'\n");
    for (const auto* name : {"冊.txt", "龘.txt"}) write(root / "Books" / name, "text\n");
    ReaderApp app(root.string(), "rare-name-test", true, false); Driver driver{app};
    assert(app.initialize()); driver.present();
    driver.tap(Control::OrganizeOpen); driver.present();
    const auto sheet = [&](int row) {
        driver.tap(Control::EntryBase + row); driver.present();
        driver.tap(Control::OrganizeDelete); driver.present();
        assert(app.view() == View::OrganizeDelete);
        constexpr int text_top = 720;
        const auto& canvas = app.canvas();
        const std::vector<std::uint8_t> text(canvas.data() + text_top * canvas.stride(), canvas.data() + canvas.pixels().size());
        driver.tap(Control::Back); driver.present();
        driver.tap(Control::EntryBase + row); driver.present();
        return text;
    };
    assert(sheet(0) != sheet(1));
}
}

void run_app_organize_suite(const Context& ctx) {
    rare_name_test(ctx.card / "OrganizeRareName", ctx.font);
    interrupted_edit_test(ctx.card / "OrganizeInterrupted");
    for (const bool async : {false, true}) {
        const std::string mode = async ? "Async" : "Sync";
        organize_test(ctx.card / ("Organize" + mode), ctx.fixtures, async);
        book_end_test(ctx.card / ("BookEnd" + mode), async);
    }
}

}
