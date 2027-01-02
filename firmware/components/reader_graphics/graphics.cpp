#include "pico_page/graphics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <limits>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H
#include FT_SYNTHESIS_H
#include FT_OUTLINE_H
#ifdef ESP_PLATFORM
#include FT_MODULE_H
#include "esp_heap_caps.h"
#endif
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
#include "esp_log.h"
#include "esp_timer.h"
#endif

#include "fallback_font.h"

namespace pico_page::graphics {

#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
namespace {
struct PageRenderTiming;
thread_local PageRenderTiming* page_render_timing = nullptr;

struct PageRenderTiming {
    explicit PageRenderTiming(std::size_t glyphs)
        : previous(page_render_timing), start_us(esp_timer_get_time()), glyphs(glyphs) {
        page_render_timing = this;
    }

    ~PageRenderTiming() {
        const auto elapsed_us = esp_timer_get_time() - start_us;
        page_render_timing = previous;
        ESP_LOGI("reader_perf", "stage=page_render us=%lld min_us=0 glyph_prepare_us=%lld glyph_blend_us=%lld glyph_calls=%u glyphs=%u success=%d cancelled=%d",
            static_cast<long long>(elapsed_us), static_cast<long long>(glyph_prepare_us),
            static_cast<long long>(glyph_blend_us), static_cast<unsigned>(glyph_calls),
            static_cast<unsigned>(glyphs), success, cancelled);
    }

    PageRenderTiming* previous;
    std::int64_t start_us;
    std::int64_t glyph_prepare_us = 0;
    std::int64_t glyph_blend_us = 0;
    std::size_t glyph_calls = 0;
    std::size_t glyphs;
    bool success = false;
    bool cancelled = false;
};
}
#endif

struct Font::Stream {
    FT_StreamRec record{};
    std::function<bool(std::size_t, char*, std::size_t)> read;
};

struct Font::FileStream {
    static constexpr unsigned long block_bytes = 512;
    static constexpr unsigned long window_bytes = 3 * block_bytes;
    static constexpr std::size_t window_count = 5;
    static constexpr std::size_t max_cached_tables = 2;

    struct Window {
        unsigned long offset = 0;
        unsigned long size = 0;
    };

    struct CachedTable {
        std::uint32_t tag = 0;
        unsigned long offset = 0;
        unsigned long length = 0;
        std::unique_ptr<unsigned char, decltype(&std::free)> data{nullptr, &std::free};
    };

    FT_StreamRec record{};
    int fd = -1;
    off_t file_offset = 0;
    bool io_failed = false;
    std::array<CachedTable, max_cached_tables> cached_tables;
    std::size_t cached_table_count = 0;
    std::array<Window, window_count> windows{};
    std::unique_ptr<unsigned char, decltype(&std::free)> window_storage{nullptr, &std::free};
    std::size_t next_window = 0;

    ~FileStream() { if (fd >= 0) ::close(fd); }

    bool open(const std::string& path) {
        fd = ::open(path.c_str(), O_RDONLY);
        struct stat info{};
        if (fd < 0 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
            static_cast<std::uintmax_t>(info.st_size) > std::numeric_limits<unsigned long>::max()) return false;
#ifdef ESP_PLATFORM
        window_storage.reset(static_cast<unsigned char*>(
            heap_caps_malloc(window_count * window_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
#else
        window_storage.reset(static_cast<unsigned char*>(std::malloc(window_count * window_bytes)));
#endif
        record.size = static_cast<unsigned long>(info.st_size);
        record.descriptor.pointer = this;
        record.read = [](FT_Stream stream, unsigned long offset, unsigned char* buffer, unsigned long count) -> unsigned long {
            if (!count) return offset > stream->size;
            return static_cast<FileStream*>(stream->descriptor.pointer)->read(offset, buffer, count);
        };
        return true;
    }

    bool has_cached_table(std::uint32_t tag) const {
        for (std::size_t i = 0; i < cached_table_count; ++i)
            if (cached_tables[i].tag == tag) return true;
        return false;
    }

    unsigned long read_file(unsigned long offset, unsigned char* buffer, unsigned long count) {
        if (io_failed) return 0;
        const auto position = static_cast<off_t>(offset);
        if (position != file_offset) {
            file_offset = lseek(fd, position, SEEK_SET);
            if (file_offset < 0 && errno == EIO) io_failed = true;
            if (file_offset != position) return 0;
        }
        unsigned long filled = 0;
        while (filled < count) {
            const auto size = std::min<unsigned long>(count - filled, std::numeric_limits<ssize_t>::max());
            const auto received = ::read(fd, buffer + filled, size);
            if (received < 0 && errno == EINTR) continue;
            if (received < 0) {
                if (errno == EIO) io_failed = true;
                file_offset = -1;
            }
            if (received <= 0) break;
            file_offset += received;
            filled += static_cast<unsigned long>(received);
        }
        return filled;
    }

    unsigned long read(unsigned long offset, unsigned char* buffer, unsigned long count) {
        if (offset >= record.size) return 0;
        count = std::min(count, record.size - offset);
        for (std::size_t i = 0; i < cached_table_count; ++i) {
            const auto& table = cached_tables[i];
            if (offset >= table.offset && offset - table.offset < table.length &&
                count <= table.length - (offset - table.offset)) {
                std::memcpy(buffer, table.data.get() + (offset - table.offset), count);
                return count;
            }
        }
        const auto prefix = offset % block_bytes;
        if (!window_storage || count > window_bytes - prefix) return read_file(offset, buffer, count);
        for (std::size_t i = 0; i < windows.size(); ++i) {
            const auto& window = windows[i];
            if (offset >= window.offset && count <= window.size && offset - window.offset <= window.size - count) {
                std::memcpy(buffer, window_storage.get() + i * window_bytes + (offset - window.offset), count);
                return count;
            }
        }

        const auto start = offset - prefix;
        const auto blocks = (prefix + count + block_bytes - 1) / block_bytes;
        const auto length = std::min(blocks * block_bytes, record.size - start);
        auto* data = window_storage.get() + next_window * window_bytes;
        const auto loaded = read_file(start, data, length);
        windows[next_window] = {start, loaded};
        next_window = (next_window + 1) % window_count;
        if (loaded <= prefix) return read_file(offset, buffer, count);
        const auto copied = std::min(count, loaded - prefix);
        std::memcpy(buffer, data + prefix, copied);
        if (copied == count) return count;
        return copied + read_file(offset + copied, buffer + copied, count - copied);
    }
};

#ifdef ESP_PLATFORM
namespace {
void* font_allocate(FT_Memory, long size) {
    return size > 0 ? heap_caps_malloc(static_cast<std::size_t>(size),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
}

void font_free(FT_Memory, void* block) {
    heap_caps_free(block);
}

void* font_reallocate(FT_Memory, long, long size, void* block) {
    if (size < 0) return nullptr;
    if (size == 0) {
        heap_caps_free(block);
        return nullptr;
    }
    return heap_caps_realloc(block, static_cast<std::size_t>(size),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// FreeType retains this descriptor for the lifetime of every library instance.
FT_MemoryRec_ font_memory{nullptr, font_allocate, font_free, font_reallocate};
}
#endif

Canvas::Canvas(int width, int height)
    : width_(std::clamp(width, 1, 4096)), height_(std::clamp(height, 1, 4096)),
      pixels_(static_cast<std::size_t>(stride()) * height_, 0xff) {}

void Canvas::clear(std::uint8_t gray) {
    gray &= 15;
    std::fill(pixels_.begin(), pixels_.end(), gray | (gray << 4));
}

std::uint8_t Canvas::pixel(int x, int y) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return 15;
    return (pixels_[static_cast<std::size_t>(y) * stride() + x / 2] >> ((x & 1) * 4)) & 15;
}

void Canvas::pixel(int x, int y, std::uint8_t gray) {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return;
    auto& byte = pixels_[static_cast<std::size_t>(y) * stride() + x / 2];
    const int shift = (x & 1) * 4;
    byte = static_cast<std::uint8_t>((byte & ~(15 << shift)) | ((gray & 15) << shift));
}

namespace {
constexpr unsigned lightest_reduced_edge = 9;
std::atomic<TextEdges> text_edges{TextEdges::Reduced};

constexpr std::uint8_t reduced_edge(unsigned gray) {
    if (gray <= lightest_reduced_edge) return static_cast<std::uint8_t>(gray);
    return gray - lightest_reduced_edge <= 15U - gray ? lightest_reduced_edge : 15U;
}

constexpr std::array<std::uint8_t, 256> white_to_ink1(bool reduced) {
    std::array<std::uint8_t, 256> lut{};
    for (unsigned c = 0; c < 256; ++c) {
        const unsigned gray = (15U * (255U - c) + c + 127U) / 255U;
        lut[c] = reduced ? reduced_edge(gray) : static_cast<std::uint8_t>(gray);
    }
    return lut;
}
constexpr auto kFineWhiteToInk1 = white_to_ink1(false);
constexpr auto kReducedWhiteToInk1 = white_to_ink1(true);
}

void set_text_edges(TextEdges edges) { text_edges.store(edges, std::memory_order_relaxed); }

void Canvas::blend_glyph(std::int64_t x, std::int64_t y, unsigned glyph_width, unsigned glyph_height,
                         const std::vector<std::uint8_t>& mask, std::uint8_t gray, bool sparse) {
    const auto left = std::max<std::int64_t>(0, x);
    const auto top = std::max<std::int64_t>(0, y);
    const auto right = std::min<std::int64_t>(width_, x + glyph_width);
    const auto bottom = std::min<std::int64_t>(height_, y + glyph_height);
    if (left >= right || top >= bottom || !glyph_width || (!sparse && glyph_height > mask.size() / glyph_width))
        return;

    const int clipped_width = static_cast<int>(right - left);
    const int clipped_height = static_cast<int>(bottom - top);
    const auto row_stride = static_cast<std::size_t>(stride());
    const auto first_byte = static_cast<std::size_t>(top) * row_stride + static_cast<std::size_t>(left) / 2;
    const auto mask_offset = static_cast<std::size_t>(top - y) * glyph_width + static_cast<std::size_t>(left - x);
    const auto ink = static_cast<unsigned>(gray & 15);
    const bool reduced = ink < lightest_reduced_edge &&
        text_edges.load(std::memory_order_relaxed) == TextEdges::Reduced;
    const auto& white_to_ink = reduced ? kReducedWhiteToInk1 : kFineWhiteToInk1;
    const auto blend = [ink, reduced](unsigned old, unsigned coverage) -> unsigned {
        if (coverage == 255U) return ink;
        const unsigned v = old * (255U - coverage) + ink * coverage + 128U;
        const unsigned out = (v + (v >> 8)) >> 8;
        return reduced && coverage ? reduced_edge(out) : out;
    };

    if (sparse) {
        const auto* source = mask.data();
        const int start_x = static_cast<int>(x);
        for (int row = static_cast<int>(y); row < bottom; ++row) {
            auto* pixels = row < 0 ? nullptr : pixels_.data() + static_cast<std::size_t>(row) * row_stride;
            for (unsigned col = 0; col < glyph_width; col += 8) {
                unsigned bits = *source++;
                while (bits) {
                    const int at = start_x + static_cast<int>(col) + __builtin_ctz(bits);
                    bits &= bits - 1;
                    const unsigned alpha = *source++;
                    if (!pixels || static_cast<unsigned>(at) >= static_cast<unsigned>(width_)) continue;
                    auto& pixel = pixels[at / 2];
                    const auto shift = (at & 1) * 4;
                    const unsigned old = (pixel >> shift) & 15U;
                    const unsigned out = old == 15U && ink == 1U ? white_to_ink[alpha] : blend(old, alpha);
                    pixel = static_cast<std::uint8_t>((pixel & ~(15U << shift)) | (out << shift));
                }
            }
        }
        return;
    }
    if (ink == 1U) {
        for (int row = 0; row < clipped_height; ++row) {
            auto* pixels = pixels_.data() + first_byte + static_cast<std::size_t>(row) * row_stride;
            const auto* coverage = mask.data() + mask_offset + static_cast<std::size_t>(row) * glyph_width;
            int remaining = clipped_width;
            if (left & 1) {
                if (*coverage) {
                    const unsigned old = *pixels;
                    const unsigned hi = old >> 4;
                    const unsigned out_hi = hi == 15U ? white_to_ink[*coverage] : blend(hi, *coverage);
                    *pixels = static_cast<std::uint8_t>((old & 15U) | (out_hi << 4));
                }
                ++pixels;
                ++coverage;
                --remaining;
            }
            for (; remaining >= 2; remaining -= 2, coverage += 2, ++pixels) {
                const unsigned low = coverage[0], high = coverage[1];
                if (!(low | high)) continue;
                const unsigned old = *pixels;
                if (old == 0xffU) {
                    *pixels = static_cast<std::uint8_t>(white_to_ink[low] | (white_to_ink[high] << 4));
                } else {
                    *pixels = static_cast<std::uint8_t>(blend(old & 15U, low) | (blend(old >> 4, high) << 4));
                }
            }
            if (remaining && *coverage) {
                const unsigned old = *pixels;
                const unsigned lo = old & 15U;
                const unsigned out_lo = lo == 15U ? white_to_ink[*coverage] : blend(lo, *coverage);
                *pixels = static_cast<std::uint8_t>((old & 0xf0U) | out_lo);
            }
        }
        return;
    }

    for (int row = 0; row < clipped_height; ++row) {
        auto* pixels = pixels_.data() + first_byte + static_cast<std::size_t>(row) * row_stride;
        const auto* coverage = mask.data() + mask_offset + static_cast<std::size_t>(row) * glyph_width;
        int remaining = clipped_width;
        if (left & 1) {
            if (*coverage) *pixels = static_cast<std::uint8_t>((*pixels & 15) | (blend(*pixels >> 4, *coverage) << 4));
            ++pixels;
            ++coverage;
            --remaining;
        }
        for (; remaining >= 2; remaining -= 2, coverage += 2, ++pixels) {
            const unsigned low = coverage[0], high = coverage[1];
            if (!(low | high)) continue;
            const unsigned old = *pixels;
            *pixels = static_cast<std::uint8_t>(blend(old & 15, low) | (blend(old >> 4, high) << 4));
        }
        if (remaining && *coverage)
            *pixels = static_cast<std::uint8_t>((*pixels & 0xf0) | blend(*pixels & 15, *coverage));
    }
}

void Canvas::fill_rect(int x, int y, int width, int height, std::uint8_t gray) {
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = static_cast<int>(std::min<std::int64_t>(width_, static_cast<std::int64_t>(x) + width));
    const int bottom = static_cast<int>(std::min<std::int64_t>(height_, static_cast<std::int64_t>(y) + height));
    if (left >= right || top >= bottom) return;
    const auto g = static_cast<std::uint8_t>(gray & 15U);
    const auto packed = static_cast<std::uint8_t>(g | (g << 4));
    const int aligned_left = (left + 1) & ~1;
    const int aligned_right = right & ~1;
    const auto row_stride = static_cast<std::size_t>(stride());
    for (int row = top; row < bottom; ++row) {
        auto* row_bytes = pixels_.data() + static_cast<std::size_t>(row) * row_stride;
        if (left & 1) {
            auto& b = row_bytes[left / 2];
            b = static_cast<std::uint8_t>((b & 0x0fU) | (g << 4));
        }
        if (aligned_right > aligned_left)
            std::memset(row_bytes + aligned_left / 2, packed, static_cast<std::size_t>(aligned_right - aligned_left) / 2);
        if (right & 1) {
            auto& b = row_bytes[aligned_right / 2];
            b = static_cast<std::uint8_t>((b & 0xf0U) | g);
        }
    }
}

void Canvas::line(int x0, int y0, int x1, int y1, std::uint8_t gray, int thickness) {
    if (thickness < 1 || thickness > 4096 || x0 < -16384 || x0 > 16384 || y0 < -16384 ||
        y0 > 16384 || x1 < -16384 || x1 > 16384 || y1 < -16384 || y1 > 16384) return;
    const int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        fill_rect(x0 - thickness / 2, y0 - thickness / 2, thickness, thickness, gray);
        if (x0 == x1 && y0 == y1) break;
        const int twice = error * 2;
        if (twice >= dy) { error += dy; x0 += sx; }
        if (twice <= dx) { error += dx; y0 += sy; }
    }
}

Font::Font(std::size_t glyph_cache_limit_bytes, std::size_t advance_cache_limit)
    : glyph_cache_limit_bytes_(std::max<std::size_t>(1, glyph_cache_limit_bytes)),
      advance_cache_limit_(std::max<std::size_t>(1, advance_cache_limit)) {
    FT_Library library = nullptr;
#ifdef ESP_PLATFORM
    const auto result = FT_New_Library(&font_memory, &library);
    if (!result) {
        FT_Add_Default_Modules(library);
        FT_Set_Default_Properties(library);
    }
#else
    const auto result = FT_Init_FreeType(&library);
#endif
    if (result) fail("FreeType initialization failed", result);
    library_ = library;
}

Font::~Font() {
    close();
#ifdef ESP_PLATFORM
    if (library_) FT_Done_Library(static_cast<FT_Library>(library_));
#else
    if (library_) FT_Done_FreeType(static_cast<FT_Library>(library_));
#endif
}

bool Font::has_io_error() const { return file_stream_ && file_stream_->io_failed; }

bool Font::valid() const { return face_ && !has_io_error(); }

void Font::close() {
    advances_.clear();
    advance_order_.clear();
    glyph_order_.clear();
    glyphs_.clear();
    glyph_bytes_ = 0;
    char_index_cache_.reset();
    if (face_) FT_Done_Face(static_cast<FT_Face>(face_));
    face_ = nullptr;
    stream_.reset();
    file_stream_.reset();
    pixel_size_ = 0;
}

bool Font::fail(const char* stage, int native_error, std::optional<char32_t> scalar) {
    retryable_glyph_load_failure_ = false;
    error_ = stage;
    if (native_error && FT_ERROR_BASE(native_error) == FT_Err_Out_Of_Memory)
        error_ += ": FreeType out of memory";
    if (native_error) error_ += " [FT=" + std::to_string(native_error) + "]";
    if (scalar) {
        char codepoint[16];
        std::snprintf(codepoint, sizeof(codepoint), " [U+%04lX]", static_cast<unsigned long>(*scalar));
        error_ += codepoint;
    }
    return false;
}

bool Font::open(const std::string& path) {
    close();
    FT_Face face = nullptr;
    if (!library_) return fail("FreeType initialization failed");
    const auto library = static_cast<FT_Library>(library_);
    auto file = std::unique_ptr<FileStream>(new (std::nothrow) FileStream);
    if (file && file->open(path)) {
        FT_Open_Args args{};
        args.flags = FT_OPEN_STREAM;
        args.stream = &file->record;
        if (FT_Open_Face(library, &args, 0, &face) == 0) file_stream_ = std::move(file);
    }
    FT_Error opened = 0;
    if (!file_stream_) {
        file.reset();
        opened = FT_New_Face(library, path.c_str(), 0, &face);
    }
    if (opened) {
        fail("Cannot open font", opened);
        error_ += "; path=" + path;
        return false;
    }
    face_ = face;
    const auto mapped = FT_Select_Charmap(face, FT_ENCODING_UNICODE);
    if (mapped) {
        close(); return fail("Font has no Unicode character map", mapped);
    }
    error_.clear();
    return set_pixel_size(28);
}

bool Font::open_memory(const unsigned char* bytes, std::size_t length) {
    close();
    FT_Face face = nullptr;
    if (!library_) return fail("FreeType initialization failed");
    if (!bytes || length > static_cast<std::size_t>(std::numeric_limits<FT_Long>::max()))
        return fail("Cannot open embedded font");
    const auto opened = FT_New_Memory_Face(static_cast<FT_Library>(library_), bytes,
                                         static_cast<FT_Long>(length), 0, &face);
    if (opened) return fail("Cannot open embedded font", opened);
    face_ = face;
    const auto mapped = FT_Select_Charmap(face, FT_ENCODING_UNICODE);
    if (mapped) {
        close(); return fail("Font has no Unicode character map", mapped);
    }
    error_.clear();
    return set_pixel_size(28);
}

bool Font::open_stream(std::size_t bytes, std::function<bool(std::size_t, char*, std::size_t)> read) {
    close();
    unsigned char signature[4];
    if (!library_) return fail("FreeType initialization failed");
    if (!read || bytes < 12 || bytes > std::numeric_limits<FT_Long>::max() ||
        !read(0, reinterpret_cast<char*>(signature), sizeof(signature)) ||
        (std::memcmp(signature, "OTTO", 4) && std::memcmp(signature, "true", 4) &&
         std::memcmp(signature, "\x00\x01\x00\x00", 4)))
        return fail("Invalid embedded SFNT font");
    stream_.reset(new (std::nothrow) Stream{});
    if (!stream_) return fail("Cannot allocate embedded font stream");
    stream_->read = std::move(read);
    auto& record = stream_->record;
    record.size = bytes;
    record.descriptor.pointer = stream_.get();
    record.read = [](FT_Stream stream, unsigned long offset, unsigned char* buffer, unsigned long count) -> unsigned long {
        if (!count) return offset > stream->size;
        if (offset > stream->size || count > stream->size - offset) return 0;
        const auto& source = *static_cast<Stream*>(stream->descriptor.pointer);
        return source.read(offset, reinterpret_cast<char*>(buffer), count) ? count : 0;
    };
    FT_Open_Args args{};
    args.flags = FT_OPEN_STREAM;
    args.stream = &record;
    FT_Face face = nullptr;
    const auto opened = FT_Open_Face(static_cast<FT_Library>(library_), &args, 0, &face);
    if (opened) { close(); return fail("Cannot open embedded font stream", opened); }
    face_ = face;
    const auto mapped = FT_Select_Charmap(face, FT_ENCODING_UNICODE);
    if (mapped || !FT_IS_SCALABLE(face)) {
        close(); return fail("Embedded font must have scalable Unicode glyphs", mapped);
    }
    if (set_pixel_size(28)) return true;
    close();
    return false;
}

const char* Font::fallback_identity() { return kFallbackIdentity; }

bool Font::open_fallback() { return open_memory(kFallbackFont, kFallbackFontSize); }

namespace {
constexpr std::size_t kCharIndexSlots = 2048;
}

bool Font::cache_sfnt_tables(const std::uint32_t* wanted_tags, std::size_t wanted_count,
                             unsigned long max_single_bytes, unsigned long max_total_bytes,
                             bool (*memory_available)(std::size_t), const std::function<bool()>& stop) {
    auto face = static_cast<FT_Face>(face_);
    if (!memory_available || !file_stream_ || !face || face->stream != &file_stream_->record) return false;
    auto& stream = *file_stream_;
    std::array<unsigned char, 12> header;
    if ((stop && stop()) || face->num_faces != 1 || FT_HAS_MULTIPLE_MASTERS(face) ||
        stream.read(0, header.data(), header.size()) != header.size()) return false;
    const auto read_be32 = [](const unsigned char* bytes) -> std::uint32_t {
        return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) |
               (std::uint32_t{bytes[2]} << 8) | bytes[3];
    };
    const auto signature = read_be32(header.data());
    if (signature != 0x00010000U && signature != FT_MAKE_TAG('O', 'T', 'T', 'O')) return false;
    const unsigned table_count = (unsigned{header[4]} << 8) | header[5];
    const auto directory_end = header.size() + table_count * 16U;
    if (!table_count || table_count > 128 || directory_end > stream.record.size) return false;
    struct Candidate {
        std::uint32_t tag = 0;
        unsigned long offset = 0, length = 0;
        std::uint32_t checksum = 0;
    };
    std::array<Candidate, FileStream::max_cached_tables> found{};
    std::size_t found_count = 0;
    for (unsigned i = 0; i < table_count; ++i) {
        std::array<unsigned char, 16> entry;
        if ((stop && stop()) || stream.read(header.size() + i * 16U, entry.data(), entry.size()) != entry.size()) return false;
        const auto tag = read_be32(entry.data());
        bool wanted = false;
        for (std::size_t w = 0; w < wanted_count; ++w) if (wanted_tags[w] == tag) { wanted = true; break; }
        if (!wanted || stream.has_cached_table(tag)) continue;
        for (std::size_t f = 0; f < found_count; ++f) if (found[f].tag == tag) return false;
        const unsigned long offset = read_be32(entry.data() + 8);
        const unsigned long length = read_be32(entry.data() + 12);
        const std::uint32_t expected_checksum = read_be32(entry.data() + 4);
        if (!length || length > max_single_bytes || offset % 4 || offset < directory_end ||
            offset > stream.record.size || length > stream.record.size - offset) continue;
        if (found_count < found.size()) found[found_count++] = {tag, offset, length, expected_checksum};
    }
    unsigned long total_cached = 0;
    for (std::size_t i = 0; i < stream.cached_table_count; ++i) total_cached += stream.cached_tables[i].length;
    bool loaded_any = false;
    for (std::size_t i = 0; i < found_count; ++i) {
        if (stream.cached_table_count >= stream.cached_tables.size()) break;
        const auto& c = found[i];
        if (total_cached + c.length > max_total_bytes || !memory_available(c.length)) continue;
#ifdef ESP_PLATFORM
        auto* data = static_cast<unsigned char*>(heap_caps_malloc(c.length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
        auto* data = static_cast<unsigned char*>(std::malloc(c.length));
#endif
        std::unique_ptr<unsigned char, decltype(&std::free)> snapshot(data, &std::free);
        if (!snapshot) continue;
        std::uint32_t checksum = 0;
        bool ok = true;
        for (unsigned long pos = 0; pos < c.length;) {
            if (stop && stop()) { ok = false; break; }
            const auto count = std::min(8192UL, c.length - pos);
            if (stream.read_file(c.offset + pos, data + pos, count) != count) { ok = false; break; }
            const auto block_end = pos + count;
            while (block_end - pos >= 4) { checksum += read_be32(data + pos); pos += 4; }
            if (pos < block_end) {
                std::array<unsigned char, 4> tail{};
                std::memcpy(tail.data(), data + pos, block_end - pos);
                checksum += read_be32(tail.data());
                pos = block_end;
            }
        }
        if (!ok || checksum != c.checksum || (stop && stop())) continue;
        stream.cached_tables[stream.cached_table_count++] = {c.tag, c.offset, c.length, std::move(snapshot)};
        total_cached += c.length;
        loaded_any = true;
    }
    return loaded_any;
}

bool Font::cache_horizontal_metrics(bool (*memory_available)(std::size_t), const std::function<bool()>& stop) {
    if (file_stream_ && file_stream_->has_cached_table(FT_MAKE_TAG('h', 'm', 't', 'x'))) return true;
    static constexpr std::uint32_t tags[] = {FT_MAKE_TAG('h', 'm', 't', 'x')};
    return cache_sfnt_tables(tags, 1, 192U * 1024, 192U * 1024, memory_available, stop);
}

bool Font::cache_reading_tables(bool (*memory_available)(std::size_t), const std::function<bool()>& stop) {
    static constexpr std::uint32_t tags[] = {
        FT_MAKE_TAG('h', 'm', 't', 'x'),
        FT_MAKE_TAG('v', 'm', 't', 'x'),
    };
    return cache_sfnt_tables(tags, std::size(tags), 256U * 1024, 512U * 1024, memory_available, stop);
}

bool Font::set_pixel_size(int pixels) {
    if (!valid()) return fail("Font face unavailable");
    if (pixels < 8 || pixels > 256) return fail("Invalid font size");
    if (pixels == pixel_size_ && error_.empty()) return true;
    const auto sized = FT_Set_Pixel_Sizes(static_cast<FT_Face>(face_), 0, pixels);
    if (sized) return fail("Invalid font size", sized);
    pixel_size_ = pixels;
    retryable_glyph_load_failure_ = false;
    error_.clear();
    return true;
}

void Font::trim_glyph_cache(std::size_t target_bytes, std::size_t max_entries) {
    while (max_entries-- && glyph_bytes_ > target_bytes && !glyph_order_.empty()) {
        const auto oldest = glyph_order_.front();
        glyph_bytes_ -= glyphs_.at(oldest).cache_bytes();
        glyphs_.erase(oldest); glyph_order_.pop_front();
    }
}

namespace {
bool invisible_without_glyph(char32_t c) {
    return c < 0x20 || c == 0xad || c == 0x34f || c == 0x61c || c == 0x115f || c == 0x1160 || c == 0x17b4 ||
           c == 0x17b5 || (c >= 0x180b && c <= 0x180f) || (c >= 0x200b && c <= 0x200f) ||
           (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0x3164 ||
           (c >= 0xfe00 && c <= 0xfe0f) || c == 0xfeff || c == 0xffa0 || (c >= 0xfff0 && c <= 0xfff8) ||
           (c >= 0x1bca0 && c <= 0x1bca3) || (c >= 0x1d173 && c <= 0x1d17a) || (c >= 0xe0000 && c <= 0xe0fff);
}
bool cjk(char32_t c) {
    return (c >= 0x2e80 && c <= 0x9fff) || (c >= 0xf900 && c <= 0xfaff) ||
           (c >= 0x20000 && c <= 0x323af);
}
}

std::uint32_t Font::char_index(char32_t scalar) const {
    if (!face_) return 0;
    if (!char_index_cache_) {
#ifdef ESP_PLATFORM
        auto* storage = static_cast<CharIndexEntry*>(
            heap_caps_malloc(kCharIndexSlots * sizeof(CharIndexEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
        auto* storage = static_cast<CharIndexEntry*>(std::malloc(kCharIndexSlots * sizeof(CharIndexEntry)));
#endif
        if (storage) {
            for (std::size_t i = 0; i < kCharIndexSlots; ++i) storage[i] = {0xffffffffU, 0};
            char_index_cache_.reset(storage);
        }
    }
    if (char_index_cache_) {
        const auto slot = (static_cast<std::uint32_t>(scalar) * 2654435761U) & (kCharIndexSlots - 1);
        auto& entry = char_index_cache_[slot];
        if (entry.scalar == scalar) return entry.glyph_index;
        const auto index = static_cast<std::uint32_t>(FT_Get_Char_Index(static_cast<FT_Face>(face_), scalar));
        entry = {scalar, index};
        return index;
    }
    return static_cast<std::uint32_t>(FT_Get_Char_Index(static_cast<FT_Face>(face_), scalar));
}

bool Font::contains(char32_t scalar) const {
    return char_index(scalar) != 0;
}

bool Font::missing(char32_t scalar) const { return !contains(scalar) && !invisible_without_glyph(scalar); }

int Font::advance(char32_t scalar) {
    if (scalar == U'\n' || scalar == U'\r') return 0;
    if (scalar == U'\t') return advance(U' ') * 4;
    const auto key = (std::uint64_t(pixel_size_) << 32) | std::uint32_t(scalar);
    const auto cached = advances_.find(key);
    if (cached != advances_.end()) return cached->second;
    const auto face = static_cast<FT_Face>(face_);
    if (!face) { fail("Font face unavailable", 0, scalar); return -1; }
    int width;
    FT_Fixed design = 0;
    const auto glyph_index = char_index(scalar);
    if (!glyph_index) {
        width = invisible_without_glyph(scalar) ? 0 : cjk(scalar) ? pixel_size_ : (pixel_size_ + 1) / 2;
    } else {
        // For static SFNT faces the hinted loader yields the scaled design advance rounded to a whole
        // pixel. Reading that advance alone avoids fetching and scaling the outline from storage.
        if (FT_IS_SFNT(face) && !FT_HAS_MULTIPLE_MASTERS(face) &&
            !FT_Get_Advance(face, glyph_index, FT_LOAD_NO_SCALE, &design)) {
            width = static_cast<int>((FT_MulFix(design, face->size->metrics.x_scale) + 32) >> 6);
        } else {
            const auto loaded = FT_Load_Glyph(face, glyph_index, FT_LOAD_DEFAULT);
            if (loaded) { fail("Font glyph metrics failed", loaded, scalar); return -1; }
            width = static_cast<int>((face->glyph->advance.x + 32) >> 6);
        }
    }
    if (!valid()) { fail("Font glyph metrics failed", 0, scalar); return -1; }
    if (advances_.size() >= advance_cache_limit_) {
        advances_.erase(advance_order_.front());
        advance_order_.pop_front();
    }
    advances_.emplace(key, width);
    advance_order_.push_back(key);
    return width;
}

FontMetrics Font::metrics() const {
    if (!face_ || !pixel_size_) return {};
    const auto& metrics = static_cast<FT_Face>(face_)->size->metrics;
    return {static_cast<int>((metrics.ascender + 63) >> 6),
            static_cast<int>((-metrics.descender + 63) >> 6),
            static_cast<int>((metrics.height + 63) >> 6)};
}

std::uint64_t Font::glyph_key_for(char32_t scalar, std::uint32_t glyph_index, bool bold, bool italic,
                                  int weight_adjustment) const {
    if (!glyph_index)
        return (std::uint64_t(pixel_size_) << 32) | (invisible_without_glyph(scalar) ? 0xfffffffdU : cjk(scalar) ? 0xffffffffU : 0xfffffffeU);
    const auto adjustment = std::clamp(weight_adjustment, -1, 1) + 1;
    return (std::uint64_t(bold) << 63) | (std::uint64_t(weight_) << 60) | (std::uint64_t(italic) << 59) |
        (std::uint64_t(adjustment) << 57) | (std::uint64_t(pixel_size_) << 32) | std::uint32_t(scalar);
}

std::uint64_t Font::glyph_key(char32_t scalar, bool bold, bool italic, int weight_adjustment) const {
    return glyph_key_for(scalar, char_index(scalar), bold, italic, weight_adjustment);
}

bool Font::placeholder(char32_t scalar, Glyph& glyph) {
    // A font's .notdef glyph may be blank or a pattern rather than a missing-character box.
    const int reserved = advance(scalar), stroke = std::max(1, pixel_size_ / 16);
    if (reserved < 0) return false;
    const int width = std::min(reserved, pixel_size_) - 2 * std::max(1, pixel_size_ / 10);
    const int rows = pixel_size_ * 4 / 5;
    if (invisible_without_glyph(scalar) || width < 3 * stroke || rows < 3 * stroke) return true;
    glyph.left = (reserved - width) / 2; glyph.top = rows - pixel_size_ / 10;
    glyph.width = static_cast<unsigned>(width); glyph.rows = static_cast<unsigned>(rows);
    glyph.coverage.assign(static_cast<std::size_t>(width) * rows, 0);
    for (int row = 0; row < rows; ++row)
        for (int col = 0; col < width; ++col)
            if (row < stroke || row >= rows - stroke || col < stroke || col >= width - stroke)
                glyph.coverage[static_cast<std::size_t>(row) * width + col] = 255;
    return true;
}

bool Font::Glyph::pack_coverage(const std::uint8_t* pixels) {
    if (width > 64 || rows > 64 || width * rows < 512) return false;
    const auto area = width * rows;
    const auto occupied = std::count_if(pixels, pixels + area, [](auto value) { return value != 0; });
    const std::size_t packed_bytes = ((width + 7) / 8) * rows + occupied;
    if (packed_bytes + sparse_entry_allowance >= area) return false;
    coverage.resize(packed_bytes);
    auto* out = coverage.data();
    for (unsigned row = 0; row < rows; ++row) {
        for (unsigned col = 0; col < width; col += 8) {
            auto* flags = out++;
            const auto count = std::min(8U, width - col);
            unsigned bits = 0;
            for (unsigned i = 0; i < count; ++i) {
                const auto value = *pixels++;
                if (!value) continue;
                bits |= 1U << i;
                *out++ = value;
            }
            *flags = static_cast<std::uint8_t>(bits);
        }
    }
    sparse = true;
    return true;
}

bool Font::rasterize(char32_t scalar, std::uint32_t glyph_index, bool bold, bool italic, int weight_adjustment, Glyph& glyph) {
    const auto loaded = FT_Load_Glyph(static_cast<FT_Face>(face_), glyph_index, FT_LOAD_DEFAULT | FT_LOAD_TARGET_NORMAL);
    if (loaded || !valid()) {
        fail("Font glyph load failed", loaded, scalar);
        retryable_glyph_load_failure_ = FT_ERROR_BASE(loaded) != FT_Err_Out_Of_Memory;
        return false;
    }
    const auto slot = static_cast<FT_Face>(face_)->glyph;
    const int adjustment = weight_adjustment < 0 ? -pixel_size_ / 2 : weight_adjustment > 0 ? pixel_size_ : 0;
    const int strength = pixel_size_ * static_cast<int>(weight_) + adjustment;
    if (strength && slot->format == FT_GLYPH_FORMAT_OUTLINE) {
        const auto adjusted = FT_Outline_Embolden(&slot->outline, strength);
        if (adjusted && weight_) return fail("Font stroke adjustment failed", adjusted, scalar);
    }
    if (italic) FT_GlyphSlot_Oblique(slot);
    if (bold) FT_GlyphSlot_Embolden(slot);
    const auto rendered = FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL);
    if (rendered) return fail("Font glyph rasterization failed", rendered, scalar);
    const auto& bitmap = slot->bitmap;
    if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY && bitmap.pixel_mode != FT_PIXEL_MODE_MONO &&
        bitmap.rows) return fail("Unsupported glyph pixel format", 0, scalar);
    glyph.left = slot->bitmap_left; glyph.top = slot->bitmap_top;
    glyph.width = bitmap.width; glyph.rows = bitmap.rows;
    const bool contiguous = bitmap.pixel_mode == FT_PIXEL_MODE_GRAY && bitmap.pitch >= 0 &&
        static_cast<unsigned>(bitmap.pitch) == bitmap.width;
    if (bitmap.width && bitmap.rows > glyph_cache_limit_bytes_ / bitmap.width)
        return fail("Font glyph exceeds cache budget", 0, scalar);
    if (file_stream_ && contiguous && glyph.pack_coverage(bitmap.buffer)) return true;
    glyph.coverage.resize(static_cast<std::size_t>(bitmap.width) * bitmap.rows);
    if (contiguous) {
        if (!glyph.coverage.empty()) std::memcpy(glyph.coverage.data(), bitmap.buffer, glyph.coverage.size());
    } else {
        for (unsigned row = 0; row < bitmap.rows; ++row) {
            const auto* bytes = bitmap.buffer + (bitmap.pitch >= 0 ? row : bitmap.rows - 1 - row) *
                                               std::abs(bitmap.pitch);
            if (bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
                std::memcpy(glyph.coverage.data() + static_cast<std::size_t>(row) * bitmap.width, bytes, bitmap.width);
            } else {
                for (unsigned col = 0; col < bitmap.width; ++col)
                    glyph.coverage[static_cast<std::size_t>(row) * bitmap.width + col] =
                        (bytes[col / 8] & (0x80 >> (col & 7))) ? 255 : 0;
            }
        }
    }
    return true;
}

const Font::Glyph* Font::warm_glyph(char32_t scalar, bool bold, bool italic, int weight_adjustment) {
    if (!face_) { fail("Font face unavailable", 0, scalar); return nullptr; }
    const auto index = char_index(scalar);
    const auto key = glyph_key_for(scalar, index, bold, italic, weight_adjustment);
    auto cached = glyphs_.find(key);
    if (cached == glyphs_.end()) {
        Glyph glyph;
        if (!(index ? rasterize(scalar, index, bold, italic, weight_adjustment, glyph) : placeholder(scalar, glyph))) return nullptr;
        const auto bytes = glyph.cache_bytes();
        if (bytes > glyph_cache_limit_bytes_) {
            fail("Font glyph exceeds cache budget", 0, scalar);
            return nullptr;
        }
        trim_glyph_cache(glyph_cache_limit_bytes_ - bytes, glyph_order_.size());
        glyph_order_.push_back(key);
        glyph.age = std::prev(glyph_order_.end());
        glyph_bytes_ += bytes;
        cached = glyphs_.emplace(key, std::move(glyph)).first;
    }
    glyph_order_.splice(glyph_order_.end(), glyph_order_, cached->second.age);
    return &cached->second;
}

bool Font::warm(char32_t scalar, bool bold, bool italic, int weight_adjustment) {
    if (scalar == U'\n' || scalar == U'\r' || scalar == U'\t') return true;
    return warm_glyph(scalar, bold, italic, weight_adjustment) != nullptr;
}

bool Font::draw(Canvas& canvas, char32_t scalar, int x, int baseline, std::uint8_t gray, bool bold, bool italic,
                int weight_adjustment) {
    if (scalar == U'\n' || scalar == U'\r' || scalar == U'\t') return true;
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    auto* const timing = page_render_timing;
    const auto preparation_start_us = timing ? esp_timer_get_time() : 0;
#endif
    const auto* glyph = warm_glyph(scalar, bold, italic, weight_adjustment);
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    if (timing) {
        timing->glyph_prepare_us += esp_timer_get_time() - preparation_start_us;
        ++timing->glyph_calls;
    }
#endif
    if (!glyph) return false;
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    const auto blend_start_us = timing ? esp_timer_get_time() : 0;
#endif
    canvas.blend_glyph(static_cast<std::int64_t>(x) + glyph->left, static_cast<std::int64_t>(baseline) - glyph->top,
                       glyph->width, glyph->rows, glyph->coverage, gray, glyph->sparse);
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    if (timing) timing->glyph_blend_us += esp_timer_get_time() - blend_start_us;
#endif
    return true;
}

bool Font::ink_rows(char32_t scalar, int& above_baseline, int& rows, bool bold) {
    if (scalar == U'\n' || scalar == U'\r' || scalar == U'\t') return false;
    const auto* glyph = warm_glyph(scalar, bold, false, 0);
    if (!glyph) return false;
    above_baseline = glyph->top;
    rows = static_cast<int>(glyph->rows);
    return true;
}

namespace {
bool closing(char32_t c) { return std::u32string_view(U"，。！？、：；）】》」』〉…’”﹐﹑﹒﹔﹕﹖﹗﹚﹜﹞｡､｣,.!?;:)]}").find(c) != std::u32string_view::npos; }
bool opening(char32_t c) { return std::u32string_view(U"（【《「『〈‘“﹙﹛﹝｢([{").find(c) != std::u32string_view::npos; }
bool latin_letter(char32_t scalar) {
    return (scalar >= U'A' && scalar <= U'Z') || (scalar >= U'a' && scalar <= U'z') ||
           (scalar >= 0xc0 && scalar <= 0x24f && scalar != 0xd7 && scalar != 0xf7) ||
           (scalar >= 0x1ea0 && scalar <= 0x1ef9);
}

bool pattern_letter(char32_t scalar) {
    return (scalar >= U'A' && scalar <= U'Z') || (scalar >= U'a' && scalar <= U'z');
}

bool line_control(char32_t scalar) {
    return scalar == 0xad || scalar == 0x200b || scalar == 0x200c || scalar == 0x200d ||
           scalar == 0x2060 || scalar == 0xfeff;
}

bool continues_grapheme(char32_t previous, char32_t next) {
    return previous == 0x200d || next == 0x200c || next == 0x200d ||
           (next >= 0x300 && next <= 0x36f) || (next >= 0x1ab0 && next <= 0x1aff) ||
           (next >= 0x1dc0 && next <= 0x1dff) || (next >= 0x20d0 && next <= 0x20ff) ||
           (next >= 0xfe00 && next <= 0xfe0f) || (next >= 0xfe20 && next <= 0xfe2f) ||
           (next >= 0x1f3fb && next <= 0x1f3ff) || (next >= 0xe0100 && next <= 0xe01ef);
}

bool no_break_space(char32_t scalar) {
    return scalar == 0xa0 || scalar == 0x2007 || scalar == 0x202f;
}

bool glue(char32_t scalar) {
    return no_break_space(scalar) || scalar == 0x2011 || scalar == 0x2060 || scalar == 0xfeff;
}

bool break_after(char32_t previous, char32_t next) {
    if (glue(previous) || glue(next) || closing(next) || opening(previous) ||
        continues_grapheme(previous, next) || next == 0x200b || next == 0xad || previous == 0xad) return false;
    if (previous == 0x200b) return true;
    if (next == U'-' || (next >= 0x2010 && next <= 0x2013)) return false;
    if (next == U'[' && previous != U' ' && previous != U'\t') return false;
    if (previous == 0x2014 || next == 0x2014) return previous != next;
    return previous == U' ' || previous == U'\t' || previous == U'-' ||
        (previous >= 0x2010 && previous <= 0x2013) || cjk(previous) || cjk(next);
}

bool justification_gap(char32_t previous, char32_t next) {
    return (previous == U' ' || previous == U'\t' || cjk(previous) || cjk(next)) &&
        previous != U'-' && !line_control(previous) && !line_control(next);
}

bool extends_pattern_word(char32_t scalar) {
    return latin_letter(scalar) || (scalar >= U'0' && scalar <= U'9') ||
        scalar == U'\'' || scalar == 0x2019 || scalar == 0xad || scalar == 0x2060 ||
        continues_grapheme(0, scalar);
}

struct LayoutGlyph {
    char32_t scalar;
    std::uint8_t source_scalars = 1;
};

struct VietnameseVowels {
    char32_t base;
    char32_t shape;
    std::u32string_view forms;
};

constexpr std::u32string_view vietnamese_tone_marks = U"\u0300\u0301\u0309\u0303\u0323";
constexpr bool possible_vietnamese_mark(char32_t scalar) { return scalar >= 0x0300 && scalar <= 0x0341; }

constexpr VietnameseVowels vietnamese_vowels[] = {
    {U'A', 0, U"AÀÁẢÃẠ"},
    {U'E', 0, U"EÈÉẺẼẸ"},
    {U'I', 0, U"IÌÍỈĨỊ"},
    {U'O', 0, U"OÒÓỎÕỌ"},
    {U'U', 0, U"UÙÚỦŨỤ"},
    {U'Y', 0, U"YỲÝỶỸỴ"},
    {U'A', 0x0306, U"ĂẰẮẲẴẶ"},
    {U'A', 0x0302, U"ÂẦẤẨẪẬ"},
    {U'E', 0x0302, U"ÊỀẾỂỄỆ"},
    {U'O', 0x0302, U"ÔỒỐỔỖỘ"},
    {U'O', 0x031b, U"ƠỜỚỞỠỢ"},
    {U'U', 0x031b, U"ƯỪỨỬỮỰ"},
    {U'a', 0, U"aàáảãạ"},
    {U'e', 0, U"eèéẻẽẹ"},
    {U'i', 0, U"iìíỉĩị"},
    {U'o', 0, U"oòóỏõọ"},
    {U'u', 0, U"uùúủũụ"},
    {U'y', 0, U"yỳýỷỹỵ"},
    {U'a', 0x0306, U"ăằắẳẵặ"},
    {U'a', 0x0302, U"âầấẩẫậ"},
    {U'e', 0x0302, U"êềếểễệ"},
    {U'o', 0x0302, U"ôồốổỗộ"},
    {U'o', 0x031b, U"ơờớởỡợ"},
    {U'u', 0x031b, U"ưừứửữự"},
};

bool has_same_glyph_style(const GlyphStyle& first, const GlyphStyle& next) {
    const auto fields = [](const GlyphStyle& style) {
        return std::tie(style.font_px, style.line_height, style.bold, style.italic,
                        style.underline, style.hidden, style.omitted, style.font_families,
                        style.hyphenation, style.english);
    };
    return fields(first) == fields(next);
}

LayoutGlyph compose_vietnamese_vowel(std::u32string_view text) {
    const auto* const last = std::end(vietnamese_vowels);
    auto* vowel = std::find_if(std::begin(vietnamese_vowels), last, [&](const auto& row) {
        return row.forms.find(text.front()) != std::u32string_view::npos;
    });
    if (vowel == last) return {text.front()};

    constexpr char32_t horn = 0x031b, dot_below = 0x0323;
    auto tone = vowel->forms.find(text.front());
    std::uint8_t source_scalars = 1;
    while (source_scalars < text.size()) {
        auto mark = text[source_scalars];
        if (mark == 0x0340 || mark == 0x0341) mark -= 0x0040;
        const auto tone_index = vietnamese_tone_marks.find(mark);
        if (tone_index != std::u32string_view::npos) {
            if (tone) break;
            tone = tone_index + 1;
        } else {
            const bool tone_above = tone && vietnamese_tone_marks[tone - 1] != dot_below;
            if (vowel->shape || (tone_above && mark != horn)) break;
            const auto* shaped = std::find_if(std::begin(vietnamese_vowels), last, [&](const auto& row) {
                return row.base == vowel->base && row.shape == mark;
            });
            if (shaped == last) break;
            vowel = shaped;
        }
        ++source_scalars;
    }
    return {vowel->forms[tone], source_scalars};
}

class LayoutText {
public:
    LayoutText(std::u32string_view text, const std::vector<std::uint32_t>* soft_line_breaks, bool starts_in_paragraph)
        : text_(text), soft_line_breaks_(soft_line_breaks), starts_in_paragraph_(starts_in_paragraph) {}

    char32_t at(std::size_t index) const {
        const auto scalar = text_[index];
        if (scalar == U'\r' && soft_break(index))
            return index + 1 < text_.size() && text_[index + 1] == U'\n' ? U'\r' : U' ';
        if (scalar == U'\n' && (soft_break(index) ||
              (index && text_[index - 1] == U'\r' && soft_break(index - 1)))) return U' ';
        return scalar;
    }

    bool suppressed(std::size_t index) const {
        return text_[index] == U'\r' && index + 1 < text_.size() &&
            text_[index + 1] == U'\n' && soft_break(index);
    }

    bool paragraph_start(std::size_t index) const {
        if (!index) return !starts_in_paragraph_;
        const auto previous = at(index - 1);
        return previous == U'\n' || (previous == U'\r' && !suppressed(index - 1));
    }

private:
    bool soft_break(std::size_t index) const {
        return soft_line_breaks_ && std::binary_search(soft_line_breaks_->begin(), soft_line_breaks_->end(), index);
    }

    std::u32string_view text_;
    const std::vector<std::uint32_t>* soft_line_breaks_;
    bool starts_in_paragraph_;
};

struct MeasuredLine {
    int width = 0, ascender = 0, descender = 0, height = 0, gaps = 0, font_px = 0;
    int trailing_space = 0, trailing_gaps = 0;
    int smallest_gap_px = std::numeric_limits<int>::max();
    int smallest_content_gap_px = std::numeric_limits<int>::max();
    std::size_t content_end = 0;
    bool latin = false, east_asian = false;

    static constexpr int comfortable_expansion_percent = 33;
    static constexpr int maximum_expansion_percent = 100;
    static constexpr int maximum_compression_percent = 20;
    static constexpr int maximum_east_asian_gap_divisor = 4;

    void include(char32_t scalar, std::size_t index, int advance, const Font& font, const GlyphStyle& style,
                 bool gap, int space_width, bool inspect_script) {
        width += advance;
        if (inspect_script) {
            latin = latin || latin_letter(scalar);
            east_asian = east_asian || cjk(scalar);
        }
        if (gap) {
            ++gaps;
            smallest_gap_px = std::min(smallest_gap_px, space_width);
        }
        if (scalar == U' ') {
            trailing_space += advance;
            trailing_gaps += gap;
        } else {
            trailing_space = trailing_gaps = 0;
            content_end = index + 1;
            smallest_content_gap_px = smallest_gap_px;
        }
        const auto metrics = font.metrics();
        ascender = std::max(ascender, metrics.ascender + (style.bold ? 2 : 0));
        descender = std::max(descender, metrics.descender + (style.underline ? 2 : 0));
        height = std::max(height, style.line_height);
        font_px = std::max(font_px, style.font_px);
    }

    int content_gaps() const { return gaps - trailing_gaps; }
    int remaining_width(int column_width) const { return column_width - width + trailing_space; }

    static int gap_budget(int count, int natural_width_px, int percent) {
        return count ? count * (natural_width_px * percent / 100) : 0;
    }

    int content_gap_budget(int percent) const { return gap_budget(content_gaps(), smallest_content_gap_px, percent); }

    int justified_width(int column_width, bool english) const {
        const int available = remaining_width(column_width);
        const int limit = east_asian ? content_gaps() * (font_px / maximum_east_asian_gap_divisor)
                                     : content_gap_budget(maximum_expansion_percent);
        return std::min(english ? available : std::max(0, available), limit);
    }

    int compression_budget(bool add_gap, int space_width) const {
        return gap_budget(gaps + add_gap, add_gap ? std::min(smallest_gap_px, space_width) : smallest_gap_px,
                          maximum_compression_percent);
    }
};

struct LineEnd {
    std::size_t offset = 0;
    MeasuredLine line;
    std::optional<PositionedGlyph> hyphen;
};

}

Font& font_for_slot(Font& body, const AuthorFonts* fonts, std::uint8_t slot) {
    return fonts && slot && slot <= fonts->faces.size() && fonts->faces[slot - 1] ? *fonts->faces[slot - 1] : body;
}

Page layout_page(Font& font, std::u32string_view text, std::size_t start, const LayoutSpec& spec, bool collect,
                 const std::function<bool()>& stop, const StyledLayout* styles, const AuthorFonts* fonts,
                 const std::vector<std::uint32_t>* soft_line_breaks) {
    Page page;
    page.start = page.end = start;
    page.font_px = spec.font_px;
    if (start > text.size() || spec.width <= 0 || spec.width > 4096 || spec.height <= 0 ||
        spec.height > 4096 || spec.top < 0 || spec.top > 4096 || spec.left < 0 || spec.left > 4096 ||
        spec.line_height <= 0 || spec.line_height > 1024 || spec.indent_chars < 0 ||
        spec.indent_chars > 4 || spec.paragraph_gap < 0 || spec.paragraph_gap > 1024 ||
        !font.set_pixel_size(spec.font_px)) {
        page.error = "Invalid page geometry or font"; return page;
    }
    const auto metrics = font.metrics();
    if (!styles && (metrics.ascender + metrics.descender > spec.line_height || spec.line_height > spec.height)) {
        page.error = "Line height cannot contain the complete font line"; return page;
    }
    const auto select_slot = [&](std::uint16_t families, char32_t scalar) -> std::uint8_t {
        for (; fonts && families; families >>= 4) {
            const auto slot = static_cast<std::uint8_t>(families & 15);
            auto& candidate = font_for_slot(font, fonts, slot);
            if (&candidate != &font && candidate.contains(scalar)) return slot;
        }
        return 0;
    };
    const auto prepare_size = [&](Font& face, int font_px) {
        if (face.pixel_size() == font_px || face.set_pixel_size(font_px)) return true;
        page.error = face.error();
        return false;
    };
    const auto glyph_style = [&](std::size_t index) {
        if (styles) return styles->at(index);
        GlyphStyle style{spec.font_px, spec.line_height};
        style.hyphenation = spec.hyphenation;
        style.english = spec.english;
        return style;
    };
    const auto has_vietnamese_mark = [&](std::size_t index, std::size_t limit, char32_t scalar) {
        return scalar >= U'A' && scalar <= 0x1ef9 && index + 1 < limit && possible_vietnamese_mark(text[index + 1]);
    };
    const auto composed_glyph = [&](std::size_t index, std::size_t limit, char32_t scalar, const GlyphStyle& style) {
        auto end = index + 1;
        while (end < limit && end - index < 3 && possible_vietnamese_mark(text[end]) &&
               (!styles || has_same_glyph_style(style, glyph_style(end)))) ++end;
        const auto composed = compose_vietnamese_vowel(text.substr(index, end - index));
        if (composed.source_scalars > 1 &&
            (select_slot(style.font_families, composed.scalar) || font.contains(composed.scalar))) {
            return composed;
        }
        return LayoutGlyph{scalar};
    };
    const LayoutText layout_text(text, spec.txt_reflow ? soft_line_breaks : nullptr, spec.starts_in_paragraph);
    const auto alignment = styles ? styles->align : spec.justify ? TextAlign::Justify : TextAlign::Start;
    const bool inspect_script = alignment == TextAlign::Justify;
    const auto english_justification = [&](const MeasuredLine& candidate) {
        return inspect_script && spec.limit_english_justification && candidate.latin && !candidate.east_asian;
    };
    const auto add_hyphen = [&](LineEnd& candidate, std::size_t source, const GlyphStyle& style) {
        constexpr char32_t hyphen = U'-';
        auto slot = select_slot(style.font_families, hyphen);
        const auto scalar = font_for_slot(font, fonts, slot).contains(hyphen) ? hyphen : U'\u2010';
        if (scalar != hyphen) slot = select_slot(style.font_families, scalar);
        auto& face = font_for_slot(font, fonts, slot);
        if (!prepare_size(face, style.font_px)) return false;
        const int advance = face.advance(scalar);
        if (advance < 0) { page.error = face.error(); return false; }
        const int compression = english_justification(candidate.line) ? candidate.line.compression_budget(false, 0) : 0;
        if (candidate.line.width + advance - spec.width > compression) return false;
        candidate.line.include(scalar, source, advance, face, style, false, 0, inspect_script);
        candidate.hyphen = PositionedGlyph{scalar, source, 0, 0, style.font_px, advance, style.bold,
                                         style.italic, style.underline, slot, true};
        return true;
    };
    const auto automatic_break = [&](std::size_t word_start, std::size_t overflow, const MeasuredLine& before_word,
                                     const GlyphStyle& style, bool leading_gap, int space_width, LineEnd& chosen) {
        constexpr std::size_t max_letters = 63;
        const std::size_t block_start = styles ? styles->block_start : 0;
        std::size_t begin = word_start;
        while (begin > block_start && word_start - begin < max_letters && pattern_letter(text[begin - 1])) --begin;
        if (begin > block_start && extends_pattern_word(text[begin - 1])) return;
        std::size_t finish = overflow;
        while (finish < text.size() && finish - begin < max_letters && pattern_letter(text[finish])) ++finish;
        if (finish == overflow || (finish < text.size() && extends_pattern_word(text[finish]))) return;
        for (std::size_t i = begin; i < finish; ++i) {
            const auto letter_style = glyph_style(i);
            if (letter_style.hidden || letter_style.omitted || letter_style.hyphenation != style.hyphenation ||
                letter_style.english != style.english) return;
        }
        const auto breaks = english_hyphenation_breaks(text.substr(begin, finish - begin), style.english);
        if (!breaks) return;
        if (stop && stop()) { page.error = "Layout cancelled"; return; }
        const bool normal_break = chosen.offset > 0;
        const bool sparse = chosen.line.remaining_width(spec.width) >
            chosen.line.content_gap_budget(MeasuredLine::maximum_expansion_percent);
        MeasuredLine candidate = before_word;
        for (std::size_t i = word_start; i < overflow; ++i) {
            const auto letter_style = glyph_style(i);
            auto& face = font_for_slot(font, fonts, select_slot(letter_style.font_families, text[i]));
            if (!prepare_size(face, letter_style.font_px)) return;
            const int advance = face.advance(text[i]);
            if (advance < 0) { page.error = face.error(); return; }
            candidate.include(text[i], i, advance, face, letter_style, i == word_start && leading_gap,
                              space_width, inspect_script);
            const auto offset = i + 1;
            if (offset <= chosen.offset || offset - word_start < 2 ||
                !(breaks & (std::uint64_t{1} << (offset - begin)))) continue;
            LineEnd hyphenated{offset, candidate, std::nullopt};
            if (add_hyphen(hyphenated, i, letter_style)) {
                const int remaining = hyphenated.line.remaining_width(spec.width);
                const int comfortable = hyphenated.line.content_gap_budget(MeasuredLine::comfortable_expansion_percent);
                const int maximum = hyphenated.line.content_gap_budget(MeasuredLine::maximum_expansion_percent);
                if (!normal_break || remaining <= comfortable || (sparse && remaining <= maximum))
                    chosen = std::move(hyphenated);
            }
            if (!page.error.empty()) return;
        }
    };
    std::size_t cursor = start;
    int top = spec.top;
    const auto none = text.size();
    while (cursor < text.size() && top + (styles ? 1 : spec.line_height) <= spec.top + spec.height) {
        if (stop && stop()) { page.error = "Layout cancelled"; break; }
        const bool paragraph_start = styles ? cursor == styles->block_start : layout_text.paragraph_start(cursor);
        const bool source_indented = text[cursor] == U'\u3000' || text[cursor] == U'\t';
        int indent = 0;
        if (paragraph_start) {
            if (styles) indent = styles->indent_px;
            else if (!source_indented) indent = spec.indent_chars * spec.font_px;
        }
        MeasuredLine line;
        line.width = indent;
        line.height = spec.line_height;
        LineEnd last_break, before_cluster;
        MeasuredLine before_word;
        std::size_t word_start = none;
        bool leading_word_gap = false;
        int preceding_word_space = 0;
        std::size_t indent_end = cursor;
        while (paragraph_start && indent_end < text.size() && (text[indent_end] == U'\u3000' || text[indent_end] == U'\t'))
            ++indent_end;
        std::size_t end = cursor, previous = none;
        std::size_t next_cancel_check = cursor;
        char32_t prior = 0;
        int prior_width = 0;
        bool newline = false, line_has_composed_vowel = false;
        while (end < text.size()) {
            if (end >= next_cancel_check) {
                if (stop && stop()) { page.error = "Layout cancelled"; break; }
                next_cancel_check += 64;
            }
            const auto format = glyph_style(end);
            if (format.omitted || layout_text.suppressed(end)) { ++end; continue; }
            const auto source_scalar = layout_text.at(end);
            if (source_scalar == U'\n' || source_scalar == U'\r') {
                ++end;
                if (source_scalar == U'\r' && end < text.size() && layout_text.at(end) == U'\n') ++end;
                newline = true;
                break;
            }
            LayoutGlyph glyph{source_scalar};
            if (has_vietnamese_mark(end, text.size(), source_scalar)) {
                glyph = composed_glyph(end, text.size(), source_scalar, format);
                line_has_composed_vowel = line_has_composed_vowel || glyph.source_scalars > 1;
            }
            const auto scalar = glyph.scalar;
            const auto next = end + glyph.source_scalars;
            const bool legal_break = previous != none && break_after(prior, scalar);
            if (legal_break) {
                last_break = {end, line, std::nullopt};
            } else if (prior == 0xad && !line.trailing_space &&
                       !glue(scalar) && !closing(scalar) && !continues_grapheme(prior, scalar)) {
                const auto format_before = glyph_style(previous);
                if (!format_before.hidden && format_before.hyphenation != Hyphenation::None && line.content_end > cursor) {
                    LineEnd candidate{end, line, std::nullopt};
                    if (add_hyphen(candidate, previous, format_before)) last_break = std::move(candidate);
                    if (!page.error.empty()) break;
                }
            }
            const bool gap = alignment == TextAlign::Justify && legal_break && previous >= indent_end &&
                justification_gap(prior, scalar);
            const int space_width = prior == U' ' ? prior_width : 0;
            if (format.hyphenation == Hyphenation::Auto && format.english != EnglishHyphenation::None &&
                pattern_letter(scalar) && !pattern_letter(prior)) {
                word_start = end;
                before_word = line;
                leading_word_gap = gap;
                preceding_word_space = space_width;
            }

            if (next < text.size() && (continues_grapheme(scalar, text[next]) || text[next] == 0xad) &&
                (previous == none || !continues_grapheme(prior, scalar)))
                before_cluster = {end, line, std::nullopt};
            if (line_control(scalar)) {
                prior_width = 0;
            } else {
                auto& face = font_for_slot(font, fonts, select_slot(format.font_families, scalar));
                if (!prepare_size(face, format.font_px)) break;
                const int width = face.advance(scalar);
                if (width < 0) { page.error = face.error(); break; }
                const bool can_adjust = inspect_script && (line.latin || latin_letter(scalar)) &&
                    !line.east_asian && !cjk(scalar);
                if (line.width + width > spec.width && (!can_adjust ||
                    (scalar != U' ' && line.width + width - spec.width > line.compression_budget(gap, space_width)))) {
                    const bool poor_justify = english_justification(last_break.line) &&
                        last_break.line.remaining_width(spec.width) >
                            last_break.line.content_gap_budget(MeasuredLine::comfortable_expansion_percent);
                    if (word_start < end && pattern_letter(prior) && pattern_letter(scalar) &&
                        format.hyphenation == Hyphenation::Auto && format.english != EnglishHyphenation::None &&
                        (!last_break.offset || poor_justify)) {
                        automatic_break(word_start, end, before_word, format, leading_word_gap, preceding_word_space, last_break);
                    }
                    if (!last_break.offset && before_cluster.offset > cursor &&
                        (continues_grapheme(prior, scalar) || prior == 0xad))
                        last_break = std::move(before_cluster);
                    if (last_break.offset > cursor) { end = last_break.offset; line = last_break.line; }
                    break;
                }
                line.include(scalar, next - 1, width, face, format, gap, space_width, inspect_script);
                prior_width = width;
            }
            previous = end;
            end = next;
            prior = scalar;
            if (end - cursor > 65536) { page.error = "Too many scalars in one text line"; break; }
        }
        if ((newline || end == text.size()) && line.remaining_width(spec.width) < 0 && last_break.offset > cursor) {
            end = last_break.offset;
            line = last_break.line;
            newline = false;
        }
        if (!page.error.empty() || end == cursor) {
            if (page.error.empty()) page.error = "A glyph does not fit the text column";
            break;
        }
        if (!line.ascender && !line.descender) {
            line.ascender = metrics.ascender;
            line.descender = metrics.descender;
        }
        const int height = std::max(line.height, styles ? line.font_px : line.ascender + line.descender);
        if (top + height > spec.top + spec.height) break;
        const int baseline = top + (height - line.ascender - line.descender) / 2 + line.ascender;
        const int justify_gaps = line.content_gaps();
        const bool justify = alignment == TextAlign::Justify && !newline && end < text.size() && justify_gaps;
        const bool english_line = english_justification(line);
        const int remaining = justify ? line.justified_width(spec.width, english_line)
                                      : std::max(0, spec.width - line.width);
        int x = spec.left + indent;
        if (alignment == TextAlign::Center) x += remaining / 2;
        if (alignment == TextAlign::Right) x += remaining;
        int gaps = 0;
        previous = none;
        prior = 0;
        for (std::size_t i = cursor; collect && i < end; ++i) {
            if (layout_text.suppressed(i)) continue;
            const auto source_scalar = layout_text.at(i);
            if (source_scalar == U'\n' || source_scalar == U'\r') continue;
            const auto format = glyph_style(i);
            if (format.omitted) continue;
            if (line_control(source_scalar)) { previous = i; prior = source_scalar; continue; }
            const auto glyph = line_has_composed_vowel && has_vietnamese_mark(i, end, source_scalar) ?
                composed_glyph(i, end, source_scalar, format) : LayoutGlyph{source_scalar};
            const auto scalar = glyph.scalar;
            const auto slot = select_slot(format.font_families, scalar);
            auto& face = font_for_slot(font, fonts, slot);
            if (!prepare_size(face, format.font_px)) break;
            const int advance = face.advance(scalar);
            if (advance < 0) { page.error = face.error(); break; }
            if (justify && i < line.content_end && previous != none && previous >= indent_end &&
                justification_gap(prior, scalar) && break_after(prior, scalar)) {
                const int adjustment = remaining * (gaps + 1) / justify_gaps - remaining * gaps / justify_gaps;
                if (english_line && prior == U' ' && !page.glyphs.empty() && page.glyphs.back().index == previous)
                    page.glyphs.back().advance += adjustment;
                x += adjustment;
                ++gaps;
            }
            if (scalar == U' ' && i >= line.content_end && english_line && x + advance > spec.left + spec.width)
                break;
            previous = i;
            prior = scalar;
            if (!format.hidden)
                page.glyphs.push_back({scalar, i, x, baseline, format.font_px, advance, format.bold,
                                      format.italic, format.underline, slot, false, glyph.source_scalars});
            x += advance;
            i += glyph.source_scalars - 1;
        }
        if (!page.error.empty()) break;
        if (collect) {
            if (end < text.size() && end == last_break.offset && last_break.hyphen) {
                auto mark = *last_break.hyphen;
                mark.x = x;
                mark.baseline = baseline;
                page.glyphs.push_back(mark);
            }
            page.lines.push_back({cursor, end, top, baseline, top + height});
        }
        cursor = end;
        top += height + (newline ? spec.paragraph_gap : 0);
    }
    if (!page.error.empty()) { page.lines.clear(); page.glyphs.clear(); return page; }
    page.end = cursor;
    page.next_top = top;
    return page;
}

std::optional<std::size_t> text_hit(const Page& page, int x, int y, bool nearest) {
    if (!page.error.empty()) return std::nullopt;
    for (const auto& image : page.images)
        if (x >= image.x && static_cast<std::int64_t>(x) < static_cast<std::int64_t>(image.x) + image.width &&
            y >= image.y && static_cast<std::int64_t>(y) < static_cast<std::int64_t>(image.y) + image.height) return std::nullopt;
    std::optional<std::size_t> result;
    std::int64_t best_y = 0, best_x = 0;
    for (const auto& line : page.lines) {
        if (!nearest && (y < line.top || y >= line.bottom)) continue;
        const auto dy = std::max<std::int64_t>({0, static_cast<std::int64_t>(line.top) - y,
                                               static_cast<std::int64_t>(y) - line.bottom + 1});
        for (const auto& glyph : page.glyphs) {
            if (glyph.generated || glyph.index < line.start || glyph.index >= line.end || glyph.advance <= 0 ||
                invisible_without_glyph(glyph.scalar) || glyph.scalar == U' ' || glyph.scalar == U'\u00a0' ||
                glyph.scalar == U'\u1680' || (glyph.scalar >= 0x2000 && glyph.scalar <= 0x200a) ||
                glyph.scalar == U'\u2028' || glyph.scalar == U'\u2029' || glyph.scalar == U'\u202f' ||
                glyph.scalar == U'\u205f' || glyph.scalar == U'\u3000' || glyph.scalar == U'\ufffc') continue;
            const auto dx = std::max<std::int64_t>({0, static_cast<std::int64_t>(glyph.x) - x,
                                                   static_cast<std::int64_t>(x) - glyph.x - glyph.advance + 1});
            if (!dy && !dx) return glyph.index;
            if (nearest && (!result || dy < best_y || (dy == best_y && dx < best_x))) {
                result = glyph.index; best_y = dy; best_x = dx;
            }
        }
    }
    return result;
}

std::vector<SelectionBox> selection_boxes(const Page& page, std::size_t begin, std::size_t end) {
    std::vector<SelectionBox> boxes;
    if (!page.error.empty() || begin >= end) return boxes;
    begin = std::max(begin, page.start); end = std::min(end, page.end);
    for (const auto& line : page.lines) {
        if (line.end <= begin || line.start >= end) continue;
        const auto selection_start = std::max(begin, line.start), selection_end = std::min(end, line.end);
        int left = 0, right = 0;
        bool present = false;
        for (const auto& glyph : page.glyphs) {
            if (glyph.generated || glyph.index + glyph.source_scalars <= selection_start || glyph.index >= selection_end ||
                glyph.advance <= 0 || invisible_without_glyph(glyph.scalar) || glyph.scalar == U'\ufffc') continue;
            left = present ? std::min(left, glyph.x) : glyph.x;
            right = std::max(right, glyph.x + glyph.advance);
            present = true;
        }
        if (present) boxes.push_back({left, line.top, right - left, line.bottom - line.top});
    }
    return boxes;
}

bool render_page(Canvas& canvas, Font& font, const Page& page, std::uint8_t gray, const std::function<bool()>& stop,
                 const AuthorFonts* fonts) {
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    PageRenderTiming timing{page.glyphs.size()};
#endif
    const AuthorFontIo input{fonts};
    if (!page.error.empty() || !font.set_pixel_size(page.font_px)) return false;
    for (const auto& glyph : page.glyphs) {
        if (stop && stop()) {
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
            timing.cancelled = true;
#endif
            return false;
        }
        auto& face = font_for_slot(font, fonts, glyph.font_slot);
        if ((glyph.font_slot && &face == &font) ||
            (face.pixel_size() != glyph.font_px && !face.set_pixel_size(glyph.font_px)) ||
            !face.draw(canvas, glyph.scalar, glyph.x, glyph.baseline, gray, glyph.bold, glyph.italic, page.weight_adjustment)) return false;
        if (glyph.underline && glyph.advance > 0)
            canvas.fill_rect(glyph.x, glyph.baseline + 2, glyph.advance, 1, gray);
    }
    const bool rendered = font.pixel_size() == page.font_px || font.set_pixel_size(page.font_px);
#ifdef CONFIG_PICO_PAGE_LEGACY_PERF_LOG
    timing.success = rendered;
#endif
    return rendered;
}

std::u32string decode_utf8(std::string_view text) {
    std::u32string result;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        int count = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 :
                    lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
        char32_t scalar = count == 1 ? lead : count ? lead & ((1 << (7 - count)) - 1) : 0;
        bool valid = count && i + count <= text.size();
        for (int j = 1; valid && j < count; ++j) {
            const auto byte = static_cast<unsigned char>(text[i + j]);
            valid = (byte & 0xc0) == 0x80;
            scalar = (scalar << 6) | (byte & 0x3f);
        }
        valid = valid && !(count == 2 && scalar < 0x80) && !(count == 3 && scalar < 0x800) &&
                !(count == 4 && scalar < 0x10000) && scalar <= 0x10ffff &&
                !(scalar >= 0xd800 && scalar <= 0xdfff);
        result.push_back(valid ? scalar : U'\ufffd');
        i += valid ? count : 1;
    }
    return result;
}

}
