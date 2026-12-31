#include "pico_page/passcode.h"
#include "pico_page/document.h"
#include "store_internal.h"
#include "tomlc17.h"

#include <algorithm>
#include <sys/stat.h>
#ifdef ESP_PLATFORM
#include "esp_random.h"
#else
#include <random>
#endif

namespace pico_page::passcode {
namespace {
constexpr char record_path[] = "PicoPage/lock.toml";
constexpr std::size_t record_limit = 1024, salt_length = 32, digest_length = 64;

bool hexadecimal(const std::string& value, std::size_t length) {
    return value.size() == length && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::string salted_digest(const std::string& salt, std::string_view digits) {
    Sha256Digest digest;
    return digest.update(salt) && digest.update(digits) ? digest.finish() : std::string();
}

std::string random_salt() {
    constexpr char hexadecimal_digits[] = "0123456789abcdef";
#ifdef ESP_PLATFORM
    const auto random_word = [] { return esp_random(); };
#else
    std::random_device random_word;
#endif
    std::string salt;
    while (salt.size() < salt_length) {
        auto word = random_word();
        for (int i = 0; i < 8; ++i, word >>= 4) salt += hexadecimal_digits[word & 15];
    }
    return salt;
}

bool parse(const std::string& bytes, Record& record) {
    if (bytes.find('\0') != std::string::npos) return false;
    store_internal::configure_toml();
    const auto parsed = toml_parse(bytes.data(), static_cast<int>(bytes.size()));
    const auto text = [&](const char* key) {
        const auto value = toml_get(parsed.toptab, key);
        return value.type == TOML_STRING ? std::string(value.u.str.ptr, value.u.str.len) : std::string();
    };
    bool valid = false;
    if (parsed.ok && parsed.toptab.u.tab.size == 4) {
        const auto schema = toml_get(parsed.toptab, "schema_version"), lock = toml_get(parsed.toptab, "lock_screen");
        Record candidate{text("salt"), text("digest"), lock.type == TOML_BOOLEAN && lock.u.boolean};
        valid = schema.type == TOML_INT64 && schema.u.int64 == 1 && lock.type == TOML_BOOLEAN &&
                hexadecimal(candidate.salt, salt_length) && hexadecimal(candidate.digest, digest_length);
        if (valid) record = std::move(candidate);
    }
    toml_free(parsed);
    return valid;
}
}

State load(const std::string& card_root, Record& record) {
    record = {};
    struct stat card{};
    if (stat(card_root.c_str(), &card) != 0 || !S_ISDIR(card.st_mode)) return State::Missing;
    const auto recovered = store_internal::recover_private_file(card_root, record_path, record_limit,
        [](const std::string& bytes) { Record ignored; return parse(bytes, ignored); });
    if (recovered != StoreStatus::Ok) return State::Unreadable;
    std::string bytes;
    const auto status = store_internal::read_file(card_root, record_path, record_limit, bytes);
    if (status == StoreStatus::Missing) return State::Missing;
    return status == StoreStatus::Ok && parse(bytes, record) ? State::Ready : State::Unreadable;
}

bool create(std::string_view digits, bool lock_screen, Record& record) {
    if (digits.size() != digit_count ||
        !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    Record candidate{random_salt(), {}, lock_screen};
    candidate.digest = salted_digest(candidate.salt, digits);
    if (candidate.digest.empty()) return false;
    record = std::move(candidate);
    return true;
}

bool matches(const Record& record, std::string_view digits) {
    return !record.digest.empty() && salted_digest(record.salt, digits) == record.digest;
}

bool save(const std::string& card_root, const Record& record, std::string& error) {
    return FileStore(card_root).save_private("lock.toml",
        "schema_version = 1\nlock_screen = " + std::string(record.lock_screen ? "true" : "false") +
        "\nsalt = \"" + record.salt + "\"\ndigest = \"" + record.digest + "\"\n", error) == StoreStatus::Ok;
}

}
