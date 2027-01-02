#pragma once
#include "pico_page/content_failure.h"
#include "pico_page/english_hyphenation.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <deque>
#include <list>
#include <functional>
#include <optional>
#include <memory>

namespace pico_page::graphics {

/** Row-major 4-bit gray pixels: even x in the low nibble, 0 black and 15 white. */
class Canvas {
public:
    explicit Canvas(int width = 684, int height = 1216);
    int width() const { return width_; }
    int height() const { return height_; }
    int stride() const { return (width_ + 1) / 2; }
    std::uint8_t* data() { return pixels_.data(); }
    const std::uint8_t* data() const { return pixels_.data(); }
    const std::vector<std::uint8_t>& pixels() const { return pixels_; }
    void clear(std::uint8_t gray = 15);
    std::uint8_t pixel(int x, int y) const;
    void pixel(int x, int y, std::uint8_t gray);
    void fill_rect(int x, int y, int width, int height, std::uint8_t gray);
    void line(int x0, int y0, int x1, int y1, std::uint8_t gray, int thickness = 1);
private:
    friend class Font;
    void blend_glyph(std::int64_t x, std::int64_t y, unsigned glyph_width, unsigned glyph_height,
                     const std::vector<std::uint8_t>& mask, std::uint8_t gray, bool sparse);
    int width_;
    int height_;
    std::vector<std::uint8_t> pixels_;
};

/**
 * Process-wide choice for dark text drawn afterwards; existing canvases are unchanged. Reduced, the
 * default, snaps edge pixels lighter than gray 9 to gray 9 or white, so gray updates can skip the
 * phases that only those levels need.
 */
enum class TextEdges : std::uint8_t { Reduced, Fine };
void set_text_edges(TextEdges edges);

struct FontMetrics {
    int ascender = 0;
    int descender = 0;  // Positive distance below the baseline.
    int height = 0;
};

/** A single-owner font face; callers serialize sizing, measuring and drawing. */
class Font {
public:
    /** Cache budgets exclude FreeType allocations. Zero budgets are clamped to one. */
    explicit Font(std::size_t glyph_cache_limit_bytes = 1024U * 1024, std::size_t advance_cache_limit = 8192);
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    /** Closes the previous face before attempting to open path; failure does not restore that face. */
    bool open(const std::string& path);
    /** Replaces the previous face; the caller retains immutable font bytes until this face is closed. */
    bool open_memory(const unsigned char* bytes, std::size_t length);
    /** Replaces the current face and retains the reader while open. Return true only after filling the requested range. */
    bool open_stream(std::size_t bytes, std::function<bool(std::size_t, char*, std::size_t)> read);
    bool open_fallback();
    /** Cache validated raw SFNT metrics from a file-backed face if memory permits. Failure preserves normal streaming. */
    bool cache_horizontal_metrics(bool (*memory_available)(std::size_t), const std::function<bool()>& stop);
    /** Cache validated SFNT hmtx and vmtx tables for a long-lived reading font if memory permits. */
    bool cache_reading_tables(bool (*memory_available)(std::size_t), const std::function<bool()>& stop = {});
    void close();
    /** SHA-256 of the compiled fallback font bytes. */
    static const char* fallback_identity();
    /**
     * Sets the pixel height of an open font face.
     * @param pixels Requested height in pixels, from 8 through 256.
     * @return True on success; false for a missing face, invalid size or FreeType failure.
     *         error() describes the failure.
     */
    bool set_pixel_size(int pixels);
    /** Synthetic stroke strength: 0 regular, 1 medium, 2 bold; larger values clamp to 2. Advances are unchanged. */
    void set_synthetic_weight(unsigned strength) { weight_ = strength > 2 ? 2 : strength; }
    bool valid() const;
    bool has_io_error() const;
    bool retryable_glyph_load_failure() const { return retryable_glyph_load_failure_; }
    /** Failure stage, with the native FreeType error and Unicode scalar when available. */
    const std::string& error() const { return error_; }
    int pixel_size() const { return pixel_size_; }
    /** Charged mask bytes include a per-entry allowance for sparse masks, not measured heap usage. */
    std::size_t cached_glyph_bytes() const { return glyph_bytes_; }
    std::size_t cached_glyphs() const { return glyphs_.size(); }
    std::size_t cached_advances() const { return advances_.size(); }
    /** Evicts at most max_entries least-recent glyphs toward target_bytes; existing canvas pixels are unchanged. */
    void trim_glyph_cache(std::size_t target_bytes, std::size_t max_entries = 32);
    bool contains(char32_t scalar) const;
    /** True for a character the face lacks that draws as the placeholder box. */
    bool missing(char32_t scalar) const;
    /** A character the face lacks draws as a hollow box: one em wide for CJK characters, half
     * an em otherwise. Missing characters that have no visible form take no room. */
    int advance(char32_t scalar);
    FontMetrics metrics() const;
    /** Rasterizes into the existing bounded glyph cache without modifying a canvas. */
    bool warm(char32_t scalar, bool bold = false, bool italic = false, int weight_adjustment = 0);
    bool draw(Canvas& canvas, char32_t scalar, int x, int baseline, std::uint8_t gray = 1, bool bold = false,
              bool italic = false, int weight_adjustment = 0);
    /** Rows of drawn coverage for scalar at the current size: above_baseline is the first row's
     * distance above the baseline. False when the glyph cannot be rasterized. */
    bool ink_rows(char32_t scalar, int& above_baseline, int& rows, bool bold = false);
private:
    struct Stream;
    struct FileStream;
    std::unique_ptr<Stream> stream_;
    std::unique_ptr<FileStream> file_stream_;
    void* library_ = nullptr;
    void* face_ = nullptr;
    int pixel_size_ = 0;
    unsigned weight_ = 0;
    bool retryable_glyph_load_failure_ = false;
    std::string error_;
    std::unordered_map<std::uint64_t, int> advances_;
    std::deque<std::uint64_t> advance_order_;
    std::list<std::uint64_t> glyph_order_;
    struct Glyph {
        static constexpr std::size_t sparse_entry_allowance = 128;
        int left = 0, top = 0;
        unsigned width = 0, rows = 0;
        std::vector<std::uint8_t> coverage;
        std::list<std::uint64_t>::iterator age;
        bool sparse = false;
        std::size_t cache_bytes() const { return coverage.size() + (sparse ? sparse_entry_allowance : 0); }
        bool pack_coverage(const std::uint8_t* pixels);
    };
    std::unordered_map<std::uint64_t, Glyph> glyphs_;
    std::size_t glyph_bytes_ = 0;
    const std::size_t glyph_cache_limit_bytes_, advance_cache_limit_;
    struct CharIndexEntry {
        char32_t scalar = 0xffffffffU;
        std::uint32_t glyph_index = 0;
    };
    mutable std::unique_ptr<CharIndexEntry[], decltype(&std::free)> char_index_cache_{nullptr, &std::free};
    std::uint32_t char_index(char32_t scalar) const;
    bool cache_sfnt_tables(const std::uint32_t* wanted_tags, std::size_t wanted_count,
                           unsigned long max_single_bytes, unsigned long max_total_bytes,
                           bool (*memory_available)(std::size_t), const std::function<bool()>& stop);
    std::uint64_t glyph_key_for(char32_t scalar, std::uint32_t glyph_index, bool bold, bool italic,
                                int weight_adjustment) const;
    std::uint64_t glyph_key(char32_t scalar, bool bold, bool italic = false, int weight_adjustment = 0) const;
    const Glyph* warm_glyph(char32_t scalar, bool bold, bool italic, int weight_adjustment);
    bool rasterize(char32_t scalar, std::uint32_t glyph_index, bool bold, bool italic, int weight_adjustment, Glyph& glyph);
    bool placeholder(char32_t scalar, Glyph& glyph);
    bool fail(const char* stage, int native_error = 0, std::optional<char32_t> scalar = std::nullopt);

};

struct AuthorFonts {
    std::vector<std::unique_ptr<Font>> faces;
    std::function<void()> close_input;
    void release_io() const { if (close_input) close_input(); }
    void clear() { faces.clear(); close_input = {}; }
};
/** Borrows the font set and releases its input handle on destruction. */
struct AuthorFontIo {
    const AuthorFonts* fonts;
    ~AuthorFontIo() { if (fonts) fonts->release_io(); }
};
Font& font_for_slot(Font& body, const AuthorFonts* fonts, std::uint8_t slot);

enum class Hyphenation : std::uint8_t { None, Manual, Auto };

struct LayoutSpec {
    int left = 36;
    int top = 64;
    int width = 612;
    int height = 1064;
    int font_px = 38;
    int line_height = 57;
    int indent_chars = 2;
    int paragraph_gap = 0;
    bool justify = false;
    bool original_epub = false;
    bool bleed_to_screen_top = false;
    Hyphenation hyphenation = Hyphenation::Manual;
    EnglishHyphenation english = EnglishHyphenation::None;
    bool limit_english_justification = false;
    bool txt_reflow = false;
    bool starts_in_paragraph = false;
    int original_weight_adjustment = 0;
};

struct PositionedGlyph {
    char32_t scalar;
    std::size_t index;
    int x;
    int baseline;
    int font_px;
    int advance = 0;
    bool bold = false, italic = false, underline = false;
    std::uint8_t font_slot = 0;
    bool generated = false;  // The glyph shares a source index and cannot be selected independently.
    std::uint8_t source_scalars = 1;
};

struct ImageBox {
    std::size_t begin;
    int x, y, width, height;
    std::string resource;
};

struct TextLine {
    std::size_t start;
    std::size_t end;
    int top;
    int baseline;
    int bottom;
};

struct Page {
    std::size_t start = 0;
    std::size_t end = 0;
    int font_px = 0;
    int next_top = 0;
    int weight_adjustment = 0;
    std::vector<TextLine> lines;
    std::vector<PositionedGlyph> glyphs;
    std::vector<ImageBox> images;
    std::string error;
};

struct SelectionBox { int x, y, width, height; };
/** Returns the first source Unicode scalar index of the visible glyph cell. Whitespace,
 * images and margins have no hit. With nearest=true, whitespace and margins
 * snap to the nearest text line and glyph for dragging an existing selection.
 * Geometry is from the already laid-out page; images still have no hit.
 */
std::optional<std::size_t> text_hit(const Page& page, int x, int y, bool nearest = false);
/** One rectangle per selected text line for the scalar range [begin,end).
 * Clips to the current page; does not select images or allocate a pixel buffer.
 */
std::vector<SelectionBox> selection_boxes(const Page& page, std::size_t begin, std::size_t end);

enum class TextAlign { Start, Left, Right, Center, Justify };
struct GlyphStyle {
    int font_px, line_height;
    bool bold = false, italic = false, underline = false, hidden = false, omitted = false;
    std::uint16_t font_families = 0;
    Hyphenation hyphenation = Hyphenation::Manual;
    EnglishHyphenation english = EnglishHyphenation::None;
};
struct StyledLayout {
    std::size_t block_start;
    int indent_px;
    TextAlign align;
    /** Receives an absolute Unicode scalar offset in the input text. */
    std::function<GlyphStyle(std::size_t)> at;
};

/**
 * Layout only the page at a Unicode scalar offset. [start,end) includes consumed
 * paragraph separators. One glyph may represent several consecutive source scalars.
 * A nonempty error leaves end equal to start.
 * collect=false uses identical line breaking without retaining drawing commands. stop is
 * checked between lines and when measurement reaches or crosses each 64-scalar boundary.
 * Cancellation returns "Layout cancelled".
 * soft_line_breaks contains sorted source offsets of TXT line breaks to lay out as spaces.
 * CRLF entries point to the CR. The returned offsets still index the original text.
 */
Page layout_page(Font& font, std::u32string_view text, std::size_t start,
                 const LayoutSpec& spec = {}, bool collect = true,
                 const std::function<bool()>& stop = {}, const StyledLayout* styles = nullptr,
                 const AuthorFonts* fonts = nullptr,
                 const std::vector<std::uint32_t>* soft_line_breaks = nullptr);
/** Cancellation may leave partial pixels; use an unpublished destination when stop is provided. */
bool render_page(Canvas& canvas, Font& font, const Page& page, std::uint8_t gray = 1,
                 const std::function<bool()>& stop = {}, const AuthorFonts* fonts = nullptr);

/** Number of image decode attempts in this process, including failures. */
std::uint64_t image_decode_count();

inline constexpr char kImageCancelled[] = "Image decode cancelled";

/** Decode PNG/JPEG or the first GIF frame centered in the box. Progressive JPEG uses a reduced-detail DC preview.
 * Crop fills the box; otherwise fit the whole image.
 * Validation and decode failures leave the canvas unchanged. Temporary pixels are bounded by
 * the box dimensions; scaling tables hold one 16-bit entry per source column and row.
 * Cancellation is checked between PNG input chunks, JPEG blocks, GIF LZW codes and output rows; it returns
 * false with kImageCancelled and may leave partial pixels after output begins. When stop is
 * provided, use an unpublished destination and discard its contents on cancellation.
 */
/** Optional failure_kind is reset on entry and set at the failure source; success reports None. */
bool render_image(Canvas& canvas, const std::vector<std::uint8_t>& encoded,
                  int x, int y, int width, int height, std::string& error, bool crop = false,
                  const std::function<bool()>& stop = {}, ContentFailureKind* failure_kind = nullptr);

/** Decode a centered, fitted PNG into interleaved 8-bit gray/alpha pairs. Padding is transparent.
 * On failure, clears layer. has_alpha reports transparency in source pixels, excluding padding.
 * Dimensions must be positive, at most 684 x 1216. The result owns no source or canvas references.
 */
bool decode_png_layer(const std::vector<std::uint8_t>& encoded, int width, int height,
                      std::string& layer, bool& has_alpha, std::string& error,
                      const std::function<bool()>& stop = {}, ContentFailureKind* failure_kind = nullptr);

/** Streams a fitted PNG without an encoded-file or full-layer allocation.
 * read supplies exact bounded byte ranges. paint receives final, disjoint destination rectangles
 * and 8-bit gray/alpha; Adam7 preview blocks are excluded. Padding receives no callbacks.
 * painted returns the centered image bounds; has_alpha excludes padding. All callbacks are
 * synchronous. Failure/cancellation may follow paint calls: discard unpublished output.
 */
bool decode_png_stream(std::size_t size,
                       const std::function<bool(std::size_t, char*, std::size_t)>& read,
                       int width, int height,
                       const std::function<void(int, int, int, int, std::uint8_t, std::uint8_t)>& paint,
                       ImageBox& painted, bool& has_alpha, std::string& error,
                       const std::function<bool()>& stop = {}, ContentFailureKind* failure_kind = nullptr);

/** Blend complete rows of a gray/alpha layer into an unpublished canvas. Returns false for
 * invalid dimensions, payload or row bounds without modifying the canvas. Pixels use 0..15 gray.
 */
bool composite_image_layer(Canvas& canvas, std::string_view layer, int first_row, int row_count);

/** Blends row_count gray/alpha rows starting at first_row. Unlike a full layer, rows contains
 * only those rows. Invalid dimensions, payload or bounds leave the canvas unchanged.
 */
bool composite_image_rows(Canvas& canvas, std::string_view rows, int first_row, int row_count);

/**
 * Draws text as a QR code whose dark modules start at (x, y) and span at most size pixels, and clears
 * a four-module quiet zone around them. Uses version 3 to 10 and error correction level M or better.
 * Returns false and leaves the canvas unchanged when the text does not fit or a module would be under 3 pixels.
 */
bool draw_qr(Canvas& canvas, std::string_view text, int x, int y, int size);

/** Invalid UTF-8 sequences become U+FFFD; valid non-BMP characters remain one scalar. */
std::u32string decode_utf8(std::string_view text);

}
