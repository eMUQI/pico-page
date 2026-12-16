#include "chapter_jump.h"

#include <algorithm>
#include <limits>
#include <new>
#include <numeric>

namespace pico_page::chapter_jump {
namespace {

constexpr auto no_toc_entry = std::numeric_limits<std::uint16_t>::max();

std::uint64_t scale_percent(std::uint64_t total, std::uint64_t percent) {
    return total / 100 * percent + total % 100 * percent / 100;
}

std::optional<Position> counted_position(const std::vector<SpineItem>& spine, const PageIndices& pages,
                                         std::uint64_t percent) {
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < spine.size(); ++i) {
        if (!spine[i].linear) continue;
        for (const auto& part : pages[i]) {
            if (part.size() > std::numeric_limits<std::uint64_t>::max() - total) return std::nullopt;
            total += part.size();
        }
    }
    if (!total) return std::nullopt;
    const auto target_page = total / 100 * percent + (total % 100 * percent + 99) / 100;
    auto remaining = target_page - 1;
    for (std::size_t i = 0; i < spine.size(); ++i) {
        if (!spine[i].linear) continue;
        for (std::uint32_t part = 0; part < pages[i].size() && part < kLastChapterPart; ++part) {
            const auto& starts = pages[i][part];
            if (remaining < starts.size())
                return Position{PositionKind::Start, i, part, starts[static_cast<std::size_t>(remaining)]};
            remaining -= starts.size();
        }
    }
    return std::nullopt;
}

}

std::optional<std::size_t> toc_index(std::size_t count, std::uint64_t ordinal) {
    if (!ordinal || ordinal > count) return std::nullopt;
    return static_cast<std::size_t>(ordinal - 1);
}

std::optional<Position> epub_position(const std::vector<SpineItem>& spine, const PageIndices* pages,
                                      std::uint64_t percent) {
    if (percent > 100) return std::nullopt;
    const auto linear = [](const SpineItem& item) { return item.linear; };
    if (percent == 100) {
        const auto last = std::find_if(spine.rbegin(), spine.rend(), linear);
        if (last == spine.rend()) return std::nullopt;
        return Position{PositionKind::End, static_cast<std::size_t>(last.base() - spine.begin() - 1),
                        kLastChapterPart, 0};
    }
    if (percent == 0) {
        const auto first = std::find_if(spine.begin(), spine.end(), linear);
        if (first == spine.end()) return std::nullopt;
        return Position{PositionKind::Start, static_cast<std::size_t>(first - spine.begin()), 0, 0};
    }
    if (pages && pages->size() == spine.size()) {
        if (const auto position = counted_position(spine, *pages, percent)) return position;
    }
    std::uint64_t total = 0;
    for (const auto& item : spine) {
        if (!item.linear) continue;
        const auto weight = std::max<std::uint32_t>(1, item.bytes);
        if (weight > std::numeric_limits<std::uint64_t>::max() - total) return std::nullopt;
        total += weight;
    }
    auto remaining = scale_percent(total, percent);
    for (std::size_t i = 0; i < spine.size(); ++i) {
        if (!spine[i].linear) continue;
        const auto weight = std::max<std::uint32_t>(1, spine[i].bytes);
        if (remaining < weight) return Position{remaining ? PositionKind::SourceByte : PositionKind::Start,
                                                i, 0, static_cast<std::uint32_t>(remaining)};
        remaining -= weight;
    }
    return std::nullopt;
}

std::optional<Position> txt_position(std::uint32_t bytes, const std::vector<std::uint32_t>& offsets,
                                     std::uint64_t percent) {
    if (!bytes || percent > 100) return std::nullopt;
    if (percent == 100) return Position{PositionKind::End, 0, kLastChapterPart, 0};
    const auto target = static_cast<std::uint32_t>(scale_percent(bytes, percent));
    if (!target) return Position{PositionKind::Start, 0, 0, 0};
    if (offsets.empty()) return Position{PositionKind::SourceByte, 0, target / kTxtPartBytes, target};
    if (offsets.front() != 0 || offsets.back() != bytes) return std::nullopt;
    const auto next = std::upper_bound(offsets.begin(), offsets.end(), target);
    return Position{PositionKind::SourceByte, 0, static_cast<std::uint32_t>(next - offsets.begin() - 1), target};
}

std::optional<std::size_t> containing_txt_heading(const std::vector<TxtHeading>& headings, std::uint32_t bytes,
                                                  const Position& position) {
    const auto byte = position.kind == PositionKind::End ? bytes :
        position.kind == PositionKind::SourceByte ? position.offset : 0U;
    const auto next = std::upper_bound(headings.begin(), headings.end(), byte,
        [](std::uint32_t value, const TxtHeading& heading) { return value < heading.byte_offset; });
    if (next == headings.begin()) return std::nullopt;
    return static_cast<std::size_t>(next - headings.begin() - 1);
}

std::optional<std::size_t> txt_entry_at(const std::vector<TxtHeading>& headings, std::uint32_t part,
                                        std::size_t offset) {
    const auto next = std::upper_bound(headings.begin(), headings.end(), std::make_pair(part, offset),
        [](const auto& position, const TxtHeading& heading) {
            return position.first < heading.part ||
                (position.first == heading.part && position.second < heading.offset);
        });
    if (next == headings.begin()) return std::nullopt;
    return static_cast<std::size_t>(next - headings.begin() - 1);
}

std::optional<std::size_t> epub_entry_at(const std::vector<TocEntry>& toc, const Chapter& chapter,
                                         std::size_t offset) {
    const auto& fragments = chapter.fragments;
    std::unique_ptr<std::uint16_t[]> order;
    std::size_t lookups = 0;
    const auto find_target = [&](const std::string& id, std::uint32_t& target) {
        constexpr std::size_t linear_search_limit = 16, max_indexed_fragments = 8192;
        if (++lookups == linear_search_limit && fragments.size() > linear_search_limit &&
            fragments.size() <= max_indexed_fragments) {
            order.reset(new (std::nothrow) std::uint16_t[fragments.size()]);
            if (order) {
                auto* end = order.get() + fragments.size();
                std::iota(order.get(), end, std::uint16_t{0});
                std::sort(order.get(), end, [&](auto a, auto b) {
                    const auto cmp = fragments[a].id.compare(fragments[b].id);
                    return cmp ? cmp < 0 : a < b;
                });
            }
        }
        if (!order) return chapter.fragment_offset(id, target);
        auto* const end = order.get() + fragments.size();
        const auto* found = std::lower_bound(order.get(), end, id,
            [&](auto index, const auto& key) { return fragments[index].id < key; });
        if (found == end || fragments[*found].id != id) return false;
        target = fragments[*found].offset;
        return true;
    };
    std::optional<std::size_t> current, resource_entry;
    std::uint32_t best = 0;
    for (std::size_t i = 0; i < toc.size(); ++i) {
        if (toc[i].resource != chapter.resource) continue;
        if (toc[i].fragment.empty()) { resource_entry = i; continue; }
        std::uint32_t target = 0;
        if (find_target(toc[i].fragment, target) && target <= offset && target >= best) {
            current = i;
            best = target;
        }
    }
    if (current) return current;
    const auto preceding = chapter.preceding_toc_entry.value_or(toc.size());
    if (preceding < toc.size() && toc[preceding].resource == chapter.resource && !toc[preceding].fragment.empty())
        return preceding;
    return resource_entry;
}

std::optional<std::size_t> saved_entry(EpubDocument& document, const Anchor& anchor,
                                       const std::function<bool()>& stop) {
    if (document.txt_index()) {
        const auto part = document.txt_part_for_anchor(anchor);
        if (!part) return std::nullopt;
        return txt_entry_at(document.metadata().txt_headings, *part, anchor.offset);
    }
    const auto& toc = document.toc();
    std::optional<std::size_t> entry;
    for (std::size_t i = 0; i < toc.size(); ++i) {
        if (toc[i].resource != anchor.resource) continue;
        if (!entry || (toc[*entry].fragment.empty() && toc[i].fragment.empty())) {
            entry = i;
            continue;
        }
        std::size_t index;
        if (!document.chapter_index_for(anchor.resource, index)) return std::nullopt;
        Chapter chapter;
        std::uint32_t offset = 0;
        std::string error;
        const auto matches = [&](const Chapter& part) { return part.offset_for(anchor, offset); };
        if (!document.find_chapter_part(index, chapter, error, ChapterLoad::Reading, matches, stop))
            return std::nullopt;
        return epub_entry_at(toc, chapter, offset);
    }
    return entry;
}

EpubTocIndex::EpubTocIndex(const std::vector<TocEntry>& toc, const std::vector<SpineItem>& spine) {
    if (toc.empty() || toc.size() > no_toc_entry || spine.empty() || spine.size() > no_toc_entry) return;
    auto resource_order = std::unique_ptr<std::uint16_t[]>(new (std::nothrow) std::uint16_t[toc.size()]);
    if (!resource_order) return;
    entry_for_spine_.reset(new (std::nothrow) std::uint16_t[spine.size()]);
    if (!entry_for_spine_) return;
    spine_size_ = spine.size();
    auto* const begin = resource_order.get();
    auto* const end = begin + toc.size();
    std::iota(begin, end, std::uint16_t{0});
    std::sort(begin, end, [&](auto left, auto right) {
        const auto order = toc[left].resource.compare(toc[right].resource);
        return order ? order < 0 : left < right;
    });

    auto preceding_entry = no_toc_entry;
    for (std::size_t i = 0; i < spine_size_; ++i) {
        const auto& resource = spine[i].resource;
        const auto first = std::lower_bound(begin, end, resource,
            [&](auto entry, const auto& key) { return toc[entry].resource < key; });
        if (first == end || toc[*first].resource != resource) {
            entry_for_spine_[i] = preceding_entry;
            continue;
        }
        entry_for_spine_[i] = *first;
        const auto next = std::upper_bound(first, end, resource,
            [&](const auto& key, auto entry) { return key < toc[entry].resource; });
        preceding_entry = *(next - 1);
    }
}

std::optional<std::size_t> EpubTocIndex::containing_entry(std::size_t spine_index) const {
    if (!entry_for_spine_ || spine_index >= spine_size_) return std::nullopt;
    const auto entry = entry_for_spine_[spine_index];
    if (entry == no_toc_entry) return std::nullopt;
    return entry;
}

}
