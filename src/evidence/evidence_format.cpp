#include "evidence_format.hpp"

#include <cstdio>
#include <string>

namespace pal::native_v1::evidence_v1 {
namespace {

constexpr std::uint32_t kCrc32Polynomial = 0xEDB88320U;

} // namespace

std::string incarnation_directory(std::uint64_t incarnation) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "inc-%06llu",
                  static_cast<unsigned long long>(incarnation));
    return buffer;
}

std::string lane_file(std::string_view lane) {
    return std::string(lane) + std::string(kLaneSuffix);
}

std::int64_t lane_ordinal(std::string_view lane) noexcept {
    for (std::size_t index = 0; index < kLanes.size(); ++index) {
        if (kLanes[index] == lane) {
            return static_cast<std::int64_t>(index);
        }
    }
    return -1;
}

std::uint32_t crc32(std::string_view bytes) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (unsigned char byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ (kCrc32Polynomial & (0U - (crc & 1U)));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

std::string crc32_hex(std::string_view bytes) {
    char buffer[9];
    std::snprintf(buffer, sizeof(buffer), "%08x", crc32(bytes));
    return buffer;
}

bool is_utf8(std::string_view text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        auto const lead = static_cast<unsigned char>(text[index]);
        std::size_t extra = 0;
        std::uint32_t code_point = 0;
        if (lead < 0x80U) {
            ++index;
            continue;
        }
        if ((lead & 0xE0U) == 0xC0U) {
            extra = 1;
            code_point = lead & 0x1FU;
        } else if ((lead & 0xF0U) == 0xE0U) {
            extra = 2;
            code_point = lead & 0x0FU;
        } else if ((lead & 0xF8U) == 0xF0U) {
            extra = 3;
            code_point = lead & 0x07U;
        } else {
            return false;
        }
        if (index + extra >= text.size()) {
            return false;
        }
        for (std::size_t offset = 1; offset <= extra; ++offset) {
            auto const continuation = static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xC0U) != 0x80U) {
                return false;
            }
            code_point = (code_point << 6U) | (continuation & 0x3FU);
        }
        if ((extra == 1 && code_point < 0x80U) || (extra == 2 && code_point < 0x800U) ||
            (extra == 3 && code_point < 0x10000U) || code_point > 0x10FFFFU ||
            (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
            return false;
        }
        index += extra + 1;
    }
    return true;
}

std::string_view script_name(Replay script) noexcept {
    switch (script) {
    case Replay::ordinary:
        return "ordinary";
    case Replay::priority_and_barriers:
        return "priority_and_barriers";
    case Replay::stale_teardown:
        return "stale_teardown";
    case Replay::stop_before_accept:
        return "stop_before_accept";
    case Replay::stop_after_accept:
        return "stop_after_accept";
    case Replay::restart:
        return "restart";
    case Replay::revoked_tool:
        return "revoked_tool";
    case Replay::outbox_rejection:
        return "outbox_rejection";
    case Replay::remote_failure:
        return "remote_failure";
    case Replay::transport_loss:
        return "transport_loss";
    case Replay::long_history:
        return "long_history";
    }
    return {};
}

std::string_view wire_name(Wire wire) noexcept {
    switch (wire) {
    case Wire::openai_completion:
        return "openai_completion";
    case Wire::anthropic_messages:
        return "anthropic_messages";
    }
    return {};
}

std::optional<Replay> parse_script(std::string_view name) noexcept {
    for (auto const candidate :
         {Replay::ordinary, Replay::priority_and_barriers, Replay::stale_teardown,
          Replay::stop_before_accept, Replay::stop_after_accept, Replay::restart,
          Replay::revoked_tool, Replay::outbox_rejection, Replay::remote_failure,
          Replay::transport_loss, Replay::long_history}) {
        if (script_name(candidate) == name) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::optional<Wire> parse_wire(std::string_view name) noexcept {
    for (auto const candidate : {Wire::openai_completion, Wire::anthropic_messages}) {
        if (wire_name(candidate) == name) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::string_view turn_kind_name(TurnKind kind) noexcept {
    switch (kind) {
    case TurnKind::chat:
        return "chat";
    case TurnKind::background:
        return "background";
    }
    return {};
}

std::string_view mark_name(Mark mark) noexcept {
    switch (mark) {
    case Mark::queued_user:
        return "queued_user";
    case Mark::reserved:
        return "reserved";
    case Mark::admission_refused:
        return "admission_refused";
    case Mark::safe_point:
        return "safe_point";
    case Mark::effect_submitted:
        return "effect_submitted";
    case Mark::effect_rejected:
        return "effect_rejected";
    case Mark::effect_completed:
        return "effect_completed";
    case Mark::batch_accepted:
        return "batch_accepted";
    case Mark::result_recorded:
        return "result_recorded";
    case Mark::stop_latched:
        return "stop_latched";
    case Mark::local_reply_accepted:
        return "local_reply_accepted";
    case Mark::terminal_stream_accepted:
        return "terminal_stream_accepted";
    case Mark::point_saved:
        return "point_saved";
    case Mark::point_degraded:
        return "point_degraded";
    case Mark::program_finished:
        return "program_finished";
    case Mark::cleanup_pending:
        return "cleanup_pending";
    case Mark::stale:
        return "stale";
    case Mark::illegal:
        return "illegal";
    case Mark::released:
        return "released";
    case Mark::failure:
        return "failure";
    }
    return {};
}

std::string_view operation_name(TraceOp op) noexcept {
    switch (op) {
    case TraceOp::open:
        return "open";
    case TraceOp::preflight:
        return "preflight";
    case TraceOp::interject:
        return "interject";
    case TraceOp::generate:
        return "generate";
    case TraceOp::accept:
        return "accept";
    case TraceOp::invoke:
        return "invoke";
    case TraceOp::seal_round:
        return "seal_round";
    case TraceOp::reply:
        return "reply";
    case TraceOp::close_turn:
        return "close_turn";
    case TraceOp::present_update:
        return "present_update";
    case TraceOp::compact:
        return "compact";
    }
    return {};
}

std::string_view admission_name(Admission admission) noexcept {
    switch (admission) {
    case Admission::eligible:
        return "eligible";
    case Admission::barrier:
        return "barrier";
    case Admission::running:
        return "running";
    case Admission::finalizing:
        return "finalizing";
    case Admission::draining:
        return "draining";
    case Admission::user_priority:
        return "user_priority";
    }
    return {};
}

std::string_view reduction_name(Reduction reduction) noexcept {
    switch (reduction) {
    case Reduction::admit:
        return "admit";
    case Reduction::program_finished:
        return "program_finished";
    case Reduction::cancel:
        return "cancel";
    case Reduction::task_finished:
        return "task_finished";
    case Reduction::effect_completion:
        return "effect_completion";
    }
    return {};
}

std::string_view phase_name(ObservedPhase phase) noexcept {
    switch (phase) {
    case ObservedPhase::idle:
        return "idle";
    case ObservedPhase::running:
        return "running";
    case ObservedPhase::finalizing:
        return "finalizing";
    }
    return {};
}

std::string_view enqueue_name(Enqueue enqueue) noexcept {
    switch (enqueue) {
    case Enqueue::queued:
        return "queued";
    case Enqueue::full:
        return "full";
    case Enqueue::closed:
        return "closed";
    case Enqueue::invalid:
        return "invalid";
    case Enqueue::duplicate:
        return "duplicate";
    }
    return {};
}

std::string_view memory_name(MemoryStatus memory) noexcept {
    switch (memory) {
    case MemoryStatus::closed:
        return "closed";
    case MemoryStatus::pending:
        return "pending";
    case MemoryStatus::unconfirmed:
        return "unconfirmed";
    }
    return {};
}

std::string_view close_point_name(ClosePoint point) noexcept {
    switch (point) {
    case ClosePoint::not_attempted:
        return "not_attempted";
    case ClosePoint::saved:
        return "saved";
    case ClosePoint::degraded:
        return "degraded";
    case ClosePoint::unconfirmed:
        return "unconfirmed";
    }
    return {};
}

std::string_view exit_kind_name(ExitKind kind) noexcept {
    switch (kind) {
    case ExitKind::completed:
        return "completed";
    case ExitKind::interrupted:
        return "interrupted";
    case ExitKind::aborted:
        return "aborted";
    }
    return {};
}

std::string_view fault_kind_name(FaultKind kind) noexcept {
    switch (kind) {
    case FaultKind::schema:
        return "schema";
    case FaultKind::stale:
        return "stale";
    case FaultKind::unavailable:
        return "unavailable";
    case FaultKind::revoked:
        return "revoked";
    case FaultKind::cancelled:
        return "cancelled";
    case FaultKind::outbox_rejected:
        return "outbox_rejected";
    case FaultKind::closure_pending:
        return "closure_pending";
    case FaultKind::transport:
        return "transport";
    case FaultKind::unsupported:
        return "unsupported";
    }
    return {};
}

std::string_view extent_name(Extent extent) noexcept {
    switch (extent) {
    case Extent::not_applied:
        return "not_applied";
    case Extent::applied:
        return "applied";
    case Extent::uncertain:
        return "uncertain";
    }
    return {};
}

} // namespace pal::native_v1::evidence_v1
