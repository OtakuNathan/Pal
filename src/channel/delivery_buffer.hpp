#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#define SM_DEF "delivery_claim_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::channel {
enum class DeliveryKind { reply, stream, status, attachment };
enum class BufferCode { ok, invalid, stale, empty, overflow, foreign_owner, busy };
struct DeliveryLimits {
    std::uint64_t items, bytes;
    bool coalesce = true;
};
struct DeliveryStats {
    std::uint64_t revision = 0, next_sequence = 1, count = 0, bytes = 0;
    bool overflowed = false;
};
struct DeliverySlot {
    std::uint64_t sequence = 0, payload = 0, version = 0;
    DeliveryKind kind = DeliveryKind::reply;
    std::string id, item_id, subtype;
    double queued_at = 0.;
    std::string text, reasoning;
    std::uint64_t opaque_bytes = 0, attempts = 0;
    bool tool_call = false, merged = false;
};
struct DeliveryTail {
    BufferCode code = BufferCode::ok;
    DeliveryStats stats;
    std::uint64_t payload = 0;
};
struct DeliveryAppend {
    std::uint64_t revision;
    DeliverySlot slot;
    bool same_response, same_status_owner;
};
struct DeliveryPop {
    std::uint64_t revision, sequence, version;
};
struct DeliveryIndex {
    std::uint64_t value;
};
struct DeliveryRevision {
    std::uint64_t value;
};
struct DeliveryDiscard {
    std::uint64_t revision;
    std::vector<std::uint64_t> sequences;
};
struct DeliveryMutation {
    BufferCode code = BufferCode::ok;
    DeliveryStats stats;
    // On normal append/pop/replace, these exact payloads no longer have
    // native queue membership. They may be dropped by the language adapter.
    std::vector<std::uint64_t> retired;
};
struct DeliveryView {
    BufferCode code = BufferCode::ok;
    DeliveryStats stats;
    std::vector<DeliverySlot> rows;
};
struct DeliveryClaimReceipt {
    BufferCode code = BufferCode::ok;
    DeliveryStats stats;
    std::uint64_t ticket = 0;
    std::optional<DeliverySlot> row;
};
struct DeliverySettlement {
    std::uint64_t ticket;
    bool accepted;
};
struct DeliveryRetry {
    std::uint64_t ticket;
    double queued_at;
};
struct DeliveryFailureKey {
    std::string id;
};
struct DeliveryFailureObservation {
    std::string id, reason;
    double observed_at, interval;
    bool permanent;
};
struct DeliveryFailureReceipt {
    BufferCode code = BufferCode::ok;
    bool emit = false;
};
struct DeliveryClaimMachine final
    : jacquard::ChannelDeliveryClaimPhase::Machine<DeliveryClaimMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, DeliveryClaimMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(DeliveryClaimMachine::validate_rulebook());

class DeliveryBuffer final {
    const std::thread::id owner_ = std::this_thread::get_id();
    DeliveryLimits limits_;
    DeliveryStats stats_;
    std::deque<DeliverySlot> entries_;
    using ClaimPhase = DeliveryClaimMachine;
    ClaimPhase phase_;
    struct Claim {
        std::uint64_t ticket, sequence, version;
    };
    std::optional<Claim> claim_;
    struct FailureRecord {
        std::string reason;
        double observed_at;
    };
    std::map<std::string, FailureRecord, std::less<>> failures_;

    static constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }
    static bool add(std::uint64_t a, std::uint64_t b, std::uint64_t& result) noexcept {
        if (b > maximum - a)
            return false;
        result = a + b;
        return true;
    }
    static std::optional<std::uint64_t> bytes(DeliverySlot const& row) noexcept {
        std::uint64_t result;
        if (!add(row.text.size(), row.reasoning.size(), result) ||
            !add(result, row.opaque_bytes, result))
            return {};
        return result;
    }
    static bool valid(DeliverySlot const& row) noexcept {
        if (row.sequence || row.version || !row.payload || row.merged ||
            !std::isfinite(row.queued_at) || row.queued_at < 0.)
            return false;
        switch (row.kind) {
        case DeliveryKind::reply:
            return row.reasoning.empty() && row.subtype.empty() && !row.tool_call &&
                   !row.opaque_bytes;
        case DeliveryKind::stream:
            return !row.subtype.empty() && !row.opaque_bytes;
        case DeliveryKind::status:
            return row.text.empty() && row.reasoning.empty() && !row.tool_call;
        case DeliveryKind::attachment:
            return row.text.empty() && row.reasoning.empty() && row.subtype.empty() &&
                   !row.tool_call && !row.opaque_bytes;
        }
        return false;
    }
    static bool text_delta(DeliverySlot const& row) noexcept {
        return row.kind == DeliveryKind::stream && row.subtype == "text_delta" && !row.tool_call;
    }
    static bool status_coalesces(DeliverySlot const& prior, DeliverySlot const& current,
                                 bool same_owner) noexcept {
        if (prior.kind != DeliveryKind::status || current.kind != DeliveryKind::status ||
            prior.subtype != current.subtype)
            return false;
        if (current.subtype == "typing_start" || current.subtype == "working_stop")
            return same_owner;
        return current.subtype == "control_catalog" || current.subtype == "llm_waiting";
    }
    bool pressure() const noexcept {
        return stats_.count > limits_.items || stats_.bytes > limits_.bytes;
    }
    DeliveryMutation failure(BufferCode code) const {
        return {code, stats_, {}};
    }
    DeliveryMutation changed(std::uint64_t bytes, std::vector<std::uint64_t> retired,
                             bool append) noexcept {
        ++stats_.revision;
        stats_.count = entries_.size();
        stats_.bytes = bytes;
        if (append) {
            ++stats_.next_sequence;
            stats_.overflowed |= pressure();
        }
        return {BufferCode::ok, stats_, std::move(retired)};
    }

  public:
    explicit DeliveryBuffer(DeliveryLimits limits) : limits_(limits) {}
    DeliveryBuffer(DeliveryBuffer const&) = delete;
    DeliveryBuffer& operator=(DeliveryBuffer const&) = delete;

    [[nodiscard]] DeliveryTail tail() const noexcept {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, 0};
        return {BufferCode::ok, stats_, entries_.empty() ? 0 : entries_.back().payload};
    }
    [[nodiscard]] DeliveryView peek(std::uint64_t index) const {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (index >= entries_.size())
            return {BufferCode::empty, stats_, {}};
        return {BufferCode::ok, stats_, {entries_[index]}};
    }
    [[nodiscard]] DeliveryView snapshot() const {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        return {BufferCode::ok, stats_, {entries_.begin(), entries_.end()}};
    }
    [[nodiscard]] DeliveryMutation append(DeliveryAppend value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (value.revision != stats_.revision)
            return failure(BufferCode::stale);
        if (stats_.revision == maximum || stats_.next_sequence == maximum)
            return failure(BufferCode::overflow);
        auto& row = value.slot;
        if (!valid(row) || row.payload != stats_.next_sequence ||
            (entries_.empty() && (value.same_response || value.same_status_owner)))
            return failure(BufferCode::invalid);
        auto count = bytes(row);
        if (!count)
            return failure(BufferCode::overflow);
        std::uint64_t total;
        row.sequence = stats_.next_sequence;
        row.version = stats_.revision + 1;
        if (limits_.coalesce && value.same_response && !entries_.empty() &&
            (!claim_ || entries_.size() > 1)) {
            auto& prior = entries_.back();
            if (text_delta(prior) && text_delta(row)) {
                if (!add(stats_.bytes, *count, total) ||
                    row.text.size() > prior.text.max_size() - prior.text.size() ||
                    row.reasoning.size() > prior.reasoning.max_size() - prior.reasoning.size())
                    return failure(BufferCode::overflow);
                // Reserve both strings and the retirement receipt before mutation.
                // The existing text is never reconstructed through the facade.
                std::vector<std::uint64_t> retired{row.payload};
                auto canonical_id = prior.item_id;
                prior.text.reserve(prior.text.size() + row.text.size());
                prior.reasoning.reserve(prior.reasoning.size() + row.reasoning.size());
                prior.text += row.text;
                prior.reasoning += row.reasoning;
                prior.id = std::move(canonical_id);
                prior.attempts = std::max(prior.attempts, row.attempts);
                prior.merged = true;
                prior.version = row.version;
                return changed(total, std::move(retired), true);
            }
            if (status_coalesces(prior, row, value.same_status_owner)) {
                auto previous = bytes(prior);
                if (!previous || *previous > stats_.bytes ||
                    !add(stats_.bytes - *previous, *count, total))
                    return failure(BufferCode::overflow);
                std::vector<std::uint64_t> retired{prior.payload};
                row.id = row.item_id;
                row.sequence = prior.sequence;
                row.queued_at = prior.queued_at;
                prior = std::move(row);
                return changed(total, std::move(retired), true);
            }
        }
        if (!add(stats_.bytes, *count, total))
            return failure(BufferCode::overflow);
        entries_.push_back(std::move(row));
        return changed(total, {}, true);
    }
    [[nodiscard]] DeliveryClaimReceipt claim(DeliveryRevision value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, 0, {}};
        if (value.value != stats_.revision)
            return {BufferCode::stale, stats_, 0, {}};
        if (claim_ || phase_.state() != ClaimPhase::State::Idle)
            return {BufferCode::busy, stats_, 0, {}};
        if (entries_.empty())
            return {BufferCode::empty, stats_, 0, {}};
        if (stats_.revision == maximum)
            return {BufferCode::overflow, stats_, 0, {}};
        // Prepare the detached presentation value before publishing its claim.
        auto row = entries_.front();
        if (!phase_.dispatch<ClaimPhase::Event::Claim>())
            return {BufferCode::invalid, stats_, 0, {}};
        auto ticket = ++stats_.revision;
        claim_.emplace(Claim{ticket, row.sequence, row.version});
        return {BufferCode::ok, stats_, ticket, std::move(row)};
    }
    [[nodiscard]] DeliveryMutation settle(DeliverySettlement value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (!claim_ || phase_.state() != ClaimPhase::State::InFlight ||
            claim_->ticket != value.ticket)
            return failure(BufferCode::stale);
        if (entries_.empty() || entries_.front().sequence != claim_->sequence ||
            entries_.front().version != claim_->version)
            return failure(BufferCode::invalid);
        if (stats_.revision == maximum)
            return failure(BufferCode::overflow);
        if (!value.accepted) {
            if (!phase_.dispatch<ClaimPhase::Event::Retain>())
                return failure(BufferCode::invalid);
            claim_.reset();
            return changed(stats_.bytes, {}, false);
        }
        auto count = bytes(entries_.front());
        if (!count || *count > stats_.bytes)
            return failure(BufferCode::invalid);
        std::vector<std::uint64_t> retired{entries_.front().payload};
        if (!phase_.dispatch<ClaimPhase::Event::Accept>())
            return failure(BufferCode::invalid);
        claim_.reset();
        entries_.pop_front();
        return changed(stats_.bytes - *count, std::move(retired), false);
    }
    [[nodiscard]] DeliveryMutation retry(DeliveryRetry value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (!claim_ || phase_.state() != ClaimPhase::State::InFlight ||
            claim_->ticket != value.ticket)
            return failure(BufferCode::stale);
        if (limits_.coalesce || entries_.empty() || entries_.front().kind != DeliveryKind::reply ||
            entries_.front().sequence != claim_->sequence ||
            entries_.front().version != claim_->version || !std::isfinite(value.queued_at) ||
            value.queued_at < 0.)
            return failure(BufferCode::invalid);
        if (stats_.revision == maximum || stats_.next_sequence == maximum ||
            entries_.front().attempts == maximum)
            return failure(BufferCode::overflow);
        // A fresh tail slot retains the exact original opaque payload and
        // presentation text. Allocate the candidate before retiring its head.
        auto candidate = entries_.front();
        candidate.sequence = stats_.next_sequence;
        candidate.version = stats_.revision + 1;
        candidate.queued_at = value.queued_at;
        ++candidate.attempts;
        entries_.push_back(std::move(candidate));
        if (!phase_.dispatch<ClaimPhase::Event::Retry>()) {
            entries_.pop_back();
            return failure(BufferCode::invalid);
        }
        claim_.reset();
        entries_.pop_front();
        return changed(stats_.bytes, {}, true);
    }
    [[nodiscard]] DeliveryFailureReceipt forget_failure(DeliveryFailureKey value) {
        if (!on_owner())
            return {BufferCode::foreign_owner};
        if (limits_.coalesce)
            return {BufferCode::invalid};
        failures_.erase(value.id);
        return {};
    }
    [[nodiscard]] DeliveryFailureReceipt observe_failure(DeliveryFailureObservation value) {
        if (!on_owner())
            return {BufferCode::foreign_owner};
        if (limits_.coalesce || !std::isfinite(value.observed_at) || value.observed_at < 0. ||
            !std::isfinite(value.interval) || value.interval < 0.)
            return {BufferCode::invalid};
        if (value.reason.empty())
            value.reason = "delivery_failed";
        if (value.permanent) {
            failures_.erase(value.id);
            return {BufferCode::ok, true};
        }
        auto prior = failures_.find(value.id);
        if (prior != failures_.end() && prior->second.reason == value.reason &&
            value.observed_at - prior->second.observed_at < value.interval)
            return {BufferCode::ok, false};
        failures_.insert_or_assign(std::move(value.id),
                                   FailureRecord{std::move(value.reason), value.observed_at});
        return {BufferCode::ok, true};
    }
    [[nodiscard]] DeliveryMutation pop(DeliveryPop value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (value.revision != stats_.revision)
            return failure(BufferCode::stale);
        if (claim_)
            return failure(BufferCode::busy);
        if (entries_.empty())
            return failure(BufferCode::empty);
        if (entries_.front().sequence != value.sequence ||
            entries_.front().version != value.version)
            return failure(BufferCode::stale);
        if (stats_.revision == maximum)
            return failure(BufferCode::overflow);
        auto count = bytes(entries_.front());
        if (!count || *count > stats_.bytes)
            return failure(BufferCode::invalid);
        std::vector<std::uint64_t> retired{entries_.front().payload};
        entries_.pop_front();
        return changed(stats_.bytes - *count, std::move(retired), false);
    }
    [[nodiscard]] DeliveryMutation discard_streams(DeliveryDiscard value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (value.revision != stats_.revision)
            return failure(BufferCode::stale);
        if (value.sequences.empty())
            return {BufferCode::ok, stats_, {}};
        if (stats_.revision == maximum)
            return failure(BufferCode::overflow);
        // A selection is an exact ordered subsequence of currently queued
        // stream slots. Validate everything before removing any payload.
        std::vector<std::uint64_t> retired;
        retired.reserve(value.sequences.size());
        std::uint64_t remaining = stats_.bytes;
        std::size_t index = 0;
        for (auto const& row : entries_) {
            if (index == value.sequences.size())
                break;
            if (row.sequence != value.sequences[index])
                continue;
            auto count = bytes(row);
            if (row.kind != DeliveryKind::stream || !count || *count > remaining)
                return failure(BufferCode::invalid);
            if (!claim_ || row.sequence != claim_->sequence) {
                remaining -= *count;
                retired.push_back(row.payload);
            }
            ++index;
        }
        if (index != value.sequences.size())
            return failure(BufferCode::invalid);
        index = 0;
        std::erase_if(entries_, [&](DeliverySlot const& row) {
            if (index == value.sequences.size() || row.sequence != value.sequences[index])
                return false;
            ++index;
            return !claim_ || row.sequence != claim_->sequence;
        });
        return changed(remaining, std::move(retired), false);
    }
    [[nodiscard]] DeliveryMutation drain(DeliveryRevision value) {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (value.value != stats_.revision)
            return failure(BufferCode::stale);
        if (claim_)
            return failure(BufferCode::busy);
        if (entries_.empty())
            return {BufferCode::ok, stats_, {}};
        if (stats_.revision == maximum)
            return failure(BufferCode::overflow);
        std::vector<std::uint64_t> retired;
        retired.reserve(entries_.size());
        for (auto const& row : entries_)
            retired.push_back(row.payload);
        entries_.clear();
        return changed(0, std::move(retired), false);
    }
    [[nodiscard]] DeliveryMutation reset_pressure(std::uint64_t revision) noexcept {
        if (!on_owner())
            return {BufferCode::foreign_owner, {}, {}};
        if (revision != stats_.revision)
            return failure(BufferCode::stale);
        if (stats_.revision == maximum)
            return failure(BufferCode::overflow);
        ++stats_.revision;
        stats_.overflowed = pressure();
        return {BufferCode::ok, stats_, {}};
    }
};
}
