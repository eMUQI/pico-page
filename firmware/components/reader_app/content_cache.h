#pragma once
#include "pico_page/document.h"
#include "pico_page/store.h"

namespace pico_page {
struct ContentCacheEntry {
    std::string name, last_name, bytes;
    bool from_disk = false;
};
ContentCacheEntry prepare_counted_chapter_cache(const EpubDocument& document, std::size_t index,
                                                const Chapter& chapter, const std::function<bool()>& stop);
bool content_cache_matches(const ContentCacheEntry& entry, const std::string& book_id,
                           std::size_t index, std::uint32_t part, bool original = false);
bool load_content_cache(const FileStore& store, const std::string& book_id, const std::string& resource,
                        std::size_t index, std::uint32_t part, Chapter& chapter,
                        const std::function<bool()>& stop = {}, const ContentCacheEntry* retained = nullptr,
                        ContentCacheEntry* loaded = nullptr, bool original = false);
StoreStatus save_content_cache(const FileStore& store, const ContentCacheEntry& entry,
                               const std::function<bool()>& stop = {});
bool load_content(const FileStore& store, EpubDocument& document, std::size_t index,
                  Chapter& chapter, std::string& error, ChapterLoad detail, std::uint32_t part,
                  const std::function<bool()>& stop = {}, ContentCacheEntry* deferred = nullptr,
                  bool cache_checked = false, bool sequential = false);
bool load_anchored_content(const FileStore& store, EpubDocument& document, std::size_t index,
                           Chapter& chapter, std::string& error, ChapterLoad detail,
                           const Anchor& anchor, std::uint32_t& offset, const std::function<bool()>& stop = {},
                           ContentCacheEntry* deferred = nullptr, bool sequential = false,
                           const std::function<void()>& before_source_read = {});
bool find_content(const FileStore& store, EpubDocument& document, std::size_t index,
                  Chapter& chapter, std::string& error, ChapterLoad detail,
                  const std::function<bool(const Chapter&)>& match, const std::function<bool()>& stop = {},
                  ContentCacheEntry* deferred = nullptr, bool sequential = false,
                  bool search_sparse_original_cache = false, const std::function<void()>& before_source_read = {});
}
