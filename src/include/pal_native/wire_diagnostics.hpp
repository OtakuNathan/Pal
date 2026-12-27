#pragma once
#include "transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace pal::native_v1::ir {

// A diagnostic describes provider-visible bytes, never replay authority.
// Immutable unit pins share the exact frozen L, while a request owns only
// its new unit blocks and small component receipts. No prompt bytes cross
// the facade for comparison.
enum class WireComponent : std::uint8_t { stable, history, dynamic, unknown, tools, count };
using WireHash = std::array<std::uint8_t, 32>;
struct WireDigest {
    WireHash hash{};
    std::uint64_t bytes = 0;
    friend bool operator==(WireDigest, WireDigest) = default;
};
struct WireUnit {
    WireComponent region;
    WireDigest digest;
};
class WireUnitBatch final {
    const std::vector<WireUnit> units_;
    const std::vector<std::size_t> non_dynamic_;
    friend class NativeValues;
    static std::vector<std::size_t> prefix(std::span<WireUnit const> units) {
        std::vector<std::size_t> result;
        result.reserve(units.size() + 1);
        result.push_back(0);
        for (auto unit : units)
            result.push_back(result.back() + (unit.region != WireComponent::dynamic));
        return result;
    }

  public:
    explicit WireUnitBatch(std::vector<WireUnit> units)
        : units_(transfer::move(units)), non_dynamic_(prefix(units_)) {}
    std::size_t size() const noexcept {
        return units_.size();
    }
    WireUnit at(std::size_t position) const noexcept {
        return units_[position];
    }
    std::size_t non_dynamic(std::size_t begin, std::size_t end) const noexcept {
        return non_dynamic_[end] - non_dynamic_[begin];
    }
};
struct WireUnitSlice {
    WireUnitBatchRef batch;
    std::size_t begin = 0, end = 0;
    // Native compact may invalidate old span claims without modifying bytes.
    // Such units become history; the exact unit identity remains unchanged.
    bool history_override = false;
    std::size_t size() const noexcept {
        return end - begin;
    }
    std::size_t non_dynamic(std::size_t first, std::size_t last) const noexcept {
        return history_override ? last - first : batch->non_dynamic(first, last);
    }
    WireUnit at(std::size_t position) const noexcept {
        auto item = batch->at(position);
        if (history_override)
            item.region = WireComponent::history;
        return item;
    }
};
struct WireDescriptionData {
    std::vector<WireUnitSlice> slices;
    std::array<WireDigest, static_cast<std::size_t>(WireComponent::count)> components{};
    WireHash parameters{};
    std::uint64_t count = 0, non_dynamic = 0;
};
struct WireComparison;
struct WireDescriptionSummary {
    std::array<WireDigest, static_cast<std::size_t>(WireComponent::count)> components{};
    WireHash parameters{};
    std::uint64_t count = 0, non_dynamic = 0;
};
struct WireDescriptionExport {
    WireDescriptionSummary summary;
    std::vector<WireUnit> units;
};
class WireDescription final {
    const WireDescriptionData data_;
    lease::access::shared_access<WireDescriptionData const> read_;

  public:
    explicit WireDescription(WireDescriptionData data)
        : data_(transfer::move(data)), read_(lease::access::make_ro(data_)) {}
    WireDescription(WireDescription const&) = delete;
    WireDescription& operator=(WireDescription const&) = delete;
    [[nodiscard]] WireDescriptionSummary summary() const noexcept {
        return {read_->components, read_->parameters, read_->count, read_->non_dynamic};
    }
    friend WireComparison compare_wire_descriptions(WireDescriptionRef, WireDescriptionRef);
    template <class F> auto read(F fn) const {
        using Result = std::invoke_result_t<F, WireDescriptionData const&>;
        static_assert(std::is_void_v<Result> || std::is_same_v<Result, WireComparison> ||
                          std::is_same_v<Result, WireDescriptionSummary> ||
                          std::is_same_v<Result, WireDescriptionExport>,
                      "wire diagnostic read returns owning facts only");
        auto ro = read_;
        return ro.read(transfer::move(fn));
    }
};
enum class WireChange : std::uint8_t {
    first_request,
    tools_changed,
    parameters_changed,
    prefix_changed,
    dynamic_changed,
    history_appended,
    unchanged
};
struct WireComparison {
    WireChange reason = WireChange::first_request;
    bool prefix_preserved = false;
    std::optional<bool> dynamic_unchanged;
    std::optional<std::uint64_t> first_different_item;
    std::optional<WireComponent> first_different_component;
    // Measurement facts: shared-unit skips are independent of L cardinality.
    std::uint64_t compared_units = 0, shared_units_skipped = 0;
};

namespace wire_diagnostic_detail {
using Read = lease::access::shared_access<WireDescriptionData const>;
class Cursor {
    Read description_;
    std::size_t slice_ = 0, position_ = 0;
    void normalize() noexcept {
        while (slice_ < description_->slices.size() &&
               position_ == description_->slices[slice_].end) {
            ++slice_;
            if (slice_ < description_->slices.size())
                position_ = description_->slices[slice_].begin;
        }
    }

  public:
    explicit Cursor(Read value) : description_(value) {
        if (!value->slices.empty())
            position_ = value->slices.front().begin;
        normalize();
    }
    bool end() const noexcept {
        return slice_ == description_->slices.size();
    }
    bool same_slice(Cursor const* other, bool filtered) const noexcept {
        return description_->slices[slice_].batch ==
                   other->description_->slices[other->slice_].batch &&
               position_ == other->position_ &&
               (!filtered || description_->slices[slice_].history_override ==
                                 other->description_->slices[other->slice_].history_override);
    }
    std::size_t non_dynamic(std::size_t count) const noexcept {
        return description_->slices[slice_].non_dynamic(position_, position_ + count);
    }
    std::size_t position() const noexcept {
        return position_;
    }
    std::size_t remaining() const noexcept {
        return description_->slices[slice_].end - position_;
    }
    WireUnit unit() const noexcept {
        return description_->slices[slice_].at(position_);
    }
    void advance(std::size_t count) noexcept {
        position_ += count;
        normalize();
    }
    void skip_dynamic() noexcept {
        while (!end()) {
            if (description_->slices[slice_].non_dynamic(position_,
                                                         description_->slices[slice_].end) == 0)
                advance(remaining());
            else if (unit().region == WireComponent::dynamic)
                advance(1);
            else
                break;
        }
    }
};
struct Match {
    std::uint64_t matched = 0, compared = 0, shared = 0;
    bool before_end = false, after_end = false;
    std::optional<WireComponent> differing_component;
};
inline Match match(Read before, Read after, bool filtered) noexcept {
    Cursor a(before), b(after);
    Match result;
    while (true) {
        if (filtered) {
            a.skip_dynamic();
            b.skip_dynamic();
        }
        if (a.end() || b.end())
            break;
        // Raw identity is independent of span attribution. When comparing the
        // filtered prefix, skip only if shared units also have the same effective
        // labels. No unit-by-unit walk through the immutable common L.
        if (a.same_slice(&b, filtered)) {
            auto n = std::min(a.remaining(), b.remaining());
            auto matched = filtered ? a.non_dynamic(n) : n;
            result.matched += matched;
            result.shared += n;
            a.advance(n);
            b.advance(n);
            continue;
        }
        ++result.compared;
        if (a.unit().digest != b.unit().digest)
            break;
        ++result.matched;
        a.advance(1);
        b.advance(1);
    }
    result.before_end = a.end();
    result.after_end = b.end();
    if (!b.end())
        result.differing_component.emplace(b.unit().region);
    else if (!a.end())
        result.differing_component.emplace(a.unit().region);
    return result;
}
}
inline WireComparison compare_wire_descriptions(WireDescriptionRef before,
                                                WireDescriptionRef after) {
    if (!before || !after)
        return {};
    const auto a = before->read_;
    const auto b = after->read_;
    auto raw = wire_diagnostic_detail::match(a, b, false);
    auto prefix = wire_diagnostic_detail::match(a, b, true);
    auto component = [](WireComponent c) { return static_cast<std::size_t>(c); };
    bool tools = a->components[component(WireComponent::tools)] ==
                 b->components[component(WireComponent::tools)];
    bool parameters = a->parameters == b->parameters;
    bool dynamic = a->components[component(WireComponent::dynamic)] ==
                   b->components[component(WireComponent::dynamic)];
    WireComparison result;
    result.reason = !tools                            ? WireChange::tools_changed
                    : !parameters                     ? WireChange::parameters_changed
                    : !prefix.before_end              ? WireChange::prefix_changed
                    : !dynamic                        ? WireChange::dynamic_changed
                    : a->non_dynamic < b->non_dynamic ? WireChange::history_appended
                                                      : WireChange::unchanged;
    result.prefix_preserved = prefix.before_end && tools && parameters;
    result.dynamic_unchanged.emplace(dynamic);
    if (!raw.before_end || !raw.after_end)
        result.first_different_item.emplace(raw.matched);
    if (!tools)
        result.first_different_component.emplace(WireComponent::tools);
    else if (raw.differing_component)
        result.first_different_component.emplace(*raw.differing_component);
    result.compared_units = raw.compared + prefix.compared;
    result.shared_units_skipped = raw.shared + prefix.shared;
    return result;
}
}
