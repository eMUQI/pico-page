#pragma once

#include "../firmware/components/reader_app/clock_panel.h"
#include "../firmware/components/reader_app/controls.h"
#include "../firmware/components/reader_app/content_cache.h"
#include "../firmware/components/reader_app/content_job.h"
#include "../firmware/components/reader_app/help_content.h"
#include "../firmware/components/reader_app/library_listing.h"
#include "../firmware/components/reader_app/reading_footer.h"
#include "image_fixtures.h"
#include "pico_page/app.h"
#include "pico_page/document.h"
#include "pico_page/host_work_probe.h"
#include "pico_page/provision.h"
#include "pico_page/released_tap.h"
#include "pico_page/sleep_input.h"
#include "pico_page/store.h"
#include "pico_page/update.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace pico_page::app_test {

namespace fs = std::filesystem;
using app_detail::Control;

#ifdef PICO_PAGE_WRAP_MALLOC_TEST
extern std::string counted_dictionary;
extern std::atomic<unsigned> dictionary_preparations;
extern std::string unreadable_cover;
extern std::atomic<unsigned> cover_read_attempts;
extern std::atomic<unsigned> cover_read_failures;
extern std::atomic<bool> fail_wait_footer_malloc;
extern std::atomic<unsigned> failed_wait_footer_mallocs;
extern std::atomic<std::size_t> fail_next_malloc_bytes;
#endif

#ifdef PICO_PAGE_WRAP_LIBRARY_IO_TEST
extern thread_local ino_t library_fault_inode;
extern thread_local dev_t library_fault_device;
extern thread_local int library_read_failure_after;
extern thread_local int library_read_entries;
extern thread_local bool library_dirty_errno;
extern thread_local std::string library_stat_failure_path;
extern thread_local int library_stat_failure;
#endif

inline const std::string kSyncConfig =
    "schema_version = 1\ndom_version = 20260812\nendpoint = \"https://example.invalid\"\n"
    "username = \"test-user\"\nuserkey = \"test-only-placeholder\"\ndevice_id = \"app-test\"\n";

struct Context {
    fs::path card;
    fs::path fixtures;
    const char* font = "";
};

inline void poll_pause(unsigned& spins) {
    if (spins < 32) {
        ++spins;
        std::this_thread::yield();
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

std::string read(const fs::path& path);
void write(const fs::path& path, const std::string& value);
void use_unified_footer_layout(const fs::path& card);
void opened(ReaderApp& app, const std::string& book);
int dictionary_panel_top(const ReaderApp& app);
bool same_outside_source_row(const std::vector<std::uint8_t>& shown, const std::vector<std::uint8_t>& expected);
bool sleep_frame(ReaderApp& app);
bool can_hold(const ReaderApp& app, int control);
/** True when the radio mark at the left of a full-width choice row is filled. */
bool choice_marked(const ReaderApp& app, int control);
/** True when the contents row carries the arrow that marks a located target. */
bool toc_row_located(const ReaderApp& app, std::size_t index);
/** Pixel at an offset from the top-left corner of an entry's cover in the card view. */
std::uint8_t card_cover_pixel(const ReaderApp& app, int entry, int x, int y);
std::vector<std::uint8_t> footer_pixels(const ReaderApp& app, int left, int right);
void shot(const char* name, const ReaderApp& shown);

#define present() present_at(__LINE__)
#define check_remote() check_remote_at(__LINE__)
#define sync_view() sync_view_at(__LINE__)

/** Center of a control on the presented screen; aborts at the caller's line when it is missing. */
struct ControlTap {
    int id, line;
    ControlTap(int control, int caller = __builtin_LINE()) : id(control), line(caller) {}
    std::pair<int, int> center(const ReaderApp& app) const;
};

struct Driver {
    ReaderApp& app;
    std::uint64_t sequence = 0;
    std::function<void(const Frame&)> frame_observer = {};
    void key(Input key);
    void tap(ControlTap control);
    void hold(ControlTap control);
    std::pair<int, int> key_center(const std::string& label) const;
    void type_key(const std::string& label);
    void tap(int x, int y);
    void drag(int x, int y, AppInput::TouchBounds bounds);
    void swipe(bool next, int x = 300, int y = 480, bool queued = false);
    void hold(int x, int y);
    void input_during_refresh(Input key, bool touch = false, int x = 0, int y = 0);
    void present_at(int line);
    void complete_content();
    void present_pagination_footer();
    void close();
    void refresh();
    void portal(PortalStatus status);
    void sync_view_at(int line);
    NetworkOperation check_remote_at(int line);
    void confirm_upload(const NetworkOperation& upload);
    void typography();
};

void open_contents(Driver& driver);
void jump_digits(Driver& driver, std::string_view digits);

void run_app_covers_suite(const Context& ctx);
void run_app_card_flow_suite(const Context& ctx);
void run_app_content_failure_suite(const Context& ctx);
void run_app_dictionary_suite(const Context& ctx);
void run_app_sleep_suite(const Context& ctx);
void run_app_lock_screen_suite(const Context& ctx);
void run_app_typography_suite(const Context& ctx);
void run_app_keys_suite(const Context& ctx);
void run_app_navigation_suite(const Context& ctx, std::string_view filter = {});
void run_app_txt_suite(const Context& ctx);
void run_app_sync_suite(const Context& ctx);
void run_app_bookmarks_suite(const Context& ctx);
void run_app_organize_suite(const Context& ctx);
void run_app_privacy_suite(const Context& ctx);

}
