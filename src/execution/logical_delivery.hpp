#pragma once
#include "../include/pal_native/transfer.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace pal::native_v1::execution::logical {
// Line intervals are signed only at the legacy restore/delivery seam. The
// reducer canonicalizes them before producing any file authority. Lifetime
// counters are distinct and checked independently for overflow.
using Line = std::int64_t;
using Turn = std::uint64_t;
using Range = std::pair<Line, Line>;
using Fragment = std::tuple<Line, Line, Line, Line>;
using Ranges = std::vector<Range>;
using Fragments = std::vector<Fragment>;
struct MergedFragments {
    Fragments fragments;
    std::vector<Line> completed;
};
inline Ranges merge_ranges(Ranges input, bool zero_based) {
    Ranges normalized;
    normalized.reserve(input.size());
    for (auto [start, end] : input) {
        if (zero_based ? end <= start : end < start)
            continue;
        auto minimum = zero_based ? Line{0} : Line{1};
        normalized.emplace_back(std::max(minimum, start), std::max(minimum, end));
    }
    std::sort(normalized.begin(), normalized.end());
    Ranges merged;
    merged.reserve(normalized.size());
    for (auto [start, end] : normalized) {
        bool separate = merged.empty();
        if (!separate) {
            auto previous = merged.back().second;
            separate = start > previous && (zero_based || start - previous > 1);
        }
        if (separate)
            merged.emplace_back(start, end);
        else
            merged.back().second = std::max(merged.back().second, end);
    }
    return merged;
}
inline MergedFragments merge_fragments(Fragments input) {
    std::map<std::pair<Line, Line>, Ranges> grouped;
    for (auto [line, start, end, length] : input) {
        if (line <= 0 || length <= 0 || end <= start)
            continue;
        grouped[{line, length}].emplace_back(std::max<Line>(0, start), std::min(length, end));
    }
    MergedFragments output;
    for (auto item = grouped.begin(); item != grouped.end(); ++item) {
        auto [line, length] = item->first;
        auto ranges = std::exchange(item->second, {});
        auto merged = merge_ranges(transfer::move(ranges), true);
        for (auto [start, end] : merged)
            output.fragments.emplace_back(line, start, end, length);
        if (!merged.empty() && merged.front().first == 0 && merged.front().second >= length)
            output.completed.push_back(line);
    }
    return output;
}
enum class SnapshotSource { delivery, mutation };
struct Snapshot {
    std::string file_key, digest;
    Line total_lines;
    bool complete;
    Turn created, expires;
    SnapshotSource source;
};
struct Lease {
    std::string result_id, file_key, digest;
    Line total_lines;
    Ranges standalone, inherited;
    std::vector<std::string> parents;
    bool empty_file = false, complete_file = false;
    std::string operation, before_digest;
    Turn created = 0;
    Fragments fragments;
};
struct Span {
    Line start_line, end_line, visible_start, visible_end, line_length;
};
struct Delivery {
    std::string result_id, file_key, digest;
    Line total_lines;
    std::vector<Span> spans;
    bool empty_file = false, complete_file = false;
    std::string operation, before_digest{};
    Ranges inherited{};
    std::vector<std::string> parents{};
};
struct Grant {
    std::string file_key, digest;
    Line total_lines;
    Ranges covered;
    bool empty_file;
    Fragments fragments;
    std::vector<std::string> result_ids;
};
using Leases = std::map<std::string, Lease, std::less<>>;
using Snapshots = std::map<std::string, Snapshot, std::less<>>;
inline bool complete(Ranges const* ranges, Line total) {
    return total > 0 && std::any_of(ranges->begin(), ranges->end(),
                                    [total](Range r) { return r.first <= 1 && r.second >= total; });
}
inline std::optional<Grant> grant(Leases const* leases, std::string file, std::string digest,
                                  std::optional<std::set<std::string, std::less<>>> visible) {
    auto active = [filter = &visible](std::string_view id) {
        return !*filter || (*filter)->contains(id);
    };
    Lease const* newest = nullptr;
    for (auto it = leases->cbegin(); it != leases->cend(); ++it) {
        auto const* lease = &it->second;
        if (active(it->first) && lease->file_key == file &&
            (digest.empty() || lease->digest == digest)) {
            if (!newest || std::tie(lease->created, lease->result_id) >
                               std::tie(newest->created, newest->result_id))
                newest = lease;
        }
    }
    if (!newest)
        return {};
    auto selected = digest.empty() ? newest->digest : digest;
    Ranges ranges;
    Fragments fragments;
    std::set<std::string, std::less<>> results;
    Line total = 0;
    bool empty = false;
    for (auto row = leases->cbegin(); row != leases->cend(); ++row) {
        auto const* lease = &row->second;
        if (!active(row->first) || lease->file_key != file || lease->digest != selected)
            continue;
        total = std::max(total, lease->total_lines);
        ranges.insert(ranges.end(), lease->standalone.begin(), lease->standalone.end());
        fragments.insert(fragments.end(), lease->fragments.begin(), lease->fragments.end());
        results.insert(lease->result_id);
        empty |= lease->empty_file;
        if (lease->complete_file && lease->total_lines > 0)
            ranges.emplace_back(1, lease->total_lines);
        bool parents = !lease->parents.empty(), before = false;
        for (auto parent = lease->parents.cbegin(); parent != lease->parents.cend(); ++parent) {
            auto it = leases->find(*parent);
            if (!active(*parent) || it == leases->end() || it->second.file_key != lease->file_key) {
                parents = false;
                break;
            }
            before |= it->second.digest == lease->before_digest;
        }
        if (parents && before) {
            ranges.insert(ranges.end(), lease->inherited.begin(), lease->inherited.end());
            results.insert(lease->parents.begin(), lease->parents.end());
        }
    }
    bool has_fragments = !fragments.empty();
    auto merged = merge_fragments(transfer::move(fragments));
    for (auto line : merged.completed)
        ranges.emplace_back(line, line);
    auto covered = merge_ranges(transfer::move(ranges), false);
    if (covered.empty() && !empty && !has_fragments)
        return {};
    return Grant{transfer::move(file),
                 transfer::move(selected),
                 total,
                 transfer::move(covered),
                 empty,
                 transfer::move(merged).fragments,
                 {results.begin(), results.end()}};
}
enum class DeliveryCode { ok, invalid, overflow };
struct DeliveryPlan {
    DeliveryCode code;
    std::optional<Lease> lease;
    std::optional<Snapshot> snapshot;
};
// Prepare both values before the store is changed. The caller commits the
// prepared map nodes on the owner lane. Invalid delivery cannot widen an
// existing grant or replace its remembered digest.
inline DeliveryPlan prepare_delivery(Delivery const* d, Leases const* leases,
                                     Snapshots const* snapshots, Turn turn, Turn retention) {
    if (d->result_id.empty() || d->file_key.empty() || d->digest.empty() || d->total_lines < 0 ||
        retention == 0)
        return {DeliveryCode::invalid, {}, {}};
    auto previous = leases->find(d->result_id);
    bool merge = previous != leases->end() && previous->second.digest == d->digest &&
                 previous->second.file_key == d->file_key;
    Ranges ranges = merge ? previous->second.standalone : Ranges{};
    Fragments fragments = merge ? previous->second.fragments : Fragments{};
    for (auto span = d->spans.cbegin(); span != d->spans.cend(); ++span) {
        if (span->start_line > 0 && span->end_line >= span->start_line &&
            span->visible_start <= 0 && span->visible_end >= span->line_length)
            ranges.emplace_back(span->start_line, span->end_line);
        if (span->start_line == span->end_line && span->line_length > 0)
            fragments.emplace_back(span->start_line, span->visible_start, span->visible_end,
                                   span->line_length);
    }
    auto merged = merge_fragments(transfer::move(fragments));
    for (auto line : merged.completed)
        ranges.emplace_back(line, line);
    if (d->complete_file && d->total_lines > 0)
        ranges.emplace_back(1, d->total_lines);
    auto inherited = d->inherited;
    auto parents = d->parents;
    if (merge) {
        inherited.insert(inherited.end(), previous->second.inherited.begin(),
                         previous->second.inherited.end());
        parents.insert(parents.end(), previous->second.parents.begin(),
                       previous->second.parents.end());
    }
    std::sort(parents.begin(), parents.end());
    parents.erase(std::unique(parents.begin(), parents.end()), parents.end());
    auto covered = merge_ranges(transfer::move(ranges), false);
    bool delivered = d->empty_file || d->complete_file || complete(&covered, d->total_lines);
    Lease lease{d->result_id,
                d->file_key,
                d->digest,
                d->total_lines,
                transfer::move(covered),
                merge_ranges(transfer::move(inherited), false),
                transfer::move(parents),
                d->empty_file || (merge && previous->second.empty_file),
                d->complete_file || (merge && previous->second.complete_file),
                d->operation,
                d->before_digest,
                turn,
                transfer::move(merged).fragments};
    auto remembered = snapshots->find(d->file_key);
    if (remembered != snapshots->end() && remembered->second.source == SnapshotSource::mutation &&
        remembered->second.digest != d->digest && d->operation == "read")
        return {DeliveryCode::ok, transfer::move(lease), {}};
    if (turn > std::numeric_limits<Turn>::max() - retention)
        return {DeliveryCode::overflow, {}, {}};
    return {DeliveryCode::ok, transfer::move(lease),
            Snapshot{d->file_key, d->digest, d->total_lines, delivered, turn, turn + retention,
                     d->operation == "edit" || d->operation == "write" ? SnapshotSource::mutation
                                                                       : SnapshotSource::delivery}};
}
}
