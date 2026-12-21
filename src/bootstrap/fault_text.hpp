#pragma once
#include <array>
#include <cstddef>
#include <string_view>

namespace pal::native_v1::bootstrap::presentation {
// Human-facing English sentences for kernel-owned diagnostic codes.
// Codes are stable execution keys; the text is presentation only and may
// change without touching a code. Keep every table contiguous from zero and
// one sentence per code: "what happened" plus "what to do next", readable by
// someone who has never seen the repository. Plugins own their own text and
// do not register here.
struct CodeText {
    int code;
    std::string_view text;
};
inline constexpr std::array<CodeText, 18> dialogue_code_text{{
    {0,
     "Pal routed this request to the wrong internal component and did not apply it. Try the action again; report it if it repeats."},
    {1, "Pal is still busy with another operation. Wait for it to finish, then try again."},
    {2,
     "This action is based on a state that has already changed. Open the command again and retry from the current state."},
    {3, "Pal rejected this request as invalid. Check what you sent and try again."},
    {4,
     "Pal has no capacity left for this operation right now. Wait for other work to finish, then try again."},
    {5,
     "Pal hit an internal consistency problem and stopped this operation safely. Try again; report it if it repeats."},
    {6, "Pal could not complete the model request."},
    {7,
     "Pal could not save or read its stored data. Check free disk space and permissions, then try again."},
    {8,
     "Pal could not use the conversation history for this operation. The history was left unchanged."},
    {9, "Pal could not prepare the prompt for the model, so nothing was sent."},
    {10,
     "Pal could not restore its saved state while starting. Restart Pal; report it if the problem persists."},
    {11,
     "An internal reference became invalid before the operation finished, so it was stopped. Try again."},
    {12,
     "Pal cannot do this while a conversation turn is still active. Wait for the current turn to finish, then try again."},
    {13,
     "The model returned a response that Pal could not use, so nothing was applied. Try again."},
    {14, "Pal could not read the current settings. Check the active configuration and try again."},
    {15,
     "Pal needs a fresh assessment before doing this. Reopen the command and review the new assessment."},
    {16, "A Pal module is not in the right state for this operation. Try again."},
    {17, "Pal could not read its usage accounting. Check /status before retrying."},
}};
inline constexpr std::array<CodeText, 14> table_code_text{{
    {0, "No history problem was reported."},
    {1,
     "The conversation history entry no longer exists. Start a fresh conversation or retry from the current state."},
    {2, "This change was already applied once, so the duplicate was ignored. No action is needed."},
    {3,
     "The conversation history changed since this operation started. Try again from the current state."},
    {4, "The conversation history is not valid for this operation."},
    {5,
     "This history belongs to a different owner and was not changed. Retry from the current conversation."},
    {6,
     "The conversation history has reached an internal limit. Compact or reset the working dialogue, then try again."},
    {7,
     "This history operation is no longer current. Retry it from the current conversation state."},
    {8, "The conversation history contains data Pal cannot parse."},
    {9,
     "The conversation history exceeded a size limit for this operation. Compact or reset the working dialogue, then try again."},
    {10, "The conversation history uses an unsupported format."},
    {11, "The current conversation history cannot be used for this operation."},
    {12, "Pal could not apply the plan for the conversation history, so nothing was changed."},
    {13, "The only closed history is already a summary. There is nothing more to compact."},
}};
inline constexpr std::array<CodeText, 3> checkpoint_code_text{{
    {0, "No compaction validation problem was reported."},
    {1,
     "The summary Pal generated for the compaction did not pass validation. Try /compact again."},
    {2, "Pal could not capture the compaction result safely. Try /compact again."},
}};
inline constexpr std::array<CodeText, 7> model_failure_kind_text{{
    {0,
     "Pal rejected the model request as invalid before sending it. Check the current request and model settings, then try again."},
    {1,
     "This model endpoint does not support the requested input. Switch models or remove the unsupported input."},
    {2,
     "The model endpoint is not available right now. Check /model and the endpoint configuration, then try again."},
    {3,
     "The connection to this model endpoint is closed. Try again or choose another model with /model."},
    {4,
     "The connection to the model provider failed. Check the network and endpoint settings, then try again."},
    {5, "The model provider reported an error."},
    {6, "Pal could not read a complete model response. Try again."},
}};
inline constexpr std::array<CodeText, 3> model_extent_text{{
    {0, "The request was not submitted."},
    {1, "Submission is unconfirmed. Check before retrying."},
    {2, "The request was submitted. Any partial reply is incomplete."},
}};
template <std::size_t N>
[[nodiscard]] constexpr std::string_view code_text(std::array<CodeText, N> const& table,
                                                   int code) noexcept {
    for (auto const& entry : table)
        if (entry.code == code)
            return entry.text;
    return {};
}
template <std::size_t N>
[[nodiscard]] constexpr bool contiguous_codes(std::array<CodeText, N> const& table) noexcept {
    for (std::size_t i = 0; i < N; ++i)
        if (table[i].code != static_cast<int>(i))
            return false;
    return true;
}
template <std::size_t N>
[[nodiscard]] constexpr bool nonempty_text(std::array<CodeText, N> const& table) noexcept {
    for (auto const& entry : table)
        if (entry.text.empty())
            return false;
    return true;
}
}
