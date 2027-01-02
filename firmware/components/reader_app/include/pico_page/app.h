#pragma once
#include "pico_page/core.h"
#include "pico_page/reading_statistics.h"
#include "pico_page/graphics.h"
#include "pico_page/sync.h"
#include "pico_page/provision.h"
#include "pico_page/network_session.h"
#include <memory>
#include <functional>
#include <atomic>
#include <chrono>
#include <string>

namespace pico_page {
enum class View {
    Library,
    Onboarding,
    Reading,
    Tools,
    Contents,
    Typography,
    Refresh,
    Settings,
    Import,
    UsbTransfer,
    Sync,
    Error,
    Sleeping,
    Confirmation,
    RefreshConfirm,
    RefreshInterval,
    BookDetails,
    WifiSettings,
    PowerSettings,
    StorageSettings,
    InputSettings,
    BookManagement,
    OrganizeMove,
    OrganizeDelete,
    OrganizeResult,
    SyncSettings,
    Portal,
    Loading,
    PowerMenu,
    PowerOff,
    NetworkClosing,
    Help,
    TextEntry,
    PageEffects,
    LockScreens,
    LockScreenPreview,
    About,
    Update,
    Dictionary,
    DictionarySettings,
    LanguageSettings,
    LanguageTimezoneSettings,
    TimezoneSettings,
    Statistics,
    KeySettings,
    KeyChoice,
    PrivacySettings,
    Passcode
};
enum class PageEffect { Off, Ripple, Diagonal, TouchPosition };
enum class PowerAction { None, Shutdown, Restart };
/**
 * install requests activation of the last verified download before the restart. battery_depleted
 * shuts down from any page without asking, even when saving fails.
 */
struct PowerRequest {
    PowerAction action = PowerAction::None;
    bool without_save = false, install = false, battery_depleted = false;
};
enum class UsbTransferAction { None, Start, Exit };
/** Upload runs over the device access point; UploadStation over a saved network. */
enum class PortalAction { None, Stop, Upload, UploadStation };
enum class PortalPhase { Starting, Waiting, Closed, Receiving };
struct PortalStatus {
    PortalPhase phase = PortalPhase::Starting;
    /** The device's own access point and upload page address; empty until the access point is up. */
    std::string access_ssid, access_password, url;
    /** Closed: a sentence for the user, or empty. */
    std::string detail;
    /** Upload over a saved network: its name; the access point fields are then empty. */
    std::string network;
    /** Upload sessions: files saved so far and the name of the latest one. */
    int saved_books = 0;
    std::string latest_book;
    /** Nonzero request/session generation; stale events are ignored. */
    std::uint64_t generation = 0;
};
struct BookPages {
    std::uint32_t page;   // 1-based, counted from the first linear chapter.
    std::uint32_t total;
};
enum class WifiPhase { Offline, Connecting, Connected, Clock, Request, Hotspot, Closing, Failed };
struct WifiStatus {
    std::uint64_t sequence = 0;
    WifiPhase phase = WifiPhase::Offline;
    std::string ssid, detail;
    bool manual = false;
};
/** Why a station link was not established; None also covers failures after the link is up. */
enum class LinkFailure { None, NotNearby, Password, Other };
/** Automatic selection tries nearby saved networks by signal strength. Otherwise supply one target.
 * An existing station link may be reused. */
struct WifiTargets {
    std::vector<provision::WifiCredentials> networks;
    bool automatic = false;
};
struct WifiOperation {
    /** Connect keeps the link; Join verifies credentials; Clock borrows a link for fresh network time.
     * A Clock that carries a successful Join's cancelled flag continues on that link. */
    enum class Kind { Connect, Scan, Join, Clock };
    Kind kind = Kind::Connect;
    std::uint64_t id = 0;
    WifiTargets targets;
    network::Hold cancelled;
};
struct NetworkOperation {
    std::uint64_t id;
    sync::HttpRequest request;
    std::shared_ptr<std::atomic_bool> cancelled;
    network::Hold session = {};
    WifiTargets targets = {};
};
enum class InstallResult { ActivationFailed, RecordFailed, Recorded };
/** Why a firmware update check, download or activation failed. */
enum class UpdateFailure {
    None,
    Cancelled,
    Link,        // No station link; detail holds a sentence for the user.
    Internet,    // Joined, but network time or the server name was not obtained; detail holds a short cause.
    Network,     // The transfer failed or was interrupted.
    Server,      // The server did not answer with the requested file.
    Mismatch,    // Length or digest differs from the manifest.
    TooLarge,    // The image does not fit the update slot.
    WrongImage,  // Invalid image header or mismatched chip, project or version.
    WrongLayout,
    Flash,       // The update slot could not be written.
    Activation,
};
/** One update request for the network worker. Check fetches url as text; Download streams the image at url into the inactive slot. */
struct UpdateOperation {
    enum class Kind { Check, Download };
    Kind kind = Kind::Check;
    std::uint64_t id = 0;
    std::string url;
    /** Download validation: byte length, lowercase hexadecimal SHA-256 and embedded version. */
    std::uint32_t size = 0;
    std::string sha256, version;
    WifiTargets targets;
    network::Hold cancelled;
};
struct AppInput {
    InputEvent event;
    bool touch = false;
    int x = 0;
    int y = 0;
    /**
     * The contact began before the previous frame finished and targets the earlier screen.
     * Ordinary reading input only chains page turns; keyboard and loading controls handle their own cases.
     * For continuous Move/Cancel, defers drawing while queued input or a system handoff is pending.
     */
    bool queued = false;
    /** The long-press threshold elapsed; continuous text contacts remain owned until release. */
    bool long_press = false;
    struct TouchBounds { int min_x, min_y, max_x, max_y; };
    /** Sampled contact extent, including press and release; omitted for synthetic point taps. */
    std::optional<TouchBounds> touch_bounds = std::nullopt;
    /** Retains one contact through Begin/Move/End/Cancel for text selection. */
    bool continuous = false;
};

/** Retained payload capacities; allocator bookkeeping and hash nodes are excluded. */
struct CacheUsage {
    std::size_t body_bitmap = 0, next_layout = 0, next_bitmap = 0, next_chapter = 0, chapter_stream = 0, page_index = 0, cover_pixels = 0;
    std::uint64_t bitmap_hits = 0, chapter_prefetch_hits = 0, evictions = 0;
    std::size_t retained = 0, target = 0;
    std::size_t ui_glyph_bytes = 0, body_glyph_bytes = 0, ui_glyphs = 0, body_glyphs = 0;
    std::size_t ui_advances = 0, body_advances = 0;
    std::size_t library_glyph_bytes = 0, library_glyphs = 0, library_advances = 0;
};

/** Owns document, UI, display transactions and reading session on one task. */
class ReaderApp {
  public:
    explicit ReaderApp(std::string card_root, std::string writer_id = "pico-page-host",
                       bool controlled_storage = false, bool async_content = false);
    ~ReaderApp();
    ReaderApp(const ReaderApp &) = delete;
    ReaderApp &operator=(const ReaderApp &) = delete;
    /** Drops all verified identities before storage can change outside this application. */
    void invalidate_identity_cache();
    bool set_diagnostic_transfer(bool active);
    bool initialize();
#ifndef ESP_PLATFORM
    void set_statistics_clock_for_test(std::function<StatisticsClock()> source);
    /** Ends the wait that follows repeated wrong passcodes. */
    void end_passcode_wait_for_test();
    /** Bounds of the first enabled control with this id on the current screen. */
    std::optional<RefreshRegion> control_bounds_for_test(int id) const;
    /** Bounds of an on-screen key by label; "\n" names the confirm key and "\b" the backspace key. */
    std::optional<RefreshRegion> key_bounds_for_test(const std::string& label) const;
#endif
    /** Refuses during active sync or portal work; cancelled HTTP may drain while local reading resumes. */
    bool open_book(const std::string &relative_path);
    /** Updates the battery reading; nullopt means unknown. Call regularly on the owning task.
     * Set allow_refresh=false while input is pending or active; the snapshot still updates.
     * Charging is independent of percentage validity and permits installation below 20%.
     * Falling to 20%, 10% and 5% while not charging queues one footer notice each. */
    void set_battery(std::optional<int> percent, bool charging = false, bool allow_refresh = true);
    /**
     * Replaces the version that update decisions treat as the running firmware. Call before
     * initialize(); host previews and tests use it in place of the build's own version.
     */
    void set_firmware_version(const std::string& version);
    /** Supplies the platform's flash layout check before initialize(). */
    void set_firmware_layout_supported(bool supported);
    void input(const AppInput &event);
    /** True when a held touch can select reading text, open an image or open a library book's details here. */
    bool can_long_press_at(int x, int y) const;
    bool has_key_hold(Input input) const;
    bool is_force_refresh(const AppInput& input) const;
    bool take_sleep_request();
    /** True only for visible selection handles; no file or font access is performed. */
    bool can_drag_selection_at(int x, int y) const;
    /** Checks whether a released input can chain the current reading page turn. The runtime validates its frame timing. */
    bool accepts_queued_page_turn(const AppInput& input) const;
    /** Checks the presented control and contact bounds after the runtime validates the tap timing. */
    bool accepts_tap_during_refresh(const AppInput::TouchBounds& bounds) const;
    /** The canvas must remain immutable until complete_frame is called. */
    const graphics::Canvas &canvas() const;
    const std::optional<Frame> &pending_frame() const;
    /** Poll before panel scanning; false defers the frame until parsing acknowledges its pause. */
    bool prepare_frame();
    void complete_frame(bool success, bool full_clean = false);
    View view() const;
    const std::string &status() const;
    const std::optional<ReadingRecord> &saved_record() const;
    /** True when the fast refresh preset selects the shorter page-update waveform. */
    bool fast_page_updates() const;
    bool has_reading_footer() const;
    /** Volatile experimental selection; shared by the UI and diagnostic console. */
    PageEffect page_effect() const;
    /** Selects an effect without saving configuration; redraws an open selection page. */
    void set_page_effect(PageEffect effect);
    /** Returns the configured idle minutes, or zero when disabled or while a Wi-Fi transfer is pending or active. */
    int auto_sleep_minutes() const;
    i18n::Language language() const;
    /** Reloads global settings when idle; uses the admitted network state, and rejects access during a bookmark commit. */
    bool wifi_enabled() const;
    /** Requests cancellation without waiting; for_sleep retains the manual target for a cancelled sleep attempt. */
    void stop_wifi(bool for_sleep = false);
    /** Consumes a Wi-Fi request when display and power-menu work permit it; credentials are owned values. */
    std::optional<WifiOperation> take_wifi_request();
    void complete_wifi(std::uint64_t id, const std::vector<provision::NearbyWifi>& nearby, const std::string& error,
                       LinkFailure failure = LinkFailure::None, bool clock_calibrated = false);
    /** Accepts a validated SNTP timestamp from the runtime on the application task. */
    void record_clock_sync(std::int64_t utc_seconds);
    enum class ClockSave { Idle, BeforeHandoff };
    /** Attempts a pending record write. Idle retries observe a delay after failure. */
    void save_clock_sync(ClockSave when = ClockSave::Idle,
                         std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void show_wifi(const WifiStatus& status);
    bool portal_visible() const;
    /** Consumes one explicit UI request; the main loop arbitrates device ownership. */
    UsbTransferAction take_usb_transfer_action();
    void cancel_usb_start();
    /** Saves confirmed progress and releases card files; false forbids USB handoff and sets problem to the reason. */
    bool prepare_usb_transfer(std::string* problem = nullptr);
    /** Draws a transfer/error page from internal fonts, without accessing the card. */
    void show_usb_transfer(bool active, const std::string& error);
    /** Consumes one explicit UI request; the main loop owns the radio and the setup page server. */
    PortalAction take_portal_action();
    /** Generation attached to worker status and completion for the current portal request. */
    std::uint64_t portal_generation() const;
    /**
     * Saves confirmed progress, ends sync work and shows the starting state of a book upload
     * session; station selects upload over a saved network instead of the device access point.
     * Stops background card jobs before returning. false when the display or network is busy,
     * the card is absent or the save fails.
     */
    bool prepare_portal(bool station = false);
    /** Reads saved-network settings before the upload worker takes ownership of the card. */
    WifiTargets upload_targets() const;
    /**
     * Draws a state tagged with the request generation. Closed confirms that the upload session
     * stopped accessing the card; an independently held station link may remain active.
     * Closed leaves that page, or the page
     * that requested the session, or the refreshed library after upload. A session that closes
     * before its first Waiting state returns to the network page with the closing sentence.
     */
    void show_portal(const PortalStatus &status);
    /**
     * Captures the wake destination and queues immediate sleep feedback without storage or
     * network teardown. Present the queued footer before stopping Wi-Fi or calling prepare_sleep().
     * Returns false while a frame or power transition prevents feedback. Low memory may omit
     * the optional footer snapshot; cancellation still preserves the source page.
     */
    bool begin_sleep();
    /**
     * Saves progress and prepares a sleep frame. After a false result, retry from the event loop if
     * sleep_pending() is true. Present a successful frame before suspending storage or hardware.
     */
    bool prepare_sleep();
    bool sleep_pending() const;
    /** Cancels sleep and restores its manual Wi-Fi intent without destroying a running cover worker. */
    void cancel_sleep();
    /**
     * Requests a modal menu without changing the underlying page or draft. A canceled cover
     * worker and a pending wait-footer restoration are polled before opening. Returns false for
     * conflicting tasks. An accepted request can still run out of snapshot memory and stay on
     * the original page. Check view() before acting on the menu.
     */
    bool show_power_menu();
    /** True until the requested menu can replace its source page after resource handoff. */
    bool power_menu_pending() const;
    /** Displays why the menu is unavailable while preserving the current task and controls. */
    void power_unavailable(const std::string& message);
    /** Consumes an explicit menu choice; the device loop performs the hardware operation. */
    PowerRequest take_power_request();
    /**
     * Validates the power request, attempts required saves and starts irreversible teardown.
     * True means teardown has begun. False includes invalid/busy requests, insufficient installation
     * power and save failure; an explicit previously offered without-save choice may bypass saving.
     * A battery_depleted request cancels background work and returns false while a frame or worker is
     * still active; retry it until it succeeds, because the current page may no longer be complete.
     */
    bool prepare_power(PowerRequest request);
    /** Closes card consumers after the final frame attempt, even if presentation failed. */
    bool close_power_files();
    /** Draws terminal hardware-off instructions using fallback fonts; never resumes reading. */
    void show_power_off_help();
    /** Resumes reading or the library; slept=false preserves a current error page, otherwise
     * also restores the cancelled manual Wi-Fi intent. */
    void wake(bool slept = true);
    /** Releases card consumers and shows why the card is unavailable; recovery needs a restart. */
    void card_unavailable(CardIssue issue);
    /**
     * True when a presented position or recent-book entry needs an eligible save attempt.
     * The caller applies the reading dwell policy before calling save_progress().
     */
    bool save_due() const;
    /**
     * Requests saving the presented position and, in asynchronous mode, its recent-book entry.
     * Asynchronous mode queues an immutable snapshot; completion and failure are handled by
     * poll_background(). Synchronous mode commits before returning. Does nothing while
     * transfer mode owns storage or a display frame is pending; return does not confirm a save.
     */
    void save_progress();
    /** True while an immutable displayed-position snapshot or a bookmark list is being committed. */
    bool save_busy() const;
    /**
     * Page number of the visible page and the page total of the open book under the applied
     * typography; nullopt until every chapter has been counted or outside the reading order.
     */
    std::optional<BookPages> book_pages() const;
    static constexpr std::int64_t background_idle_ms = 1000;
    /** True when optional background work is due or active, including covers, caches and page counting. */
    bool background_due() const;
    /** True when foreground-accelerating next-page or next-chapter prefetch can run while reading. */
    bool reading_prefetch_due(bool allow_chapter_prefetch = true) const;
    /** Advances next-page layout/render or next-chapter prefetch without waiting for background_idle_ms. */
    void reading_prefetch_step(const std::function<bool()>& stop = {}, bool allow_chapter_prefetch = true);
    /** True while foreground content is pending, including the inline-image dwell interval and cancellation. */
    bool content_busy() const;
    /**
     * Static diagnostic label for selected content work, cache preparation or page-counting state.
     * "idle" means no work selected by this query; it does not confirm that all workers have stopped.
     */
    const char *background_state() const;
    /**
     * Diagnostic name of the sync panel's last result: "unchecked", "no-record", "same", "different",
     * "unmapped", "uploaded", "uncertain", "unauthorized", "failed", "link-failed" or "config-changed".
     * Starting a check resets it to "unchecked" until the answer is applied. The string is static.
     * Defined for host builds and for firmware with the diagnostic console.
     */
    const char *sync_state() const;
    /**
     * Diagnostic order of the "different" result: 1 when the mapped remote position lies after the
     * visible page, -1 when it lies before it, 0 on the page or in any other state. Defined where
     * sync_state() is.
     */
    int sync_order() const;
    /** Effective body font size in pixels for the open book. Defined where sync_state() is. */
    int font_size_px() const;
    CacheUsage cache_usage() const;
    /**
     * Accepts worker results; image completion may queue a body frame. cancel stops statistics
     * and defers image completion until pending input has been handled.
     */
    void poll_background(bool cancel = false);
    /**
     * Advances eligible cache writes, sleep-image preparation, prefetch or page counting.
     * Call on the application owner task while no input is waiting; stop must not call back
     * into ReaderApp. Synchronous parsing, storage and individual rendering operations may
     * exceed the 15 ms cooperative layout/counting slice.
     */
    void background_step(const std::function<bool()>& stop = {});
    void show_error(const std::string &message);
    /** Copies one queued request for an external worker; never call from that worker. */
    std::optional<NetworkOperation> take_network_request();
    /** Marshal completion after worker resource release; matching cancelled work unlocks deferred navigation, old IDs are discarded. */
    void complete_network(std::uint64_t id, int status, const std::string &body,
                          const std::string &error, LinkFailure failure = LinkFailure::None);
    /** Consumes one firmware update request when the display is idle; the worker reports through the two calls below. */
    std::optional<UpdateOperation> take_update_request();
    /** Bytes written so far by the download with this ID; redraws the progress in 5% steps. Stale IDs are ignored. */
    void update_progress(std::uint64_t id, std::uint32_t bytes);
    /**
     * Ends the request with this ID after the worker released its resources. A check passes the
     * HTTP status and body; link names the Wi-Fi cause of a Link failure and ssid the joined
     * network, empty when none was joined. A completed download passes UpdateFailure::None and leaves the
     * verified image waiting for a restart requested through take_power_request().
     */
    void complete_update(std::uint64_t id, UpdateFailure failure, int status, const std::string& body,
                         const std::string& detail, LinkFailure link = LinkFailure::None, const std::string& ssid = "");
    /** True from a check or download request until its completion; the device stays awake meanwhile. */
    bool update_busy() const;
    /** Only ActivationFailed returns to the update UI. Both other results require restart. */
    InstallResult complete_install_activation(bool success);
    bool keyboard_visible() const;

  private:
#ifndef ESP_PLATFORM
    friend class LargeEpubProbe;
#endif
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
