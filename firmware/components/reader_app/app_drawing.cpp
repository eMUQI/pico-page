#include "app_impl.h"

namespace pico_page {

void ReaderApp::Impl::text(const std::string &value, int x, int top, int size, int max_width,
          std::uint8_t gray, bool bold) {
    text(ui, value, x, top, size, max_width, gray, bold);
}

void ReaderApp::Impl::text(graphics::Font& font, const std::string& value, int x, int top, int size,
          int max_width, std::uint8_t gray, bool bold) {
    const FontSizeRestore restore(font, &font == &body);
    if (!font.set_pixel_size(size))
        return;
    const int baseline = top + font.metrics().ascender;
    const auto scalars = decode_utf8(value);
    std::vector<int> widths;
    int total = 0;
    for (auto scalar : scalars) {
        const int width = font.advance(scalar);
        widths.push_back(width);
        total += width;
    }
    const int ellipsis = font.advance(U'…');
    const bool clipped = total > max_width;
    int used = 0;
    for (std::size_t i = 0; i < scalars.size(); ++i) {
        if (used + widths[i] > (clipped ? max_width - ellipsis : max_width)) {
            font.draw(canvas, U'…', x + used, baseline, gray, bold);
            break;
        }
        font.draw(canvas, scalars[i], x + used, baseline, gray, bold);
        used += widths[i];
    }
}

int ReaderApp::Impl::wrapped(graphics::Font& font, const std::string &value, int x, int top, int width, int size,
                             bool draw, std::uint8_t gray, int line_height, bool break_at_pauses) {
    const FontSizeRestore restore(font, &font == &body);
    if (!font.set_pixel_size(size)) return 0;
    const auto metrics = font.metrics();
    const int natural = metrics.ascender + metrics.descender;
    const int line = line_height ? line_height : natural + 2;
    const int ascender = metrics.ascender + (line_height ? (line - natural) / 2 : 0);
    const auto scalars = decode_utf8(value);
    const std::size_t count = scalars.size();
    if (!count) return line;
    std::vector<int> advances(count);
    for (std::size_t i = 0; i < count; ++i) advances[i] = font.advance(scalars[i]);
    const auto one_of = [](std::u32string_view set, char32_t scalar) { return set.find(scalar) != std::u32string_view::npos; };
    const auto hangs = [&](std::size_t i) { return one_of(U"，。、；：！？）」』”’》", scalars[i]); };
    const auto breakable = [&](std::size_t end) {
        return end == count || (!hangs(end) && !one_of(U"（「『《“‘", scalars[end - 1]) &&
                                !(word_scalar(scalars[end - 1]) && word_scalar(scalars[end])));
    };
    const auto pause_after = [&](std::size_t end) {
        if (!break_at_pauses) return 0;
        const char32_t last = scalars[end - 1], spaced = last == U' ' && end > 1 ? scalars[end - 2] : U' ';
        if (one_of(U"。！？", last) || one_of(U".!?", spaced)) return 3;
        return one_of(U"，；：", last) || one_of(U",;:", spaced) ? 2 : 0;
    };

    struct Tail { int rows, evenness; std::size_t next; };
    std::vector<Tail> tails(count + 1, Tail{0, 0, count});
    for (std::size_t begin = count; begin-- > 0;) {
        Tail chosen{0, 0, count};
        int used = 0;
        std::size_t end = begin;
        while (end < count) {
            const int advance = begin && !used && scalars[end] == U' ' ? 0 : advances[end];
            if (used && used + advance > width && !hangs(end)) break;
            used += advance;
            if (!breakable(++end)) continue;
            const bool stub = end == count ? begin && used < 4 * size : used < width / 4;
            const Tail option{tails[end].rows + 1,
                              tails[end].evenness + (end < count ? pause_after(end) : 0) - (stub ? 3 : 0), end};
            if (!chosen.rows || option.rows < chosen.rows || (option.rows == chosen.rows && option.evenness >= chosen.evenness))
                chosen = option;
        }
        tails[begin] = chosen.rows ? chosen : Tail{tails[end].rows + 1, tails[end].evenness, end};
    }

    if (draw)
        for (std::size_t begin = 0, row = 0; begin < count; begin = tails[begin].next, ++row) {
            int used = 0;
            for (std::size_t i = begin; i < tails[begin].next; ++i) {
                if (row && !used && scalars[i] == U' ') continue;
                font.draw(canvas, scalars[i], x + used, top + static_cast<int>(row) * line + ascender, gray);
                used += advances[i];
            }
        }
    return tails[0].rows * line;
}

int ReaderApp::Impl::title_lines(const std::string &value, int x, int y, int width, int size, bool bold, int max_rows,
                std::uint8_t gray, bool draw, bool centered) {
    return title_lines(ui, value, x, y, width, size, bold, max_rows, gray, draw, centered);
}

int ReaderApp::Impl::title_lines(graphics::Font& font, const std::string &value, int x, int y, int width, int size,
                                bool bold, int max_rows, std::uint8_t gray, bool draw, bool centered) {
    const FontSizeRestore restore(font, &font == &body);
    if (!font.set_pixel_size(size)) return 0;
    const auto metrics = font.metrics();
    const int line_height = &font == &ui ? size + 8 : std::max(size + 8, metrics.ascender + metrics.descender);
    const auto scalars = decode_utf8(value);
    const auto closing = [](char32_t c) {
        return std::u32string_view(U"，。！？、：；）】》」』〉’”﹐﹑﹒﹔﹕﹖﹗﹚﹜﹞｡､｣,.!?;:)]}»").find(c) != std::u32string_view::npos;
    };
    std::size_t begin = 0;
    int rows = 0;
    for (; begin < scalars.size() && rows < max_rows; ++rows) {
        std::size_t end = begin;
        int used = 0;
        while (end < scalars.size()) {
            const int advance = font.advance(scalars[end]), run = run_width(font, scalars, end);
            if (end > begin && (used + advance > width ||
                (rows + 1 < max_rows && run <= width && used + run > width))) break;
            if (used + advance > width) break;
            used += advance;
            ++end;
        }
        const bool ellipsis = rows + 1 == max_rows && end < scalars.size();
        if (ellipsis) {
            const int mark = font.advance(U'…');
            while (end > begin && used + mark > width) used -= font.advance(scalars[--end]);
        } else if (end < scalars.size()) {
            while (end > begin + 1 && closing(scalars[end])) --end;
        }
        int row_width = ellipsis ? font.advance(U'…') : 0;
        if (centered) for (auto i = begin; i < end; ++i) row_width += font.advance(scalars[i]);
        int offset = centered ? std::max(0, (width - row_width) / 2) : 0;
        const int baseline = y + metrics.ascender + rows * line_height;
        for (auto i = begin; i < end; ++i) {
            if (draw) font.draw(canvas, scalars[i], x + offset, baseline, gray, bold);
            offset += font.advance(scalars[i]);
        }
        if (ellipsis && draw) font.draw(canvas, U'…', x + offset, baseline, gray, bold);
        if (ellipsis || end == begin) { ++rows; break; }
        begin = end;
    }
    return rows ? metrics.ascender + metrics.descender + (rows - 1) * line_height : 0;
}

std::pair<std::uint64_t, std::uint64_t> ReaderApp::Impl::estimated_position(std::size_t index, const sync::PartPosition &at) const {
    const auto &spine = document.spine();
    const std::uint64_t size = at.part_scalars, end = std::min(at.offset, at.part_scalars);
    std::uint64_t read = 0, total = 0;
    for (std::size_t i = 0; i < spine.size(); ++i) {
        if (!spine[i].linear) continue;
        total += spine[i].bytes;
        if (i < index) read += spine[i].bytes;
        else if (i == index && size) {
            if (txt_name(book_path)) {
                const auto &offsets = document.metadata().txt_offsets;
                std::uint64_t begin = static_cast<std::uint64_t>(at.part) * kTxtPartBytes, span = kTxtPartBytes;
                if (at.part + 1 < offsets.size()) {
                    begin = offsets[at.part];
                    span = offsets[at.part + 1] - begin;
                }
                begin = std::min<std::uint64_t>(begin, spine[i].bytes);
                span = std::min<std::uint64_t>(span, spine[i].bytes - begin);
                read += begin + span * end / size;
                continue;
            }
            const std::uint64_t parts = at.part + (at.last_part ? 1 : 2);
            const std::uint64_t within = at.part * size + end;
            read += spine[i].bytes * within / (parts * size);
        }
    }
    return {read, total};
}

void ReaderApp::Impl::shade(int x, int y, float coverage, std::uint8_t gray) {
    if (coverage <= 0 || x < 0 || y < 0 || x >= canvas.width() || y >= canvas.height()) return;
    const float under = canvas.pixel(x, y), over = std::min(coverage, 1.f);
    canvas.pixel(x, y, static_cast<std::uint8_t>(under + (gray - under) * over + .5f));
}

void ReaderApp::Impl::stroke(std::initializer_list<std::pair<float, float>> points, float weight, std::uint8_t gray) {
    if (points.size() < 2) return;
    float left = 1e6f, top = 1e6f, right = -1e6f, bottom = -1e6f;
    for (const auto& [x, y] : points) {
        left = std::min(left, x); right = std::max(right, x);
        top = std::min(top, y); bottom = std::max(bottom, y);
    }
    const int margin = static_cast<int>(weight / 2) + 2;
    for (int row = static_cast<int>(top) - margin; row <= static_cast<int>(bottom) + margin; ++row)
        for (int column = static_cast<int>(left) - margin; column <= static_cast<int>(right) + margin; ++column) {
            const float px = column + .5f, py = row + .5f;
            float nearest = 1e6f;
            for (auto from = points.begin(), to = from + 1; to != points.end(); ++from, ++to) {
                const float dx = to->first - from->first, dy = to->second - from->second;
                const float length = dx * dx + dy * dy;
                const float along = length > 0
                    ? std::clamp(((px - from->first) * dx + (py - from->second) * dy) / length, 0.f, 1.f) : 0.f;
                nearest = std::min(nearest, std::hypot(px - from->first - along * dx, py - from->second - along * dy));
            }
            shade(column, row, weight / 2 + .5f - nearest, gray);
        }
}

void ReaderApp::Impl::ring(float center_x, float center_y, float radius, float weight, std::uint8_t gray) {
    const int reach = static_cast<int>(radius + weight) + 1;
    for (int row = static_cast<int>(center_y) - reach; row <= static_cast<int>(center_y) + reach; ++row)
        for (int column = static_cast<int>(center_x) - reach; column <= static_cast<int>(center_x) + reach; ++column)
            shade(column, row, weight / 2 + .5f -
                  std::abs(std::hypot(column + .5f - center_x, row + .5f - center_y) - radius), gray);
}

void ReaderApp::Impl::disc(float center_x, float center_y, float radius, std::uint8_t gray) {
    const int reach = static_cast<int>(radius) + 2;
    for (int row = static_cast<int>(center_y) - reach; row <= static_cast<int>(center_y) + reach; ++row)
        for (int column = static_cast<int>(center_x) - reach; column <= static_cast<int>(center_x) + reach; ++column)
            shade(column, row, radius + .5f - std::hypot(column + .5f - center_x, row + .5f - center_y), gray);
}

void ReaderApp::Impl::chevron(int x, int middle, bool forward, std::uint8_t gray) {
    const float tip = forward ? 10.f : 2.f, tail = forward ? 2.f : 10.f;
    stroke({{x + tail, middle - 9.f}, {x + tip, static_cast<float>(middle)}, {x + tail, middle + 9.f}}, 2.5f, gray);
}

void ReaderApp::Impl::radio_mark(int x, int middle, bool selected, std::uint8_t gray) {
    ring(x + 16.f, middle, 14.5f, 2.5f, gray);
    if (selected) disc(x + 16.f, middle, 8.f, gray);
}

void ReaderApp::Impl::check_mark(int x, int middle, bool checked) {
    const int top = middle - 16;
    outline(x, top, 32, 32);
    if (checked) stroke({{x + 8.f, top + 16.5f}, {x + 14.f, top + 22.5f}, {x + 25.f, top + 9.5f}}, 3.5f);
}

void ReaderApp::Impl::toggle_mark(int x, int middle, bool on) {
    constexpr float radius = 16.5f, half_span = 16.f, weight = 2.5f;
    const float center_x = x + 34.f;
    for (int row = middle - 19; row <= middle + 19; ++row)
        for (int column = x - 1; column <= x + 69; ++column) {
            const float dx = std::max(std::abs(column + .5f - center_x) - half_span, 0.f);
            shade(column, row, weight / 2 + .5f - std::abs(std::hypot(dx, row + .5f - middle) - radius), 1);
        }
    if (on) disc(x + 50.f, middle, 10.f);
    else ring(x + 18.f, middle, 9.f);
}

void ReaderApp::Impl::current_mark(int middle, int x) {
    disc(x + 5.f, middle, 5.f);
}

void ReaderApp::Impl::folder_icon(int x, int y, int width, int height, std::uint8_t gray) {
    const float left = x + 2.f, right = x + width - 2.f, top = y + 2.f, bottom = y + height - 2.f;
    const float tab = left + (right - left) * .36f, shoulder = tab + 5.f, step = top + 5.f;
    stroke({{left, top}, {tab, top}, {shoulder, step}, {right, step}, {right, bottom}, {left, bottom}, {left, top}}, 2.5f, gray);
}

static std::string main_title(const std::string& name) {
    constexpr std::string_view opening = "《", closing = "》";
    auto title = name.compare(0, opening.size(), opening) != 0 ? name :
        name.substr(opening.size(), name.find(closing) - opening.size());
    for (const char* separator : {" - ", "：", ": ", "（", " (", "【"}) {
        const auto end = title.find(separator);
        if (end != std::string::npos && end) title.resize(end);
    }
    return title;
}

void ReaderApp::Impl::title_cover(const std::string& name, const std::string& author, int x, int y, int width, int height) {
    const auto title = main_title(name);
    auto& font = library_text_font();
    canvas.fill_rect(x, y, width, height, 15);
    outline(x, y, width, height);
    if (width <= kRowCoverWidth) {
        std::size_t initial_bytes = title.empty() ? 0 : 1;
        while (initial_bytes < title.size() && (static_cast<unsigned char>(title[initial_bytes]) & 0xc0) == 0x80) ++initial_bytes;
        label_center(font, title.substr(0, initial_bytes), x, y + (height - 40) / 2, width, 32);
        return;
    }
    const bool full_screen = width > kCardCoverWidth;
    const int inset = width / 10, title_size = full_screen ? 60 : 28, author_size = full_screen ? 28 : 20;
    title_lines(font, title, x + inset, y + inset, width - 2 * inset, title_size, true, 4);
    label(font, author, x + inset, y + height - inset - author_size - 6, author_size, width - 2 * inset, muted);
}

int ReaderApp::Impl::headline(const std::string& value, int y, graphics::Font* font, bool draw, int max_rows) {
    auto& face = font ? *font : ui;
    const int size = text_width(face, value, 44) > 2 * page_width ? 32 : 44, line = size + 12;
    const FontSizeRestore restore(face, &face == &body);
    if (!face.set_pixel_size(size)) return y;
    const int height = title_lines(face, value, page_left, y, page_width, size, true, max_rows, 1, false);
    const int natural = face.metrics().ascender + face.metrics().descender;
    const int pitch = &face == &ui ? size + 8 : std::max(size + 8, natural);
    const int lines = 1 + (height - natural) / std::max(1, pitch);
    if (draw) title_lines(face, value, page_left, y + (line - natural) / 2, page_width, size, true, max_rows);
    return y + line + (lines - 1) * pitch;
}

int ReaderApp::Impl::quantity(const std::string& value, int x, int y, int size, int width, bool bold, bool draw) {
    const auto figure = [](char c) { return (c >= '0' && c <= '9') || c == '.' || c == ':'; };
    const int unit_size = size == figure_size ? 28 : 20;
    struct Run { std::string text; int size, gap; };
    std::vector<Run> runs;
    int used = 0;
    for (std::size_t begin = 0, end; begin < value.size(); begin = end) {
        const bool digits = figure(value[begin]);
        end = begin + 1;
        while (end < value.size() && figure(value[end]) == digits) ++end;
        const int gap = !begin ? 0 : digits ? size / 5 : value[begin] == ' ' ? 0 : size / 15;
        runs.push_back({value.substr(begin, end - begin), digits ? size : unit_size, gap});
        used += gap + text_width(runs.back().text, runs.back().size);
    }
    if (value.empty() || !figure(value.front()) || used > width) {
        const int plain_size = size == figure_size && text_width(value, 44) <= width ? 44 : 28;
        if (draw) label(value, x, y + (size - plain_size) / 2, plain_size, width, 1, bold);
        return std::min(text_width(value, plain_size), width);
    }
    if (!draw || !ui.set_pixel_size(size)) return used;
    const int baseline = top_for_middle(ui, size, y + (size + 8) / 2, bold) + ui.metrics().ascender;
    for (const auto& run : runs) {
        if (!ui.set_pixel_size(run.size)) return used;
        text(run.text, x + run.gap, baseline - ui.metrics().ascender, run.size, width, 1, bold && run.size == size);
        x += run.gap + text_width(run.text, run.size);
    }
    return used;
}

int ReaderApp::Impl::subject(const std::string& context, const std::string& value) {
    label(context, page_left, 140, 24, page_width, muted);
    label(value, page_left, 176, text_width(value, 44) > page_width ? 32 : 44, page_width, 1, true);
    return 228;
}

void ReaderApp::Impl::subject_quantity(const std::string& context, const std::string& value) {
    label(context, page_left, 140, 24, page_width, muted);
    quantity(value, page_left, 172, figure_size, page_width);
}

void ReaderApp::Impl::header(const std::string &title, int back, const std::string &parent, int right_edge,
                             graphics::Font* title_font, graphics::Font* parent_font) {
    canvas.fill_rect(0, 0, 684, 104, 15);
    auto& face = title_font ? *title_font : ui;
    int left = page_left;
    if (back) {
        const std::string name = parent.empty() ? tr("书库") : parent;
        auto& font = parent_font ? *parent_font : ui;
        const int name_width = text_width(font, name, 28);
        chevron(page_left, 52, false);
        left = page_left + 48;
        if (left - 24 + name_width + 36 + text_width(face, title, 32) <= right_edge) {
            label(font, name, page_left + 24, 34, 28, name_width);
            left = page_left + 24 + name_width + 36;
        }
        hits.push_back({0, 0, left - 12, 104, back});
    }
    label(face, title, left, 32, 32, right_edge - left, 1, true);
    rule(102, 1, 0, 684);
}

int ReaderApp::Impl::header_action(int id, const std::string& title, int right) {
    const int width = text_width(title, 28), left = right - width;
    label(title, left, 34, 28, width);
    const int hit_right = right >= page_right ? 684 : right + 18;
    hits.push_back({left - 18, 0, hit_right - left + 18, 104, id});
    return left - 36;
}

int ReaderApp::Impl::footer_bar(const std::string& message, std::size_t index, std::size_t total, bool device_status) {
    if (message.empty()) {
        if (total > 1)
            page_controls(index ? tr("上一屏") : "", std::to_string(index + 1) + " / " + std::to_string(total),
                          index + 1 < total ? tr("下一屏") : "", device_status);
        else if (device_status) page_controls("", "", "", true);
        return footer_zone;
    }
    const int zone = uncut_top(footer_zone), text_top = bottom_bar_text_top(zone);
    canvas.fill_rect(0, zone, 684, 1216 - zone, 15);
    rule(zone, 1, 0, 684);
    hits.erase(std::remove_if(hits.begin(), hits.end(), [&](const Hit& hit) {
        return hit.y > zone && hit.y < footer_hit_top;
    }), hits.end());
    int right = page_right;
    if (total > 1) {
        const auto position = std::to_string(index + 1) + " / " + std::to_string(total);
        const int middle = text_top + 16, position_width = text_width(position, 24);
        const int previous_left = page_right - position_width - 120;
        label_center(position, previous_left + 60, text_top, position_width, 24);
        if (index) {
            chevron(previous_left + 24, middle, false);
            hits.push_back({previous_left - 12, footer_hit_top, 72, 1216 - footer_hit_top, Prev});
        }
        if (index + 1 < total) {
            chevron(page_right - 36, middle);
            hits.push_back({page_right - 60, footer_hit_top, 96, 1216 - footer_hit_top, Next});
        }
        right = previous_left - 16;
    }
    const int width = right - page_left;
    if (text_width(message, 24) <= width) label(message, page_left, text_top, 24, width);
    else {
        const int height = title_lines(message, page_left, 0, width, 20, false, 2, 1, false);
        title_lines(message, page_left, zone + 2 + (bottom_bar_visual_end - zone - 2 - height) / 2, width, 20);
    }
    return zone;
}

int ReaderApp::Impl::uncut_top(int top) const {
    constexpr int row_padding = 16, tallest_control = 160;
    int uncut = top;
    for (const auto& hit : hits)
        if (hit.y < footer_hit_top && hit.y < top && hit.y + hit.h > top + row_padding && hit.h <= tallest_control)
            uncut = std::min(uncut, hit.y - 2);
    if (view == View::Reading && settings.fullscreen_reading)
        for (const auto& line : page.lines)
            if (line.top < top && line.bottom > top) uncut = std::min(uncut, line.top - 2);
    return uncut;
}

void ReaderApp::Impl::page_controls(const std::string& previous, const std::string& middle, const std::string& next,
                                    bool device_status) {
    canvas.fill_rect(0, footer_zone, 684, 1216 - footer_zone, 15);
    rule(footer_zone, 1, 0, 684);
    constexpr int text_top = bottom_bar_text_top(footer_zone), center_line = text_top + 16, hit_height = 1216 - footer_hit_top;
    label_center(middle, 242, text_top, 200, 24);
    if (device_status) {
        constexpr int center = 342, chevron_gap = 64;
        label(reading_footer::clock(std::time(nullptr), settings.timezone_offset_minutes), page_left, text_top, 24, 80);
        draw_battery_icon(page_right - battery_width, center_line, 1);
        if (!previous.empty()) {
            chevron(center - chevron_gap - 12, center_line, false);
            hits.push_back({0, footer_hit_top, center, hit_height, Prev});
        }
        if (!next.empty()) {
            chevron(center + chevron_gap, center_line);
            hits.push_back({center, footer_hit_top, center, hit_height, Next});
        }
        return;
    }
    constexpr int turn_width = 180;
    if (!previous.empty()) {
        chevron(page_left, center_line, false);
        label(previous, page_left + 24, text_top, 24, turn_width);
        hits.push_back({0, footer_hit_top, 266, hit_height, Prev});
    }
    if (!next.empty()) {
        chevron(page_right - 12, center_line);
        label_right(next, page_right - 24, text_top, 24, turn_width);
        hits.push_back({418, footer_hit_top, 266, hit_height, Next});
    }
}

int ReaderApp::Impl::rows(int y, const std::vector<Row>& items, int height) {
    for (const auto& item : items) {
        const int top = y, middle = y + height / 2;
        const bool opens = item.id && item.enabled && item.trail == Row::Trail::Chevron;
        const std::uint8_t ink = item.enabled ? 1 : unavailable, secondary = item.enabled ? muted : unavailable;
        int right = page_right;
        if (item.trail == Row::Trail::On || item.trail == Row::Trail::Off) {
            toggle_mark(right - 68, middle, item.trail == Row::Trail::On);
            right -= 68 + 24;
        } else if (opens) {
            chevron(right - 12, middle);
            right -= 28;
        }
        if (!item.command.empty())
            right -= label_right(item.command, right, middle - 16, 24, 160, item.id ? 1 : unavailable) + 24;
        if (!item.value.empty()) {
            const int value_limit = item.description.empty()
                ? std::max(180, right - page_left - 24 - std::min(text_width(item.title, 28), 380)) : 260;
            right -= label_right(item.value, right, middle - 16, 24, value_limit, secondary) + 24;
        }
        const int width = right - page_left;
        auto& font = item.book_font ? library_text_font() : ui;
        if (!item.description.empty()) {
            const bool two_rows = text_width(item.description, 24) > width && height >= 120;
            const int content_top = middle - (two_rows ? 54 : 38);
            label(font, item.title, page_left, content_top, 28, width, ink);
            if (two_rows) title_lines(item.description, page_left, content_top + 38, width, 24, false, 2, secondary);
            else label(item.description, page_left, content_top + 40, 24, width, secondary);
        } else if (text_width(font, item.title, 28) > width) {
            const int text_height = title_lines(font, item.title, page_left, 0, width, 28, false, 2, ink, false);
            title_lines(font, item.title, page_left, middle - text_height / 2, width, 28, false, 2, ink);
        } else label(font, item.title, page_left, middle - 18, 28, width, ink);
        y += height;
        if (&item != &items.back()) rule(y - 2);
        if (item.id && item.enabled) hits.push_back({0, top, 684, height, item.id});
    }
    return y;
}

void ReaderApp::Impl::radio(int id, const std::string& title, int x, int y, int width, int height, bool selected,
                            const std::string& description, bool book_font) {
    const int middle = y + height / 2, text_left = x + 52, text_width_limit = width - 52;
    const std::uint8_t ink = id ? 1 : unavailable;
    radio_mark(x, middle, selected, ink);
    auto& font = book_font ? library_text_font() : ui;
    if (description.empty()) label(font, title, text_left, middle - 18, 28, text_width_limit, ink);
    else {
        label(font, title, text_left, middle - 35, 28, text_width_limit, ink);
        label(description, text_left, middle + 2, 24, text_width_limit, id ? muted : unavailable);
    }
    if (id) hits.push_back({x == page_left ? 0 : x - 12, y, x == page_left && width == page_width ? 684 : width + 24, height, id});
}

int ReaderApp::Impl::choices(int y, const std::vector<Choice>& items, int height) {
    for (const auto& item : items) {
        radio(item.id, item.title, page_left, y, page_width, height, item.selected, item.description, item.book_font);
        y += height;
        if (&item != &items.back()) rule(y - 2);
    }
    return y;
}

void ReaderApp::Impl::strip(int y, int height, const std::string& caption, const std::vector<Tab>& right, int gap) {
    rule(y + height - 2);
    const int text_top = y + (height - 34) / 2;
    int edge = page_right;
    for (auto item = right.rbegin(); item != right.rend(); ++item) {
        const int width = text_width(item->title, 24), left = edge - width;
        label(item->title, left, text_top, 24, width + 2, 1, item->selected);
        if (item->selected) rule(y + height - 2, 1, left, width);
        if (item->id) {
            const int hit_left = left - gap / 2, hit_right = item == right.rbegin() ? 684 : edge + gap / 2;
            hits.push_back({hit_left, y, hit_right - hit_left, height, item->id});
        }
        edge = left - gap;
    }
    if (edge > page_left + 60) label(caption, page_left, text_top, 24, edge - page_left, muted);
}

void ReaderApp::Impl::tab_strip(const std::vector<Tab>& left, const Tab& action) {
    constexpr int y = panel_top + 2, height = 84, gap = 48;
    rule(y + height - 2);
    int x = page_left;
    for (const auto& item : left) {
        const int width = text_width(item.title, 28);
        label(item.title, x, y + 23, 28, width + 4, 1, item.selected);
        if (item.selected) rule(y + height - 2, 1, x, width);
        if (item.id)
            hits.push_back({x == page_left ? 0 : x - gap / 2, y, width + gap / 2 + (x == page_left ? page_left : gap / 2),
                            height, item.id});
        x += width + gap;
    }
    if (!action.id) return;
    const int width = text_width(action.title, 24), start = page_right - 28 - width;
    label(action.title, start, y + 25, 24, width);
    chevron(page_right - 12, y + 41);
    hits.push_back({start - 24, y, 684 - start + 24, height, action.id});
}

void ReaderApp::Impl::panel_title(const std::string& parent, const std::string& title, const std::string& status, int back_id) {
    constexpr int y = panel_top + 2, height = 84;
    rule(y + height - 2);
    chevron(page_left, y + 41, false);
    const int parent_width = text_width(parent, 24);
    label(parent, page_left + 24, y + 25, 24, parent_width);
    const int title_left = page_left + 24 + parent_width + 32;
    hits.push_back({0, y, title_left - 8, height, back_id});
    const int status_width = status.empty() ? 0 : label_right(status, page_right, y + 25, 24, 240, muted) + 16;
    label(title, title_left, y + 23, 28, page_right - status_width - title_left, 1, true);
}

void ReaderApp::Impl::step_glyph(bool plus, int center_x, int middle, bool enabled) {
    const std::uint8_t gray = enabled ? 1 : 10;
    canvas.fill_rect(center_x - 12, middle - 1, 24, 3, gray);
    if (plus) canvas.fill_rect(center_x - 1, middle - 12, 3, 24, gray);
}

void ReaderApp::Impl::progress_bar(int x, int y, int width, int percent) {
    canvas.fill_rect(x, y, width, 4, 13);
    canvas.fill_rect(x, y, width * std::clamp(percent, 0, 100) / 100, 4, 1);
}

void ReaderApp::Impl::action(const ActionButton& only, int y) {
    if (only.enabled) button(only.id, only.label, page_left, y, page_width, action_height);
    else disabled_button(only.label, page_left, y, page_width, action_height);
}

void ReaderApp::Impl::actions(const ActionButton& left, const ActionButton& right, Emphasis emphasis, int y) {
    const auto draw = [&](const ActionButton& item, int x, bool filled) {
        if (item.enabled) button(item.id, item.label, x, y, column_width, action_height, filled);
        else disabled_button(item.label, x, y, column_width, action_height);
    };
    draw(left, page_left, emphasis == Emphasis::Left);
    draw(right, second_column, emphasis == Emphasis::Right);
}

void ReaderApp::Impl::clear_below(int top) {
    constexpr int search_rows = 140;
    int cut = top - strip_gap;
    const int stride = canvas.stride();
    while (cut > 0 && top - cut < search_rows) {
        const auto* row = canvas.data() + static_cast<std::size_t>(stride) * (cut - 1);
        if (std::all_of(row, row + stride, [](std::uint8_t byte) { return byte == 0xff; })) break;
        --cut;
    }
    if (top - cut >= search_rows) cut = top;
    canvas.fill_rect(0, cut, 684, 1216 - cut, 15);
}

int ReaderApp::Impl::sheet(const std::string& title, const std::vector<std::string>& body_text, const std::string& detail,
                           int extra_height, const std::string& book_names) {
    const auto lay_out = [&](int y, bool draw) {
        y = headline(title, y, nullptr, draw) + 20;
        if (!book_names.empty())
            y += wrapped(library_text_font(), book_names, page_left, y, page_width, 28, draw, 1, 44) + 12;
        for (const auto& value : body_text) y += paragraph(value, y, 28, 1, page_left, page_width, draw) + 12;
        if (!detail.empty()) y += paragraph(detail, y, 24, muted, page_left, page_width, draw) + 12;
        return y;
    };
    const int top = std::min(752, action_top - 24 - extra_height - lay_out(0, false) - 36);
    clear_below(top);
    rule(top, 1, 0, 684);
    hits.clear();
    return lay_out(top + 36, true);
}

void ReaderApp::Impl::reading_header(bool panel) {
    canvas.fill_rect(0, 0, 684, 104, 15);
    const std::string back_label = panel ? tr("正文") : tr("书库");
    const int back_width = text_width(back_label, 28), chapter_left = page_left + 24 + back_width + 36;
    chevron(page_left, 52, false);
    label(back_label, page_left + 24, 34, 28, back_width);
    hits.push_back({0, 0, chapter_left - 12, 104, panel ? Back : Library});
    const auto bookmark_count = page_bookmarks().size();
    const auto bookmark_label = bookmark_count > 1
        ? trf("删 {count} 个", {{"count", std::to_string(bookmark_count)}})
        : (bookmark_count ? tr("删书签") : tr("加书签"));
    const int bookmark_width = std::min(text_width(bookmark_label, 20), 104);
    const int bookmark_left = page_right - bookmark_width;
    bookmark_ribbon(bookmark_left + bookmark_width / 2, 17, 34, bookmark_count != 0);
    label(bookmark_label, bookmark_left, 57, 20, bookmark_width);
    hits.push_back({bookmark_left - 18, 0, 684 - bookmark_left + 18, 104, BookmarkToggle});
    const auto clock = reading_footer::clock(std::time(nullptr), settings.timezone_offset_minutes);
    const bool battery_shown = battery_charging || battery_percent;
    const int status_width = std::max(text_width(clock, 24), battery_shown ? battery_width : 0);
    const int status_left = bookmark_left - 36 - status_width;
    label_center(clock, status_left, battery_shown ? 18 : 36, status_width, 24, muted);
    draw_battery_icon(status_left + (status_width - battery_width) / 2, 70, muted);
    const int width = status_left - 24 - chapter_left;
    label(body, chapter_label(), chapter_left, 16, 28, width, 1, true);
    const auto progress = book_percent() + " · ";
    const int progress_width = text_width(progress, 20);
    label(progress, chapter_left, 56, 20, progress_width, muted);
    if (width > progress_width)
        label(body, reading_footer::display_label(document.metadata().title), chapter_left + progress_width, 56, 20, width - progress_width, muted);
    rule(102, 1, 0, 684);
}

void ReaderApp::Impl::tool_icon(int id, int center_x, int middle) {
    const float x = center_x - 20.f, y = middle - 20.f;
    if (id == Contents) {
        for (float line : {10.f, 20.f, 30.f}) stroke({{x + 5, y + line}, {x + 35, y + line}});
    } else if (id == Typography) {
        label_center("Aa", center_x - 30, middle - 20, 60, 32);
    } else if (id == Sync) {
        stroke({{x + 13, y + 35}, {x + 13, y + 6}});
        stroke({{x + 6, y + 13}, {x + 13, y + 5}, {x + 20, y + 13}});
        stroke({{x + 27, y + 5}, {x + 27, y + 34}});
        stroke({{x + 20, y + 27}, {x + 27, y + 35}, {x + 34, y + 27}});
    } else if (id == Refresh) {
        constexpr float radius = 14.5f, weight = 2.5f;
        for (int row = 0; row < 40; ++row)
            for (int column = 0; column < 40; ++column) {
                const float dx = column + .5f - 20, dy = row + .5f - 20;
                if (dx > 0 && dy < 0 && dy > -dx * 1.05f) continue;
                shade(static_cast<int>(x) + column, static_cast<int>(y) + row,
                      weight / 2 + .5f - std::abs(std::hypot(dx, dy) - radius), 1);
            }
        stroke({{x + 30, y + 9.5f}, {x + 34, y + 13.5f}});
        stroke({{x + 34.5f, y + 5}, {x + 34.5f, y + 14}, {x + 25.5f, y + 14}});
    } else stroke({{x + 7, y + 14}, {x + 20, y + 27}, {x + 33, y + 14}});
}

void ReaderApp::Impl::draw_toolbar(int current) {
    canvas.fill_rect(0, toolbar_top, 684, toolbar_height, 15);
    rule(toolbar_top, 1, 0, 684);
    constexpr int count = static_cast<int>(std::size(kToolbarIds));
    const auto label_size = [&](const char* title) { return text_width(title, 24) > 124 ? 20 : 24; };
    const auto half_width = [&](const char* title) { return text_width(title, label_size(title)) / 2; };
    const int first = page_left + half_width(tr(kToolbarLabels[0])), last = page_right - half_width(tr(kToolbarLabels[count - 1]));
    const auto center = [&](int index) { return first + (last - first) * index / (count - 1); };
    for (int i = 0; i < count; ++i) {
        const auto title = tr(kToolbarLabels[i]);
        tool_icon(kToolbarIds[i], center(i), toolbar_top + 46);
        label_center(title, center(i) - 66, toolbar_top + 74, 132, label_size(title), 1, kToolbarIds[i] == current);
        const int hit_left = i ? (center(i - 1) + center(i)) / 2 : 0;
        const int hit_right = i + 1 == count ? 684 : (center(i) + center(i + 1)) / 2;
        hits.push_back({hit_left, toolbar_top, hit_right - hit_left, toolbar_height, kToolbarIds[i]});
    }
}

}
