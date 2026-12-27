#include "pico_page/platform.h"
#include "usb_block_range.h"
#include <algorithm>
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "hal/usb_serial_jtag_ll.h"
#include "read_pico_board.h"
#include "sdmmc_cmd.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include <atomic>
#include <cstring>
#include <optional>

namespace {
enum class UsbDriverState { Stopped, Running, Unconfirmed };
enum class MediaReadiness { Ready, Unavailable, DetectError };

sdmmc_card_t card{};
std::atomic<bool> accepting{false}, invalidated{false}, ejected{false};
bool host_started = false;
UsbDriverState usb_driver = UsbDriverState::Stopped;
std::uint8_t* transfer_buffer = nullptr;
std::uint32_t buffer_sectors = 0;
constexpr std::uint32_t sector_bytes = 512;
constexpr std::uint32_t callback_sectors = CFG_TUD_MSC_EP_BUFSIZE / sector_bytes;

struct UsbConsolePhyState {
    bool pad_enabled, external_phy, software_selection, otg_selected;
};
std::optional<UsbConsolePhyState> usb_console_phy;

void restore_usb_console_phy() {
    if (!usb_console_phy) return;
    usb_serial_jtag_ll_phy_enable_external(usb_console_phy->external_phy);
    RTCCNTL.usb_conf.sw_usb_phy_sel = usb_console_phy->otg_selected;
    RTCCNTL.usb_conf.sw_hw_usb_phy_sel = usb_console_phy->software_selection;
    usb_serial_jtag_ll_phy_enable_pad(usb_console_phy->pad_enabled);
    usb_console_phy.reset();
}

MediaReadiness check_media() {
    if (!accepting.load() || invalidated.load() || ejected.load()) return MediaReadiness::Unavailable;
    bool present = false;
    if (read_pico_sd_detect(&present) != ESP_OK) return MediaReadiness::DetectError;
    if (!present) invalidated.store(true);
    return present && accepting.load() ? MediaReadiness::Ready : MediaReadiness::Unavailable;
}

void report_media_unavailable(std::uint8_t lun, MediaReadiness readiness) {
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, readiness == MediaReadiness::DetectError ? 0x04 : 0x3a, 0);
}

int32_t transfer(uint8_t lun, uint32_t lba, uint32_t offset, void* buffer,
                 uint32_t size, bool write) {
    if (lun || !accepting.load() || !buffer || size > INT32_MAX) return -1;
    const std::uint64_t start = std::uint64_t(lba) * sector_bytes + offset;
    if (!pico_page::usb_block_range(card.csd.capacity, lba, offset, size)) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);
        return -1;
    }
    auto readiness = check_media();
    auto* bytes = static_cast<std::uint8_t*>(buffer);
    std::uint32_t done = 0;
    // USB transfers may begin or end within a sector; preserve all other bytes.
    while (readiness == MediaReadiness::Ready && done < size) {
        const auto position = start + done;
        const auto block = static_cast<std::uint32_t>(position / sector_bytes);
        const auto within = static_cast<std::uint32_t>(position % sector_bytes);
        const auto whole_sectors = within ? 0 : std::min((size - done) / sector_bytes, buffer_sectors);
        const auto sectors = std::max(whole_sectors, std::uint32_t{1});
        const auto count = whole_sectors ? whole_sectors * sector_bytes : std::min(size - done, sector_bytes - within);
        bool ok = true;
        if (!write || !whole_sectors)
            ok = sdmmc_read_sectors(&card, transfer_buffer, block, sectors) == ESP_OK;
        if (ok && write) {
            std::memcpy(transfer_buffer + within, bytes + done, count);
            ok = sdmmc_write_sectors(&card, transfer_buffer, block, sectors) == ESP_OK;
        } else if (ok) {
            std::memcpy(bytes + done, transfer_buffer + within, count);
        }
        if (!ok) {
            invalidated.store(true);
            tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, write ? 0x0c : 0x11, 0);
            return -1;
        }
        done += count;
        if (done < size) readiness = check_media();
    }
    if (readiness != MediaReadiness::Ready) {
        report_media_unavailable(lun, readiness);
        return -1;
    }
    return static_cast<int32_t>(size);
}
}

namespace pico_page::platform {
bool start_usb_storage(std::string& error) {
    error.clear();
    if (host_started || usb_driver != UsbDriverState::Stopped || transfer_buffer) {
        error = "USB storage already initialized";
        return false;
    }
    if (!release_card_for_usb(error)) return false;
    for (const auto sectors : {callback_sectors, std::uint32_t{1}}) {
        transfer_buffer = static_cast<std::uint8_t*>(
            heap_caps_malloc(sectors * sector_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        buffer_sectors = sectors;
        if (transfer_buffer) break;
    }
    if (!transfer_buffer) { error = "USB storage allocation failed"; return false; }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    // Pins and 1-bit bus match the pinned Read Pico BSP.
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1; slot.clk = GPIO_NUM_38; slot.cmd = GPIO_NUM_42; slot.d0 = GPIO_NUM_44;
    slot.d1 = slot.d2 = slot.d3 = GPIO_NUM_NC;
    slot.cd = slot.wp = GPIO_NUM_NC;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    auto result = sdmmc_host_init();
    host_started = result == ESP_OK;
    if (result == ESP_OK) result = sdmmc_host_init_slot(host.slot, &slot);
    if (result == ESP_OK) result = sdmmc_card_init(&host, &card);
    if (result == ESP_OK && card.csd.sector_size != sector_bytes) result = ESP_ERR_NOT_SUPPORTED;
    if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
    invalidated.store(false); ejected.store(false); accepting.store(true);
    tinyusb_config_t config = TINYUSB_DEFAULT_CONFIG();
    static const char* strings[] = {"\x09\x04", "Pico Page", "Pico Page TF Card", "PICO-PAGE-TF", "TF Card"};
    config.descriptor.string = strings;
    config.descriptor.string_count = 5;
    usb_console_phy = UsbConsolePhyState{
        usb_serial_jtag_ll_phy_is_pad_enabled(), bool(USB_SERIAL_JTAG.conf0.phy_sel),
        bool(RTCCNTL.usb_conf.sw_hw_usb_phy_sel), bool(RTCCNTL.usb_conf.sw_usb_phy_sel)};
    result = tinyusb_driver_install(&config);
    if (result == ESP_OK) {
        usb_driver = UsbDriverState::Running;
        return true;
    }
    accepting.store(false);
    error = esp_err_to_name(result);
    if (result == ESP_ERR_TIMEOUT || result == ESP_ERR_INVALID_STATE || tud_inited())
        usb_driver = UsbDriverState::Unconfirmed;
    else restore_usb_console_phy();
    return false;
}

bool stop_usb_storage(std::string& error) {
    error.clear();
    accepting.store(false);
    if (usb_driver != UsbDriverState::Stopped) {
        usb_driver = UsbDriverState::Unconfirmed;
        const auto result = tinyusb_driver_uninstall();
        if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
        usb_driver = UsbDriverState::Stopped;
        restore_usb_console_phy();
    }
    if (host_started) {
        const auto result = sdmmc_host_deinit();
        if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
        host_started = false;
    }
    heap_caps_free(transfer_buffer); transfer_buffer = nullptr;
    return true;
}
}

extern "C" {
void msc_storage_mount_to_usb(void) {}
void msc_storage_mount_to_app(void) {}
void tud_msc_inquiry_cb(uint8_t, uint8_t vendor[8], uint8_t product[16], uint8_t revision[4]) {
    std::memcpy(vendor, "PicoPage", 8);
    std::memcpy(product, "TF Card         ", 16);
    std::memcpy(revision, "1.0 ", 4);
}
bool tud_msc_test_unit_ready_cb(uint8_t lun) {
    const auto readiness = lun ? MediaReadiness::Unavailable : check_media();
    if (readiness == MediaReadiness::Ready) return true;
    report_media_unavailable(lun, readiness);
    return false;
}
void tud_msc_capacity_cb(uint8_t, uint32_t* count, uint16_t* size) {
    *count = accepting.load() ? card.csd.capacity : 0;
    *size = sector_bytes;
}
bool tud_msc_start_stop_cb(uint8_t lun, uint8_t, bool start, bool load_eject) {
    if (lun || !accepting.load()) return false;
    if (load_eject) ejected.store(!start);
    return true;
}
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void* buffer, uint32_t size) {
    return transfer(lun, lba, offset, buffer, size, false);
}
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t size) {
    return transfer(lun, lba, offset, buffer, size, true);
}
int32_t tud_msc_scsi_cb(uint8_t lun, const uint8_t command[16], void*, uint16_t) {
    // All writes are synchronous, so SYNCHRONIZE CACHE has no pending software data.
    if (command[0] == 0x35 || command[0] == SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL) return 0;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
    return -1;
}
}
