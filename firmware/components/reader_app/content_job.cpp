#include "content_job.h"
#include "chapter_jump.h"
#include "content_cache.h"
#include "pico_page/sync.h"
#include "pico_page/stage_timer.h"
#include "pico_page/update.h"
#include <sys/stat.h>
#include <chrono>
#include "pico_page/store.h"
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
#include <utility>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#else
#include <system_error>
#endif

namespace pico_page {
namespace {
#ifdef ESP_PLATFORM
constexpr unsigned content_stack_bytes = 32768;
QueueHandle_t content_requests = nullptr;
void log_worker_memory(const char* phase, ContentJob::Kind kind) {
    constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGW("content_worker", "phase=%s kind=%d stack_bytes=%u internal_free=%u internal_largest=%u internal_min=%u psram_free=%u psram_largest=%u psram_min=%u",
             phase, static_cast<int>(kind), content_stack_bytes,
             static_cast<unsigned>(heap_caps_get_free_size(internal)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(internal)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(internal)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)));
}
#else
thread_local ContentJob::Kind failed_kind = ContentJob::Kind::MapDownload;
thread_local unsigned failed_starts = 0;
thread_local ContentJob::StartFailure injected_failure = ContentJob::StartFailure::TaskCreate;
thread_local ContentJob::Kind delayed_kind = ContentJob::Kind::LockScreen;
thread_local std::chrono::milliseconds injected_delay{};
#endif
}
#ifndef ESP_PLATFORM
void ContentJob::fail_starts_for_test(Kind kind, unsigned count, StartFailure failure) {
    failed_kind = kind; failed_starts = count; injected_failure = failure;
}
void ContentJob::delay_starts_for_test(Kind kind, std::chrono::milliseconds delay) {
    delayed_kind = kind; injected_delay = delay;
}
#endif
std::size_t readable_offset(const Chapter& source, std::size_t start, bool author) {
    auto run = std::lower_bound(source.runs.begin(), source.runs.end(), start,
        [](const TextRun& item, std::size_t offset) { return item.end <= offset; });
    for (; run != source.runs.end(); ++run) {
        const auto& style = source.style(run->style);
        if (!author || (!style.hidden && style.display != document::css::Display::None))
            return std::max<std::size_t>(start, run->begin);
    }
    return source.text.size();
}
bool starts_section(const Chapter& source, std::size_t start, bool author) {
    const auto position = readable_offset(source, start, author);
    if (source.part == 0 && position == readable_offset(source, 0, author)) return true;
    const auto block = std::find_if(source.blocks.begin(), source.blocks.end(),
        [&](const TextBlock& candidate) { return position < candidate.end; });
    return block != source.blocks.end() && position >= block->begin && block->kind == BlockKind::Heading;
}

std::size_t restore_readable_offset(const Chapter& source, std::size_t start) {
    const auto next = readable_offset(source, start, true);
    if (next < source.text.size() || start >= source.text.size()) return next;
    for (auto run = source.runs.rbegin(); run != source.runs.rend(); ++run) {
        const auto& style = source.style(run->style);
        if (!style.hidden && style.display != document::css::Display::None) return run->begin;
    }
    return next;
}

const DocumentImage* image_at(const Chapter& source, std::size_t start) {
    for (const auto& image : source.images)
        if (image.begin <= start && start < image.end && image.end <= source.text.size()) return &image;
    return nullptr;
}
namespace {
int css_pixels(float value, float scale, int lower, int upper) {
    return static_cast<int>(std::lround(std::clamp(value * scale, static_cast<float>(lower), static_cast<float>(upper))));
}

graphics::Page plan_author_content(graphics::Font& font, const Chapter& source, std::size_t start,
                                   const graphics::LayoutSpec& spec, bool collect, const std::function<bool()>& stop,
                                   const graphics::AuthorFonts* fonts) {
    namespace css = document::css;
    graphics::Page page;
    page.start = page.end = start;
    page.font_px = spec.font_px;
    const auto bottom = spec.top + spec.height;
    const float scale = spec.font_px / 16.f;
    int top = spec.top;
    auto cursor = start;
    struct PageBreak {
        std::size_t end, lines, glyphs, images;
        int top;
    };
    std::optional<PageBreak> keep_start;
    while (cursor < source.text.size() && (top < bottom || keep_start)) {
        if (stop && stop()) { page.error = "Layout cancelled"; break; }
        const auto block = std::lower_bound(source.blocks.begin(), source.blocks.end(), cursor,
            [](const TextBlock& item, std::size_t offset) { return item.end <= offset; });
        if (block == source.blocks.end()) break;
        const auto& style = source.style(block->style);
        const bool page_started = page.end > page.start;
        const auto block_start = readable_offset(source, block->begin, true);
        const bool first_line = cursor == block_start;
        if (first_line && page_started && style.break_before == css::Break::Always) {
            keep_start.reset();
            break;
        }
        const bool keep_with_next = block->kind == BlockKind::Heading || style.break_after == css::Break::Avoid;
        const PageBreak before_block{page.end, page.lines.size(), page.glyphs.size(), page.images.size(), top};
        const auto length = [&](float value, unsigned bit, int width) {
            return value * (style.box_percentages & bit ? width / 100.f : scale);
        };
        const auto side = [&](std::size_t i, int limit) {
            return css_pixels(length(style.margin_px[i], css::ComputedStyle::margin_percent << i, spec.width) +
                              length(style.padding_px[i], css::ComputedStyle::padding_percent << i, spec.width), 1, 0, limit);
        };
        const int before = first_line ? side(0, spec.height / 6) : 0;
        const int after = side(2, spec.height / 6);
        graphics::LayoutSpec part = spec;
        const int left = side(3, spec.width / 4), right = side(1, spec.width / 4);
        part.left += left;
        part.width -= left + right;
        part.top = top + before;
        part.height = bottom - part.top;
        if (part.height <= 0) break;
        const auto* image = image_at(source, cursor);
        if (image) {
            const bool image_only = source.blocks.size() == 1;
            const int screen_width = 2 * spec.left + spec.width;
            const int box_left = style.bleed & (1U << 3) ? 0 : part.left;
            const int box_width = (style.bleed & (1U << 1) ? screen_width : part.left + part.width) - box_left;
            const int box_top = !page_started && top == spec.top && spec.bleed_to_screen_top && (style.bleed & 1U) ? 0 : part.top;
            const int box_height = bottom - box_top;
            const auto minimum_width = std::min(32, box_width);
            int width = box_width;
            if (!image_only && image->width && image->height) {
                const float natural_width = image->width;
                width = css_pixels(style.height_px <= 0 ? natural_width : natural_width * style.height_px / image->height,
                                   scale, minimum_width, box_width);
            }
            if (style.width_px >= 0) width = css_pixels(length(style.width_px, css::ComputedStyle::width_percent, box_width), 1, minimum_width, box_width);
            if (style.max_width_px >= 0) width = css_pixels(length(style.max_width_px, css::ComputedStyle::max_width_percent, box_width), 1, minimum_width, width);
            const bool auto_left = style.margin_auto & (1U << 3), auto_right = style.margin_auto & (1U << 1);
            int x = box_left;
            if ((auto_left && auto_right) || style.align == css::Align::Center) x += (box_width - width) / 2;
            else if (auto_left || style.align == css::Align::Right) x += box_width - width;
            int height;
            if (!image_only && image->width && image->height) {
                height = static_cast<int>(std::max<std::int64_t>(1, std::int64_t{width} * image->height / image->width));
            } else {
                const int full_height = image_only ? std::max(1, spec.height - before - after) : std::min(spec.height / 2, 480);
                height = std::max(32, full_height * width / box_width);
            }
            if (height > box_height && page_started) break;
            if (collect) page.images.push_back({image->begin, x, box_top, width,
                                               std::min(height, box_height), image->resource});
            page.end = image->end;
            top = box_top + std::min(height, box_height);
        } else {
            const auto maximum_font = std::min(part.width / 2, 128);
            part.font_px = css_pixels(style.font_px, scale, 8, maximum_font);
            part.line_height = css_pixels(style.line_height_px, scale, 1, 320);
            part.paragraph_gap = 0;
            part.limit_english_justification = style.language != css::TextLanguage::Other &&
                block->kind != BlockKind::Preformatted;
            const auto run_at = [&](std::size_t i) {
                return std::lower_bound(source.runs.begin(), source.runs.end(), i,
                    [](const TextRun& item, std::size_t offset) { return item.end <= offset; });
            };
            auto run = run_at(cursor);
            const css::ComputedStyle* cached_style = nullptr;
            graphics::GlyphStyle cached_glyph_style{};
            const bool english_prose = block->kind == BlockKind::Paragraph &&
                (style.language == css::TextLanguage::EnglishUS || style.language == css::TextLanguage::EnglishGB);
            const auto alignment = english_prose && !style.align_declared ?
                graphics::TextAlign::Justify : static_cast<graphics::TextAlign>(style.align);
            const graphics::StyledLayout format{block_start,
                css_pixels(length(style.indent_px, css::ComputedStyle::indent_percent, part.width), 1, -left, part.width / 3),
                alignment, [&](std::size_t i) {
                    if (run == source.runs.end() || i >= run->end || i < run->begin) run = run_at(i);
                    const auto& selected = run != source.runs.end() && run->begin <= i ? source.style(run->style) : style;
                    if (cached_style == &selected) return cached_glyph_style;
                    const auto english = selected.language == css::TextLanguage::EnglishGB ? graphics::EnglishHyphenation::Gb :
                        selected.language == css::TextLanguage::EnglishUS ? graphics::EnglishHyphenation::Us : graphics::EnglishHyphenation::None;
                    const auto hyphens = selected.hyphens == css::Hyphens::Auto ? graphics::Hyphenation::Auto :
                        selected.hyphens == css::Hyphens::None ? graphics::Hyphenation::None : graphics::Hyphenation::Manual;
                    cached_glyph_style = {
                        css_pixels(selected.font_px, scale, 8, maximum_font),
                        css_pixels(selected.line_height_px, scale, 1, 320),
                        selected.bold, selected.italic, selected.underline,
                        selected.hidden, selected.display == css::Display::None, selected.font_families, hyphens, english};
                    cached_style = &selected;
                    return cached_glyph_style;
                }};
            auto section = graphics::layout_page(font, std::u32string_view(source.text).substr(0, block->end),
                                                 cursor, part, collect, stop, &format, fonts);
            if (!section.error.empty()) { page.error = std::move(section.error); break; }
            if (section.end <= cursor) break;
            const bool complete = section.end == block->end;
            if (page_started && first_line && !complete &&
                (keep_with_next || style.break_inside == css::Break::Avoid)) break;
            page.lines.insert(page.lines.end(), section.lines.begin(), section.lines.end());
            page.glyphs.insert(page.glyphs.end(), section.glyphs.begin(), section.glyphs.end());
            page.end = section.end;
            top = section.next_top;
            if (!complete) {
                keep_start.reset();
                break;
            }
        }
        top += after;
        if (page_started && first_line && keep_with_next && style.break_after != css::Break::Always) {
            if (!keep_start) keep_start = before_block;
        } else keep_start.reset();
        if (style.break_after == css::Break::Always) break;
        cursor = readable_offset(source, page.end, true);
    }
    if (keep_start && cursor < source.text.size() && page.error.empty()) {
        page.end = keep_start->end;
        page.lines.resize(keep_start->lines);
        page.glyphs.resize(keep_start->glyphs);
        page.images.resize(keep_start->images);
        top = keep_start->top;
    }
    page.next_top = top;
    return page;
}
void spread_bottom_slack(graphics::Page& page, const graphics::LayoutSpec& spec) {
    if (page.lines.size() < 2) return;
    int tallest_line = 0, content_bottom = 0;
    std::vector<int> row_tops;
    row_tops.reserve(page.lines.size() + page.images.size());
    for (const auto& line : page.lines) {
        tallest_line = std::max(tallest_line, line.bottom - line.top);
        content_bottom = std::max(content_bottom, line.bottom);
        row_tops.push_back(line.top);
    }
    for (const auto& image : page.images) {
        content_bottom = std::max(content_bottom, image.y + image.height);
        row_tops.push_back(image.y);
    }
    const int slack = spec.top + spec.height - content_bottom;
    std::sort(row_tops.begin(), row_tops.end());
    row_tops.erase(std::unique(row_tops.begin(), row_tops.end()), row_tops.end());
    if (slack <= 0 || slack >= tallest_line || row_tops.size() < 2) return;
    const auto shift = [&](int top) {
        const auto row = std::lower_bound(row_tops.begin(), row_tops.end(), top) - row_tops.begin();
        return static_cast<int>(slack * row / static_cast<std::ptrdiff_t>(row_tops.size() - 1));
    };
    for (auto& glyph : page.glyphs) {
        const auto line = std::upper_bound(page.lines.begin(), page.lines.end(), glyph.index,
            [](std::size_t index, const graphics::TextLine& item) { return index < item.start; });
        if (line != page.lines.begin()) glyph.baseline += shift(std::prev(line)->top);
    }
    for (auto& line : page.lines) {
        const int offset = shift(line.top);
        line.top += offset; line.baseline += offset; line.bottom += offset;
    }
    for (auto& image : page.images) image.y += shift(image.y);
    page.next_top = content_bottom + slack;
}
graphics::Page plan_page_rows(graphics::Font& font, const Chapter& source, std::size_t start,
                              graphics::LayoutSpec spec, bool collect, const std::function<bool()>& stop,
                              const graphics::AuthorFonts* fonts) {
    if (spec.original_epub && !source.author_styles.empty()) {
        const graphics::AuthorFontIo input{fonts};
        return plan_author_content(font, source, start, spec, collect, stop, fonts);
    }
    spec.starts_in_paragraph = source.starts_in_paragraph;
    const bool styled = !source.images.empty() || std::any_of(source.blocks.begin(), source.blocks.end(),
        [](const TextBlock& block) { return block.kind == BlockKind::Heading; });
    const auto* soft_breaks = spec.txt_reflow && !source.txt_soft_breaks.empty() ? &source.txt_soft_breaks : nullptr;
    if (!styled) return graphics::layout_page(font, source.text, start, spec, collect, stop, nullptr, nullptr, soft_breaks);
    graphics::Page page;
    page.start = page.end = start;
    page.font_px = spec.font_px;
    int top = spec.top;
    const int bottom = spec.top + spec.height;
    std::size_t cursor = start;
    while (cursor < source.text.size() && top < bottom) {
        if (stop && stop()) { page.error = "Layout cancelled"; break; }
        const auto block = std::lower_bound(source.blocks.begin(), source.blocks.end(), cursor,
            [](const TextBlock& item, std::size_t offset) { return item.end <= offset; });
        if (block == source.blocks.end()) break;
        cursor = std::max<std::size_t>(cursor, block->begin);
        if (const auto* image = image_at(source, cursor)) {
            const bool image_only = source.blocks.size() == 1 && source.images.size() == 1;
            const int height = image_only ? spec.height : std::min(spec.height / 2, 480);
            const int gap = image_only ? 0 : std::min(16, spec.font_px / 3);
            if (top + height + (top > spec.top ? gap : 0) > bottom && page.end > page.start) break;
            if (top > spec.top) top += gap;
            if (collect) page.images.push_back({image->begin, spec.left, top, spec.width,
                                                 std::min(height, bottom - top), image->resource});
            top += std::min(height, bottom - top) + gap;
            page.end = image->end;
            cursor = readable_offset(source, image->end);
            continue;
        }
        const bool heading = block->kind == BlockKind::Heading;
        graphics::LayoutSpec part = spec;
        if (heading) {
            part.font_px = std::min(96, std::max(spec.font_px + 2, (spec.font_px * 23 + 10) / 20));
            if (!font.set_pixel_size(part.font_px)) { page.error = font.error(); break; }
            const auto metrics = font.metrics();
            part.line_height = std::max((spec.line_height * part.font_px + spec.font_px - 1) / spec.font_px,
                                        metrics.ascender + metrics.descender);
            part.indent_chars = 0;
            part.paragraph_gap = 0;
            part.justify = false;
        }
        const int before = heading && top > spec.top ? spec.font_px / 2 : 0;
        if (top + before + part.line_height > bottom && page.end > page.start) break;
        part.top = top + before;
        part.height = bottom - part.top;
        auto section = graphics::layout_page(font, std::u32string_view(source.text).substr(0, block->end),
                                             cursor, part, collect, stop, nullptr, nullptr, soft_breaks);
        if (!section.error.empty()) { page.error = section.error; break; }
        if (section.end <= cursor) {
            if (page.end == page.start) page.error = "A text line does not fit the page";
            break;
        }
        const bool complete = section.end == block->end;
        const int after = heading ? spec.font_px / 3 : spec.paragraph_gap;
        if (heading && page.end > page.start &&
            (!complete || (std::next(block) != source.blocks.end() &&
                           section.next_top + after + spec.line_height > bottom))) break;
        if (heading) for (auto& glyph : section.glyphs) glyph.bold = true;
        page.lines.insert(page.lines.end(), section.lines.begin(), section.lines.end());
        page.glyphs.insert(page.glyphs.end(), section.glyphs.begin(), section.glyphs.end());
        page.end = section.end;
        top = section.next_top;
        if (!complete) break;
        top += after;
        cursor = readable_offset(source, section.end);
    }
    page.next_top = top;
    return page;
}
}

graphics::Page plan_content(graphics::Font& font, const Chapter& source, std::size_t start,
                            const graphics::LayoutSpec& spec, bool collect, const std::function<bool()>& stop,
                            const graphics::AuthorFonts* fonts) {
    start = readable_offset(source, start, spec.original_epub);
    auto page = plan_page_rows(font, source, start, spec, collect, stop, fonts);
    if (spec.original_epub) page.weight_adjustment = spec.original_weight_adjustment;
    if (collect && page.error.empty() && readable_offset(source, page.end, spec.original_epub) < source.text.size())
        spread_bottom_slack(page, spec);
    return page;
}
namespace {
graphics::AuthorFonts prepare_embedded_fonts_with_cache(const FileStore& store, EpubDocument& document, const Chapter& chapter,
    bool& stable, const std::function<bool()>& stop, PaginationFontCache* pagination_cache) {
    stable = true;
    if (chapter.author_fonts.empty()) return {};
    const StageTimer timer{"epub_font_prepare", 0};
    unsigned used = 0;
    for (const auto& run : chapter.runs) {
        const auto& style = chapter.style(run.style);
        if (style.hidden || style.display == document::css::Display::None || run.element_reference) continue;
        for (auto families = style.font_families; families; families >>= 4) used |= 1U << (families & 15);
    }
    if (!used) return {};
    if (!chapter_memory_available(128U * 1024)) { stable = false; return {}; }
    using BlockChecksums = CacheReader::BlockChecksums;
    struct Input {
        using Window = std::array<char, BlockChecksums::block_bytes>;
        explicit Input(const FileStore& file_store, bool verify_blocks)
            : store(file_store), window(verify_blocks ? new (std::nothrow) Window : nullptr) {}

        bool read(const std::string& name, std::size_t size, std::size_t face_slot, const BlockChecksums* checksums,
                  std::size_t offset, char* bytes, std::size_t count) {
            if (slot != face_slot) {
                slot = face_slot;
                reader.reset();
                window_block.reset();
            }
            const auto open = [&] {
                if (reader) return true;
                if (store.open_cache(name, size, reader) == StoreStatus::Ok && reader->size() == size) return true;
                reader.reset();
                return false;
            };
            if (!checksums) return open() && reader->read_at(offset, bytes, count);
            if (offset > size || count > size - offset) return false;
            while (count) {
                const auto index = offset / BlockChecksums::block_bytes;
                const auto within = offset % BlockChecksums::block_bytes;
                if (window_block != index) {
                    window_block.reset();
                    if (!open() || !reader->read_verified_block(index, window->data(), *checksums)) return false;
                    window_block = index;
                }
                const auto length = std::min(count, BlockChecksums::block_bytes - within);
                std::memcpy(bytes, window->data() + within, length);
                offset += length;
                bytes += length;
                count -= length;
            }
            return true;
        }

        FileStore store;
        std::unique_ptr<CacheReader> reader;
        std::unique_ptr<Window> window;
        std::optional<std::size_t> window_block;
        std::size_t slot = 0;
        bool failed = false;
    };
    auto source = std::make_shared<Input>(store, pagination_cache != nullptr);
    const bool use_block_checksums = pagination_cache && source->window;
    graphics::AuthorFonts fonts;
    fonts.faces.resize(chapter.author_fonts.size());
    fonts.close_input = [source] { source->reader.reset(); };
    unsigned loaded = 0, hits = 0, bytes = 0;
    for (std::size_t i = 0; i < fonts.faces.size(); ++i) {
        if (!(used & (1U << (i + 1)))) continue;
        if (stop && stop()) return {};
        const auto& font = chapter.author_fonts[i];
        const auto name = "epub-fonts-v1/" + document.metadata().book_id + "-" + md5_hex(font.resource);
        auto& reader = source->reader;
        reader.reset();
        BlockChecksums verified_blocks;
        std::shared_ptr<const BlockChecksums> checksums;
        if (use_block_checksums) {
            const auto& entries = pagination_cache->entries;
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
                return entry.checksums && entry.font.bytes == font.bytes && entry.font.crc32 == font.crc32 &&
                    entry.font.resource == font.resource;
            });
            if (found != entries.end()) checksums = found->checksums;
        }
        if (store.open_cache(name, font.bytes, reader) == StoreStatus::Ok &&
            reader->size() == font.bytes && (checksums || reader->matches_crc32(font.crc32, stop,
                use_block_checksums ? &verified_blocks : nullptr))) {
            ++hits;
        } else {
            reader.reset();
            std::unique_ptr<CacheWriter> writer;
            if ((stop && stop()) || store.begin_cache(name, font.bytes, writer) != StoreStatus::Ok ||
                !document.read_font(font, [&](std::size_t offset, std::string_view data) {
                    return writer->write(offset, data);
                }, stop) || !writer->commit(font.bytes) ||
                store.open_cache(name, font.bytes, reader) != StoreStatus::Ok || reader->size() != font.bytes) {
                stable = false;
                continue;
            }
            if (use_block_checksums && !checksums && !reader->matches_crc32(font.crc32, stop, &verified_blocks)) {
                stable = false;
                continue;
            }
        }
        if (verified_blocks.valid()) {
            checksums = std::make_shared<const BlockChecksums>(std::move(verified_blocks));
            auto& entries = pagination_cache->entries;
            for (std::size_t n = 0; n < entries.size(); ++n) {
                const auto index = (pagination_cache->next_entry + n) % entries.size();
                if (entries[index].checksums.use_count() > 1) continue;
                entries[index] = {font, checksums};
                pagination_cache->next_entry = (index + 1) % entries.size();
                break;
            }
        }
        auto face = std::unique_ptr<graphics::Font>(new (std::nothrow) graphics::Font(64U * 1024, 512));
        source->slot = i;
        source->window_block.reset();
        source->failed = false;
        if (!face || !face->open_stream(font.bytes, [source, i, name, size = font.bytes, checksums, pagination_cache]
            (std::size_t offset, char* data, std::size_t count) {
                const auto read = source->read(name, size, i, checksums.get(), offset, data, count);
                source->failed |= !read;
                if (!read && pagination_cache) pagination_cache->read_failed = true;
                return read;
            })) {
            stable &= face && !source->failed && face->error().find("memory") == std::string::npos &&
                      face->error().find("allocate") == std::string::npos && face->error().find("initialization") == std::string::npos;
            continue;
        }
        fonts.faces[i] = std::move(face);
        ++loaded;
        bytes += font.bytes;
    }
#if defined(ESP_PLATFORM) && defined(CONFIG_PICO_PAGE_DIAGNOSTIC_CONSOLE)
    ESP_LOGI("epub_font", "used_mask=%u loaded=%u cache_hits=%u bytes=%u stable=%d psram_free=%u psram_largest=%u psram_min=%u internal_min=%u stack_free=%u",
        used, loaded, hits, bytes, stable, static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
#else
    static_cast<void>(loaded); static_cast<void>(hits); static_cast<void>(bytes);
#endif
    fonts.release_io();
    return fonts;
}
}

graphics::AuthorFonts prepare_embedded_fonts(const FileStore& store, EpubDocument& document, const Chapter& chapter,
    bool& stable, const std::function<bool()>& stop) {
    return prepare_embedded_fonts_with_cache(store, document, chapter, stable, stop, nullptr);
}

ContentJob::ContentJob(Request value) : request(std::move(value)) {}
ContentJob::~ContentJob() { cancel(); wait(); }
#ifdef ESP_PLATFORM
ContentJob::StartFailure ContentJob::prepare_worker() {
    if (content_requests) return StartFailure::None;
    auto queue = xQueueCreate(1, sizeof(ContentJob*));
    if (!queue) return StartFailure::InternalMemory;
    const auto created = xTaskCreate([](void* opaque) {
        const auto requests = static_cast<QueueHandle_t>(opaque);
        for (;;) {
            ContentJob* job = nullptr;
            if (xQueueReceive(requests, &job, portMAX_DELAY) != pdTRUE) continue;
            job->run();
            job->done_.store(true, std::memory_order_release);
        }
    }, "content_worker", content_stack_bytes, queue, 1, nullptr);
    if (created != pdPASS) {
        vQueueDelete(queue);
        return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < content_stack_bytes
            ? StartFailure::InternalMemory : StartFailure::TaskCreate;
    }
    content_requests = queue;
    return StartFailure::None;
}
#endif
bool ContentJob::start() {
    if (started_) return false;
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    ESP_LOGI("reader_perf", "content_request job=%p kind=%u generation=%llu chapter=%u part=%u target=%u prefetch=%d",
        static_cast<void*>(this), static_cast<unsigned>(request.kind), static_cast<unsigned long long>(request.generation),
        static_cast<unsigned>(request.chapter), request.part, static_cast<unsigned>(request.target), request.chapter_prefetch);
#endif
    PP_DIAGNOSTIC(
        measurement_ = diagnostics::begin(diagnostics::Kind::Content,
            {request.diagnostic_session, request.diagnostic_layout, 0, request.generation,
             static_cast<std::uint32_t>(request.kind)});
        struct StartGuard {
            ContentJob& job;
            ~StartGuard() {
                if (!job.started_) diagnostics::end(job.measurement_, diagnostics::Outcome::Failure);
            }
        } guard{*this};
    )
    start_failure_ = StartFailure::None;
#ifdef ESP_PLATFORM
    const auto required_internal = 32U * 1024 + (content_requests ? 0 : content_stack_bytes);
    if ((request.kind == Kind::Pagination || request.kind == Kind::FontIdentity || request.kind == Kind::LibraryCovers ||
         request.kind == Kind::PageCacheRead || request.kind == Kind::PageCacheWrite || request.kind == Kind::ContentCacheWrite ||
         request.kind == Kind::SleepCover || request.kind == Kind::LockScreen || request.kind == Kind::LockScreenPreview ||
         request.kind == Kind::LibraryScan || request.kind == Kind::ReadingStatistics || dictionary_kind(request.kind) || request.chapter_prefetch) &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < required_internal) {
        start_failure_ = StartFailure::InternalMemory;
        return false;
    }
    start_failure_ = prepare_worker();
    if (start_failure_ == StartFailure::None) {
        auto* job = this;
        started_ = xQueueSend(content_requests, &job, 0) == pdTRUE;
        if (!started_) start_failure_ = StartFailure::TaskCreate;
    }
    if (!started_) {
        log_worker_memory("create_failed", request.kind);
    }
#else
    if (failed_starts && request.kind == failed_kind) {
        --failed_starts; start_failure_ = injected_failure; return false;
    }
    try {
        const auto delay = request.kind == delayed_kind ? injected_delay : std::chrono::milliseconds{};
        thread_ = std::thread([this, delay] {
            const auto until = std::chrono::steady_clock::now() + delay;
            while (!checkpoint() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            run(); done_.store(true, std::memory_order_release);
        });
    } catch (const std::system_error&) {
        start_failure_ = StartFailure::TaskCreate; return false;
    }
    started_ = true;
#endif
    return started_;
}
void ContentJob::wait() {
    if (!started_) return;
#ifdef ESP_PLATFORM
    while (!done()) vTaskDelay(1);
#else
    if (thread_.joinable()) thread_.join();
#endif
}
#if defined(CONFIG_PICO_PAGE_PERF_METRICS) || defined(CONFIG_PICO_PAGE_LEGACY_PERF_LOG)
diagnostics::Outcome ContentJob::measurement_outcome() const {
    using diagnostics::Outcome;
    if (request.kind == Kind::ContentCacheWrite ||
        (request.statistics && request.statistics->kind == StatisticsWork::Kind::Commit)) {
        const auto status = request.statistics ? request.statistics->status : result.cache_status;
        if (status == StoreStatus::Cancelled) return Outcome::Cancelled;
        return status == StoreStatus::Ok ? Outcome::Success : Outcome::Failure;
    }
    if (cancellation_requested()) return Outcome::Cancelled;
    if (!result.error.empty() || !result.failed_images.empty() ||
        (request.kind == Kind::SaveProgress && result.progress.status != StoreStatus::Ok) ||
        (request.kind == Kind::SaveBookmarks && result.bookmark_status != StoreStatus::Ok) ||
        (request.management && request.management->status != StoreStatus::Ok) ||
        (request.statistics && request.statistics->status != StoreStatus::Ok) ||
        (request.kind == Kind::ClearCache && result.cache_status != StoreStatus::Ok)) return Outcome::Failure;
    if (request.kind == Kind::LibraryCovers && result.failure_kind == ContentFailureKind::NoCover) return Outcome::NoCover;
    return Outcome::Success;
}
#endif
#ifdef CONFIG_PICO_PAGE_PERF_METRICS
void ContentJob::run() {
    execute();
    diagnostics::end(measurement_, measurement_outcome());
}
void ContentJob::execute() {
#else
void ContentJob::run() {
#endif
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    struct WorkerMeasurement {
        ContentJob& job;
        std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        ~WorkerMeasurement() {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
            const auto outcome = job.measurement_outcome();
            ESP_LOGI("reader_perf", "stage=content_worker us=%lld min_us=0 job=%p kind=%u generation=%llu outcome=%s chapter=%u part=%u scalars=%u retained_hit=%d cache_committed=%d",
                static_cast<long long>(us), static_cast<void*>(&job), static_cast<unsigned>(job.request.kind),
                static_cast<unsigned long long>(job.request.generation),
                outcome == diagnostics::Outcome::Cancelled ? "cancelled" : outcome == diagnostics::Outcome::Failure ? "failed" : "complete",
                static_cast<unsigned>(job.result.chapter_index), job.result.chapter.part,
                static_cast<unsigned>(job.result.chapter.text.size()), job.result.retained_cache_hit, job.result.cache_finished);
        }
    } measurement{*this};
#endif
    const auto& chapter_session = request.chapter_session;
    const bool borrowed_epub = request.kind == Kind::Chapter && request.chapter_prefetch && chapter_session &&
        chapter_session->path == request.path && chapter_session->document.has_open_epub() &&
        chapter_session->document.metadata().book_id == request.identity.book_id &&
        chapter_session->document.metadata().partial_md5 == request.identity.partial_md5;
    struct FinishChapterSession {
        ContentJob& job;
        bool borrowed_epub;
        ~FinishChapterSession() {
            if (!job.request.chapter_session) return;
            const bool cancelled = job.cancelled_.load(std::memory_order_relaxed);
            if (cancelled && job.request.chapter_prefetch && job.result.error.empty())
                job.result.error = kChapterCancelled;
            auto& document = job.request.chapter_session->document;
            if (borrowed_epub && cancelled && job.result.error == kChapterCancelled)
                document.discard_cancelled_chapter();
            else if (!job.result.error.empty() || cancelled)
                document.close();
            job.result.chapter_stream_bytes = document.metadata().book_id.empty() ? 0 : document.retained_bytes();
        }
    } finish{*this, borrowed_epub};
    result.offset = request.offset;
    const auto stop = [this] { return checkpoint(); };
    if (request.kind == Kind::PrepareManagement) {
        auto& work = *request.management;
        Sha256Digest identity;
        work.status = FileStore(request.root).book_snapshot(request.relative_path, work.snapshot, stop,
            [&](std::string_view block) { return identity.update(block); });
        if (work.status != StoreStatus::Ok) return;
        const auto digest = identity.finish();
        if (digest.empty()) work.status = StoreStatus::IoError;
        else if ((!work.delete_original || !request.identity.book_id.empty()) && digest != request.identity.book_id)
            work.status = StoreStatus::ExternalChange;
        return;
    }
    if (request.kind == Kind::ManageBook) {
        auto& work = *request.management;
        work.status = FileStore(request.root).manage_book(work.snapshot, work.delete_original,
            request.identity.book_id, request.content_revision, stop,
            [&] { return work.leave_checking(BookManagementWork::Phase::Committing); });
        return;
    }
    if (request.kind == Kind::EditLibrary) {
        request.library_edit->run(request.root, request.library_language, stop);
        return;
    }
    if (request.kind == Kind::LibraryScan) {
        auto& work = *request.library_scan;
        FileStore store(request.root);
        work.settings = store.load_settings().settings;
        if (stop()) return;
        if (work.reuse_listing)
            work.history = app_detail::load_library_history(store, work.settings);
        else
            work.listing = app_detail::scan_library_directory(store, request.root, work.settings,
                request.relative_path, work.resume, stop);
        return;
    }
    if (request.kind == Kind::ReadingStatistics) {
        request.statistics->run(FileStore(request.root), stop);
        return;
    }
    if (request.kind == Kind::StorageScan || request.kind == Kind::ClearCache) {
        FileStore store(request.root);
        if (request.kind == Kind::ClearCache) {
            const StageTimer timer{"cache_clear"};
            CacheRemoval tracked{update::state_cache};
            result.cache_status = store.clear_cache(stop, &tracked);
            result.update_cache_removed = tracked.removed;
        }
        if (!stop()) {
            const StageTimer timer{"storage_scan"};
            result.storage = store.storage_usage(stop);
        }
        return;
    }
    if (request.kind == Kind::ContentCacheWrite) {
        result.cache_status = request.content_cache ? save_content_cache(FileStore(request.root), *request.content_cache, stop)
                                                    : StoreStatus::Invalid;
        result.cache_finished = result.cache_status == StoreStatus::Ok;
        return;
    }
    if (request.kind == Kind::SaveProgress) {
        const StageTimer timer{"progress_commit", 0};
        FileStore store(request.root);
        if (request.record) result.progress = store.save_progress(request.relative_path, *request.record, request.progress_save_policy);
        if (request.save_last_book && result.progress.status == StoreStatus::Ok)
            result.last_book_saved = store.save_last_book(request.relative_path, result.error) == StoreStatus::Ok;
        return;
    }
    if (request.kind == Kind::SaveBookmarks) {
        const StageTimer timer{"bookmark_commit"};
        FileStore store(request.root);
        if (!request.bookmark_base) { result.bookmark_status = StoreStatus::Invalid; return; }
        result.bookmark_status = store.save_bookmarks(request.relative_path, request.identity.book_id, request.content_revision,
                                                      *request.bookmark_base, request.bookmarks, request.bookmark_next, result.bookmarks);
        if (result.bookmark_status == StoreStatus::ExternalChange)
            result.bookmarks = store.load_bookmarks(request.relative_path, request.identity.book_id, request.content_revision);
        return;
    }
    if (dictionary_kind(request.kind)) { read_dictionary(); return; }
    if (stop()) {
        result.failure_kind = ContentFailureKind::Cancelled;
        if (request.kind == Kind::Chapter) result.error = kChapterCancelled;
        return;
    }
    if (request.kind == Kind::PageCacheRead || request.kind == Kind::PageCacheWrite) {
        FileStore store(request.root);
        const bool reading = request.kind == Kind::PageCacheRead;
        if (reading) {
            result.page_cache = read_page_cache(store, request.cache_name, request.cache_header, request.page_linear, stop);
            result.cache_finished = !stop();
        } else {
            result.cache_finished = request.page_cache && write_page_cache(store, request.cache_name, request.cache_header,
                request.page_cache->pages, request.page_cache->counted, stop);
            if (!result.cache_finished) {
                if (stop()) result.failure_kind = ContentFailureKind::Cancelled;
                else result.error = "Page index cache write failed";
            }
        }
#if defined(ESP_PLATFORM) && defined(CONFIG_PICO_PAGE_DIAGNOSTIC_CONSOLE)
        ESP_LOGI("page_index_cache", "read=%d hit=%d write=%d original=%d", reading,
            result.page_cache.has_value(), !reading && result.cache_finished, request.cache_name.rfind("pages-original/", 0) == 0);
#endif
        return;
    }
    if (request.kind == ContentJob::Kind::FontIdentity) {
        if (!request.cache_name.empty()) {
            std::unique_ptr<CacheReader> reader;
            std::array<char, sizeof(kPageIndexSignature) - 1> signature;
            result.page_index_candidate =
                FileStore(request.root).open_cache(request.cache_name, 2 * kPageIndexBytes, reader) == StoreStatus::Ok &&
                reader->read(signature.data(), signature.size()) &&
                std::memcmp(signature.data(), kPageIndexSignature, signature.size()) == 0;
        }
        if (request.font_scan && request.font_scan->step(64U * 1024, stop)) {
            result.font_identity = request.font_scan->digest();
            if (result.font_identity.empty()) result.error = "Font identity read failed";
        } else if (stop()) {
            result.failure_kind = ContentFailureKind::Cancelled;
        }
        return;
    }
    if (request.kind == Kind::MapUpload || request.kind == Kind::MapDownload) { map_position(); return; }
    if (request.kind == Kind::SleepCover) { prepare_cover(); return; }
    if (request.kind == Kind::LockScreenList || request.kind == Kind::LockScreen || request.kind == Kind::LockScreenPreview) { prepare_lock_screen(); return; }
    if (request.kind == Kind::LibraryCovers) { library_covers(); return; }
    if (request.kind == Kind::Chapter) {
        load_chapter();
        return;
    }
    if (request.kind == Kind::Open || request.kind == Kind::Inspect) { open_book(); return; }
    if (request.kind == Kind::Image || request.kind == Kind::ImageViewer) { render_image(); return; }
    const auto session = request.session ? request.session : std::make_shared<PaginationSession>();
    const auto& identity = request.pagination_identity ? *request.pagination_identity : request.identity;
    auto& document = session->document;
    auto& font = session->font;
    auto& source = session->chapter;
    if (session->path != request.path || (session->opened && document.metadata().book_id != identity.book_id)) {
        release(source);
        session->author_fonts.clear();
        session->font_cache = {};
        session->opened = session->loaded = false; session->path = request.path;
    }
    if (session->font_path != request.font) { session->font_opened = false; session->font_path = request.font; }
    if (!session->opened) {
        session->opened = document.open_verified(request.path, identity, result.error, stop, request.book_index);
        if (!session->opened) {
            if (stop()) result.error.clear();
            return;
        }
        if (request.layout.original_epub) document.enable_pagination_style_cache();
    }
    if (stop()) return;
    if (!session->font_opened) {
        session->font_opened = request.font.empty() ? font.open_fallback() : font.open(request.font);
        if (!session->font_opened) { result.error = font.error(); return; }
        session->metrics_cached = session->allow_metric_cache && font.cache_horizontal_metrics(chapter_memory_available, stop);
    }
    if (stop()) return;
    if (!font.valid()) { result.error = "Font glyph metrics failed"; return; }
    const auto retry_font_read = [&] {
        const auto part = std::make_pair(request.chapter, request.part);
        const bool retried = session->font_cache.retried_part == part;
        const bool cancelled = stop();
        session->author_fonts.clear();
        session->font_cache = {};
        if (retried || !cancelled) session->font_cache.retried_part = part;
        session->loaded = false;
        result.starts.clear();
        result.offset = request.offset;
        if (retried && !cancelled) result.error = "Embedded fonts temporarily unavailable for page counting";
    };
    if (!session->loaded || session->chapter_index != request.chapter || session->part != request.part) {
        release(source);
        session->author_fonts.clear();
        session->loaded = false;
        ContentCacheEntry loaded;
        if (!load_content(FileStore(request.root), document, request.chapter, source, result.error,
                          request.layout.original_epub ? ChapterLoad::OriginalLayout : ChapterLoad::Layout, request.part, stop,
                          request.layout.original_epub ? &loaded : nullptr)) {
            if (result.error == kChapterCancelled) result.error.clear();
            return;
        }
        session->chapter_from_cache = loaded.from_disk;
        loaded = {};
        if (source.author_style_fallback) {
            result.pagination_style_unavailable = true;
            result.error = "Original layout unavailable for page counting";
            return;
        }
        session->author_fonts = prepare_embedded_fonts_with_cache(FileStore(request.root), document, source,
            result.author_fonts_stable, stop, &session->font_cache);
        if (session->font_cache.read_failed) { retry_font_read(); return; }
        if (stop()) return;
        if (!result.author_fonts_stable) { result.error = "Embedded fonts temporarily unavailable for page counting"; return; }
        session->loaded = true; session->chapter_index = request.chapter; session->part = request.part;
    }
    while (!stop()) {
        const auto start = readable_offset(source, result.offset, request.layout.original_epub);
        if (start >= source.text.size()) {
            session->font_cache.retried_part.reset();
            result.part_done = true; result.last_part = source.last_part;
            if (request.cache_counted_chapter && request.layout.original_epub && !session->chapter_from_cache)
                result.content_cache = prepare_counted_chapter_cache(document, request.chapter, source, stop);
            return;
        }
        const auto page = plan_content(font, source, start, request.layout, false, stop, &session->author_fonts);
        if (session->font_cache.read_failed) { retry_font_read(); return; }
        if (page.error == "Layout cancelled") return;
        if (!page.error.empty() || page.end <= page.start) {
            result.error = page.error.empty() ? "Pagination made no progress" : page.error; return;
        }
        result.starts.push_back(static_cast<std::uint32_t>(page.start));
        result.offset = page.end;
        if (result.starts.size() >= 8) return;
#ifdef ESP_PLATFORM
        vTaskDelay(1);
#endif
        if (checkpoint()) return;
    }
}
std::string image_cache_key(const std::string& book_id, const std::string& resource, const graphics::LayoutSpec& spec) {
    return "images/gray-v1/" + book_id + "/" + md5_hex(resource + ":" + std::to_string(spec.left) + ":" +
        std::to_string(spec.top) + ":" + std::to_string(spec.width) + ":" + std::to_string(spec.height));
}
std::string page_image_cache_key(const std::string& book_id, const graphics::Page& page, const graphics::LayoutSpec& spec) {
    if (page.images.size() != 1 || page.images.front().resource.empty()) return {};
    const auto& box = page.images.front();
    if (spec.original_epub) {
        return "images/author-gray-v1/" + book_id + "/" + md5_hex(box.resource + ":" + std::to_string(box.x) + ":" +
            std::to_string(box.y) + ":" + std::to_string(box.width) + ":" + std::to_string(box.height));
    }
    return page.glyphs.empty() && box.height == spec.height ? image_cache_key(book_id, box.resource, spec) : std::string{};
}
bool read_body_image_cache(CacheReader& reader, graphics::Canvas& image, const std::function<bool()>& stop) {
    const auto size = image.pixels().size();
    if (image.width() != 684 || image.height() != 1216 || reader.size() != size + 32) return false;
    Md5Digest digest;
    for (std::size_t at = 0; at < size;) {
        const auto count = std::min<std::size_t>(16 * 1024, size - at);
        auto* bytes = reinterpret_cast<char*>(image.data() + at);
        if ((stop && stop()) || !reader.read(bytes, count) || !digest.update({bytes, count})) return false;
        at += count;
    }
    std::array<char, 32> expected;
    return (!stop || !stop()) && reader.read(expected.data(), expected.size()) &&
           digest.finish() == std::string_view(expected.data(), expected.size()) && (!stop || !stop());
}

bool write_body_image_cache(const FileStore& store, const std::string& name, const graphics::Canvas& image,
                            const std::function<bool()>& stop) {
    if (image.width() != 684 || image.height() != 1216 || (stop && stop())) return false;
    const auto size = image.pixels().size();
    std::unique_ptr<CacheWriter> writer;
    if (store.begin_cache(name, size + 32, writer) != StoreStatus::Ok) return false;
    Md5Digest digest;
    for (std::size_t at = 0; at < size;) {
        const auto count = std::min<std::size_t>(16 * 1024, size - at);
        const std::string_view bytes(reinterpret_cast<const char*>(image.data() + at), count);
        if ((stop && stop()) || !digest.update(bytes) || !writer->write(at, bytes)) return false;
        at += count;
    }
    const auto checksum = digest.finish();
    if (checksum.size() != 32 || (stop && stop()) || !writer->write(size, checksum)) return false;
    const StageTimer commit_timer{"image_cache_commit", 0};
    return (!stop || !stop()) && writer->commit(size + checksum.size());
}

void ContentJob::render_image() {
    const StageTimer timer{"image_worker", 0};
    const auto stop = [this] { return cancelled_.load(std::memory_order_relaxed); };
    if (stop()) return;
    FileStore store(request.root);
    const bool cacheable = request.kind == Kind::Image && !request.cache_name.empty();
    constexpr std::size_t size = 684U * 1216U / 2;
    if (cacheable) {
        const StageTimer cache_timer{"image_cache_read", 0};
#ifdef ESP_PLATFORM
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < size + 256U * 1024 ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < size) {
            result.error = "Image preparation memory unavailable"; return;
        }
#endif
        std::unique_ptr<CacheReader> reader;
        if (store.open_cache(request.cache_name, size + 32, reader) == StoreStatus::Ok && reader->size() == size + 32) {
            result.image = std::make_unique<graphics::Canvas>();
            if (read_body_image_cache(*reader, *result.image, stop)) {
#if defined(ESP_PLATFORM) && defined(CONFIG_PICO_PAGE_DIAGNOSTIC_CONSOLE)
                ESP_LOGI("page_image_cache", "read=hit original=%d", request.layout.original_epub);
#endif
                return;
            }
            result.image.reset();
        }
    }
    if (stop()) return;
#ifdef ESP_PLATFORM
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < cold_image_memory_required_bytes ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < size) {
        result.error = "Image preparation memory unavailable"; return;
    }
#endif
    result.image = std::make_unique<graphics::Canvas>();
    EpubDocument document;
    std::vector<std::uint8_t> bytes;
    if (!document.open_verified(request.path, request.identity, result.error, stop, request.book_index) || stop()) return;
    for (const auto& box : request.page.images) {
        std::string detail;
        bytes.clear();
        if (box.resource.empty() || !document.read_image(box.resource, bytes, detail, stop) ||
            !graphics::render_image(*result.image, bytes, box.x, box.y, box.width, box.height, detail, false, stop)) {
            if (stop()) { result.error = graphics::kImageCancelled; return; }
#ifdef ESP_PLATFORM
            ESP_LOGW("content_worker", "Image resource unavailable: resource=%s error=%s",
                     box.resource.c_str(), box.resource.empty() ? "Empty image resource" : detail.c_str());
#endif
            result.failed_images.push_back(box.begin);
        } else {
            PP_DIAGNOSTIC(++result.decoded_images;)
        }
    }
    std::vector<std::uint8_t>().swap(bytes);
    if (stop()) return;
    if (cacheable && result.failed_images.empty()) {
        const StageTimer cache_timer{"image_cache_write", 0};
        write_body_image_cache(store, request.cache_name, *result.image, stop);
    }
}
void ContentJob::map_position() {
    const StageTimer timer{"position_mapping"};
    const auto stop = [this] { return cancelled_.load(std::memory_order_relaxed); };
    EpubDocument document;
    if (!document.open_verified(request.path, request.identity, result.error, stop)) return;
    if (request.kind == Kind::MapDownload) {
        if (sync::from_xpointer(document, request.xpointer, request.dom_version, result.mapped_anchor, result.error, stop,
                                &result.mapped_place))
            result.mapped_toc_entry = chapter_jump::saved_entry(document, result.mapped_anchor, stop);
        return;
    }
    if (!request.record) { result.error = "Saved record unavailable"; return; }
    sync::map_upload_position(document, request.record->anchor, request.dom_version,
                              result.xpointer, result.progress_fraction, result.error, stop);
}
bool read_lock_screen_cache(CacheReader& reader, const std::string& header, graphics::Canvas* image,
                            bool& alpha, const std::function<bool()>& stop) {
    if ((stop && stop()) || (image && (image->width() != 684 || image->height() != 1216)) ||
        !reader.rewind()) return false;
    std::string prefix(header.size() + 1, '\0');
    if (!reader.read(prefix.data(), prefix.size()) || prefix.compare(0, header.size(), header) != 0) return false;
    const char format = prefix.back();
    if (format != 'A' && format != 'G') return false;
    const std::size_t stride = format == 'A' ? 684 * 2 : 342;
    if (reader.size() != prefix.size() + stride * 1216 + 32) return false;
    alpha = format == 'A';
    Md5Digest digest;
    std::array<char, 684 * 2> row;
    for (int y = 0; y < 1216; ++y) {
        if ((stop && stop()) || !reader.read(row.data(), stride)) return false;
        const std::string_view bytes(row.data(), stride);
        if (!digest.update(bytes)) return false;
        if (image) {
            if (alpha) graphics::composite_image_rows(*image, bytes, y, 1);
            else std::memcpy(image->data() + std::size_t(y) * stride, row.data(), stride);
        }
    }
    std::array<char, 32> expected;
    return (!stop || !stop()) && reader.read(expected.data(), expected.size()) &&
           digest.finish() == std::string_view(expected.data(), expected.size()) && reader.rewind();
}

namespace {
bool stream_lock_png(FileStore& store, std::unique_ptr<CacheReader>& source, const std::string& header,
                     graphics::Canvas* image, bool& alpha, bool& cached, std::string& error, ContentFailureKind& failure_kind,
                     const std::function<bool()>& stop, const std::function<ContentFailureKind()>& source_failure) {
    constexpr std::size_t stride = 684 * 2, height = 1216;
    std::unique_ptr<CacheWriter> writer;
    store.begin_cache("lockscreens/current", header.size() + 1 + stride * height + 32, writer);
    const auto base = header.size() + 1;
    if (writer && !writer->write(0, header + 'A')) writer.reset();
    std::array<char, stride> row{};
    std::array<bool, height> written{};
    int row_y = -1, row_height = 0, painted_y = -1;
    const auto flush = [&] {
        if (!writer || row_y < 0) return;
        for (int y = row_y; y < row_y + row_height; ++y) {
            if (stop() || !writer->write(base + std::size_t(y) * stride, {row.data(), row.size()})) {
                writer.reset(); return;
            }
            written[y] = true;
        }
    };
    graphics::ImageBox bounds{};
    const bool decoded = graphics::decode_png_stream(source->size(),
        [&](std::size_t offset, char* bytes, std::size_t size) { return source->read_at(offset, bytes, size); },
        684, 1216,
        [&](int x, int y, int w, int h, std::uint8_t gray, std::uint8_t coverage) {
            if (painted_y != y && stop()) return;
            painted_y = y;
            if (writer) {
                if (row_y != y) {
                    flush();
                    row_y = y; row_height = h; row.fill(0);
                    if (writer && written[y] && !writer->read(base + std::size_t(y) * stride, row.data(), row.size()))
                        writer.reset();
                }
                for (int col = x; col < x + w; ++col) {
                    row[col * 2] = static_cast<char>(gray);
                    row[col * 2 + 1] = static_cast<char>(coverage);
                }
            }
            if (image && coverage) {
                for (int py = y; py < y + h; ++py) for (int px = x; px < x + w; ++px) {
                    const unsigned mixed = (gray * coverage + image->pixel(px, py) * 17U * (255U - coverage) + 127U) / 255U;
                    image->pixel(px, py, static_cast<std::uint8_t>((mixed * 15U + 127U) / 255U));
                }
            }
        }, bounds, alpha, error, stop, &failure_kind);
    if (!decoded) return false;
    flush();
    source.reset();
    if (stop()) { failure_kind = ContentFailureKind::Cancelled; error = "休眠图片准备已取消或超时"; return false; }
    failure_kind = source_failure();
    if (failure_kind != ContentFailureKind::None) {
        error = "图片已改变或无法校验，请重试"; return false;
    }
    if (image && !alpha) {
        image->fill_rect(0, 0, 684, bounds.y, 15);
        image->fill_rect(0, bounds.y + bounds.height, 684, 1216 - bounds.y - bounds.height, 15);
        image->fill_rect(0, bounds.y, bounds.x, bounds.height, 15);
        image->fill_rect(bounds.x + bounds.width, bounds.y, 684 - bounds.x - bounds.width, bounds.height, 15);
    }
    Md5Digest digest;
    constexpr std::size_t gray_stride = 342;
    const bool use_canvas = !alpha && image;
    if (use_canvas) {
        const auto size = image->pixels().size();
        for (std::size_t offset = 0; writer && offset < size; offset += 16U * 1024) {
            if (stop()) { failure_kind = ContentFailureKind::Cancelled; error = "休眠图片准备已取消或超时"; return false; }
            const std::string_view bytes(reinterpret_cast<const char*>(image->data()) + offset,
                                          std::min<std::size_t>(16U * 1024, size - offset));
            if (!digest.update(bytes) || !writer->write(base + offset, bytes)) writer.reset();
        }
    }
    constexpr std::size_t batch_rows = 8;
    std::unique_ptr<char[]> batch;
    if (writer && !use_canvas) {
        batch.reset(new (std::nothrow) char[stride * batch_rows]);
        if (!batch) { failure_kind = ContentFailureKind::OutOfMemory; writer.reset(); }
    }
    for (std::size_t y = 0; writer && !use_canvas && y < height; y += batch_rows) {
        if (stop()) { failure_kind = ContentFailureKind::Cancelled; error = "休眠图片准备已取消或超时"; return false; }
        const auto rows = std::min(batch_rows, height - y);
        std::memset(batch.get(), 0, rows * stride);
        for (std::size_t first = 0; writer && first < rows;) {
            const bool present = written[y + first];
            auto end = first + 1;
            while (end < rows && written[y + end] == present) ++end;
            if (present) {
                if (!writer->read(base + (y + first) * stride, batch.get() + first * stride, (end - first) * stride))
                    writer.reset();
            } else if (alpha && !writer->write(base + (y + first) * stride,
                                               {batch.get() + first * stride, (end - first) * stride})) writer.reset();
            first = end;
        }
        if (!writer) break;
        if (!alpha) {
            for (std::size_t x = 0; x < 684 * rows; x += 2) {
                const auto quantize = [&](std::size_t col) {
                    const unsigned g = static_cast<unsigned char>(batch[col * 2]);
                    const unsigned a = static_cast<unsigned char>(batch[col * 2 + 1]);
                    const unsigned mixed = (g * a + 255U * (255U - a) + 127U) / 255U;
                    return (mixed * 15U + 127U) / 255U;
                };
                batch[x / 2] = static_cast<char>(quantize(x) | (quantize(x + 1) << 4));
            }
        }
        const auto output_stride = alpha ? stride : gray_stride;
        const std::string_view bytes(batch.get(), rows * output_stride);
        if (!digest.update(bytes) ||
            (!alpha && !writer->write(base + y * output_stride, bytes))) writer.reset();
    }
    const auto payload = (alpha ? stride : gray_stride) * height;
    const auto sum = digest.finish();
    cached = writer && sum.size() == 32 && !stop() && writer->write(0, header + (alpha ? 'A' : 'G')) &&
             writer->write(base + payload, sum) && writer->commit(base + payload + sum.size());
    if (stop()) { failure_kind = ContentFailureKind::Cancelled; error = "休眠图片准备已取消或超时"; return false; }
    if (cached) failure_kind = ContentFailureKind::None;
    else if (failure_kind != ContentFailureKind::OutOfMemory) failure_kind = ContentFailureKind::IoError;
    error = cached ? "" : "休眠图片缓存未保存，下次将重新准备";
    return true;
}
}

void ContentJob::prepare_lock_screen() {
    const StageTimer timer{"lock_screen_prepare"};
    const auto deadline = request.lock_screen_deadline == std::chrono::steady_clock::time_point{} ?
        std::chrono::steady_clock::now() + kLockScreenPrepareBudget : request.lock_screen_deadline;
    const auto stop = [this, deadline] {
        const bool stopped = cancelled_.load(std::memory_order_relaxed) || std::chrono::steady_clock::now() >= deadline;
        if (stopped) result.failure_kind = cancelled_.load(std::memory_order_relaxed) ?
            ContentFailureKind::Cancelled : ContentFailureKind::TimedOut;
        return stopped;
    };
    FileStore store(request.root);
    if (!request.lock_screen_shown.empty()) {
        result.cursor_saved = store.save_lock_screen(request.lock_screen_shown) == StoreStatus::Ok;
#ifdef ESP_PLATFORM
        if (!result.cursor_saved) ESP_LOGW("content_worker", "Lock screen rotation cursor was not saved");
#endif
    }
    const auto status = store.lock_screen_files(result.lock_screens, stop);
    if (status != StoreStatus::Ok && status != StoreStatus::Missing) {
        if (!stop()) result.failure_kind = status == StoreStatus::Invalid || status == StoreStatus::UnsafePath ?
            ContentFailureKind::InvalidFormat : ContentFailureKind::IoError;
        result.error = status == StoreStatus::Invalid ? "LockScreens/ 中的文件过多，最多支持 256 张图片"
                     : status == StoreStatus::UnsafePath ? "LockScreens 不是普通文件夹" : "无法读取 LockScreens/ 目录";
        return;
    }
    if (request.kind == Kind::LockScreenList) return;
    if (result.lock_screens.empty()) { result.failure_kind = ContentFailureKind::MissingResource; result.error = "LockScreens 中没有可用图片"; return; }
    std::size_t index = 0;
    if (!request.sleep_image.empty()) {
        const auto it = std::find(result.lock_screens.begin(), result.lock_screens.end(), request.sleep_image);
        if (it == result.lock_screens.end()) { result.failure_kind = ContentFailureKind::MissingResource; result.error = "指定图片已不存在"; return; }
        index = static_cast<std::size_t>(it - result.lock_screens.begin());
    } else {
        const auto last = request.lock_screen_shown.empty() ? store.last_lock_screen() : request.lock_screen_shown;
        const auto it = std::upper_bound(result.lock_screens.begin(), result.lock_screens.end(), last);
        if (it != result.lock_screens.end()) index = static_cast<std::size_t>(it - result.lock_screens.begin());
    }
    const auto attempts = request.sleep_image.empty() ? result.lock_screens.size() : 1;
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        if (stop()) { result.error = "休眠图片准备已取消或超时"; return; }
        result.failure_kind = ContentFailureKind::None;
        result.lock_screen = result.lock_screens[(index + attempt) % result.lock_screens.size()];
        const auto path = request.root + "/LockScreens/" + result.lock_screen;
        struct stat before{}, after{};
        if (stat(path.c_str(), &before)) {
            result.error = "图片不可读"; result.failure_kind = ContentFailureKind::IoError; return;
        }
        if (!S_ISREG(before.st_mode) || before.st_size < 8 || before.st_size > 2 * 1024 * 1024) {
            result.failure_kind = ContentFailureKind::InvalidFormat; result.error = "图片不完整或超过 2 MiB"; continue;
        }
        const auto identity = sha256_file(path, stop);
        if (identity.empty() || stop()) {
            if (!stop()) result.failure_kind = ContentFailureKind::IoError;
            result.error = "图片读取失败或已取消"; return;
        }
        const auto source_failure = [&] {
            if (stop()) return result.failure_kind;
            if (stat(path.c_str(), &after)) return ContentFailureKind::IoError;
            if (before.st_size != after.st_size || before.st_mtime != after.st_mtime)
                return ContentFailureKind::SourceChanged;
            const auto current_identity = sha256_file(path, stop);
            if (stop()) return result.failure_kind;
            if (current_identity.empty()) return ContentFailureKind::IoError;
            return current_identity == identity ? ContentFailureKind::None : ContentFailureKind::SourceChanged;
        };
        const std::string cache = "lockscreens/current";
        const auto header = "PPLOCK4\n" + identity + "\n" + result.lock_screen + "\n" + std::to_string(before.st_size) + "\n" +
                            std::to_string(before.st_mtime) + "\n684x1216-fit\n";
        constexpr std::size_t count = 342 * 1216;
        const auto canvas_available = [&] {
#ifdef ESP_PLATFORM
            const bool available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= count + 256U * 1024 &&
                                   heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= count;
#else
            const bool available = !request.lock_canvas_limit_for_test || count <= request.lock_canvas_limit_for_test;
#endif
            if (!available) { result.failure_kind = ContentFailureKind::OutOfMemory; result.error = "图片准备内存不足"; }
            return available;
        };
        const auto prepare_canvas = [&](bool preserve_background = false) {
            const bool reuse = request.sleep_overlay && request.lock_background;
            if ((!reuse || preserve_background) && !canvas_available()) return false;
            if (!reuse) result.image = std::make_unique<graphics::Canvas>();
            else if (preserve_background) result.image = std::make_unique<graphics::Canvas>(*request.lock_background);
            else result.image = std::make_unique<graphics::Canvas>(std::move(*request.lock_background));
            return true;
        };
        std::string pixels;
        bool alpha = false;
        bool cache_available = true;
#ifndef ESP_PLATFORM
        cache_available = !request.lock_cache_limit_for_test || request.lock_cache_limit_for_test >= 684 * 2;
#endif
        const auto cache_started = std::chrono::steady_clock::now();
        std::unique_ptr<CacheReader> reader;
        if (cache_available && store.open_cache(cache, header.size() + 4 * count + 33, reader) == StoreStatus::Ok) {
            result.cache_finished = read_lock_screen_cache(*reader, header, nullptr, alpha, stop);
        }
        const bool cached = result.cache_finished;
        if (cached && !request.lock_screen_prepare) {
#ifndef ESP_PLATFORM
            if (request.lock_cache_validated_for_test) request.lock_cache_validated_for_test();
#endif
            if (!prepare_canvas()) return;
            if (!read_lock_screen_cache(*reader, header, result.image.get(), alpha, stop)) {
                result.image.reset(); result.cache_finished = false; result.failure_kind = ContentFailureKind::IoError;
                result.error = stop() ? "图片准备已取消" : "休眠图片缓存读取失败，请重试";
                return;
            }
        }
        reader.reset();
        [[maybe_unused]] const auto cache_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - cache_started).count();
        if (!cached) {
            if (stop()) { result.error = "休眠图片准备已取消或超时"; return; }
            alpha = false;
            std::unique_ptr<CacheReader> source;
            std::array<char, 8> signature{};
            if (store.open_lock_screen(result.lock_screen, source) != StoreStatus::Ok ||
                source->size() != static_cast<std::size_t>(before.st_size) ||
                !source->read(signature.data(), signature.size())) {
                result.failure_kind = ContentFailureKind::IoError; result.error = "图片读取失败或已改变"; return;
            }
            if (!std::memcmp(signature.data(), "\x89PNG\r\n\x1a\n", 8)) {
                const bool preserve_background = attempts > 1 && request.sleep_overlay && request.lock_background;
#ifdef ESP_PLATFORM
                const auto output_bytes = request.lock_screen_prepare ||
                    (request.sleep_overlay && request.lock_background && !preserve_background) ? 0U : count;
                if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < output_bytes + 768U * 1024 ||
                    heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 128U * 1024) {
                    result.failure_kind = ContentFailureKind::OutOfMemory; result.error = "图片准备内存不足"; return;
                }
#endif
                if (!request.lock_screen_prepare && !prepare_canvas(preserve_background)) return;
                const bool rendered = stream_lock_png(store, source, header, result.image.get(), alpha,
                                                       result.cache_finished, result.error, result.failure_kind, stop, source_failure);
                if (!rendered) {
                    result.image.reset();
                    if (stop()) return;
                    if (result.failure_kind == ContentFailureKind::OutOfMemory) {
                        result.error = "图片准备内存不足"; return;
                    }
                    if (result.retryable_failure()) return;
                    result.error = "图片损坏、不支持或像素超限"; continue;
                }
#ifdef ESP_PLATFORM
                ESP_LOGI("content_worker", "Lock screen ready: source=stream alpha=%d cached=%d prepare=%d overlay=%d free=%u largest=%u stack_free=%u",
                    alpha, result.cache_finished, request.lock_screen_prepare, request.sleep_overlay,
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
                    static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
#endif
                return;
            }
            source.reset();
#ifdef ESP_PLATFORM
            const auto encoded_size = static_cast<std::size_t>(before.st_size);
            if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < encoded_size + 2 * count + 768U * 1024 ||
                heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < std::max(encoded_size, count)) {
                result.failure_kind = ContentFailureKind::OutOfMemory; result.error = "图片准备内存不足"; return;
            }
#endif
            std::vector<std::uint8_t> encoded;
            if (stop() || store.read_lock_screen(result.lock_screen, encoded, stop) != StoreStatus::Ok) {
                if (!stop()) result.failure_kind = ContentFailureKind::IoError;
                result.error = "图片读取失败或已取消"; return;
            }
            bool rendered;
            {
                graphics::Canvas image;
                rendered = graphics::render_image(image, encoded, 0, 0, 684, 1216, result.error, false, stop, &result.failure_kind);
                if (rendered) pixels.assign(reinterpret_cast<const char*>(image.data()), count);
            }
            std::vector<std::uint8_t>().swap(encoded);
            if (stop()) { result.error = "休眠图片准备已取消或超时"; return; }
            if (!rendered) {
                if (result.failure_kind == ContentFailureKind::OutOfMemory) {
                    result.error = "图片准备内存不足"; return;
                }
                if (result.retryable_failure()) return;
                result.error = "图片损坏、不支持或像素超限"; continue;
            }
            result.failure_kind = source_failure();
            if (result.failure_kind != ContentFailureKind::None) {
                result.error = "图片已改变，请重试"; return;
            }
            const auto digest = md5_hex(pixels);
            result.cache_finished = store.save_cache(cache, pixels, header + (alpha ? 'A' : 'G'), digest) == StoreStatus::Ok;
            if (!result.cache_finished) {
                result.failure_kind = ContentFailureKind::IoError; result.error = "休眠图片缓存未保存，下次将重新准备";
#ifdef ESP_PLATFORM
                ESP_LOGW("content_worker", "Lock screen cache was not saved");
#endif
                if (request.lock_screen_prepare) return;
            } else result.error.clear();
        } else result.error.clear();
        if (!cached && !request.lock_screen_prepare) {
            if (!prepare_canvas()) return;
            std::memcpy(result.image->data(), pixels.data(), count);
        }
        if (stop()) { result.image.reset(); result.error = "图片准备已取消"; return; }
#ifdef ESP_PLATFORM
        ESP_LOGI("content_worker", "Lock screen ready: source=%s alpha=%d cached=%d prepare=%d overlay=%d payload=%u cache_ms=%lld free=%u largest=%u stack_free=%u",
            cached ? "cache" : "decode", alpha, result.cache_finished, request.lock_screen_prepare, request.sleep_overlay,
            static_cast<unsigned>(alpha ? 4 * count : count), static_cast<long long>(cache_ms),
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
#endif
        return;
    }
    if (request.sleep_image.empty()) result.error = "轮播图片均不可用：" + result.error;
    result.lock_screen.clear();
}

static bool relative_path(const std::string &value) {
    if (value.empty() || value.front() == '/' || value.find('\\') != std::string::npos ||
        value.find('\0') != std::string::npos)
        return false;
    std::size_t p = 0;
    while (p < value.size()) {
        const auto e = value.find('/', p);
        const auto s = std::string_view(value).substr(p, e == std::string::npos ? e : e - p);
        if (s.empty() || s == "." || s == "..")
            return false;
        if (e == std::string::npos)
            return true;
        p = e + 1;
    }
    return false;
}
bool safe_existing(const std::string &root, const std::string &relative, struct stat* info) {
    if (!relative_path(relative))
        return false;
    struct stat st{};
#ifdef ESP_PLATFORM
    if (stat((root + "/" + relative).c_str(), &st) != 0) return false;
#else
    std::size_t end = 0;
    do {
        end = relative.find('/', end);
        if (lstat((root + "/" + relative.substr(0, end)).c_str(), &st) != 0 || S_ISLNK(st.st_mode))
            return false;
        if (end != std::string::npos) ++end;
    } while (end != std::string::npos);
#endif
    if (info) *info = st;
    return true;
}

unsigned long long path_hash(const std::string &relative) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : relative) hash = (hash ^ c) * 1099511628211ULL;
    return hash;
}

CoverEntry cover_entry(const std::string &relative, const struct stat &info, int width, int height, bool crop) {
    char name[64];
    std::snprintf(name, sizeof(name), "covers/%016llx-%dx%d%s", path_hash(relative),
                  width, height, crop ? "c" : "");
    return {name, "PPCOVER4\n" + relative + "\n" + std::to_string(info.st_size) + " " +
                      std::to_string(static_cast<long long>(info.st_mtime)) + "\n",
            static_cast<std::size_t>((width + 1) / 2) * height};
}

void read_library_labels(const FileStore& store, const std::string& root, const std::string& path,
                         i18n::Language language, bool status, bool position, bool recently_opened,
                         LibraryItemDetails& item) {
    const auto recalled = store.recalled_position(path, language);
    if (position) {
        item.position = recalled.first;
        item.percent = recalled.second;
    }
    if (!status) return;
    item.status = recalled.second;
    if (!item.status.empty()) return;
    char record[512] = {};
    std::size_t length = 0;
    bool unreadable = false;
    for (const auto* suffix : {"/progress.json", "/progress.json.bak"}) {
        if (auto* file = std::fopen((root + "/" + path + ".picopage" + suffix).c_str(), "rb")) {
            length = std::fread(record, 1, sizeof(record) - 1, file);
            unreadable = unreadable || std::ferror(file);
            std::fclose(file);
            if (length) break;
        } else if (errno != ENOENT) unreadable = true;
    }
    item.status = i18n::text(language, unreadable ? "位置未知" : length && !std::strstr(record, "\"cleared\"") ?
                             "在读" : recently_opened ? "已打开" : "未读");
}

void read_book_names(const FileStore& store, const std::string& root, const std::string& path,
                     LibraryItemDetails& item, const std::function<bool()>& stop) {
    struct stat info{};
    if (txt_name(path)) { read_txt_labels(path, item.title, item.author); return; }
    if (!safe_existing(root, path, &info) || !S_ISREG(info.st_mode)) return;
    constexpr std::size_t name_limit = 240;
    const auto name = "labels/" + FileStore::position_cache_name(path).substr(std::strlen("positions/"));
    const auto header = "PPLABEL1\n" + path + "\n" + std::to_string(info.st_size) + " " +
        std::to_string(static_cast<long long>(info.st_mtime)) + "\n";
    std::string bytes;
    if (store.load_cache(name, header.size() + 2 * name_limit + 1, bytes) == StoreStatus::Ok &&
        bytes.compare(0, header.size(), header) == 0) {
        const auto split = bytes.find('\n', header.size());
        if (split != std::string::npos) {
            item.title = bytes.substr(header.size(), split - header.size());
            item.author = bytes.substr(split + 1);
            return;
        }
    }
#ifdef ESP_PLATFORM
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 768U * 1024) return;
#endif
    std::string error;
    ContentFailureKind failure = ContentFailureKind::None;
    if (!EpubDocument::read_labels(root + "/" + path, item.title, item.author, error, stop, &failure) &&
        !content_failure_is_permanent(failure)) return;
    for (auto* label : {&item.title, &item.author}) {
        for (auto& c : *label) if (static_cast<unsigned char>(c) < 0x20) c = ' ';
        if (label->size() <= name_limit) continue;
        auto end = name_limit;
        while (end && (static_cast<unsigned char>((*label)[end]) & 0xc0) == 0x80) --end;
        label->resize(end);
    }
    store.save_cache(name, header, {}, item.title + "\n" + item.author);
}

std::string cover_failure_payload(const std::string& identity, ContentFailureKind kind) {
    if (identity.size() != 64 || !content_failure_is_permanent(kind)) return {};
    return std::string("NEG3\n") + (kind == ContentFailureKind::NoCover ? "N\n" :
        kind == ContentFailureKind::MissingResource ? "M\n" : "I\n") + identity;
}
static ContentFailureKind cover_failure_kind(std::string_view payload) {
    if (payload.size() != kCoverFailureBytes || payload[6] != '\n')
        return ContentFailureKind::None;
    const auto version = payload.substr(0, 5);
    if (version != "NEG2\n" && version != "NEG3\n") return ContentFailureKind::None;
    if (payload[5] == 'M') return ContentFailureKind::MissingResource;
    if (payload[5] == 'N') return ContentFailureKind::NoCover;
    if (payload[5] == 'I' && version == "NEG3\n") return ContentFailureKind::InvalidFormat;
    return ContentFailureKind::None;
}

ContentFailureKind cached_cover_failure(std::string_view payload, const std::string& identity) {
    return payload.size() == kCoverFailureBytes && identity.size() == 64 && payload.substr(7) == identity
        ? cover_failure_kind(payload) : ContentFailureKind::None;
}

static bool cacheable_cover_error(ContentFailureKind failure) {
    return failure == ContentFailureKind::MissingResource || failure == ContentFailureKind::InvalidFormat;
}

static ContentFailureKind verified_cached_cover_error(std::string_view payload, const std::string& path,
                                                      std::string& identity, const std::function<bool()>& stop) {
    if (!cacheable_cover_error(cover_failure_kind(payload))) return ContentFailureKind::None;
    identity = sha256_file(path, stop);
    if (identity.empty()) return ContentFailureKind::IoError;
    return cached_cover_failure(payload, identity);
}

static bool load_cover_image(const std::string& path, graphics::Canvas& canvas, bool crop,
                            ContentFailureKind& failure, std::string& error, const std::function<bool()>& stop) {
    std::vector<std::uint8_t> encoded;
    return EpubDocument::read_cover(path, encoded, error, stop, &failure) &&
           graphics::render_image(canvas, encoded, 0, 0, canvas.width(), canvas.height(), error, crop, stop, &failure);
}

static bool confirm_cover_error(const std::string& path, graphics::Canvas& canvas, bool crop,
                               ContentFailureKind& failure, std::string& error, std::string& identity,
                               const std::function<bool()>& stop) {
    const auto failed = [&](ContentFailureKind kind, const char* detail) {
        failure = kind;
        error = detail;
        return false;
    };
    if (identity.empty()) {
        identity = sha256_file(path, stop);
        if (stop()) return false;
        if (identity.empty()) return failed(ContentFailureKind::IoError, "Cannot verify book for cover");
        const auto observed = failure;
        const bool loaded = load_cover_image(path, canvas, crop, failure, error, stop);
        if (stop()) return false;
        if (content_failure_is_retryable(failure)) return false;
        if (loaded || failure != observed) return failed(ContentFailureKind::SourceChanged, "Cover source changed");
    }
    const auto current_identity = sha256_file(path, stop);
    if (stop()) return false;
    if (current_identity.empty()) return failed(ContentFailureKind::IoError, "Cannot verify book for cover");
    if (current_identity != identity) return failed(ContentFailureKind::SourceChanged, "Cover source changed");
    return true;
}

void ContentJob::prepare_cover() {
    const auto stop = [this] {
        if (!cancelled_.load(std::memory_order_relaxed)) return false;
        result.failure_kind = ContentFailureKind::Cancelled; return true;
    };
    FileStore store(request.root);
    const auto width = request.layout.width, height = request.layout.height;
    const auto count = static_cast<std::size_t>((width + 1) / 2) * height;
    if (stop()) return;
    std::string identity;
    {
        std::unique_ptr<CacheReader> reader;
        std::string header(request.cache_header.size(), '\0');
        if (store.open_cache(request.cache_name, header.size() + std::max(count, kCoverFailureBytes), reader) == StoreStatus::Ok &&
            reader->read(header.data(), header.size()) && header == request.cache_header) {
            if (reader->size() == header.size() + kCoverFailureBytes) {
                std::array<char, kCoverFailureBytes> payload;
                if (reader->read(payload.data(), payload.size())) {
                    reader.reset();
                    result.failure_kind = verified_cached_cover_error({payload.data(), payload.size()}, request.path, identity, stop);
                    if (stop()) return;
                    if (content_failure_is_permanent(result.failure_kind)) { result.cache_finished = true; return; }
                    if (result.failure_kind == ContentFailureKind::IoError) {
                        if (request.kind == Kind::SleepCover) result.error = "Cannot verify cached cover";
                        return;
                    }
                }
            }
            if (reader && reader->size() == header.size() + count) {
#ifdef ESP_PLATFORM
                if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < count + 256U * 1024 ||
                    heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < count) {
                    result.failure_kind = ContentFailureKind::OutOfMemory;
                    if (request.kind == Kind::SleepCover) result.error = "Cover cache memory unavailable";
                    return;
                }
#endif
                auto image = std::make_unique<graphics::Canvas>(width, height);
                std::size_t at = 0;
                while (at < count && !stop()) {
                    const auto size = std::min<std::size_t>(16 * 1024, count - at);
                    if (!reader->read(reinterpret_cast<char*>(image->data() + at), size)) break;
                    at += size;
                }
                if (at == count && !stop()) {
                    result.image = std::move(image);
                    result.cache_finished = true;
                    return;
                }
            }
        }
    }
    if (stop()) return;
#ifdef ESP_PLATFORM
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < cold_image_memory_required_bytes ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < count) {
        result.failure_kind = ContentFailureKind::OutOfMemory;
        if (request.kind == Kind::SleepCover) result.error = "Cover preparation memory unavailable";
        return;
    }
#endif
    std::string error;
    auto image = std::make_unique<graphics::Canvas>(width, height);
    const bool loaded = load_cover_image(request.path, *image, request.cover_crop, result.failure_kind, error, stop);
    if (stop()) return;
    if (loaded) {
        std::string bytes = request.cache_header;
        bytes.append(reinterpret_cast<const char*>(image->data()), image->pixels().size());
        result.cache_finished = store.save_cache(request.cache_name, bytes) == StoreStatus::Ok;
        result.image = std::move(image);
        return;
    }
    if (result.failure_kind == ContentFailureKind::NoCover) {
        if (!identity.empty()) store.save_cache(request.cache_name, request.cache_header + cover_failure_payload(identity, result.failure_kind));
        return;
    }
    if (cacheable_cover_error(result.failure_kind) &&
        confirm_cover_error(request.path, *image, request.cover_crop, result.failure_kind, error, identity, stop))
        result.cache_finished = store.save_cache(request.cache_name, request.cache_header + cover_failure_payload(identity, result.failure_kind)) == StoreStatus::Ok;
    if (!stop() && request.kind == Kind::SleepCover) result.error = std::move(error);
}

bool load_reading_content(const FileStore& store, EpubDocument& document, std::size_t& index, Chapter& chapter,
                          std::string& error, ChapterLoad detail, std::uint32_t part, ChapterNavigation navigation,
                          const std::function<bool()>& stop, ContentCacheEntry* cache, bool cache_checked, bool sequential) {
    const auto& spine = document.spine();
    while (!load_content(store, document, index, chapter, error, detail, part, stop, cache, cache_checked, sequential)) {
        if (!chapter_shows_nothing(error) || navigation == ChapterNavigation::Exact) return false;
        do {
            if (stop && stop()) { error = kChapterCancelled; return false; }
            if (part == kLastChapterPart) {
                if (!index) return false;
                --index;
            } else {
                if (index + 1 >= spine.size()) return false;
                ++index;
            }
        } while (!spine[index].linear);
        cache_checked = false;
    }
    return true;
}

void ContentJob::open_book() {
    const StageTimer timer{"book_open_worker", 0};
    const auto stop = [this] { return cancelled_.load(std::memory_order_relaxed); };
    struct stat before{}, after{};
    if (stat(request.path.c_str(), &before) != 0) { result.error = "Book file unavailable"; return; }
    auto* parked_reader = request.chapter_session && request.chapter_session->document.read_stats().stream_active
        ? &request.chapter_session->document : nullptr;
    const auto drop_parked_stream = [&] {
        if (!parked_reader) return;
        parked_reader->reset_chapter_stream();
        parked_reader = nullptr;
    };
    result.document = std::make_unique<EpubDocument>();
    auto& document = *result.document;
    const auto verify_source = [&] {
        return request.identity.book_id.empty() ? document.open(request.path, result.error, stop, request.book_index) :
            document.open_verified(request.path, request.identity, result.error, stop, request.book_index);
    };
    if (!verify_source()) {
        if (!parked_reader || stop()) return;
        drop_parked_stream();
        if (!verify_source()) return;
    }
    if (stop()) return;
    const bool inspect = request.kind == Kind::Inspect;
    FileStore store(request.root);
    if (!inspect) result.configuration = store.load_settings(request.relative_path);
    const auto detail = result.configuration.settings.original_epub ? ChapterLoad::Original : ChapterLoad::Reading;
    if (parked_reader && (detail != ChapterLoad::Original || request.chapter_session->path != request.path ||
        parked_reader->metadata().book_id != document.metadata().book_id)) drop_parked_stream();
    const auto revision = document.metadata().txt_encoding == TxtEncoding::Utf8 ? request.content_revision :
        txt_content_revision(document.metadata().txt_encoding);
    result.progress = store.load_progress(request.relative_path, document.metadata().book_id, revision);
    if (!inspect && result.progress.status == StoreStatus::IdentityMismatch && !stop() &&
        store.archive_foreign_progress(request.relative_path, document.metadata().book_id, revision) == StoreStatus::Ok) {
        result.progress = store.load_progress(request.relative_path, document.metadata().book_id, revision);
        result.foreign_progress_archived = true;
    }
    if (request.kind == Kind::Open && !stop())
        result.bookmarks = store.load_bookmarks(request.relative_path, document.metadata().book_id, revision);
    if (!inspect && result.progress.status != StoreStatus::Ok && result.progress.status != StoreStatus::Missing &&
        result.progress.status != StoreStatus::Cleared) {
        result.error = "Reading progress cannot be read; original record preserved"; return;
    }
    if (inspect) {
        if (result.progress.record)
            result.detail_toc_entry = chapter_jump::saved_entry(document, result.progress.record->anchor, stop);
        if (!stop() && !document.txt_index()) prepare_cover();
    } else if (result.progress.record) {
        const auto& anchor = result.progress.record->anchor;
        std::uint32_t offset = 0;
        if (!document.chapter_index_for(anchor.resource, result.chapter_index) ||
            !load_anchored_content(store, document, result.chapter_index, result.chapter, result.error, detail,
                                   anchor, offset, stop, &result.content_cache, !!request.chapter_session, drop_parked_stream)) {
            if (result.error.empty()) result.error = "Saved position cannot be mapped";
            return;
        }
        result.offset = offset;
    } else {
        drop_parked_stream();
        while (result.chapter_index + 1 < document.spine().size() && !document.spine()[result.chapter_index].linear)
            ++result.chapter_index;
        if (!load_reading_content(store, document, result.chapter_index, result.chapter, result.error, detail,
                                  0, ChapterNavigation::Open, stop, &result.content_cache, false, !!request.chapter_session)) return;
    }
    if (!inspect)
        result.author_fonts = prepare_embedded_fonts(store, document, result.chapter, result.author_fonts_stable, stop);
    if (stop()) return;
    if (stat(request.path.c_str(), &after) != 0 || before.st_size != after.st_size ||
        before.st_mtime != after.st_mtime || before.st_ino != after.st_ino) {
        result.error = "Book changed while opening"; return;
    }
    result.file_size = after.st_size; result.file_modified = after.st_mtime; result.file_inode = after.st_ino;
    if (request.chapter_session) {
        if (parked_reader && (!result.content_cache.from_disk || result.chapter.last_part ||
            !parked_reader->has_chapter_stream(result.chapter_index, detail, result.chapter.part + 1)))
            drop_parked_stream();
        auto reader = document.detach_reader();
        if (!reader && parked_reader) {
            drop_parked_stream();
            reader = document.detach_reader();
        }
        if (reader) {
            if (!parked_reader) {
                request.chapter_session->document = std::move(*reader);
                request.chapter_session->path = request.path;
            }
            result.chapter_stream_bytes = request.chapter_session->document.retained_bytes();
        } else {
            request.chapter_session->document.close();
            document.reset_chapter_stream();
        }
    }
}
bool ContentJob::checkpoint() {
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    std::optional<StageTimer> pause_timer;
#endif
    while (!cancelled_.load(std::memory_order_relaxed)) {
        const auto generation = pause_generation_.load(std::memory_order_acquire);
        if (!(generation & 1U)) break;
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
        if (!pause_timer) pause_timer.emplace("content_pause", 0);
#endif
        paused_generation_.store(generation, std::memory_order_release);
#ifdef ESP_PLATFORM
        vTaskDelay(1);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
    }
    return cancelled_.load(std::memory_order_relaxed);
}
void ContentJob::load_chapter() {
    const StageTimer timer{request.chapter_prefetch ? "chapter_prefetch_worker" : "chapter_worker", 0};
    const auto stop = [this] { return checkpoint(); };
    EpubDocument local;
    auto& document = request.chapter_session ? request.chapter_session->document : local;
    if (request.chapter_session && (request.chapter_session->path != request.path ||
        document.metadata().book_id != request.identity.book_id)) {
        document.close(); request.chapter_session->path = request.path;
    }
    if (request.target != Target::Start) document.reset_chapter_stream();
    FileStore store(request.root);
    result.chapter_index = request.chapter;
    const auto detail = request.layout.original_epub ? ChapterLoad::Original : ChapterLoad::Reading;
    const bool locate = request.target == Target::Anchor || request.target == Target::Fragment ||
                        request.target == Target::SourceByte;
    bool cached = false;
    if (!locate && !request.chapter_resource.empty()) {
        if (request.content_cache)
            cached = result.retained_cache_hit = load_content_cache(store, request.identity.book_id,
                request.chapter_resource, request.chapter, request.part, result.chapter, stop, request.content_cache.get(),
                nullptr, request.layout.original_epub);
        if (!cached && !stop()) cached = load_content_cache(store, request.identity.book_id,
            request.chapter_resource, request.chapter, request.part, result.chapter, stop, nullptr, &result.content_cache,
            request.layout.original_epub);
    }
    if (stop()) { result.error = kChapterCancelled; return; }
    if ((!cached || !result.chapter.author_fonts.empty()) && document.metadata().book_id.empty() &&
        !document.open_verified(request.path, request.identity, result.error, stop, request.book_index)) return;
    if (stop()) { result.error = kChapterCancelled; return; }
    std::uint32_t position = 0;
    const bool keep_original_stream = request.chapter_session && detail == ChapterLoad::Original;
    if (locate) {
        if (request.target == Target::Anchor) {
            if (!load_anchored_content(store, document, request.chapter, result.chapter, result.error, detail,
                                       request.anchor, position, stop, &result.content_cache, keep_original_stream)) return;
        } else if (request.target == Target::SourceByte) {
            const auto source_offset = static_cast<std::uint32_t>(request.offset);
            if (source_offset != request.offset) {
                result.error = "Invalid chapter byte position"; return;
            }
            if (!document.load_chapter_at_byte(request.chapter, request.part, source_offset,
                                               result.chapter, position, result.error, detail, stop)) return;
        } else {
            const auto match = [&](const Chapter& part) { return part.fragment_offset(request.fragment, position); };
            const bool found = request.fragment.empty()
                ? load_content(store, document, request.chapter, result.chapter, result.error, detail,
                               0, stop, &result.content_cache, false, keep_original_stream)
                : find_content(store, document, request.chapter, result.chapter, result.error, detail, match,
                               stop, &result.content_cache, keep_original_stream);
            if (!found && (result.error != kEmptyChapter ||
                !load_reading_content(store, document, result.chapter_index, result.chapter, result.error, detail,
                                      0, ChapterNavigation::Open, stop, &result.content_cache, false, keep_original_stream))) return;
        }
        result.offset = position;
        if (request.target == Target::Fragment && result.offset >= result.chapter.text.size() && !result.chapter.last_part) {
            const auto next = result.chapter.part + 1;
            if (!load_content(store, document, request.chapter, result.chapter, result.error, detail,
                              next, stop, &result.content_cache, false, keep_original_stream)) return;
            result.offset = 0;
        }
        result.author_fonts = prepare_embedded_fonts(store, document, result.chapter, result.author_fonts_stable, stop);
        return;
    }
    if (!cached && !load_reading_content(store, document, result.chapter_index, result.chapter, result.error, detail,
        request.part, request.navigation, stop, &result.content_cache, request.chapter < document.spine().size() &&
        request.chapter_resource == document.spine()[request.chapter].resource,
        request.chapter_session && request.target == Target::Start)) return;
    result.author_fonts = prepare_embedded_fonts(store, document, result.chapter, result.author_fonts_stable, stop);
    if (stop()) return;
    if (request.target == Target::Start) return;
    if (result.chapter_index == request.chapter && result.author_fonts_stable && request.known_start &&
        *request.known_start < result.chapter.text.size() &&
        (!request.known_end || *request.known_end == result.chapter.text.size())) { result.offset = *request.known_start; return; }
    graphics::Font font;
    if (!(request.font.empty() ? font.open_fallback() : font.open(request.font))) { result.error = font.error(); return; }
    const auto limit = request.target == Target::End ? result.chapter.text.size() : request.offset;
    std::size_t start = 0;
    result.offset = 0;
    while (start < limit && !stop()) {
        const auto page = plan_content(font, result.chapter, start, request.layout, false, stop, &result.author_fonts);
        if (!page.error.empty() || page.end <= start) {
            result.error = page.error.empty() ? "Pagination made no progress" : page.error;
            return;
        }
        if (page.start >= limit) break;
        result.offset = page.start;
        start = readable_offset(result.chapter, page.end, request.layout.original_epub);
        if (result.history.size() == 64) result.history.erase(result.history.begin());
        result.history.emplace_back(static_cast<std::uint32_t>(page.start), static_cast<std::uint32_t>(start));
    }
}
void ContentJob::library_covers() {
    const StageTimer timer{"library_covers"};
    const auto stop = [this] {
        if (!cancelled_.load(std::memory_order_relaxed)) return false;
        result.failure_kind = ContentFailureKind::Cancelled; return true;
    };
    const auto record_failure = [this](ContentFailureKind failure, std::string error = {}) {
        if (!error.empty()) {
            result.error = std::move(error);
            result.failure_kind = failure;
        } else if (result.error.empty() &&
                   (failure == ContentFailureKind::NoCover || result.failure_kind != ContentFailureKind::NoCover)) {
            result.failure_kind = failure;
        }
    };
    struct UnresolvedCover {
        std::size_t index;
        off_t source_size;
        time_t source_modified;
        CoverEntry cache;
        std::string negative_payload;
    };
    FileStore store(request.root);
    bool allow_deferred_covers = request.return_cached_library_covers_first;
    bool has_cached_pixels = false;
    std::vector<UnresolvedCover> unresolved;
    result.covers.reserve(request.covers.size());
    for (std::size_t index = 0; index < request.covers.size(); ++index) {
        if (stop()) return;
        const auto& source = request.covers[index];
        auto& details = result.covers.emplace_back();
        struct stat before{};
        const bool exists = safe_existing(request.root, source.path, &before);
        if (exists && S_ISDIR(before.st_mode)) {
            details.status = app_detail::folder_summary(request.root, source.path, request.library_language, stop);
            continue;
        }
        if (!exists || !S_ISREG(before.st_mode)) {
            if (source.status) details.status = i18n::text(request.library_language, "位置未知");
            record_failure(ContentFailureKind::IoError, "Cannot stat book for library");
            continue;
        }
        if (source.status || source.position) {
            read_library_labels(store, request.root, source.path, request.library_language,
                                source.status, source.position, source.recently_opened, details);
            read_book_names(store, request.root, source.path, details, stop);
        }
        if (!source.cover || stop()) continue;
        auto cached = cover_entry(source.path, before, kLibraryCoverWidth, kLibraryCoverHeight, true);
        std::string negative_payload;
        {
            std::unique_ptr<CacheReader> reader;
            std::string header(cached.header.size(), '\0');
            const auto cache_status = store.open_cache(cached.name, header.size() + cached.bytes, reader);
            const bool has_header = cache_status == StoreStatus::Ok && reader->size() >= header.size();
            const bool read_header = has_header && reader->read(header.data(), header.size());
            if ((has_header && !read_header) || cache_status == StoreStatus::IoError ||
                cache_status == StoreStatus::UnsafePath) allow_deferred_covers = false;
            if (read_header && header == cached.header) {
                if (reader->size() == header.size() + cached.bytes) {
#ifdef ESP_PLATFORM
                    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < cached.bytes + 256U * 1024 ||
                        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < cached.bytes) {
                        record_failure(ContentFailureKind::OutOfMemory); continue;
                    }
#endif
                    std::vector<std::uint8_t> pixels(cached.bytes);
                    if (reader->read(reinterpret_cast<char*>(pixels.data()), pixels.size())) {
                        if (std::all_of(pixels.begin(), pixels.end(), [](auto byte) { return byte == 0xff; }))
                            details.cover.emplace();
                        else {
                            details.cover = std::move(pixels);
                            has_cached_pixels = true;
                        }
                        continue;
                    }
                    record_failure(ContentFailureKind::IoError, "Cannot read cached thumbnail"); continue;
                }
                if (reader->size() == header.size() + kCoverFailureBytes) {
                    negative_payload.resize(kCoverFailureBytes);
                    if (!reader->read(negative_payload.data(), negative_payload.size())) {
                        record_failure(ContentFailureKind::IoError, "Cannot read cached cover status"); continue;
                    }
                }
            }
        }
        unresolved.push_back({index, before.st_size, before.st_mtime, std::move(cached), std::move(negative_payload)});
    }
    if (stop()) return;
    if (allow_deferred_covers && has_cached_pixels && !unresolved.empty() &&
        result.failure_kind == ContentFailureKind::None) {
        result.deferred_library_covers = true;
        return;
    }
    for (const auto& pending : unresolved) {
        if (stop()) return;
        auto& details = result.covers[pending.index];
        const auto& cached = pending.cache;
        const auto path = request.root + "/" + request.covers[pending.index].path;
        std::string identity;
        const auto cached_failure = verified_cached_cover_error(pending.negative_payload, path, identity, stop);
        if (stop()) return;
        if (cached_failure == ContentFailureKind::IoError) {
            record_failure(cached_failure, "Cannot verify cached cover"); continue;
        }
        if (cacheable_cover_error(cached_failure)) {
            record_failure(cached_failure, "Cached cover read failure");
            details.cover.emplace(); continue;
        }
#ifdef ESP_PLATFORM
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 2 * cached.bytes + 768U * 1024 ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < cached.bytes) {
            record_failure(ContentFailureKind::OutOfMemory); continue;
        }
#endif
        graphics::Canvas thumbnail(kLibraryCoverWidth, kLibraryCoverHeight);
        std::string error;
        ContentFailureKind failure_kind;
        const bool loaded = load_cover_image(path, thumbnail, true, failure_kind, error, stop);
        if (stop()) return;
        struct stat info{};
        if (stat(path.c_str(), &info) != 0) {
            record_failure(ContentFailureKind::IoError, "Cannot stat book for cover"); continue;
        }
        if (info.st_size != pending.source_size || info.st_mtime != pending.source_modified) {
            record_failure(ContentFailureKind::SourceChanged); continue;
        }
        if (loaded) {
            auto& pixels = details.cover.emplace(thumbnail.pixels());
            store.save_cache(cached.name, cached.header, {},
                             {reinterpret_cast<const char*>(pixels.data()), pixels.size()});
            if (std::all_of(pixels.begin(), pixels.end(), [](auto byte) { return byte == 0xff; }))
                std::vector<std::uint8_t>().swap(pixels);
        } else if (failure_kind == ContentFailureKind::NoCover) {
            record_failure(failure_kind);
            details.cover.emplace();
            if (!identity.empty()) store.save_cache(cached.name, cover_failure_payload(identity, failure_kind), cached.header);
        } else {
            if (cacheable_cover_error(failure_kind) &&
                confirm_cover_error(path, thumbnail, true, failure_kind, error, identity, stop)) {
                details.cover.emplace();
                store.save_cache(cached.name, cover_failure_payload(identity, failure_kind), cached.header);
            }
            if (stop()) return;
            record_failure(failure_kind, std::move(error));
        }
    }
}

}
