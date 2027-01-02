#pragma once

#include "content_cache.h"
#include "pico_page/i18n.h"
#include "content_job.h"
#include "library_listing.h"
#include "chapter_jump.h"
#include "clock_panel.h"
#include "controls.h"
#include "help_content.h"
#include "font_error_message.h"
#include "reading_footer.h"
#include "pico_page/clock_time.h"
#include "pico_page/stage_timer.h"
#include "pico_page/host_work_probe.h"
#include "pico_page/app.h"
#include "pico_page/document.h"
#include "pico_page/passcode.h"
#include "pico_page/provision.h"
#include "pico_page/store.h"
#include "pico_page/update.h"
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <functional>
#include <map>
#include <set>
#include <sys/stat.h>
#include <utility>
#ifdef ESP_PLATFORM
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

namespace pico_page {
#ifndef ESP_PLATFORM
const char* host_firmware_version();
#endif
namespace app_detail {
using graphics::decode_utf8;
inline constexpr int footer_top = 1128, footer_text_top = 1154, toolbar_top = 1080;
// The front bezel hides canvas rows 1212-1215 and shades the rows just above them.
inline constexpr int bottom_bar_visual_end = 1208;
constexpr int bottom_bar_text_top(int bar_top) { return (bar_top + bottom_bar_visual_end) / 2 - 15; }
struct TypographyRange {
    int minimum, maximum, step;

    int adjust(int value, int direction) const {
        return direction > 0 ? std::min(value + step, maximum) : std::max(value - step, minimum);
    }
};
inline constexpr TypographyRange font_size_px_range{28, 72, 2};
inline constexpr TypographyRange margin_px_range{16, 52, 4};
inline constexpr TypographyRange line_height_percent_range{120, 165, 5};
inline constexpr TypographyRange gap_percent_range{0, 100, 20};
inline int hundredths(double value) { return static_cast<int>(std::lround(value * 100)); }

inline constexpr int fullscreen_margin_y_px = 24;
inline constexpr int fullscreen_notice_top = 1216 - fullscreen_margin_y_px + 2;
inline constexpr char kProjectHome[] = "picopage.wulu.zone";
inline constexpr int viewer_left = 24, viewer_top = 104, viewer_width = 636, viewer_height = 1088;
inline constexpr int viewer_toolbar_height = 104, viewer_action_left = 456;
inline constexpr int viewer_contrast_levels = 3;
inline constexpr auto inline_image_delay = std::chrono::milliseconds(250);
inline constexpr auto dictionary_loading_panel_delay = std::chrono::milliseconds(500);
inline constexpr std::size_t kMaxScannedFonts = 256;
inline constexpr std::size_t kMaxFontChoices = kMaxScannedFonts + 1;
inline constexpr const char* kSleepFallbackNotice = "本次使用简洁屏保";
inline constexpr const char *content_revision = "epub-native-v1";
struct FontSizeRestore {
    graphics::Font* font;
    int pixels;
    FontSizeRestore(graphics::Font& value, bool restore)
        : font(restore ? &value : nullptr), pixels(value.pixel_size()) {}
    ~FontSizeRestore() { if (font && pixels > 0 && font->pixel_size() != pixels) font->set_pixel_size(pixels); }
};

struct Row {
    int id = 0;
    std::string title = {}, description = {}, value = {};
    enum class Trail : std::uint8_t { Chevron, None, On, Off } trail = Trail::Chevron;
    bool enabled = true;
    bool book_font = false;
    std::string command = {};
};
struct Choice {
    int id = 0;
    std::string title = {}, description = {};
    bool selected = false;
    bool book_font = false;
};
struct Tab {
    int id = 0;
    std::string title = {};
    bool selected = false;
};
enum class Emphasis { None, Left, Right };
struct ActionButton {
    int id = 0;
    std::string label = {};
    bool enabled = true;
};
struct Hit {
    int x, y, w, h, id;
    bool contains(int px, int py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};
struct PageEffectChoice {
    PageEffect effect;
    const char* title;
    const char* description;
};
inline constexpr PageEffectChoice page_effect_choices[] = {
    {PageEffect::Off, "关闭", "沿用当前刷新模式"},
    {PageEffect::Ripple, "水波纹", "条带依次展开，翻页可能更慢"},
    {PageEffect::Diagonal, "斜掠", "从页角斜向展开，翻页可能更慢"},
    {PageEffect::TouchPosition, "随点按位置", "上下斜掠，中部和按键水平展开"},
};
static_assert(std::size(page_effect_choices) == EffectTouchPosition - EffectOff + 1);
inline std::string basename(const std::string &path) {
    const auto i = path.find_last_of('/');
    return path.substr(i == std::string::npos ? 0 : i + 1);
}
inline const char* revision_for(const std::string& path, const DocumentMetadata& metadata) {
    return txt_name(path) ? txt_content_revision(metadata.txt_encoding) : content_revision;
}
inline std::string snippet(std::u32string_view text, std::size_t limit) {
    std::string result;
    std::size_t count = 0;
    bool space = false;
    for (char32_t c : text) {
        if (count == limit) break;
        if (c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) continue;
        if (c < 0x20 || c == 0x7f || c == U' ' || c == 0x3000 || c == 0x2028 || c == 0x2029 || c == 0xa0) {
            space = !result.empty();
            continue;
        }
        if (space) { result += ' '; ++count; space = false; if (count == limit) break; }
        if (c < 0x80) result += static_cast<char>(c);
        else if (c < 0x800) { result += static_cast<char>(0xc0 | (c >> 6)); result += static_cast<char>(0x80 | (c & 0x3f)); }
        else if (c < 0x10000) {
            result += static_cast<char>(0xe0 | (c >> 12)); result += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            result += static_cast<char>(0x80 | (c & 0x3f));
        } else {
            result += static_cast<char>(0xf0 | (c >> 18)); result += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
            result += static_cast<char>(0x80 | ((c >> 6) & 0x3f)); result += static_cast<char>(0x80 | (c & 0x3f));
        }
        ++count;
    }
    return result;
}
}
using namespace app_detail;

struct ReaderApp::Impl final : DisplayBackend {
    std::string root, writer, book_path, folder, message, last_book;
    FileStore store;
    bool controlled_storage = false;
    struct VerifiedFile { off_t size; time_t modified; ino_t inode; DocumentMetadata identity; };
    std::map<std::string, VerifiedFile> identities;
    bool open_document(const std::string& path, std::string& error) {
        struct stat before{}, after{};
        const auto full = root + "/" + path;
        const bool stat_ok = stat(full.c_str(), &before) == 0;
        const auto found = identities.find(path);
        const bool reuse = controlled_storage && stat_ok && found != identities.end() &&
            found->second.size == before.st_size && found->second.modified == before.st_mtime &&
            found->second.inode == before.st_ino;
        const bool opened = reuse ? document.open_verified(full, found->second.identity, error, {},
            path == book_path ? verified_reader_index() : EpubDocument::VerifiedIndex{}) :
            document.open(full, error, {}, path == book_path ? document.book_index() : EpubDocument::VerifiedIndex{});
        if (!opened) { identities.erase(path); return false; }
        if (controlled_storage && stat_ok && stat(full.c_str(), &after) == 0 &&
            before.st_size == after.st_size && before.st_mtime == after.st_mtime && before.st_ino == after.st_ino) {
            if (identities.size() >= 8 && found == identities.end()) identities.erase(identities.begin());
            identities[path] = {after.st_size, after.st_mtime, after.st_ino, document.metadata()};
        }
        return true;
    }
    graphics::Canvas canvas;
    graphics::Font ui, body;
    graphics::Font library_font{128U * 1024, 1024};
    std::string library_font_path;
    bool library_uses_body = false, library_font_reload = true, body_font_reload = false;
    Display display{*this};
    Session session{display};
    ReadingStatistics statistics_collector;
    StatisticsOptions statistics_options;
    std::shared_ptr<const StatisticsReport> statistics_report;
    StoreStatus statistics_status = StoreStatus::Ok;
    std::uint64_t statistics_resolved_id = 0;
    bool statistics_loading = false, statistics_save_failed = false;
    bool statistics_redraw = false, statistics_running = false, statistics_flush_requested = false;
    bool statistics_resume_open = false, statistics_confirmed = false;
    bool statistics_serial_transfer = false, statistics_lost_on_handoff = false, statistics_sleep_flushed = false;
    std::uint64_t statistics_writer = 0, statistics_mount = 1, statistics_generation = 0;
    std::uint64_t statistics_book = 0, statistics_session = 0, statistics_layout = 0, statistics_revision = 0;
    std::uint64_t statistics_next_sample_ms = 0, statistics_retry_ms = 0, statistics_commit_after_ms = 0;
    std::map<std::uint64_t, StatisticsBookSource> statistics_sources;
    std::shared_ptr<StatisticsWork> statistics_pending;
    std::optional<std::pair<View, int>> statistics_waiting_control;
    StatisticsQuery statistics_last_query;
    std::optional<StatisticsBookSource> statistics_lookup;
#ifndef ESP_PLATFORM
    std::function<StatisticsClock()> statistics_test_clock;
#endif
    std::uint64_t statistics_milliseconds() const;
    void defer_statistics_commit() { statistics_commit_after_ms = statistics_milliseconds() + background_idle_ms; }
    StatisticsClock statistics_now() const;
    void adopt_timezone_offset(int offset_minutes);
    void adopt_statistics_options(StatisticsOptions options);
    void open_statistics_book();
    bool statistics_body_visible() const;
    void pause_statistics();
    void resume_statistics();
    void confirm_statistics_body(const Frame& frame);
    void run_statistics(bool allow_start, bool idle);
    bool statistics_worker_idle();
    bool flush_statistics_for_handoff();
    void start_statistics_work(std::shared_ptr<StatisticsWork> work);
    void retire_statistics_mount();
    void complete_statistics_work(StatisticsWork& work);
    std::shared_ptr<StatisticsWork> statistics_batch();
    void request_statistics(StatisticsQuery query, std::optional<StatisticsBookSource> lookup = {});
    void cancel_statistics_query();
    std::optional<StatisticsWork::Kind> statistics_mutation() const;
    bool statistics_mutating() const { return statistics_mutation().has_value(); }
    void save_statistics_options(StatisticsOptions options);
    void clear_statistics(std::uint64_t book_id);
    void redraw_statistics_when_ready();

    InputRouter router;
    EpubDocument document;
    EpubDocument::VerifiedIndex verified_reader_index() const {
        const auto found = identities.find(book_path);
        if (!controlled_storage || found == identities.end() ||
            found->second.identity.book_id != document.metadata().book_id) return {};
        return document.verified_epub_index();
    }
    Chapter chapter;
    graphics::AuthorFonts author_fonts, counting_fonts;
    bool author_fonts_stable = true, author_fonts_released = false;
    void release_author_fonts() {
        author_fonts_released |= !author_fonts.faces.empty();
        author_fonts.clear();
        typography_preview.reset();
    }
    graphics::Page page;
    std::optional<graphics::Canvas> body_canvas;
    bool body_bookmarked = false;
    std::unique_ptr<graphics::Canvas> viewer_original;
    bool image_viewing = false;
    int image_contrast_level = 0;
    graphics::LayoutSpec body_spec;
    std::vector<Hit> body_links;
    void clear_body_cache() {
        body_canvas.reset(); body_links.clear(); viewer_original.reset();
        image_viewing = false; image_contrast_level = 0;
    }
    static bool same_layout(const graphics::LayoutSpec& a, const graphics::LayoutSpec& b) {
        return a.left == b.left && a.top == b.top && a.width == b.width && a.height == b.height &&
               a.font_px == b.font_px && a.line_height == b.line_height &&
               a.indent_chars == b.indent_chars && a.paragraph_gap == b.paragraph_gap && a.justify == b.justify &&
               a.original_weight_adjustment == b.original_weight_adjustment &&
               a.original_epub == b.original_epub && a.txt_reflow == b.txt_reflow &&
               a.bleed_to_screen_top == b.bleed_to_screen_top;
    }
    static bool body_cache_room() {
#ifdef ESP_PLATFORM
        return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 1536U * 1024 &&
               heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) > 416U * 1024;
#else
        return true;
#endif
    }
    std::optional<graphics::Page> next_page;
    std::unique_ptr<graphics::Canvas> next_bitmap;
    std::uint64_t bitmap_hits = 0;
    graphics::LayoutSpec next_spec;
    std::size_t warm_cursor = 0;
    bool prefetch_done = false;
    void clear_prefetch() {
        next_bitmap.reset();
        next_page.reset();
        warm_cursor = 0;
        prefetch_done = false;
    }
    bool prefetch_due(bool allow_unsaved = false) const {
        return !sleep_cover_deadline && !power_menu_wait && (allow_unsaved || !session.needs_save()) && view == View::Reading && !image_viewing && has_book() && card_available && !usb_prepared &&
               !display.busy() && !deferred && !save_job && !bookmark_job && !foreground_job && !pending_content && !body_images_pending && !prefetch_done;
    }
    void prepare_next(const std::function<bool()>& stop);
    ReaderSettings settings, draft;
    void adopt_settings(const ReaderSettings& values) {
        settings = values;
        graphics::set_text_edges(values.fine_text_edges ? graphics::TextEdges::Fine : graphics::TextEdges::Reduced);
    }
    struct TypographyPreview {
        Chapter chapter;
        graphics::AuthorFonts fonts;
        bool fonts_stable = true;
        ContentCacheEntry cache;
        std::size_t chapter_index = 0;
    };
    std::optional<TypographyPreview> typography_preview;
    std::size_t typography_preview_offset = 0;
    bool typography_preview_failed = false;
    enum class OnboardingStep { Language, Card, Welcome, Practice, Tools, Daily };
    enum class OnboardingTask { Next, Previous, OpenTools, CloseTools, Done };
    OnboardingStep onboarding_step = OnboardingStep::Language;
    OnboardingTask onboarding_task = OnboardingTask::Next;
    int onboarding_page = 0, onboarding_tool = 0;
    bool onboarding_from_help = false, onboarding_tools_open = false;
    bool sleep_onboarding = false, error_onboarding_help = false;
    void draw_onboarding();
    void draw_practice(const std::string& finish);
    void start_onboarding(bool from_help);
    void start_practice();
    void finish_onboarding();
    void onboarding_input(const AppInput& input, Action action);
    void draw_turn_regions(int x, int y, int width, int height, int selected, std::uint8_t divider = 1);
    std::size_t help_page = help_contents;
    int help_zone = HelpTools, help_key = HelpKey2, help_position = 0, help_device = 0;
    SettingsSnapshot edit_snapshot;
    View view = View::Library;
    struct PowerReturn {
        struct FreePixels {
            void operator()(void* pixels) const {
                PP_HOST_WORK(--host_work::power_canvas_live_blocks;)
                std::free(pixels);
            }
        };
        std::array<std::unique_ptr<void, FreePixels>, 8> blocks;
        std::size_t block_count;
        std::vector<Hit> hits;
        std::string message;

        PowerReturn() noexcept : block_count(0) {}
    };
    std::optional<PowerReturn> power_return;
    View power_return_view = View::Library;
    std::optional<View> power_menu_wait;
    bool capture_power_return();
    bool request_power_menu();
    PowerAction power_selected = PowerAction::None;
    PowerRequest power_request;
    bool sleep_requested_by_key = false;
    bool power_save_failed = false;
    bool power_progress_saved = false, power_reading = false;
    bool save_for_power(std::string& unsaved);
    void release_power_work();
    bool prepare_battery_shutdown();
    void draw_power_menu();
    void close_power_menu();
    void draw_power_state(const std::string& state, const std::vector<std::pair<std::string, std::string>>& facts);
    void draw_restarting(std::vector<std::pair<std::string, std::string>> facts);
    void draw_power_off(bool manual = false);
    enum class Origin : std::uint8_t { Reading, Library, Settings };
    Origin error_origin = Origin::Library, sleep_origin = Origin::Library, loading_origin = Origin::Library;
    bool sleep_destination_captured = false;
    passcode::Record passcode_record;
    passcode::State passcode_state = passcode::State::Missing;
    passcode::Attempts passcode_attempts;
    enum class PasscodeStep : std::uint8_t { Unlock, OpenShelf, EnableLock, DisableLock, Change, Choose, Repeat };
    struct PasscodeEntry {
        PasscodeStep goal = PasscodeStep::Unlock, step = PasscodeStep::Unlock;
        std::string digits, chosen;
        const char* notice = "";
        bool dirty = false, waiting = false;
    } passcode_entry;
    bool locked = false, home_pending = false, home_first_boot = false, shelf_from_library = false;
    bool lock_required() const;
    bool in_private_shelf() const;
    bool opens_private_shelf(int x, int y);
    void return_to_shelf_origin();
    bool sleep_keeps_page() const;
    bool sleep_overlays_page() const { return settings.sleep_overlay && sleep_keeps_page(); }
    void draw_privacy();
    void privacy_control(int id);
    void ask_passcode(PasscodeStep goal);
    void draw_passcode();
    void draw_unreadable_passcode();
    bool passcode_key(const AppInput& input);
    void flush_passcode();
    void submit_passcode();
    bool store_passcode(const passcode::Record& record);
    void finish_passcode(bool saved);
    void leave_private_shelf();
    void close_private_book();
    void draw_empty_private_shelf(int top);
    void show_home();
    void capture_sleep_destination();
    void finish_unlock();
    void resume_after_sleep();
    bool sleep_waiting_for_worker = false;
    std::optional<View> view_lost_to_sleep;
    bool usb_prepared = false, usb_active = false, usb_confirm = false;
    UsbTransferAction usb_action = UsbTransferAction::None;
    std::optional<View> usb_request_view;
    WifiStatus wifi_status;
    network::Hold manual_hold, sync_hold, wifi_hold, account_hold;
    std::optional<WifiTargets> manual_target, sleep_wifi_target;
    std::optional<WifiOperation> wifi_request;
    std::uint64_t wifi_sequence = 0, wifi_worker = 0;
    WifiOperation::Kind wifi_kind = WifiOperation::Kind::Connect;
    std::vector<provision::SavedWifi> wifi_saved;
    std::vector<provision::NearbyWifi> wifi_nearby;
    std::string pinned_wifi_ssid, wifi_notice, wifi_choice, pending_wifi_record;
    std::int64_t last_clock_sync_at = 0, pending_clock_sync_at = 0;
    std::chrono::steady_clock::time_point clock_sync_retry_at{};
    enum class ClockFeedback { Idle, Success, Cancelled, Failed };
    ClockFeedback clock_feedback = ClockFeedback::Idle;
    std::string clock_notice;
    bool clock_from_sync = false;
    enum class WifiPage { Home, Mode, Saved, Detail, Forget, Add, Joining, JoinFailed, Joined };
    WifiPage wifi_page = WifiPage::Home, wifi_entry_page = WifiPage::Home;
    enum class PresentedWifiAction { Other, Disconnect, ReplacedDisconnect };
    PresentedWifiAction presented_wifi_action = PresentedWifiAction::Other;
    bool wifi_from_sync = false, wifi_from_transfer = false, wifi_scanned = false, account_from_sync = false;
    std::size_t wifi_add_page = 0;
    provision::WifiCredentials join_draft;
    bool join_manual = false, join_open = false, join_secured = false;
    bool join_link = false;
    ClockFeedback join_clock = ClockFeedback::Idle;
    WifiPage join_origin = WifiPage::Add;
    LinkFailure join_failure = LinkFailure::None;
    std::string join_error;
    bool join_unsaved = false;
    struct TextEntry {
        enum class Field { None, WifiPassword, WifiName, Endpoint, Username, Password, FolderName, FileName };
        Field field = Field::None;
        std::string value;
        bool masked = false, shift = false;
        enum class Layer { Letters, Digits, Symbols };
        Layer layer = Layer::Letters;
        bool field_dirty = false, keys_dirty = false;
        bool enter_key_drawn_enabled = true;
        enum class NameIssue { None, InputRejected, InUse, WriteFailed };
        NameIssue name_issue = NameIssue::None;
        bool is_library_name() const { return field == Field::FolderName || field == Field::FileName; }
    } entry;
    struct AccountDraft {
        std::string endpoint, username, password;
        bool had_saved_config = false;
        bool changed = false;
        enum class Check { None, Accepted, Rejected } check = Check::None;
    } account;
    enum class AccountPage { Form, Verifying, Remove };
    AccountPage account_page = AccountPage::Form;
    std::optional<sync::Config> account_check;
    std::string account_notice;
    PortalAction portal_action = PortalAction::None;
    PortalStatus portal;
    bool portal_closing = false;
    bool portal_live = false, portal_requested = false, portal_open_wifi = false;
    std::uint64_t portal_generation = 0;
    View portal_request_view = View::Import;
    bool portal_station = false;
    bool portal_ready_received = false;
    std::optional<Frame> pending;
    std::optional<NetworkOperation> network_request;
    std::shared_ptr<std::atomic_bool> network_cancel;
    std::optional<Anchor> remote_anchor;
    std::optional<sync::PartPosition> remote_place;
    std::optional<std::size_t> remote_toc_entry;
    struct UploadSnapshot {
        ReadingRecord record;
        std::string xpointer;
    };
    std::optional<UploadSnapshot> outgoing_upload, unconfirmed_upload;
    std::optional<ReadingRecord> acknowledged_record;
    sync::Config acknowledged_config, uncertain_config;
    enum class SyncState { Unchecked, NoRecord, Same, Different, Unmapped, Uploaded, Uncertain,
                           Unauthorized, Failed, LinkFailed, ConfigChanged, Uploading, Confirming, Comparing, MissingUpload };
    SyncState sync_state = SyncState::Unchecked;
    enum class SyncSubtab { Progress, Clock };
    SyncSubtab sync_subtab = SyncSubtab::Progress;
    double remote_fraction = -1;
    std::string remote_device;
    bool sync_link_pinned = false;
    std::string sync_link_name;
    sync::Config sync_config, badge_config;
    bool badge_configured = false, tools_save_pending = false;
    void refresh_badge_config() {
        std::string detail;
        badge_configured = sync::load_config(root, badge_config, detail);
    }
    std::uint64_t network_sequence = 0, active_network = 0;
    std::uint64_t network_worker_id = 0;
    int network_after_cancel = 0;
    bool network_closing_upload = false;
    View network_return_view = View::Sync;
    bool sync_checked = false;
    std::string sync_status;
    LibraryListing library_listing;
    enum class LibraryListingRefresh { Scan, Reorder, ReorderVisible };
    bool library_listing_dirty = false;
    LibraryListingRefresh library_listing_refresh = LibraryListingRefresh::Scan;
    bool library_reorder_retried = false;
    struct CoverThumbnail {
        std::string path;
        off_t size;
        time_t modified;
        std::vector<std::uint8_t> pixels;
        std::string title = {}, author = {};
    };
    static constexpr std::size_t kCoverSlots = 10, kRoomyCoverSlots = 30, kCoverlessBooks = 128;
    static constexpr std::size_t kRoomyCoverFreeBytes = 3U * 1024 * 1024;
    std::vector<CoverThumbnail> covers;
    void remember_cover(CoverThumbnail cover);
    bool release_cover_images();
    std::unique_ptr<ContentJob> cover_job;
    std::optional<ContentJob::Request> pending_covers;
    std::vector<ContentJob::CoverSource> visible_requests;
    std::optional<LibraryItemDetails> library_resume_labels;
    ContentJob::CoverSource& request_library_item(const std::string& path);
    void clear_library_labels(std::string_view path = {});
    void invalidate_library_metadata() {
        cancel_covers();
        covers.clear();
        library_resume_labels.reset();
    }
    std::uint64_t cover_generation = 0;
    static constexpr unsigned kCoverAttempts = 3;
    unsigned cover_attempts = 0;
    std::string cover_notice;
    std::chrono::steady_clock::time_point cover_retry_after{};
    void cancel_covers() {
        ++cover_generation; pending_covers.reset(); visible_requests.clear();
        if (cover_job) cover_job->cancel();
    }
    void pause_covers() {
        if (!cover_job || cover_job->request.generation != cover_generation) return;
        ++cover_generation;
        if (cover_job->request.kind == ContentJob::Kind::LibraryCovers) {
            pending_covers = cover_job->request;
            pending_covers->generation = cover_generation;
        }
        cover_job->cancel();
    }
    void stop_covers() { cancel_covers(); cover_job.reset(); }
    void poll_covers(bool input_pending);
    void schedule_library_details();
    std::vector<Hit> hits, links;
    struct ReturnPoint {
        Anchor anchor;
        std::size_t page_end;
        bool expires_on_page_turn;
    };
    static constexpr std::size_t max_return_points = 8;
    std::vector<ReturnPoint> return_points, confirmed_return_points;
    bool has_return_bar() const { return !return_points.empty(); }
    void remember_return_point(bool expires_on_page_turn);
    sync::PartPosition confirmed_page_end;
    struct PageBoundary {
        std::size_t chapter, start, end;
        std::uint32_t part;
        bool return_bar, part_end, last_part;
    };
    std::vector<PageBoundary> page_history, computed_pages;
    void clear_page_history() { page_history.clear(); computed_pages.clear(); }
    void record_boundary(std::vector<PageBoundary>& entries, std::size_t start, std::size_t end) {
        const auto next = readable_offset(end);
        for (const auto& entry : entries)
            if (entry.chapter == chapter_index && entry.part == chapter.part &&
                entry.return_bar == has_return_bar() && entry.start == start && entry.end == next) return;
        if (entries.size() == 64) entries.erase(entries.begin());
        entries.push_back({chapter_index, start, next, chapter.part, has_return_bar(),
                           next == chapter.text.size(), chapter.last_part});
    }
    std::size_t chapter_index = 0, offset = 0, library_page = 0, toc_page = 0;
    std::vector<std::size_t> toc_starts, toc_visible;
    std::set<std::size_t> toc_collapsed;
    bool toc_locate_current = false, library_grid = false;
    std::string library_sort = "recent";
    BookmarkList bookmarks;
    bool contents_bookmarks = false;
    bool contents_jump_open = false, contents_jump_percent = false;
    bool contents_jump_accepts_queued_keys = false;
    std::string contents_jump_input;
    std::optional<std::size_t> contents_jump_current, contents_jump_located;
    std::optional<chapter_jump::EpubTocIndex> contents_jump_epub_index;
    int contents_jump_current_percent = 0, contents_jump_located_percent = -1;
    struct ContentsJumpPreview {
        std::optional<std::size_t> target_toc, current_toc;
        std::optional<chapter_jump::Position> target_position;
        std::uint64_t value = 0, minimum = 0, maximum = 0;
        int current_percent = 0, target_percent = 0;
        bool out_of_range = false, can_step_down = false, can_step_up = false;
        bool can_jump = false, same_position = false;
    };
    std::size_t bookmark_page = 0;
    mutable std::vector<std::uint32_t> bookmark_offsets;
    mutable std::string bookmark_offsets_resource;
    mutable std::uint32_t bookmark_offsets_part = 0;
    mutable std::uint64_t bookmark_offsets_version = 0;
    std::uint64_t bookmark_version = 1;
    bool bookmarks_usable() const {
        return bookmarks.status == StoreStatus::Ok || bookmarks.status == StoreStatus::Missing;
    }
    void load_bookmarks(BookmarkList* loaded = nullptr) {
        bookmarks = loaded ? std::move(*loaded) :
            store.load_bookmarks(book_path, document.metadata().book_id, revision_for(book_path, document.metadata()));
        ++bookmark_version;
        bookmark_page = 0;
    }
    bool bookmarked(std::size_t start, std::size_t end) const {
        if (!bookmarks_usable() || bookmarks.bookmarks.empty()) return false;
        if (bookmark_offsets_version != bookmark_version || bookmark_offsets_resource != chapter.resource ||
            bookmark_offsets_part != chapter.part) {
            bookmark_offsets.clear();
            for (const auto& bookmark : bookmarks.bookmarks) {
                std::uint32_t position;
                if (chapter.offset_for(bookmark.anchor, position)) bookmark_offsets.push_back(position);
            }
            std::sort(bookmark_offsets.begin(), bookmark_offsets.end());
            bookmark_offsets_version = bookmark_version;
            bookmark_offsets_resource = chapter.resource;
            bookmark_offsets_part = chapter.part;
        }
        const auto first = std::lower_bound(bookmark_offsets.begin(), bookmark_offsets.end(), start);
        return first != bookmark_offsets.end() && *first < end;
    }
    std::vector<std::size_t> page_bookmarks() const {
        std::vector<std::size_t> found;
        if (!bookmarks_usable()) return found;
        for (std::size_t i = 0; i < bookmarks.bookmarks.size(); ++i) {
            std::uint32_t position;
            if (chapter.offset_for(bookmarks.bookmarks[i].anchor, position) && position >= page.start && position < page.end)
                found.push_back(i);
        }
        return found;
    }
    void bookmark_ribbon(int cx, int top, int height, bool filled) {
        constexpr int half = 12, notch = 12;
        for (int y = 0; y < height; ++y) {
            const int cut = y < height - notch ? -1 : y - (height - notch);
            for (int x = -half; x < half; ++x) {
                const bool inside = cut < 0 || x < -cut || x >= cut;
                const bool edge = y < 3 || x < -half + 3 || x >= half - 3 ||
                                  (cut >= 0 && ((x >= -cut - 3 && x < -cut) || (x >= cut && x < cut + 3)));
                if (inside && (filled || edge)) canvas.pixel(cx + x, top + y, 1);
            }
        }
    }
    std::string bookmark_problem() const {
        switch (bookmarks.status) {
        case StoreStatus::Ok: case StoreStatus::Missing: return {};
        case StoreStatus::IdentityMismatch:
            return tr("书签文件与当前原书不符，未使用其中的书签。原文件已保留；本书加书签时，旧文件改名后保留在同一目录。");
        case StoreStatus::Invalid:
            return tr("书签文件无法读取，已保留原文件，暂不能添加或删除书签。阅读进度不受影响。");
        case StoreStatus::UnsupportedVersion:
            return tr("书签文件由较新的固件写入，本固件无法读取，原文件未修改。阅读进度不受影响。");
        default:
            return tr("书签文件读取失败，请检查 TF 卡后重新打开本书。阅读进度不受影响。");
        }
    }
    std::unique_ptr<ContentJob> bookmark_job;
    bool bookmark_adding = false;
    void toggle_bookmark();
    void poll_bookmark(bool redraw = true) {
        if (!bookmark_job || !async_content) return;
        if (!bookmark_job->started()) {
            if ((save_job && save_job->started()) || counting_job || cover_job ||
                (foreground_job && foreground_job->started() && !foreground_job->done())) return;
            if (!bookmark_job->start()) {
                bookmark_job->result.bookmark_status = StoreStatus::IoError;
                if (!finish_bookmark(redraw) && !redraw) { bookmark_drain_failed = true; bookmark_drain_message = message; }
            }
            return;
        }
        if (!bookmark_job->done() || (redraw && display.busy())) return;
        finish_bookmark(redraw);
    }
    bool bookmark_drain_failed = false;
    std::string bookmark_drain_message;
    std::string bookmark_error;
    void pause_foreground() {
        const auto& request = foreground_job->request;
        if (request.management || request.library_edit || request.kind == ContentJob::Kind::ClearCache) {
            foreground_job->resume();
            return;
        }
        if (request.generation == foreground_generation && !ContentJob::dictionary_kind(request.kind) &&
            (content_loading || inline_image_pending)) {
            pending_content = request;
            pending_content->generation = ++foreground_generation;
        }
        foreground_job->cancel();
    }
    void wait_for_foreground() {
        if (!foreground_job || !foreground_job->started()) return;
        foreground_job->resume();
        foreground_job->wait();
    }
    void drain_bookmark() {
        if (!bookmark_job) return;
        if (!bookmark_job->started()) {
            stop_covers(); clear_prefetch(); stop_counting_job();
            wait_for_foreground();
            if (save_job && save_job->started()) { save_job->wait(); poll_save(); }
            poll_bookmark(false);
        }
        if (bookmark_job) {
            bookmark_job->wait();
            if (!finish_bookmark(false)) { bookmark_drain_failed = true; bookmark_drain_message = message; }
        }
    }
    bool bookmark_io_ready() {
        drain_bookmark();
        if (!bookmark_drain_failed) return true;
        bookmark_drain_failed = false;
        bookmark_error.clear();
        error(bookmark_drain_message);
        return false;
    }
    bool finish_bookmark(bool redraw);
    std::string library_home_root;
    bool folder_root = false;
    bool library_scan_failed() const {
        return library_listing.status != LibraryScan::Complete && library_listing.status != LibraryScan::Limited &&
               library_listing.status != LibraryScan::Partial;
    }
    const char* library_scan_notice() const;
    struct LibraryProblem {
        std::string title, summary;
        std::vector<std::string> steps;
        int action = 0;
        const char* action_label = "";
    };
    LibraryProblem library_problem() const;
    void draw_library_problem(const LibraryProblem& problem, int top);
    CardIssue card_issue = CardIssue::Removed;
    reading_footer::Position footer_position = reading_footer::Position::Pages;
    reading_footer::Device footer_device = reading_footer::Device::Battery;
    bool footer_charging = false;
    bool footer_pages_complete = false, footer_pages_failed = false;
    PageEffect page_effect = PageEffect::Off;
    bool refresh_from_settings = false, help_from_settings = false, typography_from_settings = false;
    Origin origin_for(View source) const;
    const char *return_label(Origin origin) const {
        if (view == View::Error && error_onboarding_help) return tr("返回使用说明");
        switch (origin) {
        case Origin::Reading: return card_available ? tr("恢复阅读") : tr("返回书库");
        case Origin::Library: return tr("返回书库");
        case Origin::Settings: return tr("返回设置");
        }
        return tr("返回书库");
    }
    void return_to_origin(Origin origin, bool full = false) {
        if (locked) { ask_passcode(PasscodeStep::Unlock); overlay(full); return; }
        if (view == View::Error && error_onboarding_help) {
            error_onboarding_help = false; help_page = help_contents; draw_help(); overlay(full); return;
        }
        if (origin == Origin::Reading && has_book()) { recover_body(); return; }
        if (origin == Origin::Settings) {
            draft = {}; edit_snapshot = {}; reset_overrides = false;
            leave_join(WifiPage::Home);
            std::fill(account.password.begin(), account.password.end(), '\0');
            account = {}; entry = {};
            draw_settings();
        } else draw_library();
        overlay(full);
    }
    std::string detail_path, detail_position, detail_error;
    std::shared_ptr<BookManagementWork> management;
    struct Organizer {
        bool active = false, from_details = false, entry_from_targets = false;
        std::vector<std::string> selected, names;
        std::shared_ptr<LibraryEditWork> work;
        std::size_t folder_page = 0;
        std::string extension, original_name, relocated_detail;
    } organizer;
    bool organizer_selected(const std::string& path) const;
    std::string folder_label(const std::string& path) const;
    const Entry* listed_entry(const std::string& path) const;
    std::string organizer_item_title(const std::string& path) const;
    std::string organizer_item_names() const;
    std::string organizer_folder() const;
    void open_organizer();
    void close_organizer();
    void leave_organizer();
    void draw_organizer(bool decode, bool& undecoded);
    void draw_move_targets();
    void draw_organizer_deletion();
    void draw_organizer_result();
    void open_name_entry(bool folder_name);
    void draw_name_entry();
    void name_entry_done();
    void begin_library_edit(std::shared_ptr<LibraryEditWork> work);
    void cancel_library_edit();
    void finish_library_edit(const std::shared_ptr<LibraryEditWork>& work);
    bool organizer_back();
    bool organizer_control(int id);
    void close_current_book();
    bool drawing_error = false;
    DocumentMetadata detail_metadata;
    std::unique_ptr<graphics::Canvas> detail_cover;
    static constexpr int detail_cover_width = 156, detail_cover_height = 208;
    ProgressResult detail_progress;
    std::optional<std::uint64_t> detail_size;
    std::uint64_t detail_generation = 0;
    std::optional<std::uint64_t> detail_statistics_ms;
    bool detail_statistics_due = false, detail_statistics_redraw = false;
    struct ReadingTotals {
        int day;
        std::uint64_t today_ms, week_ms, month_ms;
        bool same_durations(const ReadingTotals& other) const {
            return today_ms == other.today_ms && week_ms == other.week_ms && month_ms == other.month_ms;
        }
    };
    std::optional<ReadingTotals> reading_totals;
    bool reading_totals_failed = false, reading_totals_redraw = false, statistics_leave_after_save = false;
    bool reading_totals_due() const;
    static StatisticsQuery reading_totals_query(int today);
    void adopt_reading_totals(const StatisticsWork& work);
    void draw_reading_totals();
    void redraw_reading_totals();
    std::optional<int> battery_percent;
    static constexpr int low_battery_percent = 20;
    int battery_level = 100;
    bool battery_notice_pending = false;
    std::string battery_notice;
    bool battery_low() const { return battery_percent && *battery_percent <= low_battery_percent && !battery_charging; }
    void track_battery_level();
    void present_footer_notice();
    std::uint64_t ui_sequence = 0;
    bool book_scope = true, card_available = true, font_fallback = false, builtin_body = false, weight_unavailable = false,
         reset_overrides = false;
    unsigned body_updates = 0;
    std::string effective_font, effective_weight, last_recorded;
    std::vector<std::string> fonts;
    static constexpr std::size_t fonts_per_screen = 6;
    bool font_picker_open = false, font_entry_reset = false;
    std::size_t font_picker_page = 0;
    std::string font_entry, font_entry_weight;
    std::function<void()> deferred;
    bool save_failed = false, notice_shown = false;
    bool turned = false;
    static constexpr const char *kFallbackFontNotice = "所选字体不可用，已使用替代字体";
    static constexpr const char *kWeightUnavailableNotice = "所选字重不可用，保留字体原有字重";
    static constexpr const char *kBuiltinFontNotice = "未找到正文字体，已使用内置字体";
    static constexpr const char *kMissingNotice = "部分字符无法显示，可在排版中更换字体";
    static constexpr const char *kSaveFailed = "进度未保存，请检查 TF 卡后重试";
    static constexpr std::size_t not_counting = static_cast<std::size_t>(-1);
    static constexpr std::size_t max_pages_bytes = kPageIndexBytes;
    PageIndices chapter_pages;
    std::vector<bool> counted;
    std::vector<bool> counted_live;
    std::string pages_name, pages_header, font_identity;
    std::shared_ptr<FileDigest> font_scan;
    static constexpr unsigned font_scan_slices_with_page_index = 16;
    std::optional<unsigned> font_scan_slice_limit;
    unsigned completed_font_scan_slices = 0;
    bool pages_cache_disabled = false;
    std::string body_font_path() const {
        return builtin_body ? "" : root + "/" +
            (font_fallback ? "Fonts/LXGWWenKai-Regular.ttf" : effective_font);
    }
    Chapter counting_chapter;
    bool async_content = false;
    std::uint64_t counting_generation = 0;
    bool allow_pagination_metric_cache = true;
    std::shared_ptr<PaginationSession> counting_session;
    void invalidate_counting() {
        ++counting_generation;
        counting_session.reset();
        font_scan_slice_limit.reset();
        completed_font_scan_slices = 0;
    }
    bool reclaim_counting_session() {
        allow_pagination_metric_cache = false;
        return yield_counting_session();
    }
    bool yield_counting_session() {
        if (!counting_session) return false;
        if (counting_job && counting_job->request.session) counting_job->cancel();
        counting_session.reset();
        return true;
    }
    std::unique_ptr<ContentJob> counting_job;
    std::unique_ptr<ContentJob> foreground_job;
    unsigned mapping_start_attempts = 0;
    std::chrono::steady_clock::time_point mapping_start_retry{};
    std::optional<ContentJob::Request> pending_content;
    std::shared_ptr<DictionarySession> dictionary_session;
    std::chrono::steady_clock::time_point dictionary_panel_due{}, dictionary_slow_due{};
    bool dictionary_slow = false;
    std::vector<DictionaryItem> dictionary_items;
    std::vector<DictionaryItem> dictionary_failed_sources;
    std::size_t dictionary_list_page = 0, dictionary_source = 0, dictionary_entry = 0, dictionary_entry_base = 0;
    bool dictionary_list_complete = true, dictionary_full = false, dictionary_search_all = true;
    bool dictionary_missing_glyphs = false, dictionary_omitted_fields = false;
    bool dictionary_previous_exhausted = false, dictionary_next_exhausted = false;
    int dictionary_retry_direction = 0;
    std::size_t dictionary_layout_anchor = 0, dictionary_picker_page = 0;
    bool dictionary_choosing = false, dictionary_settings_from_lookup = false, dictionary_settings_changed = false;
    std::string dictionary_return_notice, dictionary_settings_source;
    int dictionary_page_move = 0;
    int dictionary_touch_y = 0;
    std::string dictionary_notice, dictionary_headword, dictionary_name, dictionary_matched_word;
    dictionary::Selection dictionary_selection;
    dictionary::Selection dictionary_contact_anchor;
    std::uint64_t dictionary_contact = 0;
    std::size_t dictionary_trigger = 0;
    int dictionary_drag_dx = 0, dictionary_drag_dy = 0;
    bool dictionary_selecting = false, dictionary_manual = false;
    bool dictionary_selection_dirty = false, dictionary_query_pending = false, dictionary_close_pending = false;
    std::vector<dictionary::Candidate> dictionary_candidates;
    std::vector<dictionary::Entry> dictionary_entries;
    bool dictionary_more_entries = false, dictionary_page_end = true;
    std::shared_ptr<const std::vector<dictionary::Field>> dictionary_definition;
    std::vector<dictionary::TextCursor> dictionary_pages;
    dictionary::TextCursor dictionary_next;
    std::uint32_t dictionary_page_number = 0;
    graphics::Page dictionary_page;
    void queue_dictionary(ContentJob::Request request);
    void open_dictionary_settings(bool from_lookup = false);
    void leave_dictionary_settings();
    void draw_dictionary_sources();
    void cancel_dictionary_sources();
    void select_dictionary(std::size_t source);
    void navigate_dictionary(int direction);
    void draw_dictionary_settings();
    void begin_dictionary(int x, int y, bool selecting = false);
    bool dictionary_contact_input(const AppInput& input, bool accepted);
    void submit_dictionary_selection();
    void flush_dictionary_selection();
    void reset_dictionary_contact();
    void query_dictionary(bool retry = false, bool defer_panel = false);
    void poll_dictionary_panel();
    void page_dictionary(int movement = 0, bool redraw = true);
    void draw_dictionary();
    void finish_dictionary(ContentJob& job);
    void dictionary_control(int id, bool by_scalar = false);
    void release_dictionary_lookup();
    void close_dictionary();
    std::optional<dictionary::Selection> dictionary_range_step(int id, bool by_scalar) const;
    std::pair<int, int> dictionary_bounds(bool full) const;
    graphics::LayoutSpec dictionary_layout(bool full) const;
    std::shared_ptr<const ContentCacheEntry> chapter_cache, recent_chapter_cache;
    bool chapter_cache_write_needed = false, recent_cache_write_needed = false;
    void adopt_chapter_cache(ContentCacheEntry entry) {
        if (entry.bytes.empty()) return;
        chapter_cache_write_needed = !entry.from_disk;
        chapter_cache = std::make_shared<ContentCacheEntry>(std::move(entry));
    }
    std::unique_ptr<ContentJob> prepared_chapter;
    std::shared_ptr<ChapterSession> chapter_session;
    std::size_t chapter_stream_bytes = 0;
    static constexpr std::size_t maximum_library_chapter_stream_bytes = 1024U * 1024;
    bool chapter_session_in_library = false;
    bool has_original_next_part() const {
        return chapter_session && chapter_session.use_count() == 1 && !chapter.last_part &&
            reading_detail() == ChapterLoad::Original &&
            chapter_session->document.has_chapter_stream(chapter_index, ChapterLoad::Original, chapter.part + 1);
    }
    void cancel_chapter_prefetch() {
        if (counting_job && counting_job->request.chapter_prefetch) counting_job->cancel();
        prepared_chapter.reset();
    }
    void release_chapter_session() {
        cancel_chapter_prefetch();
        chapter_session.reset(); chapter_stream_bytes = 0; chapter_session_in_library = false;
    }
    std::uint64_t chapter_prefetch_hits = 0;
    std::size_t prepared_chapter_size_bytes = 0;
    bool chapter_prefetch_attempted = false;
    bool chapter_prefetch_cancelled_for_pressure = false;
    bool chapter_prefetch_due(bool allow_unsaved = false) const;
    void prepare_chapter();
    void finish_chapter(ContentJob& job, PageTurnOrigin origin);
    std::optional<std::chrono::steady_clock::time_point> chapter_feedback_after;
    std::unique_ptr<graphics::Canvas> prepared_image;
    std::vector<std::size_t> prepared_image_failures;
    std::uint64_t foreground_generation = 0;
    PP_DIAGNOSTIC(std::uint64_t diagnostic_session = 0, diagnostic_layout = 0;)
    bool content_loading = false, image_prepared = false;
    bool inline_image_pending = false, body_images_pending = false;
    std::chrono::steady_clock::time_point inline_image_after = std::chrono::steady_clock::time_point::max();
    std::string prepared_image_error;
    enum class ChapterCacheRetention { Discard, Keep };
    void abandon_content(ChapterCacheRetention cache_retention = ChapterCacheRetention::Discard) {
        cancel_covers();
        ++foreground_generation;
        if (foreground_job) {
            foreground_job->cancel();
            const auto& edit = foreground_job->request.library_edit;
            if (foreground_job->started() && edit && edit->action != LibraryEditWork::Action::ListFolders) organizer = {};
        }
        pending_content.reset();
        if (cache_retention == ChapterCacheRetention::Discard) {
            chapter_cache.reset(); recent_chapter_cache.reset();
            chapter_cache_write_needed = recent_cache_write_needed = false;
        }
        chapter_prefetch_attempted = false;
        release_chapter_session();
        chapter_feedback_after.reset();
        content_loading = image_prepared = false;
        inline_image_pending = false;
        prepared_image.reset();
        prepared_image_failures.clear();
    }
    Hit loading_cancel{};
    void loading(const std::string &status) {
        loading_origin = origin_for(view);
        const bool panel = view == View::Tools || view == View::Contents || view == View::Typography ||
                           view == View::Refresh || view == View::Sync || view == View::Confirmation;
        if (panel && body_canvas) canvas = *body_canvas;
        else if (panel || view == View::Error) canvas.fill_rect(0, 104, 684, 1112, 15);
        const int top = view == View::TextEntry ? keyboard_top :
            view == View::StorageSettings || view == View::BookManagement || view == View::OrganizeDelete || view == View::Passcode ? 1080 :
            panel || view == View::Reading || view == View::Error ? footer_top : footer_zone;
        content_loading = true;
        view = View::Loading;
        hits.clear();
        canvas.fill_rect(0, top, 684, 1216 - top, 15);
        if (top == footer_zone) rule(top, 1, 0, 684);
        const int text_top = bottom_bar_text_top(top), cancel_width = text_width(tr("取消"), 24);
        label(status, page_left, text_top, 24, page_width - cancel_width - 48, muted);
        label(tr("取消"), page_right - cancel_width, text_top, 24, cancel_width);
        loading_cancel = {page_right - cancel_width - 36, top, 684 - page_right + cancel_width + 36, 1216 - top, Dismiss};
        hits.push_back(loading_cancel);
        overlay();
    }
    void close_image_viewer() {
        viewer_original.reset();
        image_viewing = false; image_contrast_level = 0;
        view = View::Reading;
        if (body_canvas && body_bookmarked != bookmarked(page.start, page.end) && render_body(offset)) { overlay(); return; }
        if (body_canvas) canvas = *body_canvas;
        links = body_links;
        overlay();
    }
    void draw_image_viewer(bool full = false);
    const graphics::ImageBox* image_at(int x, int y) const {
        if (view != View::Reading || image_viewing || content_loading || display.busy() ||
            pending || !card_available || usb_prepared || y >= reading_touch_bottom())
            return nullptr;
        for (const auto& link : links)
            if (link.contains(x, y)) return nullptr;
        for (const auto& box : page.images)
            if (!box.resource.empty() && x >= box.x && x < box.x + box.width &&
                y >= box.y && y < box.y + box.height)
                return &box;
        return nullptr;
    }
    void trim_glyph_caches_for_free_memory(std::size_t required_free_bytes) {
#ifdef ESP_PLATFORM
        for (auto* font : {&library_font, &body, &ui}) {
            const auto available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            if (available >= required_free_bytes) return;
            const auto cached = font->cached_glyph_bytes();
            font->trim_glyph_cache(cached - std::min(cached, required_free_bytes - available), font->cached_glyphs());
            if (font->cached_glyph_bytes() < cached) ++cache_evictions;
        }
#else
        static_cast<void>(required_free_bytes);
#endif
    }
    void make_room_for_cold_image() {
        trim_glyph_caches_for_free_memory(ContentJob::cold_image_memory_required_bytes + 256U * 1024);
    }
    void begin_image_viewer(const graphics::ImageBox& box) {
        if (!body_canvas && !body_cache_room()) {
            message = tr("内存不足，无法查看图片");
            footer(); overlay();
            return;
        }
        body_canvas = canvas;
        body_spec = reading_layout(settings, has_return_bar());
        body_links = links;
        body_bookmarked = bookmarked(page.start, page.end);
        abandon_content();
        release_counting(); clear_prefetch(); make_room_for_cold_image();
        ContentJob::Request request;
        request.kind = ContentJob::Kind::ImageViewer;
        request.root = root; request.path = root + "/" + book_path; request.identity = document.metadata();
        request.page.images.push_back({box.begin, viewer_left, viewer_top, viewer_width, viewer_height, box.resource});
        request.image_resource = box.resource;
        request.generation = foreground_generation;
        request.chapter = chapter_index; request.part = chapter.part;
        pending_content = std::move(request);
        loading(tr("正在查看图片…"));
    }
    bool begin_image(std::size_t start, const graphics::Page& planned, bool preview = false, bool progressive = false);
    bool begin_open(const std::string& path, ContentJob::Kind kind = ContentJob::Kind::Open) {
        cancel_sync();
        ContentJob::Request request;
        request.kind = kind;
        if (kind == ContentJob::Kind::Open) {
            if (!chapter_session) chapter_session = std::make_shared<ChapterSession>();
            request.chapter_session = chapter_session;
        } else if (chapter_session_in_library) release_chapter_session();
        request.root = root; request.relative_path = path; request.path = root + "/" + path;
        request.generation = foreground_generation;
        struct stat info{};
        const auto found = identities.find(path);
        if (controlled_storage && found != identities.end() && stat(request.path.c_str(), &info) == 0 &&
            found->second.size == info.st_size && found->second.modified == info.st_mtime && found->second.inode == info.st_ino) {
            request.identity = found->second.identity;
            if (kind == ContentJob::Kind::Open && path == book_path) request.book_index = verified_reader_index();
        } else if (kind == ContentJob::Kind::Open && path == book_path) {
            request.book_index = document.book_index();
        }
        request.content_revision = revision_for(path, request.identity);
        if (kind == ContentJob::Kind::Inspect && stat(request.path.c_str(), &info) == 0) {
            const auto cover = cover_entry(path, info, detail_cover_width, detail_cover_height, false);
            request.cache_name = cover.name; request.cache_header = cover.header;
            request.layout.width = detail_cover_width; request.layout.height = detail_cover_height;
        }
        pending_content = std::move(request);
        clear_prefetch(); release_cover_images();
        loading(tr("正在准备书籍…"));
        if (kind == ContentJob::Kind::Open) { clear_body_cache(); release_author_fonts(); release(chapter); page = {}; }
        return true;
    }
    bool begin_chapter(std::size_t index, std::uint32_t part, ContentJob::Target target,
                       std::size_t position = 0, PageTurnOrigin origin = PageTurnOrigin::Middle,
                       const Anchor& anchor = {}, const std::string& fragment = "");
    bool begin_seek(const Anchor& anchor) {
        std::size_t index;
        if (!document.chapter_index_for(anchor.resource, index)) { error(tr("目标位置不在正文中")); return false; }
        return begin_chapter(index, 0, ContentJob::Target::Anchor, 0, PageTurnOrigin::Middle, anchor);
    }
    void complete_inline_image(const ContentJob& job);
    std::unique_ptr<ContentJob> take_foreground_job();
    void relocate_edited_items(const LibraryEditWork& work);
    void poll_content(bool allow_inline = true);

    void release_storage_readers();
    void stop_counting_job() {
        sleep_cover_deadline.reset();
        if (counting_job) {
            counting_job->cancel();
            if (counting_job->request.kind == ContentJob::Kind::ReadingStatistics) {
                counting_job->wait();
                poll_counting_job();
            } else counting_job.reset();
        }
        counting_session.reset();
        font_scan.reset();
    }
    void poll_counting_job();
    std::size_t counting_index = not_counting, counting_offset = 0;
    std::uint32_t counting_part = 0;
    std::size_t counting_blocked = not_counting;
    std::chrono::steady_clock::time_point counting_retry{};
    void defer_counting() {
        counting_blocked = chapter_index;
        counting_retry = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    }
    bool counting_loaded = false;
    std::optional<std::chrono::steady_clock::time_point> sleep_cover_deadline;
    bool sleep_waiting_for_cover = false;
    std::unique_ptr<graphics::Canvas> sleep_cover_image;
    bool sleep_screen_shows_book() const {
        return card_available && has_book() && (session.visible_record() || session.saved_record()) &&
            !settings.sleep_hide_book && !is_private_library_path(book_path) &&
            (sleep_origin == Origin::Reading || !sleep_uses_cover());
    }
    bool sleep_uses_cover() const {
        return settings.sleep_screen == "cover" || settings.sleep_screen == "framed_cover";
    }
    struct SleepCoverLayout { int width, height; bool crop; };
    SleepCoverLayout sleep_cover_layout() const {
        return settings.sleep_screen == "cover" ? SleepCoverLayout{684, 1040, true} : SleepCoverLayout{480, 640, false};
    }
    bool confirmed_page_loaded() const {
        const auto record = session.visible_record() ? session.visible_record() : session.saved_record();
        std::size_t index;
        std::uint32_t position;
        return record && document.chapter_index_for(record->anchor.resource, index) && index == chapter_index &&
               chapter.resource == record->anchor.resource && chapter.offset_for(record->anchor, position);
    }
    void prepare_sleep_cover() {
        if (counting_job) return;
        sleep_cover_image.reset();
        struct stat info{};
        if (stat((root + "/" + book_path).c_str(), &info) != 0) return;
        const auto layout = sleep_cover_layout();
        const auto cover = cover_entry(book_path, info, layout.width, layout.height, layout.crop);
        ContentJob::Request request;
        request.kind = ContentJob::Kind::SleepCover; request.root = root; request.path = root + "/" + book_path;
        request.cache_name = cover.name; request.cache_header = cover.header; request.cover_crop = layout.crop;
        request.layout.width = layout.width; request.layout.height = layout.height; request.generation = counting_generation;
        counting_job = std::make_unique<ContentJob>(std::move(request));
        if (!counting_job->start()) counting_job.reset();
    }
    bool pages_complete = false, pages_failed = false, pages_cache_pending = false;
    std::size_t counted_chapters_since_cache_write = 0;

    Impl(std::string card, std::string id)
        : root(std::move(card)), writer(std::move(id)), store(root) {}
    bool start(const Frame &frame) override {
        PP_DIAGNOSTIC(
            if (frame.purpose == FramePurpose::Body) {
                diagnostic_session = frame.token.session;
                diagnostic_layout = frame.token.layout;
            }
        )
        pause_statistics();
        if (frame.purpose == FramePurpose::Body) statistics_confirmed = false;
        if (statistics_collector.pending_count() && (view != View::Reading || image_viewing || content_loading))
            statistics_flush_requested = true;
        pending = frame;
        return true;
    }
    bool has_book() const {
        return !book_path.empty();
    }
    std::unique_ptr<ContentJob> save_job;
    std::optional<SaveRequest> saving_request;
    bool save_error_pending = false, recent_save_failed = false;
    void poll_save();
    void discard_unstarted_saves() {
        if (save_job && !save_job->started()) {
            if (saving_request) session.saved(*saving_request, false);
            saving_request.reset();
            save_job.reset();
        }
        if (bookmark_job && !bookmark_job->started()) {
            finish_bookmark(false);
            bookmark_drain_failed = true;
            bookmark_drain_message = message;
        }
        pending_position.reset();
    }
    void drain_save() {
        drain_bookmark();
        if (!save_job) return;
        stop_covers(); clear_prefetch(); stop_counting_job();
        wait_for_foreground();
        poll_save();
        if (save_job) { save_job->wait(); poll_save(); }
    }
    bool recent_record_due() const {
        return !recent_save_failed && last_recorded != book_path && !is_private_library_path(book_path);
    }
    void schedule_save() {
        if (!card_available) return;
        if (!async_content) { if (!persist()) error(message); return; }
        if (save_job) return;
        saving_request = session.request_save();
        if (!saving_request && (!session.visible_record() || !recent_record_due())) return;
        pause_covers();
        ContentJob::Request request;
        request.kind = ContentJob::Kind::SaveProgress; request.root = root; request.relative_path = book_path;
        request.record = saving_request ? saving_request->record : *session.visible_record();
        if (!saving_request) request.progress_save_policy = ProgressSavePolicy::ReuseConfirmed;
        request.save_last_book = recent_record_due();
        save_job = std::make_unique<ContentJob>(std::move(request));
        if (counting_job) counting_job->cancel();
        poll_save();
    }
    bool persist() {
        drain_save();
        save_error_pending = false;
        const bool bookmark_stored = !std::exchange(bookmark_drain_failed, false);
        if (!bookmark_stored) message = bookmark_drain_message;
        if (!card_available) return !session.needs_save() && bookmark_stored;
        auto request = session.request_save();
        if (!request)
            return !session.needs_save() && bookmark_stored;
        const StageTimer timer{"progress_commit", 0};
        const auto result = store.save_progress(book_path, request->record);
        const bool okay =
            result.status == StoreStatus::Ok && result.record && *result.record == request->record;
        session.saved(*request, okay);
        save_failed = !okay;
        if (okay) defer_statistics_commit();
        else message = tr(kSaveFailed);
        return okay && bookmark_stored;
    }
    const char* tr(const char* source) const { return i18n::text(settings.language, source); }
    std::string trf(const char* source, std::initializer_list<i18n::Argument> arguments) const {
        return i18n::format(settings.language, source, arguments);
    }
    void text(const std::string &value, int x, int top, int size = 28, int max_width = 612,
              std::uint8_t gray = 1, bool bold = false);
    void text(graphics::Font& font, const std::string& value, int x, int top, int size = 28,
              int max_width = 612, std::uint8_t gray = 1, bool bold = false);
    static bool word_scalar(char32_t c) {
        return (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') ||
               (c >= 0x00c0 && c <= 0x024f && c != U'×' && c != U'÷') || (c >= 0x1e00 && c <= 0x1eff) ||
               std::u32string_view(U"._-/%',!?;:«»\"").find(c) != std::u32string_view::npos;
    }
    static int run_width(graphics::Font& font, const std::u32string &scalars, std::size_t index) {
        if (!word_scalar(scalars[index]) || (index && word_scalar(scalars[index - 1]))) return 0;
        int width = 0;
        for (; index < scalars.size() && word_scalar(scalars[index]); ++index) width += font.advance(scalars[index]);
        return width;
    }
    int wrapped(const std::string &value, int x, int top, int width, int size = 26, bool draw = true,
                std::uint8_t gray = 1, int line_height = 0, bool break_at_pauses = false) {
        return wrapped(ui, value, x, top, width, size, draw, gray, line_height, break_at_pauses);
    }
    int wrapped(graphics::Font& font, const std::string &value, int x, int top, int width, int size = 26,
                bool draw = true, std::uint8_t gray = 1, int line_height = 0, bool break_at_pauses = false);
    int text_width(const std::string &value, int size) { return text_width(ui, value, size); }
    int text_width(graphics::Font& font, const std::string &value, int size) {
        const FontSizeRestore restore(font, &font == &body);
        if (!font.set_pixel_size(size)) return 0;
        int length = 0;
        for (auto c : decode_utf8(value))
            length += font.advance(c);
        return length;
    }
    int top_for_middle(graphics::Font& font, int size, int middle, bool bold = false) {
        const FontSizeRestore restore(font, &font == &body);
        if (!font.set_pixel_size(size)) return middle - size / 2;
        int above = 0, rows = 0;
        if (!font.ink_rows(font.contains(U'中') ? U'中' : U'H', above, rows, bold) || !rows) return middle - size / 2;
        return middle + above - rows / 2 - font.metrics().ascender;
    }
    void center(const std::string &value, int x, int top, int w, int size = 28,
                std::uint8_t gray = 1, bool bold = false) {
        text(value, x + std::max(0, (w - text_width(value, size)) / 2), top, size, w, gray, bold);
    }
    static constexpr int page_left = 36, page_right = 648, page_width = 612;
    static constexpr int column_width = 288, second_column = 360;
    static constexpr int action_top = 1092, paged_action_top = 1020, action_height = 88, panel_action_top = 968;
    static constexpr int panel_top = 400, toolbar_height = 136;
    static constexpr std::uint8_t muted = 4, unavailable = 7, hairline = 12;
    void shade(int x, int y, float coverage, std::uint8_t gray);
    void stroke(std::initializer_list<std::pair<float, float>> points, float weight = 2.5f, std::uint8_t gray = 1);
    void ring(float center_x, float center_y, float radius, float weight = 2.5f, std::uint8_t gray = 1);
    void disc(float center_x, float center_y, float radius, std::uint8_t gray = 1);
    void chevron(int x, int middle, bool forward = true, std::uint8_t gray = 1);
    void radio_mark(int x, int middle, bool selected, std::uint8_t gray = 1);
    void check_mark(int x, int middle, bool checked);
    void toggle_mark(int x, int middle, bool on);
    void current_mark(int middle, int x = 14);
    void folder_icon(int x, int y, int width, int height, std::uint8_t gray = 1);
    void title_cover(const std::string& name, const std::string& author, int x, int y, int width, int height);
    void rule(int y, std::uint8_t gray = hairline, int x = page_left, int width = page_width) {
        canvas.fill_rect(x, y, width, 2, gray);
    }
    void label(graphics::Font& font, const std::string& value, int x, int y, int size, int width = page_width,
               std::uint8_t gray = 1, bool bold = false) {
        text(font, value, x, top_for_middle(font, size, y + (size + 8) / 2, bold), size, width, gray, bold);
    }
    void label(const std::string& value, int x, int y, int size, int width = page_width,
               std::uint8_t gray = 1, bool bold = false) {
        label(ui, value, x, y, size, width, gray, bold);
    }
    int label_right(graphics::Font& font, const std::string& value, int right, int y, int size, int width,
                    std::uint8_t gray = 1, bool bold = false) {
        const int used = std::min(text_width(font, value, size), width);
        label(font, value, right - used, y, size, used, gray, bold);
        return used;
    }
    int label_right(const std::string& value, int right, int y, int size, int width,
                    std::uint8_t gray = 1, bool bold = false) {
        return label_right(ui, value, right, y, size, width, gray, bold);
    }
    void label_center(graphics::Font& font, const std::string& value, int x, int y, int width, int size,
                      std::uint8_t gray = 1, bool bold = false) {
        const int used = std::min(text_width(font, value, size), width);
        label(font, value, x + (width - used) / 2, y, size, used, gray, bold);
    }
    void label_center(const std::string& value, int x, int y, int width, int size,
                      std::uint8_t gray = 1, bool bold = false) {
        label_center(ui, value, x, y, width, size, gray, bold);
    }
    int paragraph(const std::string& value, int y, int size = 28, std::uint8_t gray = 1, int x = page_left,
                  int width = page_width, bool draw = true) {
        return wrapped(value, x, y, width, size, draw, gray, size >= 28 ? size + 16 : size + 14, true);
    }
    int note(const std::string& value, int y, int x = page_left, int width = page_width) {
        return y + paragraph(value, y, 24, muted, x, width);
    }
    int headline(const std::string& value, int y, graphics::Font* font = nullptr, bool draw = true, int max_rows = 3);
    int subject(const std::string& context, const std::string& value);
    static constexpr int figure_size = 60;
    int quantity(const std::string& value, int x, int y, int size, int width, bool bold = true, bool draw = true);
    void subject_quantity(const std::string& context, const std::string& value);
    int rows(int y, const std::vector<Row>& items, int height = 88);
    int choices(int y, const std::vector<Choice>& items, int height);
    void radio(int id, const std::string& title, int x, int y, int width, int height, bool selected,
               const std::string& description = {}, bool book_font = false);
    void strip(int y, int height, const std::string& caption, const std::vector<Tab>& right, int gap = 40);
    void tab_strip(const std::vector<Tab>& left, const Tab& action = {});
    void panel_title(const std::string& parent, const std::string& title, const std::string& status = {}, int back = Back);
    void step_glyph(bool plus, int center_x, int middle, bool enabled);
    void progress_bar(int x, int y, int width, int percent);
    void action(const ActionButton& only, int y = action_top);
    void actions(const ActionButton& left, const ActionButton& right, Emphasis emphasis = Emphasis::Right,
                 int y = action_top);
    int sheet(const std::string& title, const std::vector<std::string>& body, const std::string& detail = {},
              int extra_height = 0, const std::string& book_names = {});
    static constexpr int strip_gap = 12;
    void clear_below(int top);
    int header_action(int id, const std::string& title, int right = page_right);
    void draw_toolbar(int current);
    void outline(int x, int y, int w, int h, int weight = 2, std::uint8_t gray = 1) {
        canvas.fill_rect(x, y, w, weight, gray);
        canvas.fill_rect(x, y + h - weight, w, weight, gray);
        canvas.fill_rect(x, y, weight, h, gray);
        canvas.fill_rect(x + w - weight, y, weight, h, gray);
    }
    void button_label(const std::string& title, int x, int y, int width, int height, int size,
                      std::uint8_t gray, bool bold = false) {
        if (text_width(title, size) > width - 24) {
            const int text_height = title_lines(title, x + 12, y, width - 24, size, bold, 2, gray, false);
            if (text_height <= height - 12) {
                title_lines(title, x + 12, y + (height - text_height) / 2, width - 24, size, bold, 2, gray, true, true);
                return;
            }
            const int line_pitch = size + 8;
            if (height >= size + line_pitch + 8) {
                const int first_middle = y + (height - line_pitch) / 2;
                title_lines(title, x + 12, top_for_middle(ui, size, first_middle, bold), width - 24, size, bold, 2,
                            gray, true, true);
                return;
            }
        }
        center(title, x, top_for_middle(ui, size, y + height / 2), width, size, gray, bold);
    }
    void button(int id, const std::string &title, int x, int y, int w, int h = 88,
                bool selected = false, int size = 28, bool bold = false) {
        if (selected)
            canvas.fill_rect(x, y, w, h, 1);
        else
            outline(x, y, w, h);
        button_label(title, x, y, w, h, size, selected ? 15 : 1, bold || selected);
        hits.push_back({x, y, w, h, id});
    }
    void header(const std::string &title, int back = Back, const std::string &parent = {}, int right_edge = page_right,
                graphics::Font* title_font = nullptr, graphics::Font* parent_font = nullptr);
    void disabled_button(const std::string &label, int x, int y, int w, int h = 88, int size = 28) {
        outline(x, y, w, h, 2, hairline);
        button_label(label, x, y, w, h, size, unavailable);
    }
    const std::string &current_notice() const {
        return view == View::Library && !cover_notice.empty() ? cover_notice : message;
    }
    const std::string &notice() {
        notice_shown = notice_shown || !current_notice().empty();
        return current_notice();
    }
    static constexpr int footer_zone = 1144, footer_hit_top = 1140;
    int footer_bar(const std::string& message, std::size_t index = 0, std::size_t total = 1, bool device_status = false);
    int uncut_top(int top) const;
    void page_controls(const std::string& previous, const std::string& middle, const std::string& next,
                       bool device_status = false);
    int title_lines(const std::string &value, int x, int y, int width, int size, bool bold = false, int max_rows = 2,
                    std::uint8_t gray = 1, bool draw = true, bool centered = false);
    int title_lines(graphics::Font& font, const std::string &value, int x, int y, int width, int size,
                    bool bold = false, int max_rows = 2, std::uint8_t gray = 1, bool draw = true, bool centered = false);
    bool typography_changed() const {
        const auto &applied = edit_snapshot.config.settings;
        return reset_overrides || draft.original_epub != applied.original_epub || draft.txt_reflow != applied.txt_reflow ||
            draft.original_weight_adjustment != applied.original_weight_adjustment || draft.justify != applied.justify ||
            draft.fullscreen_reading != applied.fullscreen_reading || draft.font != applied.font || draft.font_weight != applied.font_weight || draft.font_size_px != applied.font_size_px ||
            draft.line_height != applied.line_height || draft.margin_x_px != applied.margin_x_px ||
            draft.paragraph_gap_lines != applied.paragraph_gap_lines || draft.indent_chars != applied.indent_chars;
    }
    std::string chapter_label() const {
        const auto current = current_toc();
        if (txt_name(book_path) && (document.metadata().txt_headings.empty() || current >= document.toc().size()))
            return tr("正文");
        if (current < document.toc().size() && !document.toc()[current].label.empty())
            return reading_footer::chapter_label(document.toc()[current].label, chapter_index);
        return trf("第 {chapter} 章", {{"chapter", std::to_string(chapter_index + 1)}});
    }
    std::uint32_t total_pages() const {
        std::size_t total = 0;
        for (const auto &item : chapter_pages)
            for (const auto &starts : item) total += starts.size();
        return static_cast<std::uint32_t>(total);
    }
    std::uint32_t current_page() const {
        return current_page(page.start);
    }
    std::uint32_t current_page(std::size_t start) const {
        return counted_page(chapter_index, chapter.part, start);
    }
    std::uint32_t counted_page(std::size_t index, std::uint32_t in_part, std::size_t start) const {
        const auto &spine = document.spine();
        if (!pages_complete || index >= spine.size() || !spine[index].linear) return 0;
        const auto &parts = chapter_pages[index];
        if (in_part >= parts.size() || parts[in_part].empty()) return 0;
        std::size_t before = 0;
        for (std::size_t i = 0; i < index; ++i)
            for (const auto &starts : chapter_pages[i]) before += starts.size();
        for (std::uint32_t part = 0; part < in_part; ++part) before += parts[part].size();
        const auto &starts = parts[in_part];
        const auto within = std::upper_bound(starts.begin(), starts.end(), static_cast<std::uint32_t>(start)) - starts.begin();
        return static_cast<std::uint32_t>(before + std::max<std::ptrdiff_t>(1, within));
    }
    std::pair<std::uint64_t, std::uint64_t> estimated_position(std::size_t end) const {
        return estimated_position(chapter_index, loaded_part(end));
    }
    sync::PartPosition loaded_part(std::size_t offset) const {
        return {chapter.part, static_cast<std::uint32_t>(offset), static_cast<std::uint32_t>(chapter.text.size()),
                chapter.last_part};
    }
    std::pair<std::uint64_t, std::uint64_t> estimated_position(std::size_t index, const sync::PartPosition &at) const;
    double estimated_fraction(std::size_t end) const {
        const auto [read, total] = estimated_position(end);
        return total ? static_cast<double>(read) / total : 0;
    }
    int book_percent_value(std::size_t start, std::size_t end) const {
        return book_percent_value(chapter_index, loaded_part(end), start);
    }
    int book_percent_value(std::size_t index, const sync::PartPosition &at, std::size_t start) const {
        if (const auto current = counted_page(index, at.part, start))
            return static_cast<int>(static_cast<std::uint64_t>(current) * 100 / total_pages());
        const auto [read, total] = estimated_position(index, at);
        return total ? static_cast<int>(read * 100 / total) : 0;
    }
    std::string book_percent(std::size_t start, std::size_t end) const {
        return std::to_string(book_percent_value(start, end)) + "%";
    }
    std::string book_percent() const {
        return book_percent(page.start, page.end);
    }
    std::string confirmed_book_position() const {
        const auto end = session.visible_record() ? confirmed_page_end : loaded_part(offset);
        const auto percent = std::to_string(book_percent_value(chapter_index, end, offset)) + "%";
        if (const auto current = counted_page(chapter_index, end.part, offset))
            return std::to_string(current) + " / " + std::to_string(total_pages()) + " · " + percent;
        if (pages_complete) return trf("共 {count} 页 · {percent}", {{"count", std::to_string(total_pages())}, {"percent", percent}});
        return percent;
    }
    std::string footer_position_text() const {
        switch (footer_position) {
        case reading_footer::Position::Hidden:
            return {};
        case reading_footer::Position::Chapters:
            if (!document.metadata().txt_headings.empty()) {
                const auto current = current_toc();
                const auto total = std::to_string(document.toc().size());
                return current < document.toc().size() ?
                    trf("第 {chapter} 章 / 共 {total} 章", {{"chapter", std::to_string(current + 1)}, {"total", total}}) : trf("正文 · 共 {total} 章", {{"total", total}});
            }
            return trf("第 {chapter} 章 / 共 {total} 章", {{"chapter", std::to_string(chapter_index + 1)}, {"total", std::to_string(document.spine().size())}});
        case reading_footer::Position::ChapterName:
            return chapter_label();
        case reading_footer::Position::Percent:
            if (const auto current = current_page())
                return reading_footer::percent(static_cast<double>(current) / total_pages());
            return reading_footer::percent(estimated_fraction(page.end), pages_complete);
        case reading_footer::Position::Pages:
            if (const auto current = current_page())
                return std::to_string(current) + " / " + std::to_string(total_pages());
            if (pages_complete) return trf("共 {count} 页", {{"count", std::to_string(total_pages())}});
            if (pages_failed) return tr("页数未知");
            return counting_blocked == chapter_index ? tr("等待统计页数") : tr("正在统计页数");
        }
        return {};
    }
    bool needs_confirmation(const sync::Config& config) const {
        return unconfirmed_upload && unconfirmed_upload->record.book_id == document.metadata().book_id &&
               same_account(config, uncertain_config);
    }
    std::string sync_badge() const {
        if (txt_name(book_path)) return tr("仅本地");
        if (session.needs_save()) return tr("尚未保存");
        if (active_network) return tr("同步中");
        if (!badge_configured) return tr("未配置");
        const auto& config = badge_config;
        if (needs_confirmation(config)) return tr("同步未完成");
        if (acknowledged_record && session.saved_record() && *acknowledged_record == *session.saved_record() && same_account(config, acknowledged_config))
            return tr("已同步");
        return tr("待上传");
    }
    void reading_header(bool panel = false);
    static constexpr int bookmark_cell_left = 584;
    void tool_icon(int id, int cx, int cy);
    void force_refresh() {
        if (view == View::TimezoneSettings) draw_timezone_settings();
        else if (view == View::LanguageTimezoneSettings) draw_language_timezone_settings();
        const auto &visible = session.visible_record();
        display.present({{"ui", 0, 0, ++ui_sequence}, visible ? visible->anchor : Anchor{},
                         FramePurpose::ManualRefresh, RefreshIntent::FullClean});
    }
    void overlay(bool full = false) {
        if (library_listing_pending()) {
            if (!library_outline_due) library_outline_due = std::chrono::steady_clock::now() + kLibraryOutlineDelay;
            library_full_clean_due |= full;
            return;
        }
        library_outline_due.reset();
        present_overlay(std::exchange(library_full_clean_due, false) || full);
    }
    void present_overlay(bool full) {
        display.present({{"ui", 0, 0, ++ui_sequence},
                         {},
                         FramePurpose::Overlay,
                         full ? RefreshIntent::FullClean : RefreshIntent::Content});
    }
    void defer(const std::string &status, std::function<void()> work) {
        if (display.busy())
            return;
        if (view == View::Reading) {
            canvas.fill_rect(0, footer_top, 684, 88, 15);
            text(status, 36, 1156, 24, 612, 3);
        } else footer_bar(status);
        deferred = std::move(work);
        overlay();
    }
    int page_bookmark_height() const { return settings.fullscreen_reading ? fullscreen_margin_y_px - 2 : 44; }
    int reading_touch_bottom() const { return settings.fullscreen_reading ? 1216 : footer_top; }
    int reading_status_top() const { return settings.fullscreen_reading ? fullscreen_notice_top : footer_top; }
    static int reading_top(const ReaderSettings& cfg) { return cfg.fullscreen_reading ? fullscreen_margin_y_px : 64; }
    graphics::LayoutSpec reading_layout(const ReaderSettings& cfg, bool return_bar = false) {
        const int bottom = cfg.fullscreen_reading ? 1216 - fullscreen_margin_y_px : footer_top;
        auto spec = layout(cfg, return_bar ? 144 : reading_top(cfg), bottom);
        spec.bleed_to_screen_top = cfg.fullscreen_reading && !return_bar;
        return spec;
    }
    graphics::LayoutSpec layout(const ReaderSettings &cfg, int top, int bottom) {
        graphics::LayoutSpec spec;
        spec.left = cfg.margin_x_px;
        spec.top = top;
        spec.width = 684 - 2 * spec.left;
        spec.height = bottom - top;
        spec.font_px = cfg.font_size_px;
        spec.original_epub = cfg.original_epub && !txt_name(book_path);
        spec.original_weight_adjustment = spec.original_epub ? cfg.original_weight_adjustment : 0;
        spec.justify = !spec.original_epub && cfg.justify;
        spec.limit_english_justification = spec.justify;
        spec.txt_reflow = cfg.txt_reflow && txt_name(book_path);
        body.set_pixel_size(spec.font_px);
        spec.indent_chars = cfg.indent_chars;
        const auto metrics = body.metrics();
        spec.line_height = std::max(static_cast<int>(std::lround(cfg.line_height * spec.font_px)),
                                    metrics.ascender + metrics.descender);
        spec.paragraph_gap = static_cast<int>(std::lround(cfg.paragraph_gap_lines * spec.line_height));
        return spec;
    }
    bool open_body_file(const std::string& path);
    void load_fonts(const ReaderSettings *preview = nullptr);
    void load_library_font(const std::string& path);
    graphics::Font& library_text_font() {
        auto& font = library_uses_body ? body : library_font;
        return font.valid() ? font : ui;
    }
    void scan_fonts() {
        fonts.clear();
        DIR *dir = opendir((root + "/Fonts").c_str());
        if (dir) {
            for (int visited = 0; visited < 2048 && fonts.size() < kMaxScannedFonts; ++visited) {
                const auto *item = readdir(dir);
                if (!item) break;
                const std::string name = item->d_name;
                if (name.size() <= 4 || name.front() == '.') continue;
                auto extension = name.substr(name.size() - 4);
                for (auto &c : extension) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
                if (extension == ".ttf" || extension == ".otf") fonts.push_back("Fonts/" + name);
            }
            closedir(dir);
            std::sort(fonts.begin(), fonts.end());
        }
        if (std::find(fonts.begin(), fonts.end(), settings.font) == fonts.end())
            fonts.push_back(settings.font);
    }
    bool initialize() {
        if (card_available && !provision::recover_credentials(root)) message = tr("文件无法读取，请检查 TF 卡");
        const bool first_boot = store.needs_onboarding();
        last_clock_sync_at = store.last_clock_sync();
        refresh_badge_config();
        if (!ui.open_fallback()) return false;
        const auto configuration = store.load_settings();
        adopt_settings(configuration.settings);
        if (!configuration.diagnostics.empty()) settings.statistics.enabled = false;
        adopt_statistics_options(settings.statistics);
        library_grid = settings.library_view == "grid";
        library_sort = settings.library_sort;
        std::string detail;
        if (card_available) store.finish_library_move();
        const auto recent = store.load_last_book(detail);
        if (recent) {
            last_book = *recent;
            last_recorded = *recent;
        }
        scan_fonts();
        load_fonts();
        if (card_available) {
            adopt_library_listing(scan_library_directory(store, root, settings, folder, last_book), settings);
            for (const auto* directory : {"Fonts", "LockScreens", "Dictionaries"}) {
                int error_number = 0;
                store.create_top_level_directory(directory, error_number);
            }
        }
        home_first_boot = first_boot;
        if (card_available) passcode_state = passcode::load(root, passcode_record);
        home_pending = lock_required();
        if (home_pending) ask_passcode(PasscodeStep::Unlock);
        else show_home();
        overlay(true);
        return true;
    }
    enum class LibraryScanMode { Reload, Navigate, ReuseEntries, ReturnFromReading };
    void scan_library(LibraryScanMode mode = LibraryScanMode::Reload);
    void adopt_library_listing(LibraryListing listing, const ReaderSettings& options);
    bool library_work_allowed() const {
        return view == View::Library && card_available && !usb_prepared && !portal_live &&
               !statistics_serial_transfer && !sleep_destination_captured;
    }
    bool library_listing_pending() const {
        return async_content && library_listing_dirty && !organizer.active &&
               library_listing_refresh != LibraryListingRefresh::ReorderVisible && library_work_allowed();
    }
    static constexpr std::chrono::milliseconds kLibraryOutlineDelay{500};
    std::optional<std::chrono::steady_clock::time_point> library_outline_due;
    bool library_full_clean_due = false;
    bool poll_library_scan(bool input_pending);
    void present_library_outline_when_due();
    void draw_library_outline();
    void draw_library_commands(int top, bool scanning);
    static constexpr int library_row_pitch = 96, library_card_pitch = 292;
    static constexpr std::size_t library_home_entries = 6, library_page_entries = 9, library_organizer_entries = 8;
    bool library_resume() const { return (folder.empty() || folder_root) && (has_book() || !last_book.empty()); }
    int library_content_top() const { return !library_shows_resume() ? 116 : statistics_options.enabled ? 464 : 376; }
    bool library_shows_resume() const { return card_available && !organizer.active && library_page == 0 && library_resume(); }
    std::size_t library_first_page_size() const { return organizer.active ? library_organizer_entries : library_resume() ? library_home_entries : library_page_entries; }
    std::size_t library_page_size() const { return library_page && !organizer.active ? library_page_entries : library_first_page_size(); }
    std::size_t library_begin() const {
        return organizer.active ? library_page * library_organizer_entries :
            library_page ? library_first_page_size() + (library_page - 1) * library_page_entries : 0;
    }
    std::size_t library_pages() const {
        const auto count = library_listing.entries.size(), first = library_first_page_size();
        return count <= first ? 1 : 2 + (count - first - 1) / (organizer.active ? library_organizer_entries : library_page_entries);
    }
    std::string recent_date(std::int64_t utc) const {
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        if (now < provision::clock_floor || utc < provision::clock_floor || utc > now) return "";
        const auto today = clock_time::local_day(now, settings.timezone_offset_minutes);
        const auto date = clock_time::local_day(utc, settings.timezone_offset_minutes);
        if (!today || !date) return "";
        const auto days = *today - *date;
        if (days == 0) return tr("今天");
        if (days == 1) return tr("昨天");
        if (days < 30) return trf("{count} 天前", {{"count", std::to_string(days)}});
        return clock_panel::local_date(utc, settings.timezone_offset_minutes);
    }
    static std::string entry_title(const Entry &entry) {
        if (entry.directory) return entry.name;
        return entry.title.empty() ? book_file_title(entry.name) : entry.title;
    }
    static std::string book_file_title(const std::string& path) {
        const auto name = basename(path);
        if (!txt_name(name)) return name.substr(0, name.size() - 5);
        std::string title, author;
        read_txt_labels(name, title, author);
        return title;
    }
    struct PendingPosition {
        std::string name, bytes, book_id;
        Anchor anchor;
    };
    std::optional<PendingPosition> pending_position;
    void remember_position() {
        if (!has_book() || !card_available || !session.visible_record() || page.end <= page.start) return;
        const auto name = FileStore::position_cache_name(book_path);
        auto bytes = store.encode_cached_position(book_path, *session.visible_record(), chapter_label(), book_percent(), settings.language);
        if (bytes.empty()) return;
        if (session.needs_save()) {
            pending_position = PendingPosition{name, std::move(bytes), document.metadata().book_id, session.visible_record()->anchor};
            return;
        }
        pending_position.reset();
        store.save_cache(name, bytes);
    }
    void describe(Entry &entry);
    bool cached_cover(const CoverEntry &entry, std::vector<std::uint8_t> &pixels) {
        std::string cached;
        if (store.load_cache(entry.name, entry.header.size() + entry.bytes, cached) != StoreStatus::Ok ||
            cached.compare(0, entry.header.size(), entry.header) != 0 ||
            cached.size() != entry.header.size() + entry.bytes)
            return false;
        pixels.assign(cached.begin() + static_cast<std::ptrdiff_t>(entry.header.size()), cached.end());
        return true;
    }
    std::optional<std::vector<std::uint8_t>> decode_cover(const std::string &relative, const CoverEntry &entry,
                                           int width, int height, bool crop) {
        std::vector<std::uint8_t> encoded;
        std::string detail;
        ContentFailureKind failure_kind;
        if (!EpubDocument::read_cover(root + "/" + relative, encoded, detail, {}, &failure_kind)) {
            if (content_failure_is_permanent(failure_kind)) return std::vector<std::uint8_t>{};
            return std::nullopt;
        }
        graphics::Canvas thumbnail(width, height);
        if (!graphics::render_image(thumbnail, encoded, 0, 0, width, height, detail, crop, {}, &failure_kind)) {
            if (content_failure_is_permanent(failure_kind)) return std::vector<std::uint8_t>{};
            return std::nullopt;
        }
        store.save_cache(entry.name, entry.header, {},
                         {reinterpret_cast<const char*>(thumbnail.data()), thumbnail.pixels().size()});
        return thumbnail.pixels();
    }
    std::vector<std::uint8_t> cover_pixels(const std::string &relative, const struct stat &info,
                                           int width, int height, bool crop) {
        const auto entry = cover_entry(relative, info, width, height, crop);
        std::vector<std::uint8_t> pixels;
        return cached_cover(entry, pixels) ? pixels : decode_cover(relative, entry, width, height, crop).value_or(std::vector<std::uint8_t>{});
    }
    void blit(const std::vector<std::uint8_t> &pixels, int x, int y, int width, int height) {
        const int stride = (width + 1) / 2;
        for (int row = 0; row < height; ++row)
            for (int column = 0; column < width; ++column) {
                const auto packed = pixels[row * stride + column / 2];
                canvas.pixel(x + column, y + row, column % 2 ? packed >> 4 : packed & 15);
            }
    }
    static constexpr int kRowCoverWidth = 57, kRowCoverHeight = 76;
    static constexpr int kCardCoverWidth = 180, kCardCoverHeight = 240;
    void framed_cover(const std::vector<std::uint8_t>& pixels, int x, int y, int width, int height) {
        blit(pixels, x, y, width, height);
        outline(x, y, width, height, 2);
    }
    void blit_reduced(const std::vector<std::uint8_t> &pixels, int source_width, int source_height,
                      int x, int y, int width, int height) {
        const int stride = (source_width + 1) / 2;
        for (int row = 0; row < height; ++row) {
            const int top = row * source_height / height, bottom = std::max(top + 1, (row + 1) * source_height / height);
            for (int column = 0; column < width; ++column) {
                const int left = column * source_width / width, right = std::max(left + 1, (column + 1) * source_width / width);
                int sum = 0;
                for (int v = top; v < bottom; ++v)
                    for (int u = left; u < right; ++u) {
                        const auto packed = pixels[v * stride + u / 2];
                        sum += u % 2 ? packed >> 4 : packed & 15;
                    }
                canvas.pixel(x + column, y + row, static_cast<std::uint8_t>(sum / ((bottom - top) * (right - left))));
            }
        }
    }
    enum class Cover { Drawn, None, Undecoded };
    Cover draw_cover(const Entry &entry, int x, int y, bool decode,
                     int width = kLibraryCoverWidth, int height = kLibraryCoverHeight);
    std::string library_location() const {
        return library_home_root.empty() ? tr("已设置的书库目录") : " " + library_home_root + "/";
    }
    std::string direct_copy_hint() {
        auto path = library_home_root;
        bool cut = false;
        const auto line = [&] { return tr("拷到卡上 ") + std::string(cut ? "…/" : "") + path + tr("/，插回后重启设备"); };
        for (auto slash = path.find('/'); text_width(line(), 24) > page_width && slash != std::string::npos; slash = path.find('/')) {
            path.erase(0, slash + 1);
            cut = true;
        }
        return path.empty() || text_width(line(), 24) > page_width ? tr("拷到卡上已设置的书库目录，插回后重启设备") : line();
    }
    void draw_first_use(int action_y);
    void draw_library_header();
    void finish_library_drawing(bool undecoded);
    void draw_book_title(const std::string& title, const std::string& author, int left, int width, bool unknown_author);
    void draw_library_resume(bool decode, bool& undecoded);
    void draw_library_entries(int top, bool decode, bool& undecoded);
    std::string library_caption(int width);
    void draw_library(bool decode = false, bool keep_cover_attempts = false);
    bool open(std::string path);
    bool finish_open(const std::string& path, ContentJob::Result* loaded = nullptr);
    bool restore_confirmed_position() {
        const auto record =
            session.visible_record() ? session.visible_record() : session.saved_record();
        if (!record) {
            draw_library();
            overlay();
            return false;
        }
        std::uint32_t position;
        if (!seek(record->anchor, position, tr("已显示位置无法恢复")))
            return false;
        offset = position;
        return true;
    }
    bool recover_body() {
        if (!card_available) {
            draw_library(); overlay();
            return false;
        }
        const auto record = session.visible_record() ? session.visible_record() : session.saved_record();
        std::uint32_t position;
        if (async_content && record && (author_fonts_released || !chapter.offset_for(record->anchor, position)))
            return begin_seek(record->anchor);
        if (author_fonts_released && !async_content) {
            author_fonts = prepare_embedded_fonts(store, document, chapter, author_fonts_stable);
            author_fonts_released = false;
        }
        return restore_confirmed_position() && show_page(offset);
    }
    void show_current_page() {
        if (async_content && !confirmed_page_loaded()) recover_body();
        else show_page(offset);
    }
    std::uint32_t restored_offset = 0;
    static bool memory_error(const std::string &detail) {
        return detail.rfind(kChapterMemoryError, 0) == 0;
    }
    std::string chapter_error(const std::string &detail) const {
        return memory_error(detail) ? tr("本章内容过大，设备内存不足，无法显示。") : trf("章节读取失败。{reason}。", {{"reason", reason(detail, tr("无法解析文件内容"))}});
    }
    void restore_after_empty_turn(bool forward) {
        return_points = confirmed_return_points;
        view = View::Reading;
        if (recover_body() && forward && view == View::Reading) draw_book_end();
    }
    void draw_book_end();
    bool load_with(const std::size_t& index, const std::function<bool(Chapter &, std::string &)> &load,
                   const std::string &missing = "", bool turning = false) {
        clear_body_cache();
        clear_prefetch();
        std::string detail;
        Chapter candidate;
        bool loaded = load(candidate, detail);
        if (!loaded && memory_error(detail) && !chapter.text.empty()) {
            release(chapter);
            loaded = load(candidate, detail);
        }
        if (!loaded && turning && chapter_shows_nothing(detail)) {
            restore_after_empty_turn(index > chapter_index);
            return false;
        }
        if (!loaded) {
            error(!missing.empty() && detail.rfind("Chapter part is not available", 0) == 0 ? missing : chapter_error(detail));
            return false;
        }
        chapter = std::move(candidate);
        author_fonts = prepare_embedded_fonts(store, document, chapter, author_fonts_stable);
        author_fonts_released = false;
        chapter_index = index;
        offset = 0;
        return true;
    }
    ChapterLoad reading_detail() const {
        return settings.original_epub && !txt_name(book_path) ? ChapterLoad::Original : ChapterLoad::Reading;
    }
    bool load_chapter(std::size_t index, std::uint32_t part = 0, ChapterNavigation action = ChapterNavigation::Exact) {
        const StageTimer timer{"chapter_reading", 0};
        return load_with(index, [&](Chapter &loaded, std::string &detail) {
            return load_reading_content(store, document, index, loaded, detail, reading_detail(), part, action);
        }, "", action == ChapterNavigation::Turn);
    }
    bool seek(const Anchor &anchor, std::uint32_t &position, const std::string &missing) {
        std::size_t index;
        if (!document.chapter_index_for(anchor.resource, index)) {
            error(missing);
            return false;
        }
        if (index == chapter_index && chapter.resource == anchor.resource && chapter.offset_for(anchor, position))
            return true;
        return load_with(index, [&](Chapter &loaded, std::string &detail) {
            return load_anchored_content(store, document, index, loaded, detail, reading_detail(), anchor, position);
        }, missing);
    }
    bool seek_fragment(std::size_t index, const std::string &fragment, std::uint32_t &position,
                       const std::string &missing) {
        position = 0;
        if (fragment.empty()) return load_chapter(index, 0, ChapterNavigation::Open);
        const auto holds = [&](const Chapter &part) {
            std::uint32_t ignored;
            return part.fragment_offset(fragment, ignored);
        };
        if (!load_with(index, [&](Chapter &loaded, std::string &detail) {
                return find_content(store, document, index, loaded, detail, reading_detail(), holds);
            }, missing) || !chapter.fragment_offset(fragment, position))
            return false;
        if (position >= chapter.text.size() && !chapter.last_part) {
            position = 0;
            return load_chapter(index, chapter.part + 1);
        }
        return true;
    }
    void footer();
    void draw_footer_position();
    void refresh_pagination_footer();
    static constexpr int battery_width = 50;
    void draw_battery_icon(int x, int center_y, std::uint8_t gray = muted);
    std::size_t readable_offset(std::size_t start) const {
        return pico_page::readable_offset(chapter, start, settings.original_epub);
    }
    const DocumentImage* image_at(std::size_t start) const {
        return pico_page::image_at(chapter, start);
    }
    graphics::Page plan_page(std::size_t start, const graphics::LayoutSpec& spec) {
        return plan_page(chapter, start, spec);
    }
    graphics::Page plan_page(const Chapter &source, std::size_t start, const graphics::LayoutSpec& spec,
                             bool collect = true, const std::function<bool()>& stop = {}) {
        const StageTimer timer{"page_layout", 0};
        return plan_content(body, source, start, spec, collect, stop, &fonts_for(source));
    }
    const graphics::AuthorFonts& fonts_for(const Chapter& source) const {
        if (typography_preview && &source == &typography_preview->chapter) return typography_preview->fonts;
        return &source == &counting_chapter ? counting_fonts : author_fonts;
    }

    void reset_pages(bool keep_prepared_frames = false) {
        invalidate_counting();
        if (!keep_prepared_frames) { clear_body_cache(); clear_prefetch(); }
        const auto &spine = document.spine();
        chapter_pages.assign(spine.size(), {});
        counted.assign(spine.size(), false);
        counted_live.assign(spine.size(), false);
        for (std::size_t i = 0; i < spine.size(); ++i) counted[i] = !spine[i].linear;
        counting_index = counting_blocked = not_counting;
        release_counting();
        pages_failed = pages_cache_pending = false;
        allow_pagination_metric_cache = true;
        counted_chapters_since_cache_write = 0;
        pages_cache_disabled = false;
        pages_complete = std::find(counted.begin(), counted.end(), false) == counted.end();
        pages_name.clear();
        if (reading_detail() == ChapterLoad::Original && !author_fonts_stable) { pages_cache_disabled = true; return; }
        if (builtin_body) font_identity = graphics::Font::fallback_identity();
        if (!async_content && font_identity.empty()) font_identity = sha256_file(body_font_path());
        if (!font_identity.empty()) load_pages_cache();
    }
    std::string page_index_cache_name() const {
        char name[32];
        const char* directory = reading_detail() == ChapterLoad::Original ? "pages-original" : "pages";
        std::snprintf(name, sizeof(name), "%s/%016llx", directory, path_hash(book_path));
        return name;
    }
    void load_pages_cache() {
        const auto& spine = document.spine();
        struct stat book {}, font {};
        const std::string font_file = builtin_body ? "" : font_fallback ? "Fonts/LXGWWenKai-Regular.ttf" : effective_font;
        if (stat((root + "/" + book_path).c_str(), &book) != 0 ||
            (!font_file.empty() && stat((root + "/" + font_file).c_str(), &font) != 0)) {
            pages_cache_disabled = true;
            return;
        }
        const auto spec = reading_layout(settings);
        char geometry[160];
        std::snprintf(geometry, sizeof(geometry), "%lld %lld\n%lld %lld\n%d %d %d %d %d %d %d %d %d %d %zu\n",
                      static_cast<long long>(book.st_size), static_cast<long long>(book.st_mtime),
                      static_cast<long long>(font.st_size), static_cast<long long>(font.st_mtime),
                      spec.left, spec.top, spec.width, spec.height, spec.font_px, spec.line_height,
                      spec.indent_chars, spec.paragraph_gap, spec.bleed_to_screen_top, spec.txt_reflow, spine.size());
        pages_name = page_index_cache_name();
        const auto revision = spec.original_epub ? ":original-pagination-v9\n" :
            txt_name(book_path) ? ":txt-pagination-v9\n" : ":pagination-v9\n";
        pages_header = std::string(kPageIndexSignature) + revision_for(book_path, document.metadata()) + revision + book_path + "\n" + font_file + "\n" + geometry +
            document.metadata().book_id + "\n" + font_identity + "\n";
        if (spec.justify) pages_header += "justify\n";
        if (async_content) { pages_cache_pending = true; return; }
        if (auto cached = read_page_cache(store, pages_name, pages_header, spine)) adopt_pages(std::move(*cached));
    }
    void adopt_pages(PageCache cached) {
        std::size_t combined = page_index_bytes() + cached.pages.capacity() * sizeof(PageIndices::value_type);
        for (const auto& parts : cached.pages) {
            combined += parts.capacity() * sizeof(std::vector<std::uint32_t>);
            for (const auto& starts : parts) combined += starts.capacity() * sizeof(std::uint32_t);
        }
        if (combined > max_pages_bytes) return;
        for (std::size_t i = 0; i < counted.size(); ++i) {
            if (counted[i] || (i == counting_index && !cached.counted[i])) {
                cached.pages[i] = std::move(chapter_pages[i]);
                cached.counted[i] = counted[i];
            }
        }
        chapter_pages = std::move(cached.pages); counted = std::move(cached.counted);
        counted_live = counted;
        if (counting_index != not_counting && counted[counting_index]) {
            release_counting(); counting_index = not_counting;
        }
        pages_complete = std::find(counted.begin(), counted.end(), false) == counted.end();
        if (pages_complete) counting_session.reset();
    }

    static std::size_t chapter_page_bytes(const PageIndices::value_type& parts) {
        PP_HOST_WORK(host_work::add(host_work::PageIndexVisits);)
        std::size_t bytes = parts.capacity() * sizeof(std::vector<std::uint32_t>);
        for (const auto& starts : parts) {
            PP_HOST_WORK(host_work::add(host_work::PageIndexVisits);)
            bytes += starts.capacity() * sizeof(std::uint32_t);
        }
        return bytes;
    }
    std::size_t page_index_bytes() const {
        std::size_t bytes = chapter_pages.capacity() * sizeof(decltype(chapter_pages)::value_type);
        for (const auto& parts : chapter_pages) bytes += chapter_page_bytes(parts);
        return bytes;
    }
    bool add_counting_part() {
        auto& parts = chapter_pages[counting_index];
        if (parts.size() == parts.capacity()) {
            const auto bytes = page_index_bytes();
            const auto unit = sizeof(std::vector<std::uint32_t>);
            if (bytes > max_pages_bytes || max_pages_bytes - bytes < unit) {
                pages_failed = true; release_counting(); counting_session.reset(); return false;
            }
            const auto desired = std::max<std::size_t>(1, parts.capacity() * 2);
            parts.reserve(std::min(desired, parts.capacity() + (max_pages_bytes - bytes) / unit));
        }
        parts.emplace_back();
        return true;
    }
    bool reserve_page_starts(std::vector<std::uint32_t>& starts, std::size_t extra) {
        const auto required = starts.size() + extra;
        if (required <= starts.capacity()) return true;
        const auto bytes = page_index_bytes();
        const auto growth = required - starts.capacity();
        if (bytes > max_pages_bytes || growth > (max_pages_bytes - bytes) / sizeof(std::uint32_t)) {
            pages_failed = true;
            release_counting();
            counting_session.reset();
            return false;
        }
        const auto spare = (max_pages_bytes - bytes) / sizeof(std::uint32_t);
        const auto desired = std::max(required, starts.capacity() * 2);
        starts.reserve(std::min(desired, starts.capacity() + spare));
        return true;
    }
    bool page_cache_io_due() const {
        constexpr std::size_t chapters_per_cache_write = 32;
        return !pages_cache_disabled && !font_identity.empty() &&
            (pages_cache_pending || (counted_chapters_since_cache_write &&
                (pages_complete || counted_chapters_since_cache_write >= chapters_per_cache_write)));
    }
    void save_pages() {
        if (!card_available || async_content || !counted_chapters_since_cache_write || pages_name.empty() || pages_cache_disabled) return;
        if (!write_page_cache(store, pages_name, pages_header, chapter_pages, counted)) pages_cache_disabled = true;
        counted_chapters_since_cache_write = 0;
    }
    static constexpr std::size_t cache_target = 4U * 1024 * 1024;
    std::uint64_t cache_evictions = 0;
#ifdef ESP_PLATFORM
    std::chrono::steady_clock::time_point next_fragmentation_check{};
#endif
    CacheUsage cache_usage(std::size_t page_index_size) const {
        CacheUsage usage;
        usage.body_bitmap = body_canvas ? body_canvas->pixels().capacity() : 0;
        if (next_page) usage.next_layout = next_page->glyphs.capacity() * sizeof(graphics::PositionedGlyph) +
            next_page->lines.capacity() * sizeof(graphics::TextLine);
        usage.next_bitmap = next_bitmap ? next_bitmap->pixels().capacity() : 0;
        usage.bitmap_hits = bitmap_hits;
        usage.next_chapter = prepared_chapter ? prepared_chapter_size_bytes : 0;
        usage.chapter_prefetch_hits = chapter_prefetch_hits;
        usage.chapter_stream = chapter_session ? chapter_stream_bytes : 0;
        usage.page_index = page_index_size;
        for (const auto& cover : covers) usage.cover_pixels += cover.pixels.capacity();
        if (detail_cover) usage.cover_pixels += detail_cover->pixels().capacity();
        if (custom_sleep_image) usage.cover_pixels += custom_sleep_image->pixels().capacity();
        if (sleep_cover_image) usage.cover_pixels += sleep_cover_image->pixels().capacity();
        usage.cover_pixels += sleep_wait_footer ? wait_notice_bytes() : 0;
        usage.ui_glyph_bytes = ui.cached_glyph_bytes(); usage.body_glyph_bytes = body.cached_glyph_bytes();
        usage.ui_glyphs = ui.cached_glyphs(); usage.body_glyphs = body.cached_glyphs();
        usage.ui_advances = ui.cached_advances(); usage.body_advances = body.cached_advances();
        for (const auto& face : author_fonts.faces) if (face) {
            usage.body_glyph_bytes += face->cached_glyph_bytes();
            usage.body_glyphs += face->cached_glyphs();
            usage.body_advances += face->cached_advances();
        }
        usage.library_glyph_bytes = library_font.cached_glyph_bytes();
        usage.library_glyphs = library_font.cached_glyphs(); usage.library_advances = library_font.cached_advances();
        usage.evictions = cache_evictions; usage.target = cache_target;
        usage.retained = (chapter_cache ? chapter_cache->bytes.capacity() : 0) +
            (recent_chapter_cache ? recent_chapter_cache->bytes.capacity() : 0) + usage.next_chapter + usage.chapter_stream +
            usage.body_bitmap + usage.next_layout + usage.next_bitmap +
            usage.page_index + usage.cover_pixels + usage.ui_glyph_bytes + usage.body_glyph_bytes + usage.library_glyph_bytes +
            (usage.ui_advances + usage.body_advances + usage.library_advances) * (sizeof(std::uint64_t) + sizeof(int));
        return usage;
    }
    CacheUsage cache_usage() const { return cache_usage(page_index_bytes()); }
    void reclaim_caches();
    bool background_content_ready(bool allow_unsaved = false) const {
        return !sleep_cover_deadline && !power_menu_wait && (allow_unsaved || !session.needs_save()) && view == View::Reading && !image_viewing && has_book() && card_available && !usb_prepared &&
               !display.busy() && !deferred && !save_job && !bookmark_job && !foreground_job && !pending_content && !body_images_pending &&
               !cover_job && !pending_covers;
    }
    bool chapter_cache_due() const {
        return chapter_cache_write_needed && chapter_cache && background_content_ready() && !counting_job;
    }
    void write_chapter_cache() {
        ContentJob::Request request;
        request.kind = ContentJob::Kind::ContentCacheWrite;
        request.root = root; request.generation = counting_generation;
        request.content_cache = chapter_cache;
        chapter_cache_write_needed = false;
        counting_job = std::make_unique<ContentJob>(std::move(request));
        if (!counting_job->start()) counting_job.reset();
    }
    bool counting_due() const {
        return background_content_ready() &&
               (!pages_complete || page_cache_io_due() || (async_content && !pages_cache_disabled && font_identity.empty())) && !pages_failed &&
               (counting_blocked != chapter_index || std::chrono::steady_clock::now() >= counting_retry);
    }
    void release_counting() {
        if (counting_job) counting_job->cancel();
        else if (counting_session) {
            release(counting_session->chapter); counting_session->author_fonts.clear(); counting_session->loaded = false;
        }
        release(counting_chapter);
        counting_fonts.clear();
        counting_loaded = false;
    }
    static bool counting_memory(std::uint32_t bytes) {
#ifdef ESP_PLATFORM
        const std::size_t text = 4U * (std::min<std::uint32_t>(bytes, 2 * kChapterPartScalars) + 1024);
        return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= text + 64U * 1024 &&
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= text + 1408U * 1024;
#else
        static_cast<void>(bytes);
        return true;
#endif
    }
    void finish_counting() {
        counted[counting_index] = true;
        counted_live[counting_index] = true;
        counting_index = not_counting;
        release_counting();
        ++counted_chapters_since_cache_write;
        pages_complete = std::find(counted.begin(), counted.end(), false) == counted.end();
        if (pages_complete) {
            counting_session.reset();
            if (!async_content) save_pages();
        }
    }
    void count_pages(const std::function<bool()>& stop);
    void draw_image_error(const graphics::ImageBox& box) {
        outline(box.x, box.y + 12, box.width, box.height - 24, 2);
        center(tr("图片无法显示"), box.x + 8, box.y + box.height / 2 - 14, box.width - 16, 28);
    }
    bool draw_page_content(const graphics::Page& planned, const graphics::LayoutSpec& spec, bool progressive = false,
                           const graphics::AuthorFonts* fonts = nullptr);
    bool body_reusable(std::size_t start, const graphics::LayoutSpec& spec) const {
        return body_canvas && start == page.start && same_layout(body_spec, spec);
    }
    bool render_body(std::size_t start);
    bool show_page(std::size_t start, bool reverse_page_effect = false, PageTurnOrigin origin = PageTurnOrigin::Middle);
    void remember_page() {
        confirmed_page_end = loaded_part(page.end);
        if (author_fonts_stable) record_boundary(page_history, page.start, page.end);
    }
    std::optional<std::size_t> previous_page(std::size_t limit) const {
        for (const auto* entries : {&page_history, &computed_pages})
            for (auto i = entries->rbegin(); i != entries->rend(); ++i)
                if (i->chapter == chapter_index && i->part == chapter.part &&
                    i->return_bar == has_return_bar() && i->end == limit && i->start < limit)
                    return i->start;
        if (has_return_bar() || chapter_index >= counted_live.size() || !counted_live[chapter_index] ||
            chapter.part >= chapter_pages[chapter_index].size()) return std::nullopt;
        const auto& starts = chapter_pages[chapter_index][chapter.part];
        const auto i = std::lower_bound(starts.begin(), starts.end(), limit);
        if (i == starts.begin() || (limit != chapter.text.size() && (i == starts.end() || *i != limit)))
            return std::nullopt;
        return *std::prev(i);
    }
    bool paginate(std::size_t limit, std::size_t &previous) {
        if (const auto cached = previous_page(limit)) { previous = *cached; return true; }
        const auto spec = reading_layout(settings, has_return_bar());
        std::size_t start = 0;
        previous = 0;
        while (start < limit) {
            const auto planned = plan_page(chapter, start, spec, false);
            if (planned.start >= limit)
                break;
            if (planned.end <= start || !planned.error.empty())
                return false;
            record_boundary(computed_pages, planned.start, planned.end);
            previous = planned.start;
            start = planned.end;
        }
        return true;
    }
    void show_page_before(std::size_t limit, PageTurnOrigin origin) {
        std::size_t previous = 0;
        if (!paginate(limit, previous)) {
            error(tr("上一页无法排版"));
            return;
        }
        show_page(previous, true, origin);
    }
    void turn_back_to(std::size_t limit, PageTurnOrigin origin) {
        if (const auto cached = previous_page(limit)) { show_page(*cached, true, origin); return; }
        if (async_content) { begin_chapter(chapter_index, chapter.part, ContentJob::Target::Before, limit, origin); return; }
        constexpr std::size_t announced_scalars = 10000;
        if (limit > announced_scalars)
            defer(tr("正在排版…"), [this, limit, origin] { show_page_before(limit, origin); });
        else
            show_page_before(limit, origin);
    }
    static constexpr std::uint32_t announced_bytes = 150000;
    void change_part(std::size_t index, std::function<void()> work) {
        if (document.spine()[index].bytes > announced_bytes) defer(tr("正在排版…"), std::move(work));
        else work();
    }
    Action queued_page_turn(const AppInput& input) const;
    void turn(bool forward, PageTurnOrigin origin);
    void expire_return_points() {
        if (has_return_bar() && return_points.back().expires_on_page_turn) return_points.clear();
    }
    static constexpr int kToolbarIds[] = {Contents, Typography, Sync, Refresh, Back};
    static constexpr const char* kToolbarLabels[] = {"目录", "排版", "同步", "刷新", "收起"};
    void draw_tools();
    std::size_t current_toc() const {
        if (!document.metadata().txt_headings.empty())
            return chapter_jump::txt_entry_at(document.metadata().txt_headings, chapter.part, offset)
                .value_or(document.toc().size());
        return chapter_jump::epub_entry_at(document.toc(), chapter, offset).value_or(document.toc().size());
    }
    bool toc_parent(std::size_t index) const {
        const auto &toc = document.toc();
        return index + 1 < toc.size() && toc[index+1].depth > toc[index].depth;
    }
    int toc_percent(std::size_t index) const {
        const auto &toc = document.toc();
        const auto &spine = document.spine();
        const auto& txt_headings = document.metadata().txt_headings;
        if (index < txt_headings.size()) {
            const auto& heading = txt_headings[index];
            return spine.empty() || !spine[0].bytes ? -1 :
                static_cast<int>(static_cast<std::uint64_t>(heading.byte_offset) * 100 / spine[0].bytes);
        }
        std::size_t target;
        if (!document.chapter_index_for(toc[index].resource, target) || target >= spine.size()) return -1;
        if (!toc[index].fragment.empty())
            for (std::size_t i = 0; i < index; ++i)
                if (toc[i].resource == toc[index].resource) return -1;
        std::uint64_t before = 0, total = 0;
        for (std::size_t i = 0; i < spine.size(); ++i) {
            if (!spine[i].linear) continue;
            std::uint64_t weight = spine[i].bytes;
            if (pages_complete) {
                weight = 0;
                for (const auto &starts : chapter_pages[i]) weight += starts.size();
            }
            total += weight;
            if (i < target) before += weight;
        }
        return total ? static_cast<int>(before * 100 / total) : -1;
    }
    static constexpr int panel_list_top = panel_top + 86, panel_pages_top = 1002, bookmark_row = 124;
    static constexpr int panel_list_height = panel_pages_top - panel_list_top;
    static constexpr std::size_t bookmarks_per_screen = panel_list_height / bookmark_row;
    static constexpr int toast_height = 96;
    void toast(const std::string& message, int top, const ActionButton& follow_up = {});
    bool open_panel(int current, bool closes_outside = true);
    void panel_pages(std::size_t index, std::size_t total, int top = panel_pages_top, int height = 78);
    std::size_t contents_jump_toc_count() const { return document.has_chapter_toc() ? document.toc().size() : 0; }
    int contents_jump_entry_percent(std::size_t index) const;
    bool at_toc_target(std::size_t index) const;
    ContentsJumpPreview contents_jump_preview() const;
    void reset_contents_jump();
    void contents_jump_control(int id);
    void jump_to_toc(std::size_t index, bool reversible);
    void jump_to_position(const chapter_jump::Position& position);
    void show_source_byte_jump(std::size_t start);
    void show_fragment_jump(std::size_t start);
    void draw_contents_jump();
    void draw_bookmarks();
    void draw_contents();
    void draw_font_picker();
    void cancel_font_picker() {
        abandon_content();
        draft.font = font_entry;
        draft.font_weight = font_entry_weight;
        reset_overrides = font_entry_reset;
        font_picker_open = false;
        draw_typography(false);
    }
    void font_picker_control(int id);
    void draw_typography(bool prepare_images = true);
    void prepare_typography_preview();
    std::string weight_name(const std::string &weight) const {
        return weight == "light" ? tr("细") : weight == "medium" ? tr("中粗") : weight == "bold" ? tr("粗") : tr("常规");
    }
    std::string weight_font(const ReaderSettings &values) const {
        if (values.font_weight == "regular") return values.font;
        const auto dot = values.font.find_last_of('.');
        const auto dash = values.font.find_last_of('-');
        if (dot == std::string::npos || dash == std::string::npos || dash > dot) return values.font;
        const auto suffix = values.font.substr(dash + 1, dot - dash - 1);
        if (suffix != "Regular" && suffix != "Light" && suffix != "Medium" && suffix != "Bold") return values.font;
        const auto weight = values.font_weight == "light" && values.font_size_px >= 34 ? "Light" : values.font_weight == "medium" ? "Medium" :
                            values.font_weight == "bold" ? "Bold" : "Regular";
        const auto path = values.font.substr(0, dash + 1) + weight + values.font.substr(dot);
        if (std::find(fonts.begin(), fonts.end(), path) != fonts.end()) return path;
        if (values.font_weight == "medium" || values.font_weight == "bold") {
            const auto regular = values.font.substr(0, dash + 1) + "Regular" + values.font.substr(dot);
            if (std::find(fonts.begin(), fonts.end(), regular) != fonts.end()) return regular;
        }
        return values.font;
    }
    bool light_available(const ReaderSettings &values) const {
        auto light = values; light.font_weight = "light";
        return values.font_size_px >= 34 && (weight_font(light) != values.font || values.font.find("-Light.") != std::string::npos);
    }
    std::string font_name(const std::string &font) const {
        return font.find("WenKai") != std::string::npos     ? tr("文楷")
               : font.find("NotoSans") != std::string::npos ? tr("思源黑体")
                                                            : basename(font);
    }
    static std::string decimal(double value) {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "%.2f", value);
        return buf;
    }
    static std::string compact(double value) {
        auto shown = decimal(value);
        shown.erase(shown.find_last_not_of('0') + 1);
        if (shown.back() == '.') shown.pop_back();
        return shown;
    }
    std::string refresh_name(const ReaderSettings &values) const {
        return values.refresh_preset == "clear" ? tr("清晰") : values.refresh_preset == "fast" ? tr("快速") : tr("均衡");
    }
    std::string sleep_name(const ReaderSettings &values) const {
        return values.sleep_screen == "custom" ? tr("自定义图片") : values.sleep_screen == "reading" ? tr("保留正文") : values.sleep_screen == "simple" ? tr("简洁屏保") : tr("书籍封面");
    }
    static int refresh_interval(const ReaderSettings &values) {
        return values.refresh_preset == "fast" ? values.fast_full_refresh_pages : values.balanced_full_refresh_pages;
    }
    std::string refresh_interval_label(const ReaderSettings &values) const {
        const auto pages = refresh_interval(values);
        if (pages == 1) return tr("1 页");
        return pages == 0 ? tr("不自动全刷") : trf("{count} 页", {{"count", std::to_string(pages)}});
    }

    inline static constexpr std::pair<int, i18n::Language> language_choices[] = {
        {LanguageSimplified, i18n::Language::SimplifiedChinese},
        {LanguageTraditional, i18n::Language::TraditionalChinese},
        {LanguageEnglish, i18n::Language::English},
        {LanguageVietnamese, i18n::Language::Vietnamese},
    };
    static std::optional<i18n::Language> language_for_action(int id) {
        for (const auto& [action, language] : language_choices)
            if (id == action) return language;
        return std::nullopt;
    }
    int draw_language_choices() {
        std::vector<Choice> items;
        for (const auto& [action, language] : language_choices)
            items.push_back({action, i18n::language_name(language), "", settings.language == language});
        const int bottom = choices(120, items, 96) + 32;
        return note(tr("只更改界面语言，书籍正文、书名和文件名保持原文。"), bottom);
    }
    bool panel_background(int top, bool live = true) {
        hits.clear();
        if (has_book()) {
            if (async_content && !confirmed_page_loaded()) { recover_body(); return false; }
            load_fonts();
            if (!render_body(offset)) return false;
            for (const auto &line : page.lines)
                if ((live && line.top < 104 && line.bottom > 104) || (line.top < top && line.bottom > top - strip_gap))
                    canvas.fill_rect(0, line.top, 684, line.bottom - line.top + 1, 15);
            if (live) reading_header(true);
        } else {
            canvas.clear();
            header(tr("阅读"), Back, tr("设置"));
        }
        canvas.fill_rect(0, top, 684, 1216 - top, 15);
        return true;
    }
    void draw_reading_settings();
    KeyBinding editing_key = KeyBinding::K1;
    const char* key_name(KeyBinding binding) const;
    const char* key_action_name(KeyAction action, bool hold = false) const;
    const char* refresh_press() const {
        return settings.keys[KeyBinding::K2] == KeyAction::Refresh ? tr("按中键") : tr("长按中键");
    }
    void draw_key_settings();
    void draw_key_choice();
    void key_settings_control(int id);
    int draw_refresh_choices(int y, int height);
    std::vector<Row> refresh_rows() const;
    void draw_refresh() {
        if (refresh_from_settings) { draw_reading_settings(); return; }
        if (!open_panel(Refresh)) return;
        view = View::Refresh;
        draw_refresh_choices(408, 104);
        rows(752, refresh_rows());
        action({FullRefresh, tr("立即全刷")}, panel_action_top);
    }
    int refresh_subpage(const std::string& title) {
        if (refresh_from_settings) {
            hits.clear(); canvas.clear(); header(title, Back, tr("阅读"));
            return 112;
        }
        if (!open_panel(Refresh)) return 0;
        panel_title(tr("刷新"), title);
        return panel_list_top;
    }
    void draw_page_effects() {
        const int top = refresh_subpage(tr("翻页效果"));
        if (!top) return;
        view = View::PageEffects;
        std::vector<Choice> items;
        for (std::size_t index = 0; index < std::size(page_effect_choices); ++index) {
            const auto& option = page_effect_choices[index];
            items.push_back({EffectOff + static_cast<int>(index), tr(option.title), tr(option.description),
                             page_effect == option.effect});
        }
        const int bottom = choices(top, items, 112);
        note(tr("实验功能 · 本次启动有效。清晰模式每页全刷，不播放效果。"), bottom + 28);
    }
    void draw_refresh_confirm() {
        if (refresh_from_settings) draw_reading_settings();
        else if (!panel_background(752, false)) return;
        view = View::RefreshConfirm;
        sheet(tr("改用快速刷新？"), {trf("快速模式可能减少灰阶或更易留下残影。{press}可全刷当前画面。", {{"press", refresh_press()}})},
              tr("确认前保留当前刷新模式。"));
        actions({Back, trf("保持{mode}", {{"mode", refresh_name(edit_snapshot.config.settings)}})}, {RefreshAccept, tr("改用快速")});
    }
    void draw_interval() {
        const int top = refresh_subpage(tr("自动全刷间隔"));
        if (!top) return;
        view = View::RefreshInterval;
        constexpr int cell_width = 96, cell_height = 120, edge = 12;
        const int y = top + (refresh_from_settings ? 60 : 44), middle = y + cell_height / 2;
        const int pages = refresh_interval(draft);
        const bool can_less = pages > 0, can_more = pages < ReaderSettings::max_full_refresh_pages;
        label_center("−10", edge, middle - 18, cell_width, 28, can_less ? 1 : unavailable);
        step_glyph(false, edge + cell_width + cell_width / 2, middle, can_less);
        step_glyph(true, 684 - edge - cell_width - cell_width / 2, middle, can_more);
        label_center("+10", 684 - edge - cell_width, middle - 18, cell_width, 28, can_more ? 1 : unavailable);
        const auto value = refresh_interval_label(draft);
        const int value_left = edge + 2 * cell_width, value_width = 684 - 2 * value_left;
        const int used = quantity(value, 0, 0, figure_size, value_width, true, false);
        quantity(value, value_left + (value_width - used) / 2, middle - (figure_size + 8) / 2, figure_size, value_width);
        if (can_less) {
            hits.push_back({0, y, edge + cell_width, cell_height, IntervalLessTen});
            hits.push_back({edge + cell_width, y, cell_width, cell_height, IntervalLess});
        }
        if (can_more) {
            hits.push_back({684 - edge - 2 * cell_width, y, cell_width, cell_height, IntervalMore});
            hits.push_back({684 - edge - cell_width, y, edge + cell_width, cell_height, IntervalMoreTen});
        }
        const int bottom = note(trf("局部刷新指定页数后，下一页全刷。间隔越短，清理残影越频繁。{press}可立即全刷。", {{"press", refresh_press()}}), y + cell_height + 44);
        note(trf("可设为 0 至 {max} 页，0 表示不自动全刷。", {{"max", std::to_string(ReaderSettings::max_full_refresh_pages)}}), bottom + 16);
    }
    bool wifi_enabled() const {
        if (portal_live || network_worker_id || update_worker_id) return true;
        if (bookmark_job) return false;
        const auto cfg = store.load_settings();
        return cfg.diagnostics.empty() && cfg.settings.wifi_enabled;
    }
    std::string quoted_name(const std::string& name) const {
        if (settings.language == i18n::Language::Vietnamese) return "«" + name + "»";
        return settings.language == i18n::Language::English ? "\"" + name + "\"" : "「" + name + "」";
    }
    bool wifi_online() const {
        return wifi_status.phase == WifiPhase::Connected || wifi_status.phase == WifiPhase::Clock ||
               wifi_status.phase == WifiPhase::Request;
    }
    std::string wifi_summary() const {
        if (!wifi_enabled()) return tr("Wi-Fi 已关闭");
        if (portal_live && !portal_station) return portal_closing ? tr("正在结束…") : tr("设备热点已开启");
        switch (wifi_status.phase) {
        case WifiPhase::Connecting:
            return wifi_status.ssid.empty() ? tr("正在连接…") : trf("正在连接{network}", {{"network", quoted_name(wifi_status.ssid)}});
        case WifiPhase::Clock:
        case WifiPhase::Request:
        case WifiPhase::Connected: return trf("已连接{network}", {{"network", quoted_name(wifi_status.ssid)}});
        case WifiPhase::Hotspot: return tr("设备热点已开启");
        case WifiPhase::Closing: return tr("正在结束…");
        default: return tr("未连接");
        }
    }
    std::string network_label(std::string_view pinned_ssid) const {
        if (wifi_online()) return trf("已连接{network}", {{"network", quoted_name(wifi_status.ssid)}});
        return pinned_ssid.empty() ? tr("自动") : tr("指定 ") + std::string(pinned_ssid);
    }
    std::string network_label() const {
        if (wifi_online()) return network_label("");
        std::optional<provision::SavedWifi> pinned;
        std::string detail;
        if (!provision::load_selected_network(root, pinned, detail)) return tr("配置无效");
        return network_label(pinned ? pinned->ssid : "");
    }
    WifiTargets wifi_targets(std::string& problem, bool automatic = false) const {
        WifiTargets targets;
        std::vector<provision::SavedWifi> saved;
        std::optional<provision::SavedWifi> pinned;
        std::string detail;
        if (!provision::load_networks(root, saved, detail) || !provision::load_selected_network(root, pinned, detail))
            problem = tr("网络配置无效，请检查 PicoPage/network.toml。");
        else if (saved.empty()) problem = tr("还没有保存 Wi-Fi 网络，请先在 Wi-Fi 设置中添加。");
        else if (pinned && !automatic) targets.networks.push_back(*pinned);
        else {
            targets.automatic = true;
            targets.networks.assign(saved.begin(), saved.end());
        }
        return targets;
    }
    void draw_wifi();
    Row wifi_clock_row() const;
    bool clock_running() const { return wifi_worker && wifi_kind == WifiOperation::Kind::Clock; }
    void start_clock_sync();
    bool wifi_free(bool allow_link = false) {
        if (wifi_worker || portal_live || active_network) wifi_notice = tr("请先结束当前任务。");
        else if (!wifi_enabled()) wifi_notice = tr("请先打开 Wi-Fi。");
        else if (!allow_link && (network::live(manual_hold) || wifi_online())) wifi_notice = tr("请先断开 Wi-Fi。");
        else return true;
        return false;
    }
    void start_wifi(WifiOperation::Kind kind, WifiTargets targets, network::Hold& hold, bool continue_link = false) {
        if (!continue_link) {
            network::release(hold);
            hold = std::make_shared<std::atomic_bool>(false);
        }
        wifi_worker = ++wifi_sequence;
        if (&hold == &manual_hold) manual_target = targets;
        wifi_kind = kind;
        if (kind == WifiOperation::Kind::Clock) clock_from_sync = view == View::Sync;
        wifi_request = WifiOperation{kind, wifi_worker, std::move(targets), hold};
        wifi_notice.clear();
        join_clock = ClockFeedback::Idle;
    }
    void connect_wifi() {
        std::string problem;
        if (wifi_free(true)) {
            auto targets = wifi_targets(problem);
            if (targets.networks.empty()) wifi_notice = problem;
            else start_wifi(WifiOperation::Kind::Connect, std::move(targets), manual_hold);
        }
        draw_wifi(); overlay();
    }
    void scan_wifi() {
        if (wifi_free()) {
            wifi_page = WifiPage::Add;
            wifi_nearby.clear();
            wifi_scanned = false;
            wifi_add_page = 0;
            start_wifi(WifiOperation::Kind::Scan, {}, wifi_hold);
        }
        draw_wifi(); overlay();
    }
    void join_wifi() {
        entry.field = TextEntry::Field::None;
        join_unsaved = false;
        join_failure = LinkFailure::Other;
        wifi_page = WifiPage::JoinFailed;
        if (!provision::valid_wifi(join_draft)) join_error = tr("网络名称或密码的格式不正确。");
        else if (!wifi_free()) join_error = std::exchange(wifi_notice, std::string());
        else {
            WifiTargets targets;
            targets.networks.push_back(join_draft);
            start_wifi(WifiOperation::Kind::Join, std::move(targets), wifi_hold);
            join_link = true;
            wifi_page = WifiPage::Joining;
        }
        draw_wifi(); overlay();
    }
    void leave_join(WifiPage page) {
        std::fill(join_draft.password.begin(), join_draft.password.end(), '\0');
        join_draft = {};
        entry = {};
        wifi_page = page;
    }
    void join_complete(const std::string& error, LinkFailure failure) {
        join_unsaved = false;
        if (!error.empty()) {
            network::release(wifi_hold);
            join_error = error; join_failure = failure == LinkFailure::None ? LinkFailure::Other : failure;
            wifi_page = WifiPage::JoinFailed;
            return;
        }
        std::string detail;
        if (!provision::save_network_edit(root, join_draft, false, std::time(nullptr), detail)) {
            network::release(wifi_hold);
            join_error.clear(); join_failure = LinkFailure::Other; join_unsaved = true;
            wifi_page = WifiPage::JoinFailed;
            return;
        }
        refresh_badge_config();
        start_wifi(WifiOperation::Kind::Clock, {{join_draft}, false}, wifi_hold, true);
        std::fill(join_draft.password.begin(), join_draft.password.end(), '\0');
        join_draft.password.clear();
        wifi_page = WifiPage::Joined;
    }

    static constexpr int keyboard_top = 758;
    static constexpr RefreshRegion entry_field_region{0, 104, 684, 416}, entry_keys_region{0, keyboard_top, 684, 1216 - keyboard_top};
    enum class KeyKind { Character, Shift, Backspace, Letters, Digits, Symbols, Enter };
    struct Key {
        std::string label, text;
        KeyKind kind;
        int x, y, w, h;
    };
    bool entry_url() const { return entry.field == TextEntry::Field::Endpoint; }
    bool entry_secret() const {
        return entry.field == TextEntry::Field::WifiPassword || entry.field == TextEntry::Field::Password;
    }
    std::size_t entry_limit() const {
        switch (entry.field) {
        case TextEntry::Field::WifiName: return 32;
        case TextEntry::Field::WifiPassword: return 64;
        case TextEntry::Field::Endpoint: return 1024;
        case TextEntry::Field::FolderName:
        case TextEntry::Field::FileName: return kMaxLibraryNameBytes - organizer.extension.size();
        default: return 256;
        }
    }
    bool entry_ready() const {
        if (entry.is_library_name())
            return entry.value != organizer.original_name && valid_library_name(entry.value + organizer.extension);
        if (entry.field == TextEntry::Field::WifiPassword)
            return entry.value.empty() ? !join_secured
                                       : entry.value.size() >= 8 && provision::valid_wifi({"-", entry.value});
        if (entry.field == TextEntry::Field::WifiName) return !entry.value.empty();
        return true;
    }
    std::vector<Key> keyboard() const;
    void draw_entry();
    void draw_entry_field(int y, const std::string& suffix = {});
    void draw_keyboard();
    void open_entry(TextEntry::Field field, const std::string& value) {
        entry = {};
        entry.field = field;
        entry.value = value;
        draw_entry(); overlay();
    }
    bool key_input(const AppInput& input);
    void flush_entry() {
        if (view != View::TextEntry || display.busy() || (!entry.field_dirty && !entry.keys_dirty)) return;
        const bool field = entry.field_dirty, keys = entry.keys_dirty || entry.enter_key_drawn_enabled != entry_ready();
        draw_entry();
        display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay, RefreshIntent::Content,
                         field && keys ? RefreshRegion{0, 104, 684, 1112} : field ? entry_field_region : entry_keys_region});
    }
    void entry_done();
    enum class UpdatePage { Home, Checking, Notes, Schema, Downloading, Failed, Ready, Result, RecordFailed, SkipFailed };
    struct NoteLine {
        std::u32string text;
        std::vector<bool> bold;
        int size = 28, indent = 0, gap = 0;
        bool bullet = false, heading = false;
        std::size_t block_rows = 0;
    };
    update::State update_state;
    std::optional<std::size_t> update_cache_hash;
    UpdatePage update_page = UpdatePage::Home, notes_return = UpdatePage::Home;
    std::optional<UpdateOperation> update_request;
    network::Hold update_hold;
    std::uint64_t update_sequence = 0, update_request_id = 0, update_worker_id = 0;
    bool update_cancelling = false, update_ready = false, battery_charging = false;
    bool update_layout_supported = true;
    bool update_fresh = false;
    bool update_confirming = false;
    UpdateFailure update_failure = UpdateFailure::None;
    enum class CheckStage : std::uint8_t { None, Wifi, Internet, Server };
    struct CheckResult {
        CheckStage stage = CheckStage::None;
        std::string ssid, note, body;
    };
    CheckResult update_check;
    std::uint32_t update_bytes = 0;
    int update_step = 0;
    std::string update_notice, update_to, running_version = firmware_version();
    std::vector<NoteLine> note_lines;
    std::vector<std::size_t> note_starts;
    std::size_t note_page = 0;
    i18n::Language note_layout_language = i18n::Language::SimplifiedChinese;
    int note_layout_first_top = 0;
    static constexpr int notes_top = 196, notes_first_top = notes_top, notes_bottom = 996;
    std::string load_update_state();
    bool save_update_state();
    update::Offer update_offer() const {
        return update_layout_supported && update_state.manifest
            ? update::evaluate(*update_state.manifest, running_version, update_state.skipped) : update::Offer::Current;
    }
    static bool update_installable(update::Offer offer) {
        return offer == update::Offer::Newer || offer == update::Offer::NewerSchema || offer == update::Offer::Development;
    }
    bool update_waiting() const { return update_request || update_worker_id; }
    std::string update_battery_block() const {
        if (battery_charging || (battery_percent && *battery_percent >= 20)) return {};
        return battery_percent ? trf("电量 {percent}%。充电或电量到 20% 以上再安装。", {{"percent", std::to_string(*battery_percent)}})
                               : tr("电量未知。请确认设备正在充电后再安装。");
    }
    std::string update_block() const {
        if (const auto battery = update_battery_block(); !battery.empty()) return battery;
        if (active_network || portal_live || wifi_worker || content_loading || foreground_job || save_job || bookmark_job)
            return tr("请先结束正在进行的同步、传书或书籍加载。");
        return {};
    }
    static int note_line_height(const NoteLine& line) { return line.heading ? 36 : 44; }
    void layout_notes(const update::Manifest* manifest, int first_top);
    int draw_note_lines(std::size_t screen, int top, int bottom = 0) {
        const auto begin = note_starts[screen];
        const auto end = screen + 1 < note_starts.size() ? note_starts[screen + 1] : note_lines.size();
        int y = top;
        for (auto i = begin; i < end; ++i) {
            const auto& line = note_lines[i];
            const int height = note_line_height(line);
            if (i != begin && line.block_rows) y += line.gap;
            if (bottom && y + height > bottom) { label("…", page_left, y, 24, page_width, muted); return y + 32; }
            ui.set_pixel_size(line.size);
            const int baseline = top_for_middle(ui, line.size, y + height / 2, line.heading) + ui.metrics().ascender;
            if (line.bullet && line.block_rows) ui.draw(canvas, ui.contains(U'•') ? U'•' : U'·', page_left, baseline, 1);
            int x = page_left + line.indent;
            for (std::size_t k = 0; k < line.text.size(); ++k) {
                ui.draw(canvas, line.text[k], x, baseline, 1, line.bold[k]);
                x += ui.advance(line.text[k]);
            }
            y += height;
        }
        if (bottom && end < note_lines.size()) { label("…", page_left, y, 24, page_width, muted); y += 32; }
        return y;
    }
    std::string update_stage(const std::string& version) const {
        return version.find("-beta.") != std::string::npos ? tr("测试版") : version.find("-rc.") != std::string::npos ? tr("候选版") : tr("正式版");
    }
    std::string update_checked() const {
        const auto day = recent_date(update_state.checked_at);
        if (day.empty()) return tr("上次检查时间未知");
        return tr("上次检查 ") + day + " " + reading_footer::clock(update_state.checked_at, settings.timezone_offset_minutes);
    }
    ActionButton update_install_action(update::Offer offer) const {
        return {UpdateStart, offer == update::Offer::Development ? tr("换成发布构建") : tr("下载并安装"),
                update_installable(offer) && update_block().empty()};
    }
    std::string update_checked_at() const {
        const auto checked = update_checked();
        return checked.rfind(tr("上次检查 "), 0) == 0 ? checked.substr(std::string(tr("上次检查 ")).size()) : "";
    }
    void draw_update_home(update::Offer offer);
    void draw_update();
    void update_begin(UpdateOperation::Kind kind);
    void update_cancel() {
        network::release(update_hold);
        update_confirming = false;
        if (update_request) {
            update_request.reset();
            update_request_id = 0;
            update_page = UpdatePage::Home;
        } else if (update_worker_id) update_cancelling = true;
    }
    void update_progress(std::uint64_t id, std::uint32_t bytes) {
        if (!id || id != update_worker_id || id != update_request_id || update_cancelling || display.busy() ||
            view != View::Update || update_page != UpdatePage::Downloading || !update_state.manifest) return;
        const auto total = update_state.manifest->size;
        const int step = bytes >= total ? 21 : static_cast<int>(20ull * bytes / total);
        if (step == update_step) return;
        update_step = step;
        update_bytes = bytes;
        draw_update();
        display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay, RefreshIntent::Content,
                         step == 21 ? std::nullopt : std::optional<RefreshRegion>(RefreshRegion{0, 168, 684, 160})});
    }
    void update_complete(std::uint64_t id, UpdateFailure failure, int status, const std::string& body, const std::string& detail,
                         LinkFailure link, const std::string& ssid);
    void update_boot() {
        update_to = load_update_state();
        if (update_to.empty()) return;
        update_page = UpdatePage::Result;
        note_lines.clear(); note_page = 0;
        draw_update();
    }
    void update_open() {
        if (view != View::Settings || !bookmark_io_ready()) return;
        if (foreground_job && foreground_job->request.kind == ContentJob::Kind::ClearCache) {
            if (foreground_job->started() && !foreground_job->done()) {
                message = tr("正在结束后台任务，请稍后重试。");
                draw_settings(); overlay();
                return;
            }
            take_foreground_job();
        }
        message.clear(); update_notice.clear();
        if (update_check.stage != CheckStage::None) update_notice = update_check.body;
        if (!update_waiting()) {
            update_page = UpdatePage::Home;
            note_lines.clear(); note_page = 0;
        }
        draw_update(); overlay();
    }
    bool update_control(int id);
    void draw_installing() {
        draw_power_state(tr("正在安装"), {{tr("安装期间"), tr("请勿断电")}, {tr("版本"), update_to},
                                         {tr("重启后核对"), tr("设置 → 固件更新")}});
    }
    void draw_settings();
    void draw_language_timezone_settings();
    void draw_language_settings();
    bool save_language(const SettingsSnapshot& snapshot, i18n::Language language, bool onboarding_pending = false);
    void open_timezone_settings();
    void draw_timezone_settings();
    void save_timezone(int offset_minutes);
    static constexpr std::size_t timezones_per_screen = 6;
    static constexpr std::size_t timezone_screens = (clock_time::timezones.size() + timezones_per_screen - 1) / timezones_per_screen;
    std::size_t timezone_screen = 0;
    void draw_about() {
        view = View::About;
        hits.clear(); canvas.clear(); header(tr("关于"), Back, tr("设置"));
        subject(tr("小纸 Pico 墨水屏阅读固件"), "Pico Page");
        rows(276, {{0, tr("版本"), "", firmware_version()}, {0, tr("硬件"), "", hardware_name()}, {0, tr("作者"), "", "wulu"}});
        constexpr int code_top = 600, code_size = 180, text_left = 252, text_right_width = page_right - text_left;
        graphics::draw_qr(canvas, std::string("https://") + kProjectHome, page_left, code_top, code_size);
        label(tr("扫码打开项目主页"), text_left, code_top - 5, 28, text_right_width);
        const int address_bottom = note(kProjectHome, code_top + 40, text_left, text_right_width);
        note(tr("查看介绍和字体下载。"), address_bottom, text_left, text_right_width);
        label(tr("第三方组件"), page_left, 868, 24, page_width, muted);
        rows(900, {{0, tr("epdiy 显示驱动"), "", "LGPL-3.0-or-later"}, {0, tr("内置正文字体"), "", "OFL 1.1"}});
        if (notice().empty()) label(tr("GPL-3.0+ · 含 ESP-IDF 链接许可"), page_left, 1100, 24, page_width, muted);
        else footer_bar(message);
    }
    static constexpr std::size_t help_contents = static_cast<std::size_t>(-1);
    static constexpr int help_row_height = 76;
    void help_regions(int x, int y, int width, int height);
    void draw_help_demo();
    void draw_help();
    std::vector<std::string> lock_screens;
    std::size_t lock_screen_page = 0;
    std::string lock_screen_error, custom_notice;
    std::string custom_rotation_name, custom_rotation_shown;
    std::chrono::steady_clock::time_point custom_retry_at{};
    std::optional<std::chrono::steady_clock::time_point> custom_sleep_deadline;
    std::unique_ptr<std::uint8_t, decltype(&std::free)> sleep_wait_footer{nullptr, &std::free};
    bool sleep_wait_restore_pending = false;
    int wait_notice_top = footer_top;
    std::size_t wait_notice_bytes() const { return static_cast<std::size_t>(342) * (1216 - wait_notice_top); }
    View sleep_wait_view = View::Library;
    static constexpr unsigned kCustomPrepareAttempts = 3;
    unsigned custom_prepare_attempts = 0;
    bool custom_prepare_finished = false, custom_sleep_attempted = false, custom_notice_pending = false;
    std::unique_ptr<graphics::Canvas> custom_sleep_image;
    void list_lock_screens() {
        abandon_content();
        if (counting_job) counting_job->cancel();
        if (cover_job) cover_job->cancel();
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreenList;
        request.root = root; request.generation = foreground_generation;
        pending_content = std::move(request);
        loading(tr("正在读取休眠图片"));
    }
    void preview_lock_screen() {
#ifdef ESP_PLATFORM
        if (sleep_overlays_page() && (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 342U * 1216 + 768U * 1024 ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 342U * 1216)) {
            draw_power(tr("预览内存不足，请稍后重试。")); overlay(); return;
        }
#endif
        abandon_content();
        if (counting_job) counting_job->cancel();
        if (cover_job) cover_job->cancel();
        ContentJob::Request request;
        request.kind = ContentJob::Kind::LockScreenPreview; request.root = root;
        request.sleep_image = draft.sleep_image; request.sleep_overlay = sleep_overlays_page();
        request.generation = foreground_generation;
        if (request.sleep_overlay) request.lock_background = std::make_shared<graphics::Canvas>(canvas);
        pending_content = std::move(request);
        loading(tr("正在准备图片预览"));
    }
    static constexpr std::size_t lock_screens_per_screen = 6;
    void draw_lock_screens() {
        view = View::LockScreens;
        hits.clear(); canvas.clear(); header(tr("自定义休眠图片"), Back, tr("电源与休眠"));
        if (lock_screens.empty()) {
            const int bottom = headline(lock_screen_error.empty() ? tr("还没有图片") : tr("无法读取图片"), 140);
            paragraph(lock_screen_error.empty()
                ? tr("请将 PNG 或 JPEG 图片放入 TF 卡 LockScreens/ 目录，或用「传书」从手机上传。") : lock_screen_error, bottom + 24);
            action({SleepRefresh, tr("重新读取")});
            return;
        }
        choices(112, {{SleepRotation, tr("按文件名轮播"), tr("每次休眠使用下一张图片"), draft.sleep_image.empty()}}, 112);
        label("LockScreens/", page_left, 260, 24, page_width, muted);
        const auto pages = (lock_screens.size() + lock_screens_per_screen - 1) / lock_screens_per_screen;
        lock_screen_page = std::min(lock_screen_page, pages - 1);
        std::vector<Choice> items;
        const auto begin = lock_screen_page * lock_screens_per_screen;
        for (auto i = begin; i < std::min(lock_screens.size(), begin + lock_screens_per_screen); ++i)
            items.push_back({LockScreenBase + static_cast<int>(i), lock_screens[i], "", draft.sleep_image == lock_screens[i]});
        choices(300, items, 96);
        action({SleepRefresh, tr("重新读取")}, pages > 1 ? paged_action_top : action_top);
        footer_bar(notice(), lock_screen_page, pages);
    }
    bool cancel_custom_preparation() {
        if (!counting_job || counting_job->request.kind != ContentJob::Kind::LockScreen || counting_job->done()) return false;
        counting_job->cancel();
        return true;
    }
    void present_wait_notice() {
        display.present({{"ui", 0, 0, ++ui_sequence}, {}, FramePurpose::Overlay,
            RefreshIntent::Content, RefreshRegion{0, wait_notice_top, 684, 1216 - wait_notice_top}});
    }
    void restore_sleep_wait() {
        if (view != sleep_wait_view) {
            sleep_wait_footer.reset();
            sleep_wait_restore_pending = false;
            return;
        }
        if (!sleep_wait_footer || display.busy()) return;
        if (view == View::Sync ||
            (view == View::WifiSettings && wifi_kind == WifiOperation::Kind::Clock)) {
            sleep_wait_footer.reset();
            sleep_wait_restore_pending = false;
            if (view == View::Sync) draw_sync();
            else draw_wifi();
            overlay();
            return;
        }
        std::memcpy(canvas.data() + 342 * wait_notice_top, sleep_wait_footer.get(), wait_notice_bytes());
        sleep_wait_footer.reset();
        present_wait_notice();
    }
    void show_wait_notice(const char* hint) {
        if (display.busy() || sleep_wait_footer) return;
        wait_notice_top = uncut_top(footer_top);
#ifdef ESP_PLATFORM
        constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        const auto available = sleep_destination_captured ? heap_caps_get_largest_free_block(caps)
                                                          : heap_caps_get_free_size(caps);
        if (available < wait_notice_bytes() + 64U * 1024) return;
        sleep_wait_footer.reset(static_cast<std::uint8_t*>(heap_caps_malloc(wait_notice_bytes(), caps)));
#else
        sleep_wait_footer.reset(static_cast<std::uint8_t*>(std::malloc(wait_notice_bytes())));
#endif
        if (!sleep_wait_footer) return;
        sleep_wait_view = view;
        std::memcpy(sleep_wait_footer.get(), canvas.data() + 342 * wait_notice_top, wait_notice_bytes());
        canvas.fill_rect(0, wait_notice_top, 684, 1216 - wait_notice_top, 15);
        rule(wait_notice_top, 1, 0, 684);
        label(hint, page_left, bottom_bar_text_top(wait_notice_top), 24, page_width);
        present_wait_notice();
    }
    bool custom_prepare_due() const {
        return settings.sleep_screen == "custom" && !custom_prepare_finished &&
               custom_prepare_attempts < kCustomPrepareAttempts &&
               std::chrono::steady_clock::now() >= custom_retry_at && card_available && !usb_prepared &&
               !portal_live && !portal_requested && usb_action != UsbTransferAction::Start &&
               !sleep_cover_deadline && !power_menu_wait && !active_network && !network_worker_id &&
               !display.busy() && !content_loading && !foreground_job && !pending_content && !counting_job &&
               !body_images_pending && !inline_image_pending && !session.needs_save() && !save_job && !bookmark_job && !cover_job &&
               (view == View::Library || view == View::Reading || view == View::Settings || view == View::PowerSettings);
    }
    void prepare_custom_sleep(bool sleeping);
    void draw_power(const std::string& preview_notice = {});
    bool save_power_settings();
    void sleep_thumbnail(int style, int x, int y);
    void stepper(int y, const std::string& title, const std::string& value, int less_id, int more_id,
                 bool can_less, bool can_more);
    static std::string server_name(const sync::Config &account) {
        const auto scheme = account.endpoint.find("://");
        return scheme == std::string::npos ? account.endpoint : account.endpoint.substr(scheme + 3);
    }
    std::string typography_summary(const ReaderSettings &values) const {
        return font_name(values.font) + tr(" · 字号 ") + std::to_string(values.font_size_px) + tr(" · 行距 ") + compact(values.line_height);
    }
    const char *hardware_name() const {
#ifdef ESP_PLATFORM
        return tr("小纸 Pico");
#else
        return tr("桌面预览");
#endif
    }
    static std::string firmware_version() {
#ifdef ESP_PLATFORM
        return esp_app_get_description()->version;
#else
        return host_firmware_version();
#endif
    }
    StorageUsage storage_usage;
    void begin_storage(bool clear_cache = false);
    void draw_storage();
    void draw_input_settings();
    void open_account() {
        sync::Config saved;
        std::string detail;
        std::fill(account.password.begin(), account.password.end(), '\0');
        account = {};
        account.had_saved_config = sync::load_config(root, saved, detail);
        account.endpoint = account.had_saved_config ? saved.endpoint : provision::default_endpoint;
        account.username = saved.username;
        account_page = AccountPage::Form;
        account_notice.clear();
    }
    bool account_config(sync::Config& next) const {
        sync::Config saved;
        std::string detail;
        const bool had = sync::load_config(root, saved, detail);
        next = had ? saved : sync::Config{};
        next.endpoint = account.endpoint;
        next.username = account.username;
        if (!account.password.empty()) next.userkey = md5_hex(account.password);
        else if (!had || saved.endpoint != next.endpoint || saved.username != next.username) next.userkey.clear();
        if (next.device_id.empty()) next.device_id = writer;
        return sync::valid_config(next);
    }
    void draw_sync_settings();
    const char* account_kept() const {
        return !account.had_saved_config ? tr("账户没有保存。") : account.changed ? tr("修改没有保存，原来的账户保留。") : tr("原来的账户保留。");
    }
    void verify_account();
    void cancel_account() {
        if (!account_check) return;
        network::release(account_hold);
        if (network_cancel) network_cancel->store(true);
        active_network = 0;
        network_request.reset();
        account_check.reset();
        account_page = AccountPage::Form;
    }
    void account_complete(int status, const std::string& failure, LinkFailure link) {
        const auto checked = *std::exchange(account_check, std::nullopt);
        network::release(account_hold);
        active_network = 0;
        account_page = AccountPage::Form;
        std::string detail;
        if (!failure.empty()) account_notice = trf("{failure}{account}", {{"failure", link != LinkFailure::None ? failure : tr("没有连上同步服务器。")}, {"account", account_kept()}});
        else if (status == 401 || status == 403) {
            account.check = AccountDraft::Check::Rejected;
            account_notice = account.had_saved_config && !account.changed ? tr("服务器拒绝了已保存的账户，账户或密码不正确。")
                                                               : trf("账户或密码不正确。{account}", {{"account", account_kept()}});
        }
        else if (status != 200) account_notice = trf("同步服务返回 HTTP {status}，无法确认账户。{account}", {{"status", std::to_string(status)}, {"account", account_kept()}});
        else if (store.save_private("sync.toml", provision::sync_toml(checked), detail) != StoreStatus::Ok)
            account_notice = tr("账户已通过验证，但没有写入 TF 卡。请检查 TF 卡。");
        else {
            open_account();
            account.check = AccountDraft::Check::Accepted;
            refresh_badge_config();
            account_notice = tr("账户已验证并保存。");
        }
        if (view == View::SyncSettings && !display.busy()) { draw_sync_settings(); overlay(); }
    }
    static std::string file_size(std::uint64_t bytes) {
        if (bytes < 1024) return std::to_string(bytes) + " B";
        if (bytes < 1024 * 1024) return std::to_string((bytes + 1023) / 1024) + " KiB";
        char value[40];
        if (bytes < 1024ULL * 1024 * 1024) std::snprintf(value, sizeof(value), "%.1f MiB", bytes / 1048576.0);
        else std::snprintf(value, sizeof(value), "%.1f GiB", bytes / 1073741824.0);
        return value;
    }
    void set_detail_position(const EpubDocument& source, std::optional<std::size_t> entry);
    void inspect_book(const std::string &path, bool keep_message = false);
    void draw_details();
    void begin_management(ContentJob::Kind kind);
    void draw_management() {
        const bool remove = management->delete_original;
        draw_details();
        view = View::BookManagement;
        sheet(remove ? tr("删除这本书？") : tr("清除本地进度？"),
              {remove ? tr("将删除 TF 卡中的原书文件。阅读记录和排版设置会保留；把同一本书放回原文件夹并使用原文件名，即可恢复。服务器上的记录不受影响。")
                      : tr("将清除本书在本机的阅读位置及其备份，下次打开从头开始。原书和排版设置会保留。服务器上的记录不受影响。")});
        actions({Back, tr("取消")}, {ManageConfirm, remove ? tr("删除原书") : tr("清除进度")}, Emphasis::Left);
    }
    void finish_management(const ContentJob::Request& request);
    void draw_detail_statistics_row();
    void redraw_detail_statistics_row();
    void draw_sleep();
    int draw_title_plaque(const std::string& title, int middle);
    void draw_sleep_position(int y);
    int sleep_position_percent();
    void draw_sleep_cover_strip(const std::string& hint, bool with_position);
    void draw_import();
    void upload_summary(int y);
    void transfer_icon(bool wifi, int x, int y);
    int portal_summary_line = 0;
    void draw_portal();
    void draw_usb();
    static bool same_account(const sync::Config &a, const sync::Config &b) {
        return a.endpoint == b.endpoint && a.username == b.username && a.userkey == b.userkey &&
               a.device_id == b.device_id && a.dom_version == b.dom_version;
    }
    bool upload_dispatched() const {
        return sync_state == SyncState::Confirming || (outgoing_upload && network_worker_id == active_network && active_network);
    }
    void clear_sync_acknowledgement() {
        if (acknowledged_record && acknowledged_record->book_id == document.metadata().book_id &&
            same_account(sync_config, acknowledged_config)) acknowledged_record.reset();
    }
    void remember_upload() {
        unconfirmed_upload = std::exchange(outgoing_upload, std::nullopt);
        uncertain_config = sync_config;
        clear_sync_acknowledgement();
    }
    void cancel_sync() {
        network::release(sync_hold);
        cancel_account();
        if (sync_state == SyncState::Comparing) clear_sync_acknowledgement();
        if (outgoing_upload && upload_dispatched()) remember_upload();
        if (network_cancel)
            network_cancel->store(true);
        active_network = 0;
        network_request.reset();
        remote_anchor.reset();
        remote_place.reset();
        outgoing_upload.reset();
        sync_checked = false;
        sync_state = SyncState::Unchecked;
        remote_fraction = -1;
        remote_device.clear();
    }
    std::string anchor_label(const Anchor& anchor) const {
        for (const auto& item : document.toc())
            if (item.resource == anchor.resource) return item.label;
        return basename(anchor.resource);
    }
    std::string remote_chapter_label() const {
        return remote_toc_entry && *remote_toc_entry < document.toc().size() ? document.toc()[*remote_toc_entry].label
                                                                             : anchor_label(*remote_anchor);
    }
    static std::string percent_text(double fraction) {
        return std::to_string(static_cast<int>(std::lround(std::clamp(fraction, 0., 1.) * 100))) + "%";
    }
    std::string local_position() const { return chapter_label() + " · " + book_percent(); }
    bool remote_chapter(std::size_t& index) const {
        const auto& spine = document.spine();
        return remote_anchor && remote_place && document.chapter_index_for(remote_anchor->resource, index) &&
               spine[index].linear && chapter_index < spine.size() && spine[chapter_index].linear;
    }
    std::string remote_book_percent() const {
        std::size_t index;
        if (!remote_chapter(index)) return {};
        return std::to_string(book_percent_value(index, *remote_place, remote_place->offset)) + "%";
    }
    std::string remote_position() const {
        if (remote_anchor) {
            const auto percent = remote_book_percent();
            return remote_chapter_label() + (percent.empty() ? "" : " · " + percent);
        }
        return remote_fraction >= 0 ? tr("约 ") + percent_text(remote_fraction) : tr("位置未知");
    }
    int further() const {
        std::size_t index;
        if (!remote_chapter(index)) return 0;
        if (index != chapter_index) return index > chapter_index ? 1 : -1;
        if (remote_place->part != chapter.part) return remote_place->part > chapter.part ? 1 : -1;
        return remote_place->offset >= page.end ? 1 : remote_place->offset < page.start ? -1 : 0;
    }
    void sync_cancelled() {
        const bool sent = upload_dispatched();
        cancel_sync();
        sync_status = sent ? tr("已取消。已发出的上传仍可能生效。") : tr("已取消。本机位置没有改动。");
    }
    void draw_network_closing() {
        const bool account_page_waiting = network_return_view == View::SyncSettings;
        view = View::NetworkClosing;
        hits.clear(); canvas.clear(); header(account_page_waiting ? tr("KOReader 同步") : tr("同步"), 0);
        const int bottom = headline(account_page_waiting ? tr("正在结束验证…") : tr("正在结束同步…"), 140);
        paragraph(account_page_waiting ? trf("网络任务正在结束。{account}", {{"account", account_kept()}})
                  : network_closing_upload ? tr("网络任务正在结束。已发出的上传仍可能生效。")
                  : tr("网络任务正在结束。本机位置没有改动。"), bottom + 24);
        action({ContinueOffline, return_label(origin_for(view))});
    }
    void wait_network(int next_control) {
        network_after_cancel = next_control;
        network_return_view = view;
        network_closing_upload = upload_dispatched();
        sync_cancelled();
        draw_network_closing(); overlay();
    }
    struct SyncPosition { std::string position, chapter, detail; };
    void draw_sync_positions(const SyncPosition& remote);
    void sync_body(const Row& row, const std::string& hint, bool hint_is_result, const ActionButton& left,
                   const ActionButton& right);
    void draw_sync_progress(const Row& network, bool enabled, bool saved_network, const std::string& network_problem);
    void draw_sync_clock(const Row& network, std::time_t now, bool enabled, bool saved_network,
                         const std::string& network_problem, const std::string& network_name);
    void draw_sync();
    void start_sync_query(bool automatic);
    void check_sync(bool automatic = false);
    void confirm_upload();
    void begin_mapping(ContentJob::Kind kind, const std::string& xpointer = "") {
        abandon_content(); invalidate_counting(); release_counting(); clear_prefetch();
        ContentJob::Request request;
        request.kind = kind; request.path = root + "/" + book_path; request.identity = document.metadata();
        request.dom_version = sync_config.dom_version; request.xpointer = xpointer;
        if (kind == ContentJob::Kind::MapUpload) request.record = session.saved_record();
        request.generation = foreground_generation;
        pending_content = std::move(request); content_loading = true;
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
        ESP_LOGI("reader_sync", "mapping kind=%s", kind == ContentJob::Kind::MapDownload ? "download" : "upload");
#endif
        draw_sync();
        if (view != View::Sync) { abandon_content(); return; }
        loading_origin = origin_for(view);
        view = View::Loading;
        overlay();
    }
    void accept_remote_mapping(const Anchor& candidate, const sync::PartPosition& place, const std::string& detail,
                               std::optional<std::size_t> toc_entry = std::nullopt) {
        sync_status.clear();
        remote_toc_entry = toc_entry;
        remote_place.reset();
        const bool confirming = needs_confirmation(sync_config);
        if (detail.empty()) {
            remote_anchor = candidate;
            if (session.saved_record() && !session.needs_save() && session.saved_record()->anchor == candidate) {
                network::release(sync_hold);
                remote_anchor.reset(); sync_state = SyncState::Same;
                if (confirming && unconfirmed_upload->record == *session.saved_record()) {
                    acknowledged_record = unconfirmed_upload->record;
                    acknowledged_config = sync_config;
                    sync_state = SyncState::Uploaded;
                }
            } else {
                clear_sync_acknowledgement();
                remote_place = place; sync_state = SyncState::Different;
                if (confirming) sync_status = tr("云端进度与本机不同，本机位置未改变。");
            }
        } else {
            clear_sync_acknowledgement();
            remote_anchor.reset(); sync_state = SyncState::Unmapped;
            log_mapping_failure("Download", detail);
            if (memory_error(detail)) sync_status = tr("设备内存不足，暂时无法定位云端位置，没有跳转。");
            else if (detail == sync::kLongSourceNode)
                sync_status = tr("这一章含有超长文本节点，暂时无法准确换算位置，没有跳转。");
            else if (outside_mapping(detail))
                sync_status = tr("云端位置所在的章节含有表格等暂不支持的内容，无法换算成本机位置，没有跳转。");
        }
        if (confirming) unconfirmed_upload.reset();
    }
    static bool outside_mapping(const std::string& detail) {
        return detail == sync::kUnsupportedStructure || detail == sync::kUnresolvedVisibility || detail == sync::kLongSourceNode;
    }
    static void log_mapping_failure([[maybe_unused]] const char* direction, [[maybe_unused]] const std::string& detail) {
#ifdef ESP_PLATFORM
        ESP_LOGW("reader_sync", "%s mapping failed: %s", direction, detail.c_str());
#endif
    }
    void upload_mapping_failed(const std::string& detail) {
        log_mapping_failure("Upload", detail);
        sync_status = memory_error(detail) ? tr("设备内存不足，暂时无法计算上传位置。") :
            detail == sync::kLongSourceNode ? tr("这一章含有超长文本节点，暂时无法准确换算位置，没有上传。") :
            outside_mapping(detail) ? tr("这一章含有表格等暂不支持的内容，无法换算成 KOReader 的位置，没有上传。") :
            tr("这个位置暂时不能上传。");
    }
    void upload();
    void send_upload(const ReadingRecord& record, const std::string& xpointer, double progress_fraction);
    void network_complete(std::uint64_t id, int status, const std::string &bytes,
                          const std::string &failure, LinkFailure link);
    std::string reason(const std::string &detail, const char *fallback = "操作失败") const {
        if (auto message = font_error_message(detail, settings.language); !message.empty()) {
#ifdef ESP_PLATFORM
            ESP_LOGW("reader_app", "Font failure: %s", detail.c_str());
#endif
            return message;
        }
        std::string lower = detail;
        for (auto &c : lower) if (c >= 'A' && c <= 'Z') c += 32;
        const auto has = [&](const char *word) { return lower.find(word) != std::string::npos; };
        if (lower == "missing epub mimetype") return tr("EPUB 缺少格式标识");
        if (lower == "epub mimetype exceeds limit") return tr("EPUB 格式标识过长");
        if (lower == "cannot read epub mimetype") return tr("EPUB 格式标识读取失败");
        if (lower == "invalid epub mimetype") return tr("EPUB 格式标识不正确");
        if (has("memory") || has("alloc")) return tr("设备内存不足");
        if (has("changed")) return tr("文件在读取过程中发生了变化");
        if (has("unsupported") || has("requires") || has("exactly") || has("not retained")) return tr("内容结构暂不支持");
        if (has("unavailable") || has("no longer") || has("cannot be read") || has("read failed") ||
            has("cannot open") || has("cannot seek") || has("cannot hash") || has("cannot read"))
            return tr("文件无法读取，请检查 TF 卡");
        if (detail.find(": ") == std::string::npos &&
            std::any_of(detail.begin(), detail.end(), [](unsigned char c) { return c >= 0x80; })) {
            const std::string stop = "。";
            const bool ended = detail.size() >= stop.size() && detail.compare(detail.size() - stop.size(), stop.size(), stop) == 0;
            std::string translated = tr(detail.c_str());
            if (ended) {
                if (translated.size() >= stop.size() && translated.compare(translated.size() - stop.size(), stop.size(), stop) == 0)
                    translated.resize(translated.size() - stop.size());
                else if (!translated.empty() && translated.back() == '.') translated.pop_back();
            }
            return translated;
        }
        return tr(fallback);
    }
    std::string retry_path;
    void error(const std::string &text_in, const std::string &retry = "", bool repeatable = true);
    void open_failed(const std::string& detail, const std::string& path) {
        const auto cause = reason(detail, tr("无法解析文件内容"));
        const bool transient = cause == tr("设备内存不足") || cause == tr("文件在读取过程中发生了变化") ||
                               cause == tr("文件无法读取，请检查 TF 卡") || cause == tr("EPUB 格式标识读取失败");
        error(cause + tr("。原书没有被修改。"), path, transient);
    }
    std::string settings_file_problem(const std::vector<ConfigDiagnostic>& diagnostics) const {
        for (const auto& diagnostic : diagnostics)
            if (diagnostic.status == StoreStatus::IoError) return tr("设置文件无法读取");
        for (const auto& diagnostic : diagnostics)
            if (diagnostic.status == StoreStatus::UnsupportedVersion) return tr("设置文件来自较新的固件");
        return tr("设置文件内容有误");
    }
    void back();
    bool begin_settings_edit(bool global = false) {
        if (!bookmark_io_ready()) return false;
        auto snapshot = store.settings_snapshot(global ? "" : book_path);
        if (!snapshot.config.diagnostics.empty()) {
            error(settings_file_problem(snapshot.config.diagnostics) + tr("。原文件未修改，请在电脑上检查后重新打开设置。"));
            return false;
        }
        edit_snapshot = std::move(snapshot);
        return true;
    }
    void wifi_control(int id);
    void control(int id, PageTurnOrigin turn_origin = PageTurnOrigin::Middle);
    void apply_typography();
    void apply_refresh(int id);
    bool store_refresh(const ReaderSettings &values);
    void save_interval();
    Context input_context() const;
    Action input_action(const AppInput& input) const;
    void navigate(Action action);
    enum class StatisticsPage { Overview, Year, Month, Day, Books, Book, Settings, ClearBook, ClearAll };
    struct StatisticsCacheEntry {
        StatisticsQuery query;
        std::shared_ptr<const StatisticsReport> report;
    };
    struct StatisticsBrowseCache {
        StatisticsCacheEntry overview, year, month, list;
    } statistics_browse;
    StatisticsPage statistics_page = StatisticsPage::Overview, statistics_book_parent = StatisticsPage::Books;
    bool statistics_from_details = false;
    int statistics_today = -1, statistics_year = 1970, statistics_month = 1, statistics_day = -1;
    unsigned statistics_list_page = 0;
    std::uint64_t statistics_book_id = 0;
    std::string statistics_book_title, statistics_book_path;
    StatisticsOptions statistics_draft;
    const char* statistics_entry(bool book) const;
    void open_statistics(bool book);
    void load_statistics_page();
    bool statistics_cache_available() const;
    StatisticsCacheEntry* statistics_cache_entry();
    std::shared_ptr<const StatisticsReport> find_statistics_report(const StatisticsQuery& query);
    const StatisticsReport& statistics_data() const;
    const StatisticsBook* statistics_list_row(unsigned index) const;
    void draw_statistics();
    void draw_statistics_overview();
    void draw_statistics_calendar();
    void draw_statistics_books();
    void draw_statistics_book();
    void draw_statistics_legend(int y);
    std::vector<Row> statistics_overview_rows() const;
    void draw_statistics_settings();
    void statistics_control(int id);
    void statistics_back();
    bool draw_statistics_status_footer();
    std::string statistics_duration(std::uint64_t duration_ms) const;
    void input(const AppInput &input);
};

}
