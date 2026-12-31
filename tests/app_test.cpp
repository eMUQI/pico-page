#include "app_test_support.h"

int main(int argc, char** argv) {
    using namespace pico_page::app_test;
    assert(argc == 3 || argc == 4);
    char temporary[] = "/tmp/pico-app-XXXXXX";
    const char* directory = mkdtemp(temporary);
    assert(directory);
    const Context ctx{fs::path(directory), fs::path(argv[1]), argv[2]};
    if (argc == 4) {
        const std::string_view arg(argv[3]);
        constexpr std::string_view prefix = "--suite=";
        if (arg.rfind(prefix, 0) == 0) {
            const std::string_view suite = arg.substr(prefix.size());
            if (suite == "covers") run_app_covers_suite(ctx);
            else if (suite == "card_flow") run_app_card_flow_suite(ctx);
            else if (suite == "content_failure") run_app_content_failure_suite(ctx);
            else if (suite == "dictionary") run_app_dictionary_suite(ctx);
            else if (suite == "sleep") run_app_sleep_suite(ctx);
            else if (suite == "lock_screen") run_app_lock_screen_suite(ctx);
            else if (suite == "typography") run_app_typography_suite(ctx);
            else if (suite == "keys") run_app_keys_suite(ctx);
            else if (suite == "navigation") run_app_navigation_suite(ctx);
            else if (suite == "txt") run_app_txt_suite(ctx);
            else if (suite == "sync") run_app_sync_suite(ctx);
            else if (suite == "bookmarks") run_app_bookmarks_suite(ctx);
            else if (suite == "organize") run_app_organize_suite(ctx);
            else if (suite == "privacy") run_app_privacy_suite(ctx);
            else { std::cerr << "Unknown suite: " << suite << '\n'; return 2; }
            fs::remove_all(ctx.card);
            return 0;
        }
        run_app_navigation_suite(ctx, arg);
        fs::remove_all(ctx.card);
        return 0;
    }
    run_app_navigation_suite(ctx);
    run_app_keys_suite(ctx);
    run_app_dictionary_suite(ctx);
    run_app_content_failure_suite(ctx);
    run_app_lock_screen_suite(ctx);
    run_app_typography_suite(ctx);
    run_app_txt_suite(ctx);
    run_app_covers_suite(ctx);
    run_app_sync_suite(ctx);
    run_app_sleep_suite(ctx);
    run_app_bookmarks_suite(ctx);
    run_app_organize_suite(ctx);
    run_app_privacy_suite(ctx);
    run_app_card_flow_suite(ctx);
    fs::remove_all(ctx.card);
    std::cout << "reader app display, progress protection, typography, cover and stale network checks: passed\n";
    return 0;
}
