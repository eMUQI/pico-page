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
    {0, 13, "0"}, {1, 9, "<15"}, {15 * minute_ms, 5, "15–44"}, {45 * minute_ms, 1, "45+"},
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

void ReaderApp::Impl::draw_statistics_overview() {
    const auto& report = statistics_data();
    const bool has_today = statistics_today >= 0;
    int first = 0, month_start = 0;
    if (has_today) {
        const auto date = calendar_date(statistics_today);
        month_start = first_day_of_month(date.year, date.month);
        first = std::max(0, std::min(statistics_today - 6, month_start));
    }
    text(tr("今日阅读"), 36, 132, 24, 612, 3);
    const auto today_duration = has_today ? statistics_duration(day_duration(report, first, statistics_today)) : "—";
    text(today_duration, 36, 168, text_width(today_duration, 44) <= 612 ? 44 : 32, 612, 1, true);
    text(tr("近 7 天 · 分钟"), 36, 256, 24, 612, 3);
    if (!has_today) {
        text(tr("时间未校准，暂无法按日汇总"), 36, 304, 24, 612, 3);
        canvas.line(36, 358, 648, 358, 12, 2);
    } else {
        constexpr int axis_y = 440, column_width = 84, column_step = 88;
        std::uint64_t peak = 1;
        for (int i = 0; i < 7; ++i) peak = std::max(peak, day_duration(report, first, statistics_today - i));
        for (int i = 0; i < 7; ++i) {
            const int day_number = statistics_today - 6 + i;
            const auto value = day_duration(report, first, day_number);
            const int height = value ? std::max(6, static_cast<int>(108.0 * value / peak)) : 0;
            const int x = 36 + i * column_step;
            const bool today = day_number == statistics_today;
            if (height) canvas.fill_rect(x + 24, axis_y - height, 36, height, 1);
            const auto minutes = value / minute_ms;
            center(value && !minutes ? "<1" : std::to_string(minutes), x, axis_y - height - 30, column_width, 20,
                   value ? 1 : 5, today);
            if (today) center(tr("今日"), x, 452, column_width, 20, 1, true);
            else if (day_number >= 0) {
                const auto date = calendar_date(day_number);
                center(std::to_string(date.month) + "/" + std::to_string(date.day), x, 452, column_width, 20, 3);
            }
        }
        canvas.line(36, axis_y, 648, axis_y, 1, 2);
    }
    std::uint64_t month_ms = 0;
    for (int i = month_start; i <= statistics_today; ++i) month_ms += day_duration(report, first, i);
    const auto metric = [&](const char* label, const std::string& value, int x, int y) {
        text(label, x, y, 24, 294, 3);
        text(value, x, y + 34, 28, 294, 1, true);
    };
    const int metrics_top = has_today ? 504 : 392;
    metric(tr("本月"), has_today ? statistics_duration(month_ms) : "—", 36, metrics_top);
    metric(tr("累计时长"), statistics_duration(report.total_ms), 354, metrics_top);
    metric(tr("有效阅读天数"), std::to_string(report.days), 36, metrics_top + 98);
    metric(tr("读过的书"), std::to_string(report.book_count), 354, metrics_top + 98);
    if (!report.total_ms) text(tr("尚无有效阅读记录"), 36, metrics_top + 184, 24, 612, 3);

    const bool has_status_footer = draw_statistics_status_footer();
    const bool compact_navigation = has_today && report.unknown_ms && has_status_footer;
    const int divider_y = metrics_top + (!report.total_ms ? 236 : compact_navigation ? 184 : 208);
    const int row_height = compact_navigation ? 96 : 104;
    canvas.line(36, divider_y, 648, divider_y, 1, 2);
    int y = divider_y + 16;
    if (report.unknown_ms) {
        value_row(StatisticsUnknown, tr("日期未知"), "", statistics_duration(report.unknown_ms), y, row_height);
        y += row_height;
    }
    const bool calendar_disabled = !has_today && report.last_day < 0;
    value_row(StatisticsCalendar, tr("年度热力图"), "", calendar_disabled ? tr("需先校准时间") : "",
              y, row_height, false, true, calendar_disabled);
    y += row_height;
    value_row(StatisticsBooks, tr("统计书单"), "", "", y, row_height);
    y += row_height;
    value_row(StatisticsSettings, tr("统计设置"), "", "", y, row_height, false, true, false, !has_status_footer);
}

void ReaderApp::Impl::draw_statistics_calendar() {
    const auto& report = statistics_data();
    const bool annual = statistics_page == StatisticsPage::Year;
    const int first = annual ? first_day_of_year(statistics_year) : first_day_of_month(statistics_year, statistics_month);
    const auto year = std::to_string(statistics_year);
    const auto heading = annual ? year : trf("{year} 年 {month} 月", {{"year", year}, {"month", std::to_string(statistics_month)}});
    const int heading_width = std::min(text_width(heading, 32), annual ? 240 : 300);
    text(heading, 36, 128, 32, heading_width, 1, true);
    std::uint64_t duration_ms = 0;
    unsigned active_days = 0;
    for (const auto day_ms : report.day_ms) {
        duration_ms += std::min(day_ms, std::numeric_limits<std::uint64_t>::max() - duration_ms);
        if (day_ms) ++active_days;
    }
    const auto summary = trf("有效阅读 {days} 天 · {duration}",
                             {{"days", std::to_string(active_days)}, {"duration", statistics_duration(duration_ms)}});
    const int summary_width = std::min(text_width(summary, 24), 612 - heading_width - 16);
    text(summary, 648 - summary_width, top_for_middle(ui, 24, 144), 24, summary_width, 3);
    if (annual) {
        constexpr int month_width = 188, month_gap = 24, month_height = 194, grid_top = 192;
        for (int month = 1; month <= 12; ++month) {
            const int x = 36 + (month - 1) % 3 * (month_width + month_gap);
            const int y = grid_top + (month - 1) / 3 * month_height;
            const int start = first_day_of_month(statistics_year, month);
            if (start >= statistics_day_limit) continue;
            const int weekday = monday_column(start);
            const int days = std::min<int>(month_length(statistics_year, month), statistics_day_limit - start);
            text(trf("{month} 月", {{"month", std::to_string(month)}}) + " ›", x, y, 26, month_width, 1, true);
            for (int i = 0; i < days; ++i) {
                const int cell = weekday + i;
                const auto gray = statistics_heat_gray(day_duration(report, first, start + i));
                canvas.fill_rect(x + 2 + cell % 7 * 27, y + 40 + cell / 7 * 23, 20, 19, gray);
            }
            canvas.line(x, y + month_height - 12, x + month_width, y + month_height - 12, 12, 2);
            hits.push_back({x - 8, y, month_width + 16, month_height, StatisticsMonthBase + month});
        }
    } else {
        constexpr int grid_left = 37, grid_top = 254, card_width = 82, card_height = 96, card_gap = 6;
        constexpr const char* weekdays[] = {"一", "二", "三", "四", "五", "六", "日"};
        for (int i = 0; i < 7; ++i)
            center(tr(weekdays[i]), grid_left + i * (card_width + card_gap), 200, card_width, 24, 3);
        canvas.line(36, 238, 648, 238, 1, 2);
        const int weekday = monday_column(first);
        const int days = std::min<int>(month_length(statistics_year, statistics_month), statistics_day_limit - first);
        for (int i = 0; i < days; ++i) {
            const int cell = weekday + i, day_number = first + i;
            const int x = grid_left + cell % 7 * (card_width + card_gap);
            const int y = grid_top + cell / 7 * (card_height + card_gap);
            const bool today = day_number == statistics_today;
            const bool future = statistics_today >= 0 && day_number > statistics_today;
            const auto day_ms = day_duration(report, first, day_number);
            const auto day = std::to_string(i + 1);
            if (future && !day_ms) {
                center(day, x, top_for_middle(ui, 26, y + 26), card_width, 26, 5);
                continue;
            }
            canvas.fill_rect(x, y, card_width, card_height, 14);
            const bool emphasized = day_ms || today;
            center(day, x, top_for_middle(ui, 26, y + 24, emphasized), card_width, 26, emphasized ? 1 : 3, emphasized);
            if (day_ms) {
                const auto minutes = day_ms / minute_ms;
                std::string duration;
                if (!minutes) duration = tr("<1分");
                else if (minutes > 999) duration = trf("{hours}时", {{"hours", std::to_string(minutes / 60)}});
                else duration = trf("{minutes}分", {{"minutes", std::to_string(minutes)}});
                center(duration, x, top_for_middle(ui, 18, y + 54), card_width, 18, 3);
                canvas.fill_rect(x + 8, y + card_height - 22, card_width - 16, 14, statistics_heat_gray(day_ms));
            }
            if (today) outline(x, y, card_width, card_height, 3);
            hits.push_back({x - 2, y - 2, card_width + 4, card_height + 4, StatisticsDayBase + i});
        }
    }
    const int legend_top = annual ? 994 : 920;
    const int legend_middle = legend_top + 62;
    const int legend_text_top = top_for_middle(ui, 24, legend_middle);
    text(tr("有效阅读时长（分钟）"), 36, legend_top, 24, 612, 3);
    int legend_x = 36;
    for (const auto& level : statistics_heat_levels) {
        canvas.fill_rect(legend_x, legend_middle - 11, 22, 22, level.gray);
        text(level.legend, legend_x + 32, legend_text_top, 24, 118);
        legend_x += 154;
    }
    const int earliest = report.first_day >= 0 ? report.first_day : statistics_today;
    const int latest = std::max<int>(report.last_day, statistics_today);
    const int first_year = calendar_date(std::min(earliest, statistics_today >= 0 ? statistics_today : earliest)).year;
    const int last_year = calendar_date(latest).year;
    const bool previous = statistics_year > first_year || (!annual && statistics_month > 1);
    const bool next = statistics_year < last_year || (!annual && statistics_month < 12 && first + month_length(statistics_year, statistics_month) < statistics_day_limit);
    if (previous || next) {
        const auto* previous_label = annual ? tr("‹ 上一年") : tr("‹ 上一月");
        const auto* next_label = annual ? tr("下一年 ›") : tr("下一月 ›");
        footer_bar(previous ? previous_label : "", heading, next ? next_label : "");
    }
}

void ReaderApp::Impl::draw_statistics_data_management(bool all) {
    canvas.line(36, 864, 648, 864, 1, 2);
    text(tr("数据管理"), 36, 892, 24, 612, 5);
    text(all ? tr("清除本机全部统计记录，原书、进度和书签保留。")
             : tr("清除本书统计记录，原书、进度和书签保留。"), 36, 932, 24, 612, 3);
    danger_button(StatisticsClear, all ? tr("清除全部统计") : tr("清除本书统计"), 36, 988, 612);
}

void ReaderApp::Impl::draw_statistics_books() {
    const auto& report = statistics_data();
    auto& book_font = library_text_font();
    if (statistics_page == StatisticsPage::Book) {
        const int title_height = title_lines(book_font, statistics_book_title, 36, 136, 612, 32, true, 2);
        const int path_y = 136 + title_height + 12;
        text(book_font, statistics_book_path, 36, path_y, 24, 612, 3);
        const int divider_y = path_y + 44;
        canvas.line(36, divider_y, 648, divider_y, 1, 2);
        constexpr int row_height = 76;
        int y = divider_y;
        const auto stat_row = [&](const char* label, const std::string& value, bool draw_rule = true) {
            const int middle = y + row_height / 2;
            const int value_width = std::min(text_width(value, 28), 356);
            text(label, 36, top_for_middle(ui, 24, middle), 24, 240, 3);
            text(value, 648 - value_width, top_for_middle(ui, 28, middle, true), 28, value_width, 1, true);
            if (draw_rule) canvas.line(36, y + row_height - 1, 647, y + row_height - 1, 12, 2);
            y += row_height;
        };
        stat_row(tr("累计时长"), statistics_duration(report.total_ms));
        stat_row(tr("有效阅读天数"), trf("{days} 天", {{"days", std::to_string(report.days)}}));
        stat_row(tr("首次记录"), date_label(report.first_day));
        stat_row(tr("最近阅读"), date_label(report.last_day));
        const auto* record = report.books.empty() ? nullptr : &report.books.front();
        int progress = record ? record->progress_percent : -1;
        if (has_book() && statistics_book_path == book_path && session.visible_record() && page.end > page.start) {
            const auto& current_id = document.metadata().book_id;
            const bool same_copy = statistics_from_details ? detail_metadata.book_id == current_id
                                                           : record && record->content_id == current_id;
            if (same_copy) progress = book_percent_value(page.start, page.end);
        }
        std::string position = progress < 0 ? "—" : std::to_string(progress) + "%";
        if (progress < 0 && statistics_from_details && detail_progress.record) {
            position = detail_position == tr("已保存阅读位置") ?
                tr("已保存位置") : detail_position;
        }
        const bool has_unknown = report.total_ms && report.unknown_ms;
        stat_row(tr("当前进度"), position, has_unknown);
        if (has_unknown) stat_row(tr("日期未知"), statistics_duration(report.unknown_ms), false);
        if (!report.total_ms) text(tr("本书暂无有效阅读记录"), 36, y + 20, 24, 612, 3);
        if (report.total_ms && statistics_resolved_id) draw_statistics_data_management(false);
        draw_statistics_status_footer();
        return;
    }
    const bool daily = statistics_page == StatisticsPage::Day;
    const auto heading = daily ? statistics_day < 0 ? tr("日期未知") : date_label(statistics_day)
                               : trf("{count} 本书", {{"count", std::to_string(report.matching_books)}});
    const auto total_ms = !daily ? report.total_ms : statistics_day < 0 ? report.unknown_ms
        : day_duration(report, statistics_day, statistics_day);
    const auto duration = statistics_duration(total_ms);
    const auto summary = daily ? duration : trf("累计 {duration}", {{"duration", duration}});
    const int summary_width = std::min(text_width(summary, 24), 356);
    text(heading, 36, 128, 32, 612 - summary_width - 16, 1, true);
    text(summary, 648 - summary_width, top_for_middle(ui, 24, 144), 24, summary_width, 3);
    canvas.line(36, 184, 648, 184, 1, 2);
    constexpr int top = 196, row_height = 124;
    if (!statistics_list_row(0))
        text(tr("暂无有效阅读记录"), 36, top + 40, 28, 612, 3);
    for (unsigned i = 0; const auto* row = statistics_list_row(i); ++i) {
        const auto& book = *row;
        const int y = top + static_cast<int>(i) * row_height;
        const int title_middle = y + 40, subtitle_middle = y + 84;
        const auto time = statistics_duration(daily ? book.selected_day_ms : book.total_ms) + " ›";
        const int time_width = std::min(text_width(time, 24), 356);
        text(book_font, book.title.empty() ? basename(book.path) : book.title, 36,
             top_for_middle(book_font, 28, title_middle, true), 28, 612 - time_width - 16, 1, true);
        text(time, 648 - time_width, top_for_middle(ui, 24, title_middle), 24, time_width);

        std::string subtitle;
        if (!daily && book.last_day >= 0) {
            const auto date = calendar_date(book.last_day);
            subtitle = trf("最近 {date}", {{"date", two_digits(date.month) + "-" + two_digits(date.day)}});
        }
        if (book.progress_percent >= 0) {
            if (!subtitle.empty()) subtitle += " · ";
            subtitle += trf("已读 {percent}", {{"percent", std::to_string(book.progress_percent) + "%"}});
        }
        auto& subtitle_font = subtitle.empty() ? book_font : ui;
        text(subtitle_font, subtitle.empty() ? book.path : subtitle, 36,
             top_for_middle(subtitle_font, 24, subtitle_middle), 24, 612, 3);
        if (statistics_list_row(i + 1)) canvas.line(36, y + row_height - 1, 647, y + row_height - 1, 12, 2);
        hits.push_back({24, y, 636, row_height, StatisticsBookBase + static_cast<int>(i)});
    }
    const auto pages = (report.matching_books + books_per_statistics_page - 1) / books_per_statistics_page;
    if (pages > 1) footer_bar("", statistics_list_page, pages);
}

void ReaderApp::Impl::draw_statistics_settings() {
    value_row(StatisticsToggle, tr("采集阅读时长"),
              tr("关闭后保留已有记录"),
              statistics_draft.enabled ? tr("开") : tr("关"), 104, 112, true, false);
    text(tr("计时阈值"), 36, 248, 24, 612, 5);
    const bool enabled = statistics_draft.enabled;
    const auto stepper = [&](const char* title, int y, unsigned value, int down, bool can_down, bool can_up) {
        const int middle = y + 44;
        text(title, 36, top_for_middle(ui, 28, middle), 28, 318, enabled ? 1 : 5);
        if (enabled && can_down) button(down, "−", 364, y, 88, 88, false, 40);
        else disabled_button("−", 364, y, 88, 88, 40);
        center(std::to_string(value), 454, top_for_middle(ui, 32, middle, true), 104, 32, enabled ? 1 : 5, true);
        if (enabled && can_up) button(down + 1, "+", 560, y, 88, 88, false, 40);
        else disabled_button("+", 560, y, 88, 88, 40);
    };
    stepper(tr("最短停留（秒）"), 292, statistics_draft.minimum_seconds, StatisticsMinDown,
            statistics_draft.minimum_seconds > 1, statistics_draft.minimum_seconds < std::min(60u, statistics_draft.maximum_seconds));
    stepper(tr("单次上限（秒）"), 404, statistics_draft.maximum_seconds, StatisticsMaxDown,
            statistics_draft.maximum_seconds > std::max(5u, statistics_draft.minimum_seconds), statistics_draft.maximum_seconds < 600);
    wrapped(tr("同一页的有效停留达到最短时长后，按实际时长计入，到达上限后停止。时长为本机估算值。"),
            36, 516, 612, 24, true, 3);
    const bool changed = statistics_draft.enabled != statistics_options.enabled ||
        statistics_draft.minimum_seconds != statistics_options.minimum_seconds || statistics_draft.maximum_seconds != statistics_options.maximum_seconds;
    if (changed) button(StatisticsApply, tr("保存设置"), 36, 628, 612, 96, true);
    else disabled_button(tr("已保存"), 36, 628, 612, 96);
    draw_statistics_data_management(true);
}

void ReaderApp::Impl::draw_statistics() {
    hits.clear();
    canvas.clear();
    const auto* settings_title = tr("统计设置");
    if (statistics_loading) {
        if (const auto mutation = statistics_mutation()) {
            header(statistics_page == StatisticsPage::Book ? statistics_entry(true) : settings_title, 0);
            text(*mutation == StatisticsWork::Kind::Clear ? tr("正在清除…") : tr("正在保存…"), 36, 172, 28, 612);
            return;
        }
    }
    const auto* overview = tr("总览");
    const auto* library = tr("书库");
    const auto* books = tr("书单");
    const auto* day = tr("日期详情");
    const auto* year = tr("年度热力图");
    const auto* month = tr("月历");
    switch (statistics_page) {
    case StatisticsPage::Overview: header(statistics_entry(false), Back, library); break;
    case StatisticsPage::Year: header(year, Back, overview); break;
    case StatisticsPage::Month: header(month, Back, year); break;
    case StatisticsPage::Day: header(day, Back, statistics_day < 0 ? overview : month); break;
    case StatisticsPage::Books: header(tr("统计书单"), Back, overview); break;
    case StatisticsPage::Book: header(statistics_entry(true), Back, statistics_from_details ? tr("详情") :
                                     statistics_book_parent == StatisticsPage::Day ? day : books); break;
    case StatisticsPage::Settings: header(settings_title, Back, overview); break;
    case StatisticsPage::ClearBook: header(statistics_entry(true), 0); break;
    case StatisticsPage::ClearAll: header(settings_title, 0); break;
    }
    if (statistics_loading) {
        text(tr("正在处理统计…"), 36, 172, 28, 612);
        return;
    }
    if (statistics_status != StoreStatus::Ok && statistics_status != StoreStatus::Missing && statistics_status != StoreStatus::Cleared) {
        outline(36, 166, 612, 212, 3);
        canvas.fill_rect(60, 194, 40, 40, 1);
        const int title_top = top_for_middle(ui, 28, 214, true);
        center("!", 60, title_top, 40, 28, 15, true);
        text(tr("统计操作未完成"), 118, title_top, 28, 500, 1, true);
        const bool cleanup_incomplete = statistics_status == StoreStatus::StatisticsCleanupIncomplete;
        wrapped(cleanup_incomplete ? tr("统计已清空，旧统计文件仍留在 TF 卡上。请检查 TF 卡后重试。")
                                   : tr("请检查 TF 卡，再重新读取统计。"), 60, 268, 560, 24, true, 3);
        button(StatisticsRetry, cleanup_incomplete ? tr("重试") : tr("重新读取"), 36, 428, 612, 96, true);
        if (statistics_page == StatisticsPage::Overview)
            value_row(StatisticsSettings, tr("统计设置"), "", "", 552);
        return;
    }
    switch (statistics_page) {
    case StatisticsPage::Overview: draw_statistics_overview(); break;
    case StatisticsPage::Year:
    case StatisticsPage::Month: draw_statistics_calendar(); break;
    case StatisticsPage::Day:
    case StatisticsPage::Books:
    case StatisticsPage::Book: draw_statistics_books(); break;
    case StatisticsPage::Settings: draw_statistics_settings(); break;
    case StatisticsPage::ClearBook:
    case StatisticsPage::ClearAll: {
        const bool all = statistics_page == StatisticsPage::ClearAll;
        text(all ? tr("清除全部阅读统计？") :
                   tr("清除本书阅读统计？"), 36, 160, 32, 612, 1, true);
        int y = 244;
        if (!all) {
            auto& font = library_text_font();
            y += title_lines(font, statistics_book_title, 36, y, 612, 30, true, 2) + 10;
            y += title_lines(font, statistics_book_path, 36, y, 612, 22, false, 2, 3) + 32;
        }
        wrapped(tr("清除后无法恢复。原书、阅读进度和书签将保留。"), 36, y, 612, 28);
        button(Back, tr("取消"), 24, 1080, 306, 96, true);
        danger_button(StatisticsConfirm, all ? tr("清除全部统计") :
                                               tr("清除本书统计"), 354, 1080, 306);
        break;
    }
    }
}

void ReaderApp::Impl::statistics_back() {
    if (statistics_mutating()) return;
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
    if (statistics_loading) return;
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
        case StatisticsApply: save_statistics_options(statistics_draft); break;
        default: return;
        }
        draw_statistics(); overlay(); return;
    } else return;
    load_statistics_page();
}
}
