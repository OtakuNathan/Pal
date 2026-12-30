#pragma once
#include "effect_facts.hpp"

#include "pal_native/human_body.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1 {

// A prepared internal runtime observation and its opening delivery authority
// are kept by the business owner, not turned into a synthetic user message.
// The reference names that immutable record for a single resident session.
struct BackgroundInput {
    std::string turn_id;
    std::uint64_t reference;
};
// Session- and ticket-checked references to edge-owned records, not serialized
// prompts, Python object addresses, provider keys, or transferable authority.
struct DraftRef {
    std::uint64_t value;
};
struct BatchRef {
    std::uint64_t value;
};

struct Point {
    Persistence persistence;
};
struct Prepared {};
struct NeedsCompaction {
    std::uint64_t target_input_budget = 0;
    std::uint64_t reserved_output_tokens = 0;
};
struct OpenBackground {
    BackgroundInput opening;
    using Result = Point;
};
enum class RoundMode : std::uint8_t { ordinary, finalization };
// Only a closed/unpublished round may compact. The resident decides the
// logical-turn limit; the Memory owner performs the atomic installation.
struct CompactionInstalled {};
struct CompactionUnchanged {};
struct CallPosition {
    std::size_t index, count;
    std::uint64_t sequence;
    constexpr CallPosition(std::size_t i, std::size_t n, std::uint64_t s) noexcept
        : index(i), count(n), sequence(s) {}
    constexpr bool valid() const noexcept {
        return index < count && index <= sequence &&
               sequence < std::numeric_limits<std::uint64_t>::max();
    }
};
struct Invoke {
    BatchRef batch;
    CallId id;
    CallPosition position;
    using Result = RecordedResult;
};
// Finish tool context after the complete batch (or finish an answer-only round),
// then checkpoint. A failed save leaves RAM truth and the last valid point intact.
struct AnswerRound {};
struct SealRound {
    std::variant<BatchRef, AnswerRound> round;
    using Result = Point;
};
// For a confirmed Batch with mid_text, present it once on the opening binding
// and settle this effect before the first Invoke. With no mid_text, skip it.
// This local presentation update has no reply ID, outbox slot or transport
// response. Even a presentation fault is not a terminal-reply observation.
struct UpdatePresented {};
// A known local refusal settles delivery without undoing the already
// accepted assistant contribution. Unknown acceptance remains a Fault.
struct DeliveryRejected {
    std::string diagnostic;
};

struct MemoryClosed {};
struct ClosePending {
    std::string reason;
}; // known unclosed: retain exact close obligation
struct CloseUnconfirmed {
    std::string reason;
}; // terminal for this session; no query or retry
// Retained by the resident after task exit. The original ticket and independent
// point observation identify the unresolved effect without sending another request.

struct UnconfirmedCloseResidue {
    Ticket original;
    CloseUnconfirmed memory;
    ClosePoint checkpoint;
};
struct CloseDiagnostic {
    FaultKind kind;
    std::string diagnostic;
};
struct CloseReceipt {
    std::variant<MemoryClosed, ClosePending, CloseUnconfirmed> memory;
    ClosePoint checkpoint;
    std::optional<CloseDiagnostic> diagnostic;
};
struct CloseTurn {
    ExitKind kind;
    std::string reason;
    using Result = CloseReceipt;
};
// Even a transport loss for an admitted CloseTurn returns both stage observations
// (unconfirmed only where unknown). Its extent is carried by memory itself:
// closed=applied, pending=not_applied, unconfirmed=uncertain. A known close
// retry is memory cleanup only; it never repeats tools, egress or a completed save.
template <class Op>
using Terminal = std::conditional_t<std::is_same_v<Op, CloseTurn>, CloseReceipt,
                                    std::variant<typename Op::Result, Fault>>;
// Each callback is for this operation only. An admitted operation produces one
// terminal, also on cancel/close. Delivery is nonblocking into
// reserved completion capacity, never inline dispatch of resident transitions.
template <class Op> struct Request {
    Ticket ticket;
    Op input;
    std::function<void(Terminal<Op>)> finish;
};
// Live effect payloads retain immutable registered input and reply pins.
// An offline transport has only inline envelopes and ticket references.
// Both instantiate the same typed operations and terminal relations.
template <class Registered, class Response> struct EffectPayloads {
    // Normalized conversational input only. binding names the edge-owned delivery
    // binding; neither a later interjection nor a provider can redirect the reply.
    struct UserInput {
        std::string message_id;
        // A registered envelope keeps its content at the owner named by binding.
        // An explicitly supplied empty text is still inline content.
        std::optional<std::string> text{std::in_place};
        std::string binding;
        // Immutable channel IR may outlive the pending FIFO through its history receipt.
        Registered body{};
        // New native provider bodies are owning values, not legacy capsules or JSON.
        std::optional<history::HumanBody> human_body{};
    };
    struct AcceptedText {
        Response response;
        std::size_t bytes = 0;
    };
    struct TextRef {
        std::uint64_t value;
        AcceptedText source{};
    }; // terminal answer text only
    struct MidTextRef {
        std::uint64_t value;
        AcceptedText source{};
    }; // continuing text from an accepted batch
    struct TerminalFailure {
        TextRef explanation;
    };
    struct Open {
        UserInput opening;
        using Result = Point;
    };
    struct Preflight {
        RoundMode mode = RoundMode::ordinary;
        using Result = std::variant<Prepared, NeedsCompaction, TerminalFailure>;
    };
    struct Interject {
        std::vector<UserInput> prefix;
        using Result = Merged;
    };
    // Return only after transport/stream teardown, codec validation and response
    // hooks. A draft is private: not L1 truth, not permission to execute a call.
    struct Generate {
        RoundMode mode = RoundMode::ordinary;
        using Result = std::variant<DraftRef, NeedsCompaction, TerminalFailure>;
    };
    struct CompactionRefused {
        TextRef explanation;
    };
    struct Compact {
        NeedsCompaction budget;
        bool limit_reached;
        using Result = std::variant<CompactionInstalled, CompactionRefused, CompactionUnchanged>;
    };
    struct Batch {
        BatchRef handle;
        std::vector<CallId> ordered_calls;
        std::variant<std::monostate, MidTextRef> mid_text;
    };
    struct Answer {
        TextRef final_text;
    };
    struct Accept {
        DraftRef draft;
        RoundMode mode = RoundMode::ordinary;
        using Result = std::variant<Batch, Answer>;
    };
    struct PresentUpdate {
        MidTextRef text;
        using Result = UpdatePresented;
    };
    struct Reply {
        TextRef text;
        using Result = std::variant<OutboxAccepted, StreamAccepted, DeliveryRejected>;
    };
};
} // namespace pal::native_v1
