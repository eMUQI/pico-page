#include "usb_storage_stubs.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>

UsbSerialJtagRegisters USB_SERIAL_JTAG{};
RtcRegisters RTCCNTL{};
namespace {
esp_err_t install_result = ESP_OK, uninstall_result = ESP_OK;
bool stack_initialized = false, initialize_on_failure = false;
bool card_release_ok = true;
bool card_present = true;
unsigned phy_writes = 0, failures = 0;
unsigned host_stops = 0, buffers_released = 0, card_probes = 0;
unsigned fail_probe = 0, block_reads = 0, block_writes = 0;
std::uint8_t sense_code = 0;
esp_err_t block_result = ESP_OK;
std::array<std::uint8_t, 16 * 512> medium{};
std::size_t largest_allocation = SIZE_MAX;

void check(bool condition, const char* name) {
    if (!condition) {
        std::cerr << "FAIL " << name << '\n';
        ++failures;
    }
}

void prepare(unsigned original_phy = 1) {
    install_result = uninstall_result = ESP_OK;
    stack_initialized = initialize_on_failure = false;
    card_release_ok = card_present = true;
    phy_writes = host_stops = buffers_released = card_probes = 0;
    fail_probe = block_reads = block_writes = sense_code = 0;
    block_result = ESP_OK;
    largest_allocation = SIZE_MAX;
    USB_SERIAL_JTAG.conf0 = {bool(original_phy & 2), bool(original_phy & 1)};
    RTCCNTL.usb_conf = {bool(original_phy & 4), bool(original_phy & 8)};
}

bool console_restored(unsigned original_phy = 1) {
    return USB_SERIAL_JTAG.conf0.phy_sel == bool(original_phy & 2) &&
           USB_SERIAL_JTAG.conf0.usb_pad_enable == bool(original_phy & 1) &&
           RTCCNTL.usb_conf.sw_hw_usb_phy_sel == bool(original_phy & 4) &&
           RTCCNTL.usb_conf.sw_usb_phy_sel == bool(original_phy & 8);
}
}

const char* esp_err_to_name(esp_err_t) { return "injected USB error"; }
void* heap_caps_malloc(std::size_t bytes, unsigned) { return bytes > largest_allocation ? nullptr : std::malloc(bytes); }
void heap_caps_free(void* allocation) {
    if (allocation) ++buffers_released;
    std::free(allocation);
}
esp_err_t sdmmc_host_init() { return ESP_OK; }
esp_err_t sdmmc_host_init_slot(int, const sdmmc_slot_config_t*) { return ESP_OK; }
esp_err_t sdmmc_card_init(const sdmmc_host_t*, sdmmc_card_t*) { return ESP_OK; }
esp_err_t sdmmc_host_deinit() { ++host_stops; return ESP_OK; }
esp_err_t sdmmc_read_sectors(sdmmc_card_t*, void* buffer, std::uint64_t first, std::size_t count) {
    ++block_reads;
    if (block_result == ESP_OK) std::memcpy(buffer, medium.data() + first * 512, count * 512);
    return block_result;
}
esp_err_t sdmmc_write_sectors(sdmmc_card_t*, const void* buffer, std::uint64_t first, std::size_t count) {
    ++block_writes;
    if (block_result == ESP_OK) std::memcpy(medium.data() + first * 512, buffer, count * 512);
    return block_result;
}
esp_err_t read_pico_sd_detect(bool* present) {
    if (++card_probes == fail_probe) return ESP_ERR_TIMEOUT;
    *present = card_present;
    return ESP_OK;
}
bool pico_page::platform::release_card_for_usb(std::string&) { return card_release_ok; }

esp_err_t tinyusb_driver_install(const tinyusb_config_t*) {
    RTCCNTL.usb_conf = {true, true};
    stack_initialized = install_result == ESP_OK || initialize_on_failure;
    return install_result;
}

esp_err_t tinyusb_driver_uninstall() {
    check(!tud_msc_test_unit_ready_cb(0), "driver shutdown rejects late requests");
    if (uninstall_result == ESP_OK) stack_initialized = false;
    return uninstall_result;
}

bool tud_inited() { return stack_initialized; }
void tud_msc_set_sense(std::uint8_t, std::uint8_t, std::uint8_t code, std::uint8_t) { sense_code = code; }
bool usb_serial_jtag_ll_phy_is_pad_enabled() { return USB_SERIAL_JTAG.conf0.usb_pad_enable; }
void usb_serial_jtag_ll_phy_enable_external(bool external) {
    assert(!stack_initialized);
    USB_SERIAL_JTAG.conf0.phy_sel = external;
    RTCCNTL.usb_conf = {true, external};
    ++phy_writes;
}
void usb_serial_jtag_ll_phy_enable_pad(bool enabled) {
    assert(!stack_initialized);
    USB_SERIAL_JTAG.conf0.usb_pad_enable = enabled;
    ++phy_writes;
}

int main() {
    using namespace pico_page::platform;
    std::string error;
    for (unsigned original_phy = 0; original_phy < 16; ++original_phy) {
        for (const auto failure : {ESP_ERR_NO_MEM, ESP_ERR_NOT_FINISHED}) {
            prepare(original_phy);
            install_result = failure;
            check(!start_usb_storage(error), "installation failure is reported");
            check(console_restored(original_phy), "installation failure restores original console PHY");
            check(stop_usb_storage(error), "failed installation resources can be released");
        }

        prepare(original_phy);
        check(start_usb_storage(error), "storage starts");
        check(RTCCNTL.usb_conf.sw_usb_phy_sel, "storage retains OTG ownership");
        check(!start_usb_storage(error), "duplicate start is refused");
        check(stop_usb_storage(error), "storage stops");
        check(console_restored(original_phy), "successful stop restores original console PHY");
        const auto writes_after_stop = phy_writes;
        check(stop_usb_storage(error) && phy_writes == writes_after_stop, "repeated stop leaves PHY unchanged");
    }

    for (const auto failure : {ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE}) {
        prepare();
        install_result = failure;
        check(!start_usb_storage(error), "startup ownership failure is reported");
        check(phy_writes == 0 && RTCCNTL.usb_conf.sw_usb_phy_sel, "startup failure does not reclaim unknown PHY ownership");
        uninstall_result = ESP_ERR_TIMEOUT;
        check(!stop_usb_storage(error), "unconfirmed startup waits for driver shutdown");
        check(host_stops == 0 && buffers_released == 0 && phy_writes == 0,
              "unconfirmed startup retains card resources and PHY");
        uninstall_result = ESP_OK;
        check(stop_usb_storage(error) && console_restored(), "driver confirms shutdown before releasing ownership");
    }

    prepare();
    install_result = ESP_ERR_NO_MEM;
    initialize_on_failure = true;
    check(!start_usb_storage(error), "initialized stack failure is reported");
    check(phy_writes == 0, "initialized stack retains PHY ownership after failure");
    check(!tud_msc_test_unit_ready_cb(0) && card_probes == 0, "failed startup rejects new card probes");
    check(stop_usb_storage(error) && console_restored(), "failed startup can proceed after confirmed shutdown");

    prepare();
    check(start_usb_storage(error), "storage starts before teardown failure");
    check(tud_msc_test_unit_ready_cb(0) && card_probes == 1, "running storage checks media");
    uninstall_result = ESP_ERR_TIMEOUT;
    check(!stop_usb_storage(error) && host_stops == 0 && buffers_released == 0 && phy_writes == 0,
          "busy callbacks retain USB and SDMMC ownership");
    check(card_probes == 1, "closing storage performs no new card probes");
    uninstall_result = ESP_ERR_INVALID_STATE;
    check(!stop_usb_storage(error) && phy_writes == 0, "uninstall failure retains PHY ownership");
    uninstall_result = ESP_OK;
    check(stop_usb_storage(error) && console_restored(), "successful teardown retry restores console");

    prepare();
    check(start_usb_storage(error), "storage starts before media observation faults");
    std::array<std::uint8_t, 1024> data{};
    fail_probe = 1;
    check(!tud_msc_test_unit_ready_cb(0) && sense_code == 0x04, "CD read failure reports temporarily not ready");
    check(tud_msc_test_unit_ready_cb(0), "successful CD read recovers the same USB session");
    fail_probe = card_probes + 1;
    check(tud_msc_read10_cb(0, 0, 0, data.data(), 512) == -1 && block_reads == 0,
          "unknown CD prevents new block reads");
    fail_probe = card_probes + 2;
    check(tud_msc_write10_cb(0, 0, 256, data.data(), data.size()) == -1 && block_writes == 1 && sense_code == 0x04,
          "transient CD failure between card operations stops the transfer");
    check(tud_msc_write10_cb(0, 0, 256, data.data(), data.size()) == 1024 && block_writes == 4,
          "host retry can complete the transfer");
    card_present = false;
    check(!tud_msc_test_unit_ready_cb(0) && sense_code == 0x3a, "confirmed removal reports no medium");
    card_present = true;
    check(!tud_msc_test_unit_ready_cb(0), "reinsertion does not clear removal in the same session");
    check(stop_usb_storage(error), "removed storage can still stop");

    prepare();
    check(start_usb_storage(error), "storage starts before a block I/O fault");
    block_result = ESP_ERR_TIMEOUT;
    check(tud_msc_read10_cb(0, 0, 0, data.data(), 512) == -1 && block_reads == 1,
          "block I/O failure is reported");
    check(!tud_msc_test_unit_ready_cb(0), "block I/O failure still invalidates the medium");
    check(stop_usb_storage(error), "failed storage can still stop");

    for (const bool low_memory : {false, true}) {
        prepare();
        if (low_memory) largest_allocation = 512;
        check(start_usb_storage(error), "storage starts with either buffer size");
        for (std::size_t i = 0; i < medium.size(); ++i) medium[i] = static_cast<std::uint8_t>(i * 7 + i / 512);
        auto expected = medium;
        std::array<std::uint8_t, 4096> block{};
        check(tud_msc_read10_cb(0, 3, 0, block.data(), block.size()) == 4096 &&
              std::equal(block.begin(), block.end(), expected.begin() + 3 * 512), "aligned read returns the requested sectors");
        check(block_reads == (low_memory ? 8 : 1) && card_probes == block_reads, "aligned read uses the whole buffer");
        check(tud_msc_read10_cb(0, 2, 100, block.data(), 1500) == 1500 &&
              std::equal(block.begin(), block.begin() + 1500, expected.begin() + 2 * 512 + 100), "unaligned read returns the exact range");
        for (std::size_t i = 0; i < block.size(); ++i) block[i] = static_cast<std::uint8_t>(251 - i);
        block_reads = block_writes = 0;
        check(tud_msc_write10_cb(0, 8, 0, block.data(), block.size()) == 4096 && !block_reads &&
              block_writes == (low_memory ? 8 : 1), "aligned write needs no preliminary read");
        std::copy(block.begin(), block.end(), expected.begin() + 8 * 512);
        check(tud_msc_write10_cb(0, 1, 200, block.data(), 1400) == 1400, "unaligned write completes");
        std::copy_n(block.begin(), 1400, expected.begin() + 512 + 200);
        check(medium == expected, "writes preserve every byte outside the request");
        check(tud_msc_read10_cb(0, 9, 0, block.data(), block.size()) == -1 && sense_code == 0x21, "read past the card is refused");
        check(stop_usb_storage(error), "storage stops after transfers");
    }

    prepare(0);
    card_release_ok = false;
    check(!start_usb_storage(error), "card handoff failure is reported");
    check(stop_usb_storage(error) && phy_writes == 0, "failure before PHY handoff preserves console");
    if (failures) return 1;
    std::cout << "PASS USB storage PHY recovery and failure ownership\n";
}
