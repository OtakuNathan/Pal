#pragma once
#include "../../../src/bootstrap/dialogue_effects.hpp"

namespace pal::native_v1::bootstrap::fixture {
template <class Sample> class TextSink {
    Sample sample_;

  public:
    template <class... Args> explicit TextSink(Args... args) : sample_(transfer::move(args)...) {}
    Reply::Result enqueue(DialogueTextDelivery delivery) noexcept {
        return sample_.enqueue(transfer::move(delivery));
    }
    std::optional<ObservationOpening> take_observation(BackgroundInput input) noexcept {
        if constexpr (requires { sample_.take_observation(transfer::move(input)); })
            return sample_.take_observation(transfer::move(input));
        else
            return {};
    }
    OpeningContext take_opening_context(std::string_view binding,
                                        std::string_view message) noexcept {
        if constexpr (requires { sample_.take_opening_context(binding, message); })
            return sample_.take_opening_context(binding, message);
        else
            return {};
    }
    bool compact_pending(std::string_view binding, std::string_view message) const noexcept {
        if constexpr (requires { sample_.compact_pending(binding, message); })
            return sample_.compact_pending(binding, message);
        else
            return false;
    }
    void compact_settled(std::string_view binding, std::string_view message,
                         DialogueCompactReport report) noexcept {
        if constexpr (requires {
                          sample_.compact_settled(binding, message, transfer::move(report));
                      })
            return sample_.compact_settled(binding, message, transfer::move(report));
    }
    void interject(std::string_view binding, std::string_view message,
                   InterjectionAccess access) noexcept {
        if constexpr (requires { sample_.interject(binding, message, transfer::move(access)); })
            return sample_.interject(binding, message, transfer::move(access));
    }
    void preview(DialogueTextDelivery delivery) noexcept {
        if constexpr (requires { sample_.preview(transfer::move(delivery)); })
            return sample_.preview(transfer::move(delivery));
    }
    bool tool_activity(std::string_view binding, std::string_view message) const noexcept {
        if constexpr (requires { sample_.tool_activity(binding, message); })
            return sample_.tool_activity(binding, message);
        else
            return false;
    }
    void tool_echo(std::string_view binding, std::string_view message,
                   channel::ToolEcho echo) noexcept {
        if constexpr (requires { sample_.tool_echo(binding, message, transfer::move(echo)); })
            return sample_.tool_echo(binding, message, transfer::move(echo));
    }
    bool finish_tool_message(DialogueTextDelivery delivery) noexcept {
        if constexpr (requires { sample_.finish_tool_message(transfer::move(delivery)); })
            return sample_.finish_tool_message(transfer::move(delivery));
        else
            return false;
    }
    void diagnose(DialogueTextDiagnostic diagnostic) noexcept {
        return sample_.diagnose(transfer::move(diagnostic));
    }
    void settled(DialogueTextSettlement value) noexcept {
        if constexpr (requires { sample_.settled(transfer::move(value)); })
            return sample_.settled(transfer::move(value));
    }
    Enqueue stage_compact_proposal(std::string binding, std::string message,
                                   CompactProposalDraft draft,
                                   std::function<void()> done) noexcept {
        if constexpr (requires {
                          sample_.stage_compact_proposal(
                              transfer::move(binding), transfer::move(message),
                              transfer::move(draft), transfer::move(done));
                      })
            return sample_.stage_compact_proposal(transfer::move(binding), transfer::move(message),
                                                  transfer::move(draft), transfer::move(done));
        else
            return Enqueue::invalid;
    }
    Enqueue retry_compact_proposals(std::string binding, std::string message,
                                    std::function<void()> done) noexcept {
        if constexpr (requires {
                          sample_.retry_compact_proposals(transfer::move(binding),
                                                          transfer::move(message),
                                                          transfer::move(done));
                      })
            return sample_.retry_compact_proposals(transfer::move(binding), transfer::move(message),
                                                   transfer::move(done));
        else
            return Enqueue::invalid;
    }
    bool maintenance_notice(channel::UserRoute route, std::function<void(bool)> done) noexcept {
        if constexpr (requires {
                          sample_.maintenance_notice(transfer::move(route), transfer::move(done));
                      })
            return sample_.maintenance_notice(transfer::move(route), transfer::move(done));
        else
            return false;
    }
    CacheNoticeSubmission cache_notice(channel::UserRoute route, CacheNoticeProjection notice,
                                       std::function<void(bool)> done) noexcept {
        if constexpr (requires {
                          sample_.cache_notice(transfer::move(route), transfer::move(notice),
                                               transfer::move(done));
                      })
            return sample_.cache_notice(transfer::move(route), transfer::move(notice),
                                        transfer::move(done));
        else
            return CacheNoticeSubmission::absent;
    }
    CacheNoticeSubmission cache_hot_result(channel::UserRoute route, CacheHotResult result,
                                           std::optional<CompactProposalDraft> draft,
                                           std::function<void(bool)> done) noexcept {
        if constexpr (requires {
                          sample_.cache_hot_result(transfer::move(route), transfer::move(result),
                                                   transfer::move(draft), transfer::move(done));
                      })
            return sample_.cache_hot_result(transfer::move(route), transfer::move(result),
                                            transfer::move(draft), transfer::move(done));
        else
            return CacheNoticeSubmission::absent;
    }
    void quiesce() noexcept {
        if constexpr (requires { sample_.quiesce(); })
            return sample_.quiesce();
    }
};
template <class Sample, class... Args> port::Owner<DialogueTextSink> text_sink(Args... args) {
    return port::make<DialogueTextSink, TextSink<Sample>>(transfer::move(args)...);
}
}
