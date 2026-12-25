#include "app_impl.h"

#include <limits>
#include <tuple>

namespace pico_page {
namespace {
constexpr unsigned books_per_statistics_page = 7;
constexpr unsigned statistics_pages_per_batch = 2;
constexpr std::uint64_t minute_ms = 60000;

auto statistics_query_key(const StatisticsQuery& query) {
    return std::tie(query.from_day, query.to_day, query.selected_day, query.book_id, query.offset, query.limit);
}

struct StatisticsHeatLevel {
    std::uint64_t minimum_ms;
    std::uint8_t gray;
    const char* legend;
};

constexpr StatisticsHeatLevel statistics_heat_levels[] = {
    {0, 14, "0"}, {1, 12, "15 以下"}, {15 * minute_ms, 10, "15–44"}, {45 * minute_ms, 8, "45 以上"},
};

std::uint8_t statistics_heat_gray(std::uint64_t duration_ms) {
    auto gray = statistics_heat_levels[0].gray;
    for (const auto& level : statistics_heat_levels) {
        if (duration_ms < level.minimum_ms) break;
        gray = level.gray;
    }
    return gray;
}

bool leap_year(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

int month_length(int year, int month) {
    constexpr int lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return lengths[month - 1] + (month == 2 && leap_year(year));
}

int first_day_of_year(int year) {
    const auto leaps = [](int y) { return y / 4 - y / 100 + y / 400; };
    return (year - 1970) * 365 + leaps(year - 1) - leaps(1969);
}

int first_day_of_month(int year, int month) {
    int result = first_day_of_year(year);
    for (int i = 1; i < month; ++i) result += month_length(year, i);
    return result;
}

struct CalendarDate { int year, month, day; };
CalendarDate calendar_date(int day_number) {
    int low = 1970, high = 10000;
    while (high - low > 1) {
        const int middle = (low + high) / 2;
        if (first_day_of_year(middle) <= day_number) low = middle;
        else high = middle;
    }
    int month = 1, offset = day_number - first_day_of_year(low);
    while (month < 12 && offset >= month_length(low, month)) {
        offset -= month_length(low, month);
        ++month;
    }
    return {low, month, offset + 1};
}

int monday_column(int day_number) { return (day_number + 3) % 7; }

std::string two_digits(int number) {
    return (number < 10 ? "0" : "") + std::to_string(number);
}

std::string date_label(int day_number) {
    if (day_number < 0) return "—";
    const auto date = calendar_date(day_number);
    return std::to_string(date.year) + "-" + two_digits(date.month) + "-" + two_digits(date.day);
}

std::uint64_t day_duration(const StatisticsReport& report, int first, int day_number) {
    const auto index = static_cast<std::size_t>(day_number - first);
    return index < report.day_ms.size() ? report.day_ms[index] : 0;
}
}

const char* ReaderApp::Impl::statistics_entry(bool book) const {
    return book ? tr("本书统计")
                : tr("阅读统计");
}

std::string ReaderApp::Impl::statistics_duration(std::uint64_t duration_ms) const {
    const auto seconds = duration_ms / 1000, minutes = seconds / 60;
    if (duration_ms && !seconds) return tr("不足 1 秒");
    if (seconds < 60) return std::to_string(seconds) + tr(" 秒");
    if (minutes < 60) return std::to_string(minutes) + tr(" 分钟");
    const auto hours = std::to_string(minutes / 60) + tr(" 小时");
    return minutes % 60 ? hours + " " + std::to_string(minutes % 60) + tr(" 分") : hours;
}

void ReaderApp::Impl::open_statistics(bool book) {
    if ((book && view != View::BookDetails) || (!book && view != View::Library)) return;
    statistics_browse = {};
    statistics_from_details = book;
    statistics_book_parent = StatisticsPage::Books;
    statistics_book_title = book ? (detail_metadata.title.empty() ? basename(detail_path) : detail_metadata.title) : "";
    statistics_book_path = book ? detail_path : "";
    statistics_book_id = 0;
    statistics_list_page = 0;
    statistics_page = book ? StatisticsPage::Book : StatisticsPage::Overview;
    view = View::Statistics;
    load_statistics_page();
}

bool ReaderApp::Impl::statistics_cache_available() const {
#ifdef ESP_PLATFORM
    constexpr unsigned statistics_browse_min_psram_bytes = 256U * 1024;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < statistics_browse_min_psram_bytes ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 32U * 1024) return false;
#endif
    return controlled_storage && card_available && !statistics_serial_transfer &&
           !statistics_collector.pending_count() && !statistics_mutating();
}

ReaderApp::Impl::StatisticsCacheEntry* ReaderApp::Impl::statistics_cache_entry() {
    switch (statistics_page) {
    case StatisticsPage::Overview: return &statistics_browse.overview;
    case StatisticsPage::Year: return &statistics_browse.year;
    case StatisticsPage::Month: return &statistics_browse.month;
    case StatisticsPage::Day:
    case StatisticsPage::Books: return &statistics_browse.list;
    default: return nullptr;
    }
}

bool ReaderApp::Impl::reading_totals_due() const {
    if (view != View::Library || !library_shows_resume() || !statistics_options.enabled) return false;
    const auto now = statistics_now();
    const auto today = now.unix_seconds ? clock_time::local_day(*now.unix_seconds, now.utc_offset_minutes) : std::nullopt;
    if (!today || *today < 0 || *today >= statistics_day_limit) return false;
    return !reading_totals_failed && (!reading_totals || reading_totals->day != *today);
}

StatisticsQuery ReaderApp::Impl::reading_totals_query(int today) {
    const auto date = calendar_date(today);
    StatisticsQuery query;
    query.from_day = std::max(0, std::min(today - monday_column(today), first_day_of_month(date.year, date.month)));
    query.to_day = today;
    return query;
}

void ReaderApp::Impl::adopt_reading_totals(const StatisticsWork& work) {
    const int today = work.query.to_day, first = work.query.from_day;
    const auto date = calendar_date(today);
    const auto total_since = [&](int start) {
        std::uint64_t total = 0;
        for (int day = std::max(start, first); day <= today; ++day) total += day_duration(work.report, first, day);
        return total;
    };
    const ReadingTotals next{today, total_since(today), total_since(today - monday_column(today)),
                             total_since(first_day_of_month(date.year, date.month))};
    reading_totals_redraw = !reading_totals || !reading_totals->same_durations(next);
    reading_totals = next;
}

std::shared_ptr<const StatisticsReport> ReaderApp::Impl::find_statistics_report(const StatisticsQuery& query) {
    if (!statistics_cache_available()) return {};
    const auto* entry = statistics_cache_entry();
    if (entry && entry->report && statistics_query_key(entry->query) == statistics_query_key(query))
        return entry->report;

    const auto& year = statistics_browse.year;
    if (statistics_page != StatisticsPage::Month || !year.report || query.from_day < year.query.from_day ||
        query.to_day > year.query.to_day || query.to_day < query.from_day) return {};
    const auto first = query.from_day - year.query.from_day;
    const auto last = query.to_day - year.query.from_day + 1;
    const auto& annual = *year.report;
    if (static_cast<std::size_t>(last) > annual.day_ms.size()) return {};
    return std::make_shared<StatisticsReport>(StatisticsReport{
        annual.total_ms, annual.unknown_ms, annual.days, annual.book_count, annual.matching_books,
        annual.first_day, annual.last_day, {annual.day_ms.begin() + first, annual.day_ms.begin() + last}, {}});
}

const StatisticsReport& ReaderApp::Impl::statistics_data() const {
    static const StatisticsReport empty;
    return statistics_report ? *statistics_report : empty;
}

const StatisticsBook* ReaderApp::Impl::statistics_list_row(unsigned index) const {
    const auto offset = statistics_list_page * books_per_statistics_page;
    if (index >= books_per_statistics_page || offset < statistics_last_query.offset) return nullptr;
    const auto row = offset - statistics_last_query.offset + index;
    const auto& books = statistics_data().books;
    return row < books.size() ? &books[row] : nullptr;
}

void ReaderApp::Impl::load_statistics_page() {
    const auto now = statistics_now();
    const auto local_day = now.unix_seconds && *now.unix_seconds >= 0
        ? clock_time::local_day(*now.unix_seconds, now.utc_offset_minutes) : std::nullopt;
    const int today = local_day && *local_day >= 0 && *local_day < statistics_day_limit
        ? static_cast<int>(*local_day) : -1;
    if (today != statistics_today) statistics_browse = {};
    statistics_today = today;
    StatisticsQuery query;
    std::optional<StatisticsBookSource> lookup;
    switch (statistics_page) {
    case StatisticsPage::Overview:
        if (statistics_today >= 0) {
            const auto date = calendar_date(statistics_today);
            query.from_day = std::max(0, std::min(statistics_today - 6, first_day_of_month(date.year, date.month)));
            query.to_day = statistics_today;
        }
        break;
    case StatisticsPage::Year:
        query.from_day = first_day_of_year(statistics_year);
        query.to_day = std::min<int>(statistics_day_limit, first_day_of_year(statistics_year + 1)) - 1;
        break;
    case StatisticsPage::Month:
        query.from_day = first_day_of_month(statistics_year, statistics_month);
        query.to_day = std::min<int>(statistics_day_limit, query.from_day + month_length(statistics_year, statistics_month)) - 1;
        break;
    case StatisticsPage::Day:
        query.selected_day = statistics_day;
        if (statistics_day >= 0) query.from_day = query.to_day = statistics_day;
        [[fallthrough]];
    case StatisticsPage::Books:
        if (statistics_cache_available()) {
            query.limit = books_per_statistics_page * statistics_pages_per_batch;
            query.offset = statistics_list_page / statistics_pages_per_batch * query.limit;
        } else {
            query.limit = books_per_statistics_page;
            query.offset = statistics_list_page * query.limit;
        }
        break;
    case StatisticsPage::Book:
        query.limit = 1;
        query.book_id = statistics_book_id;
        if (statistics_from_details) lookup = StatisticsBookSource{detail_path, detail_metadata.book_id,
            {}, -1, revision_for(detail_path, detail_metadata)};
        break;
    case StatisticsPage::Settings:
    case StatisticsPage::ClearBook:
    case StatisticsPage::ClearAll:
        break;
    }
    if (auto report = find_statistics_report(query)) {
        cancel_statistics_query();
        statistics_last_query = query;
        statistics_lookup.reset();
        statistics_report = std::move(report);
        statistics_status = StoreStatus::Ok;
        statistics_resolved_id = 0;
    } else request_statistics(query, std::move(lookup));
    draw_statistics();
    overlay();
}

bool ReaderApp::Impl::draw_statistics_status_footer() {
    if (statistics_save_failed || statistics_collector.dropped_ms())
        footer_bar(tr("部分阅读时长未保存"));
    else if (!statistics_options.enabled)
        footer_bar(tr("已暂停采集，历史保留"));
    else return false;
    return true;
}

std::vector<Row> ReaderApp::Impl::statistics_overview_rows() const {
    const auto& report = statistics_data();
    std::vector<Row> items;
    if (report.unknown_ms) items.push_back({StatisticsUnknown, tr("日期未知"), "", statistics_duration(report.unknown_ms)});
    const bool calendar_available = statistics_today >= 0 || report.last_day >= 0;
    items.push_back({StatisticsCalendar, tr("年度热力图"), "", calendar_available ? "" : tr("需先校准时间"),
                     Row::Trail::Chevron, calendar_available});
    items.push_back({StatisticsBooks, tr("统计书单")});
    items.push_back({StatisticsSettings, tr("统计设置")});
    return items;
}

void ReaderApp::Impl::draw_statistics_overview() {
    const auto& report = statistics_data();
    const bool has_today = statistics_today >= 0;
    int first = 0, month_start = 0;
    if (has_today) {
        const auto date = calendar_date(statistics_today);
        month_start = first_day_of_month(date.year, date.month);
        first = std::max(0, std::min(statistics_today - 6, month_start));
    }
    subject_quantity(tr("今日阅读"), has_today ? statistics_duration(day_duration(report, first, statistics_today)) : "—");
    if (!has_today || !report.total_ms) {
        int y = note(!has_today ? tr("时间未校准，暂无法按日汇总。") : tr("尚无有效阅读记录。读书时会自动计时。"), 252) + 34;
        if (report.total_ms) y = rows(y, {{0, tr("累计时长"), "", statistics_duration(report.total_ms)},
                                         {0, tr("读过的书"), "", trf("{count} 本", {{"count", std::to_string(report.book_count)}})}}) + 48;
        rows(y, statistics_overview_rows());
        draw_statistics_status_footer();
        return;
    }
    constexpr int axis_y = 468, column_step = 93, bar_width = 54, label_width = 88, tallest_bar = 168;
    std::uint64_t peak = 1;
    for (int i = 0; i < 7; ++i) peak = std::max(peak, day_duration(report, first, statistics_today - i));
    for (int i = 0; i < 7; ++i) {
        const int day_number = statistics_today - 6 + i;
        const auto value = day_duration(report, first, day_number);
        const int height = value ? std::max(6, static_cast<int>(static_cast<double>(tallest_bar) * value / peak)) : 0;
        const int x = page_left + i * column_step, label_left = x + (bar_width - label_width) / 2;
        const bool today = day_number == statistics_today;
        if (height) canvas.fill_rect(x, axis_y - height, bar_width, height, today ? 1 : 10);
        const auto minutes = value / minute_ms;
        label_center(value && !minutes ? "<1" : std::to_string(minutes), label_left, axis_y - height - 34, label_width, 20,
                     value ? 1 : muted, today);
        if (day_number < 0) continue;
        const auto date = calendar_date(day_number);
        const auto name = today ? std::string(tr("今日")) : std::to_string(date.month) + "/" + std::to_string(date.day);
        const int name_width = text_width(name, 20);
        label(name, std::min(label_left + (label_width - name_width) / 2, page_right - name_width), 480, 20, name_width, today ? 1 : muted, today);
    }
    rule(axis_y);
    std::uint64_t month_ms = 0;
    for (int i = month_start; i <= statistics_today; ++i) month_ms += day_duration(report, first, i);
    const std::pair<const char*, std::string> metrics[] = {
        {tr("本月"), statistics_duration(month_ms)}, {tr("累计时长"), statistics_duration(report.total_ms)},
        {tr("有效阅读天数"), trf("{days} 天", {{"days", std::to_string(report.days)}})},
        {tr("读过的书"), trf("{count} 本", {{"count", std::to_string(report.book_count)}})}};
    for (int i = 0; i < 4; ++i) {
        const int x = i % 2 ? second_column : page_left, y = 556 + i / 2 * 100;
        quantity(metrics[i].second, x, y - 2, 32, column_width, false);
        label(metrics[i].first, x, y + 38, 20, column_width, muted);
    }
    constexpr int rows_top = 766;
    rule(rows_top - 2);
    rows(rows_top, statistics_overview_rows());
    draw_statistics_status_footer();
}

void ReaderApp::Impl::draw_statistics_legend(int y) {
    label(tr("分钟"), page_left, y - 8, 24, 90, muted);
    int x = std::max(132, page_left + text_width(tr("分钟"), 24) + 28);
    for (const auto& level : statistics_heat_levels) {
        const auto name = tr(level.legend);
        canvas.fill_rect(x, y, 28, 16, level.gray);
        label(name, x + 40, y - 8, 24, 120);
        x += 40 + text_width(name, 24) + 32;
    }
}

void ReaderApp::Impl::draw_statistics_calendar() {
    const auto& report = statistics_data();
    const bool annual = statistics_page == StatisticsPage::Year;
    const int first = annual ? first_day_of_year(statistics_year) : first_day_of_month(statistics_year, statistics_month);
    const auto year = std::to_string(statistics_year);
    const auto heading = annual ? trf("{year} 年", {{"year", year}})
                                : trf("{year} 年 {month} 月", {{"year", year}, {"month", std::to_string(statistics_month)}});
    std::uint64_t duration_ms = 0;
    unsigned active_days = 0;
    for (const auto day_ms : report.day_ms) {
        duration_ms += std::min(day_ms, std::numeric_limits<std::uint64_t>::max() - duration_ms);
        if (day_ms) ++active_days;
    }
    const auto active = trf("有效阅读 {days} 天", {{"days", std::to_string(active_days)}});
    subject_quantity(annual ? heading + " · " + active : active, statistics_duration(duration_ms));
    const auto is_future = [&](int day_number) { return statistics_today >= 0 && day_number > statistics_today; };
    if (annual) {
        constexpr int month_width = 176, month_step = 218, month_height = 196, grid_top = 272;
        const auto today = statistics_today >= 0 ? calendar_date(statistics_today) : CalendarDate{};
        for (int month = 1; month <= 12; ++month) {
            const int x = page_left + (month - 1) % 3 * month_step, y = grid_top + (month - 1) / 3 * month_height;
            const int start = first_day_of_month(statistics_year, month);
            if (start >= statistics_day_limit) continue;
            const int weekday = monday_column(start);
            const int days = std::min<int>(month_length(statistics_year, month), statistics_day_limit - start);
            const auto name = trf("{month} 月", {{"month", std::to_string(month)}});
            const bool current = statistics_year == today.year && month == today.month;
            label(name, x, y, 24, month_width, 1, current);
            const float arrow = static_cast<float>(x + text_width(name, 24) + 11);
            stroke({{arrow, y + 10.f}, {arrow + 6, y + 16.f}, {arrow, y + 22.f}}, 2.f, muted);
            for (int i = 0; i < days; ++i) {
                const int cell = weekday + i, left = x + cell % 7 * 26, top = y + 40 + cell / 7 * 22;
                const auto day_ms = day_duration(report, first, start + i);
                if (is_future(start + i) && !day_ms) outline(left, top, 20, 16, 2, hairline);
                else canvas.fill_rect(left, top, 20, 16, statistics_heat_gray(day_ms));
            }
            hits.push_back({x - 18, y, month_step, month_height, StatisticsMonthBase + month});
        }
        draw_statistics_legend(1080);
    } else {
        constexpr int cell_step = 90, cell_size = 72, grid_top = 316;
        constexpr const char* weekdays[] = {"一", "二", "三", "四", "五", "六", "日"};
        for (int i = 0; i < 7; ++i) label_center(tr(weekdays[i]), page_left + i * cell_step, 268, cell_size, 24, muted);
        const int weekday = monday_column(first);
        const int days = std::min<int>(month_length(statistics_year, statistics_month), statistics_day_limit - first);
        for (int i = 0; i < days; ++i) {
            const int cell = weekday + i, day_number = first + i;
            const int x = page_left + cell % 7 * cell_step, y = grid_top + cell / 7 * cell_step;
            const bool today = day_number == statistics_today;
            const auto day_ms = day_duration(report, first, day_number);
            const auto day = std::to_string(i + 1);
            if (is_future(day_number) && !day_ms) {
                label_center(day, x, y + 20, cell_size, 24, unavailable);
                continue;
            }
            canvas.fill_rect(x, y, cell_size, cell_size, statistics_heat_gray(day_ms));
            if (day_ms) {
                const auto minutes = day_ms / minute_ms;
                const auto duration = !minutes ? std::string("<1") : minutes > 999
                    ? trf("{hours}时", {{"hours", std::to_string(minutes / 60)}}) : std::to_string(minutes);
                label_center(day, x, y + 8, cell_size, 24, 1, today);
                label_center(duration, x, y + 38, cell_size, 20, 1, today);
            } else label_center(day, x, y + 20, cell_size, 24, today ? 1 : muted, today);
            if (today) outline(x - 6, y - 6, cell_size + 12, cell_size + 12);
            hits.push_back({x - 9, y - 9, cell_step, cell_step, StatisticsDayBase + i});
        }
        const int weeks = (weekday + days + 6) / 7;
        note(tr("格内数字是当天的阅读分钟数。点日期看读了哪些书。"), grid_top + weeks * cell_step + 20);
    }
    const int earliest = report.first_day >= 0 ? report.first_day : statistics_today;
    const int latest = std::max<int>(report.last_day, statistics_today);
    const int first_year = calendar_date(std::min(earliest, statistics_today >= 0 ? statistics_today : earliest)).year;
    const int last_year = calendar_date(latest).year;
    const bool previous = statistics_year > first_year || (!annual && statistics_month > 1);
    const bool next = statistics_year < last_year || (!annual && statistics_month < 12 && first + month_length(statistics_year, statistics_month) < statistics_day_limit);
    if (!annual || previous || next)
        page_controls(previous ? annual ? tr("上一年") : tr("上一月") : "", heading,
                      next ? annual ? tr("下一年") : tr("下一月") : "");
}

void ReaderApp::Impl::draw_statistics_book() {
    const auto& report = statistics_data();
    auto& book_font = library_text_font();
    constexpr int cover_top = 140, text_left = 216, text_width_limit = 432;
    const auto thumbnail = std::find_if(covers.begin(), covers.end(), [&](const auto& cover) {
        return cover.path == statistics_book_path && !cover.pixels.empty();
    });
    if (statistics_from_details && detail_cover)
        framed_cover(detail_cover->pixels(), page_left, cover_top, detail_cover_width, detail_cover_height);
    else if (thumbnail != covers.end()) {
        blit_reduced(thumbnail->pixels, kLibraryCoverWidth, kLibraryCoverHeight, page_left, cover_top, detail_cover_width, detail_cover_height);
        outline(page_left, cover_top, detail_cover_width, detail_cover_height);
    } else title_cover(statistics_book_title, "", page_left, cover_top, detail_cover_width, detail_cover_height);
    const auto total = statistics_duration(report.total_ms);
    label(tr("累计"), text_left, 138, 20, text_width_limit, muted);
    quantity(total, text_left, 162, figure_size, text_width_limit);
    title_lines(book_font, statistics_book_title, text_left, 236, text_width_limit, 24, false, 2, muted);

    const auto* record = report.books.empty() ? nullptr : &report.books.front();
    int progress = record ? record->progress_percent : -1;
    if (has_book() && statistics_book_path == book_path && session.visible_record() && page.end > page.start) {
        const auto& current_id = document.metadata().book_id;
        const bool same_copy = statistics_from_details ? detail_metadata.book_id == current_id
                                                       : record && record->content_id == current_id;
        if (same_copy) progress = book_percent_value(page.start, page.end);
    }
    if (progress >= 0) {
        label(tr("当前进度"), text_left, 298, 24, 300, muted);
        label_right(std::to_string(progress) + "%", page_right, 298, 24, 100);
        progress_bar(text_left, 342, text_width_limit, progress);
    } else if (statistics_from_details && detail_progress.record)
        label(book_font, detail_position, text_left, 298, 24, text_width_limit, muted);

    int y = 396;
    if (report.total_ms) {
        std::vector<Row> items{{0, tr("有效阅读天数"), "", trf("{days} 天", {{"days", std::to_string(report.days)}})},
                               {0, tr("首次记录"), "", date_label(report.first_day)},
                               {0, tr("最近阅读"), "", date_label(report.last_day)}};
        if (report.unknown_ms) items.push_back({0, tr("日期未知"), "", statistics_duration(report.unknown_ms)});
        y = rows(y, items) + 48;
        if (statistics_resolved_id) rows(y, {{StatisticsClear, tr("清除本书统计")}});
    } else note(tr("本书暂无有效阅读记录"), y);
    draw_statistics_status_footer();
}

void ReaderApp::Impl::draw_statistics_books() {
    const auto& report = statistics_data();
    const bool daily = statistics_page == StatisticsPage::Day;
    const auto total_ms = !daily ? report.total_ms : statistics_day < 0 ? report.unknown_ms
        : day_duration(report, statistics_day, statistics_day);
    const auto count = trf("{count} 本书", {{"count", std::to_string(report.matching_books)}});
    subject_quantity(std::string(daily ? tr("有效阅读") : tr("累计")) + " · " + count, statistics_duration(total_ms));
    if (!statistics_list_row(0)) { note(tr("暂无有效阅读记录"), 252); return; }
    std::vector<Row> items;
    for (unsigned i = 0; const auto* row = statistics_list_row(i); ++i) {
        const auto& book = *row;
        std::string subtitle;
        if (!daily && book.last_day >= 0) {
            const auto date = calendar_date(book.last_day);
            subtitle = trf("最近 {date}", {{"date", two_digits(date.month) + "-" + two_digits(date.day)}});
        }
        if (book.progress_percent >= 0) {
            if (!subtitle.empty()) subtitle += " · ";
            subtitle += trf("已读 {percent}", {{"percent", std::to_string(book.progress_percent) + "%"}});
        }
        items.push_back({StatisticsBookBase + static_cast<int>(i), book.title.empty() ? basename(book.path) : book.title,
                         subtitle.empty() ? book.path : subtitle, statistics_duration(daily ? book.selected_day_ms : book.total_ms),
                         Row::Trail::Chevron, true, true});
    }
    rows(276, items, 112);
    const auto pages = (report.matching_books + books_per_statistics_page - 1) / books_per_statistics_page;
    footer_bar("", statistics_list_page, pages);
}

void ReaderApp::Impl::draw_statistics_settings() {
    const bool enabled = statistics_draft.enabled;
    rows(112, {{StatisticsToggle, tr("采集阅读时长"), tr("关闭后保留已有记录"), "", enabled ? Row::Trail::On : Row::Trail::Off}}, 112);
    label(tr("计时阈值"), page_left, 272, 24, page_width, muted);
    const auto seconds = [this](unsigned value) { return trf("{seconds} 秒", {{"seconds", std::to_string(value)}}); };
    stepper(308, tr("最短停留"), seconds(statistics_draft.minimum_seconds), StatisticsMinDown, StatisticsMinUp,
            enabled && statistics_draft.minimum_seconds > 1,
            enabled && statistics_draft.minimum_seconds < std::min(60u, statistics_draft.maximum_seconds));
    rule(404);
    stepper(406, tr("单次上限"), seconds(statistics_draft.maximum_seconds), StatisticsMaxDown, StatisticsMaxUp,
            enabled && statistics_draft.maximum_seconds > std::max(5u, statistics_draft.minimum_seconds),
            enabled && statistics_draft.maximum_seconds < 600);
    const int bottom = note(tr("同一页的有效停留达到最短时长后，按实际时长计入，到达上限后停止。时长为本机估算值。"), 520);
    rows(std::max(680, bottom + 40), {{StatisticsClear, tr("清除全部统计")}});
}

void ReaderApp::Impl::draw_statistics() {
    hits.clear();
    canvas.clear();
    const auto* overview = tr("阅读统计");
    const auto* settings_title = tr("统计设置");
    const auto mutation = statistics_loading ? statistics_mutation() : std::nullopt;
    if (mutation == StatisticsWork::Kind::Clear) {
        header(statistics_page == StatisticsPage::Book ? statistics_entry(true) : settings_title, 0);
        headline(tr("正在清除…"), 140);
        return;
    }
    const auto* year = tr("年度热力图");
    const auto* month = tr("月历");
    const auto day = statistics_day < 0 ? std::string(tr("日期未知")) : date_label(statistics_day);
    switch (statistics_page) {
    case StatisticsPage::Overview: header(statistics_entry(false), Back, tr("书库")); break;
    case StatisticsPage::Year: header(year, Back, overview); break;
    case StatisticsPage::Month: header(month, Back, year); break;
    case StatisticsPage::Day: header(day, Back, statistics_day < 0 ? overview : month); break;
    case StatisticsPage::Books: header(tr("统计书单"), Back, overview); break;
    case StatisticsPage::Book:
    case StatisticsPage::ClearBook:
        header(statistics_entry(true), Back, statistics_from_details ? std::string(tr("书籍详情")) :
               statistics_book_parent == StatisticsPage::Day ? day : tr("统计书单")); break;
    case StatisticsPage::Settings:
    case StatisticsPage::ClearAll: header(settings_title, Back, overview); break;
    }
    if (statistics_loading && !mutation) {
        note(tr("正在处理统计…"), 140);
        return;
    }
    if (statistics_status != StoreStatus::Ok && statistics_status != StoreStatus::Missing && statistics_status != StoreStatus::Cleared) {
        const bool cleanup_incomplete = statistics_status == StoreStatus::StatisticsCleanupIncomplete;
        int y = headline(tr("统计操作未完成"), 140) + 24;
        y += paragraph(cleanup_incomplete ? tr("统计已清空，旧统计文件仍留在 TF 卡上。请检查 TF 卡后重试。")
                                          : tr("请检查 TF 卡，再重新读取统计。"), y) + 40;
        if (statistics_page == StatisticsPage::Overview) rows(y, {{StatisticsSettings, tr("统计设置")}});
        action({StatisticsRetry, cleanup_incomplete ? tr("重试") : tr("重新读取")});
        return;
    }
    switch (statistics_page) {
    case StatisticsPage::Overview: draw_statistics_overview(); break;
    case StatisticsPage::Year:
    case StatisticsPage::Month: draw_statistics_calendar(); break;
    case StatisticsPage::Day:
    case StatisticsPage::Books: draw_statistics_books(); break;
    case StatisticsPage::Book: draw_statistics_book(); break;
    case StatisticsPage::Settings: draw_statistics_settings(); break;
    case StatisticsPage::ClearBook:
    case StatisticsPage::ClearAll: {
        const bool all = statistics_page == StatisticsPage::ClearAll;
        if (all) draw_statistics_settings();
        else draw_statistics_book();
        sheet(all ? tr("清除全部阅读统计？") : tr("清除本书阅读统计？"), {tr("清除后无法恢复。原书、阅读进度和书签将保留。")},
              "", 0, all ? "" : trf("《{title}》", {{"title", statistics_book_title}}));
        actions({Back, tr("取消")}, {StatisticsConfirm, all ? tr("清除全部") : tr("清除")}, Emphasis::Left);
        break;
    }
    }
}

void ReaderApp::Impl::statistics_back() {
    if (const auto mutation = statistics_mutation()) {
        if (mutation == StatisticsWork::Kind::Options) statistics_leave_after_save = true;
        return;
    }
    cancel_statistics_query();
    switch (statistics_page) {
    case StatisticsPage::Overview:
        statistics_browse = {};
        statistics_report.reset();
        draw_library(); overlay(); return;
    case StatisticsPage::Year:
    case StatisticsPage::Books:
    case StatisticsPage::Settings:
        statistics_page = StatisticsPage::Overview; break;
    case StatisticsPage::Month:
        statistics_page = StatisticsPage::Year; break;
    case StatisticsPage::Day:
        statistics_page = statistics_day < 0 ? StatisticsPage::Overview : StatisticsPage::Month; break;
    case StatisticsPage::Book:
        if (statistics_from_details) {
            statistics_browse = {};
            statistics_report.reset();
            draw_details(); overlay(); return;
        }
        statistics_page = statistics_book_parent; break;
    case StatisticsPage::ClearBook:
        statistics_page = StatisticsPage::Book; break;
    case StatisticsPage::ClearAll:
        statistics_page = StatisticsPage::Settings;
        draw_statistics(); overlay(); return;
    }
    load_statistics_page();
}

void ReaderApp::Impl::statistics_control(int id) {
    if (id == Back) { statistics_back(); return; }
    if (statistics_loading && (statistics_page != StatisticsPage::Settings || statistics_mutation() != StatisticsWork::Kind::Options))
        return;
    if (id == StatisticsSettings && statistics_page == StatisticsPage::Overview) {
        statistics_page = StatisticsPage::Settings;
        load_statistics_page(); return;
    }
    if (id == StatisticsRetry) {
        if (statistics_status == StoreStatus::StatisticsCleanupIncomplete) {
            clear_statistics(statistics_resolved_id);
            statistics_pending->finish_cleanup = true;
            draw_statistics(); overlay();
        } else {
            statistics_browse = {};
            load_statistics_page();
        }
        return;
    }
    if (statistics_status != StoreStatus::Ok && statistics_status != StoreStatus::Missing && statistics_status != StoreStatus::Cleared) return;
    if (id == Prev || id == Next) {
        const int delta = id == Prev ? -1 : 1;
        if (statistics_page == StatisticsPage::Year || statistics_page == StatisticsPage::Month) {
            if (std::none_of(hits.begin(), hits.end(), [id](const Hit& hit) { return hit.id == id; })) return;
            if (statistics_page == StatisticsPage::Year) statistics_year += delta;
            else {
                statistics_month += delta;
                if (statistics_month < 1) { statistics_month = 12; --statistics_year; }
                if (statistics_month > 12) { statistics_month = 1; ++statistics_year; }
            }
        } else if (statistics_page == StatisticsPage::Day || statistics_page == StatisticsPage::Books) {
            if (id == Prev && statistics_list_page > 0) --statistics_list_page;
            else if (id == Next && (statistics_list_page + 1) * books_per_statistics_page < statistics_data().matching_books) ++statistics_list_page;
            else return;
        } else return;
        load_statistics_page();
        return;
    }
    if (statistics_page == StatisticsPage::Year && id > StatisticsMonthBase && id <= StatisticsMonthBase + 12) {
        statistics_month = id - StatisticsMonthBase;
        statistics_page = StatisticsPage::Month;
    } else if (statistics_page == StatisticsPage::Month && id >= StatisticsDayBase && id < StatisticsDayBase + month_length(statistics_year, statistics_month)) {
        statistics_day = first_day_of_month(statistics_year, statistics_month) + id - StatisticsDayBase;
        statistics_page = StatisticsPage::Day;
        statistics_list_page = 0;
    } else if ((statistics_page == StatisticsPage::Books || statistics_page == StatisticsPage::Day) && id >= StatisticsBookBase) {
        const auto* book = statistics_list_row(static_cast<unsigned>(id - StatisticsBookBase));
        if (!book) return;
        statistics_book_title = book->title.empty() ? basename(book->path) : book->title;
        statistics_book_path = book->path;
        statistics_book_id = book->id;
        statistics_book_parent = statistics_page;
        statistics_page = StatisticsPage::Book;
    } else if (statistics_page == StatisticsPage::Overview) {
        switch (id) {
        case StatisticsCalendar: {
            const int day_number = statistics_today >= 0 ? statistics_today : statistics_data().last_day;
            if (day_number < 0) return;
            statistics_year = calendar_date(day_number).year;
            statistics_page = StatisticsPage::Year;
            break;
        }
        case StatisticsUnknown:
            statistics_day = -1; statistics_list_page = 0; statistics_page = StatisticsPage::Day; break;
        case StatisticsBooks:
            statistics_list_page = 0; statistics_page = StatisticsPage::Books; break;
        default: return;
        }
    } else if (id == StatisticsClear) {
        if (statistics_page == StatisticsPage::Settings) statistics_page = StatisticsPage::ClearAll;
        else if (statistics_page == StatisticsPage::Book && statistics_resolved_id) statistics_page = StatisticsPage::ClearBook;
        else return;
        draw_statistics(); overlay(); return;
    } else if (id == StatisticsConfirm) {
        const bool all = statistics_page == StatisticsPage::ClearAll;
        if (!all && (statistics_page != StatisticsPage::ClearBook || !statistics_resolved_id)) return;
        statistics_page = all ? StatisticsPage::Settings : StatisticsPage::Book;
        clear_statistics(all ? 0 : statistics_resolved_id);
        draw_statistics(); overlay(); return;
    } else if (statistics_page == StatisticsPage::Settings) {
        switch (id) {
        case StatisticsToggle: statistics_draft.enabled = !statistics_draft.enabled; break;
        case StatisticsMinDown: if (statistics_draft.minimum_seconds > 1) --statistics_draft.minimum_seconds; break;
        case StatisticsMinUp:
            if (statistics_draft.minimum_seconds < std::min(60u, statistics_draft.maximum_seconds)) ++statistics_draft.minimum_seconds;
            break;
        case StatisticsMaxDown: {
            const auto minimum = std::max(5u, statistics_draft.minimum_seconds);
            statistics_draft.maximum_seconds = std::max(minimum, statistics_draft.maximum_seconds - 5);
            break;
        }
        case StatisticsMaxUp: statistics_draft.maximum_seconds = std::min(600u, statistics_draft.maximum_seconds + 5); break;
        default: return;
        }
        save_statistics_options(statistics_draft);
        draw_statistics(); overlay(); return;
    } else return;
    load_statistics_page();
}
}
