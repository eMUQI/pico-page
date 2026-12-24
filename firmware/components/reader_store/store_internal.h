#pragma once

#include "pico_page/store.h"

namespace pico_page::store_internal {
/** Installs the shared UTF-8 parser options once, before any TOML parse. */
void configure_toml();
std::optional<ReadingRecord> position_cache_record(const std::string& root, const std::string& path);
bool relative_path(const std::string& path);
StoreStatus safe_path(const std::string& root, const std::string& path);
bool sync_directory(const std::string& path);
StoreStatus remove_directory_tree(const std::string& absolute_path);
enum class FilePathCheck { AllComponents, GeneratedStatisticsOnFat };
StoreStatus read_file(const std::string& root, const std::string& path,
                      std::size_t limit, std::string& contents,
                      const std::function<bool(std::size_t)>& admit = {},
                      FilePathCheck path_check = FilePathCheck::AllComponents);
StoreStatus recover_private_file(const std::string& root, const std::string& path, std::size_t limit,
                                 bool (*valid)(const std::string&));
/** Publishes exact bytes with comparison, synced temporary verification and backup. */
StoreStatus commit_file(const std::string& root, const std::string& path,
                        const std::optional<std::string>& expected, const std::string& bytes,
                        std::size_t limit, std::string& error, bool preserve_backup = false);
}
