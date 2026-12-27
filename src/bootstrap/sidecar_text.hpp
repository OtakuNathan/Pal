#pragma once
#include "../include/pal_native/transfer.hpp"
#include "sidecar_device.hpp"
#include "text_exchange.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
inline ir::Json text_result(TextRunResult value) {
    namespace n = ::pal::native_v1;
    using J = ir::Json;
    if (auto* measured = std::get_if<TextMeasurement>(&value))
        return J::array({"measurement", measured->ready, measured->estimated_input_tokens});
    if (auto* completed = std::get_if<TextCompletion>(&value)) {
        if (completed->finish != ir::Finish::stop && completed->finish != ir::Finish::length)
            return nullptr;
        return J::array({"completion", std::exchange(completed->text, {}),
                         completed->finish == ir::Finish::stop ? "stop" : "length",
                         completed->input_tokens, completed->output_tokens, completed->cost});
    }
    if (auto* fault = std::get_if<n::Fault>(&value)) {
        auto name = [](n::FaultKind kind) {
            using enum n::FaultKind;
            switch (kind) {
            case schema:
                return "schema";
            case stale:
                return "stale";
            case unavailable:
                return "unavailable";
            case revoked:
                return "revoked";
            case cancelled:
                return "cancelled";
            case outbox_rejected:
                return "outbox_rejected";
            case closure_pending:
                return "closure_pending";
            case transport:
                return "transport";
            case unsupported:
                return "unsupported";
            }
            return "unknown";
        };
        return J::array({"failure",
                         fault->extent == n::Extent::not_applied ? "not_submitted" : "unknown",
                         name(fault->kind), std::exchange(fault->diagnostic, {})});
    }
    auto error = std::get<TextFailure>(transfer::move(value));
    using Extent = n::model::Extent;
    auto extent = error.submission == Extent::submitted       ? "submitted"
                  : error.submission == Extent::not_submitted ? "not_submitted"
                                                              : "unknown";
    auto kind = error.cancelled    ? "cancelled"
                : error.cleanup    ? "cleanup"
                : error.accounting ? "accounting"
                                   : "model";
    std::string detail;
    if (error.primary) {
        detail.assign(std::exchange(error.primary->diagnostic, {}));
        if (error.primary->http_status)
            detail += " HTTP " + std::to_string(*error.primary->http_status);
        if (error.primary->model_kind) {
            using enum n::model::FailureKind;
            switch (*error.primary->model_kind) {
            case invalid_request:
                kind = "invalid_request";
                break;
            case unsupported:
                kind = "unsupported";
                break;
            case unavailable:
                kind = "unavailable";
                break;
            case closed:
                kind = "closed";
                break;
            case transport:
                kind = "transport";
                break;
            case provider:
                kind = "provider";
                break;
            case protocol:
                kind = "protocol";
                break;
            }
        }
    }
    if (error.catalogue)
        detail += " catalogue=" + std::to_string(int(*error.catalogue));
    if (error.policy)
        detail += " policy=" + std::to_string(int(*error.policy));
    if (error.budget)
        detail += " budget=" + std::to_string(int(*error.budget));
    if (error.cleanup)
        detail += " cleanup=" + error.cleanup->diagnostic;
    if (error.persistence)
        detail += " persistence=" + error.persistence->diagnostic;
    if (error.accounting)
        detail += " accounting=" + std::to_string(int(*error.accounting));
    if (error.outstanding)
        detail += " stream outstanding";
    return J::array({"failure", extent, kind, transfer::move(detail)});
}

// Called only by the FF exchange worker. The owner loop validates the
// capture scope, purpose and current model binding before dispatch.
class TextPort final : public PluginTextPort {
    DevicePost send_;
    std::string token_;

  public:
    TextPort(DevicePost send, std::string token)
        : send_(transfer::move(send)), token_(transfer::move(token)) {}
    PluginTextRead take() noexcept override {
        using J = ir::Json;
        auto reply = lifecycle_request(
            &send_, {"text:" + token_, sidecar::Text::id, J::array({token_}).dump()});
        if (!reply)
            return {};
        auto packet = J::parse(*reply, nullptr, false);
        if (!packet.is_array() || packet.size() != 2 || !packet[0].is_string())
            return {};
        PluginTextRead read{packet[0].get<std::string>()};
        if (read.ticket.size() != 32 ||
            read.ticket.find_first_not_of("0123456789abcdef") != std::string::npos)
            return {};
        auto parts = std::exchange(packet[1], {});
        if (!parts.is_array() || parts.size() != 9)
            return read;
        for (size_t i = 0; i < 6; i++)
            if (!parts[i].is_string() || parts[i].get_ref<std::string const&>().empty() ||
                parts[i].get_ref<std::string const&>().find('\0') != std::string::npos)
                return read;
        if ((parts[0] != "measure" && parts[0] != "generate") || !parts[6].is_number_unsigned() ||
            !parts[8].is_number_unsigned() || !parts[6].get<Id>() || !parts[8].get<Id>() ||
            parts[8].get<Id>() > UINT32_MAX)
            return read;
        if (!parts[7].is_null() && !parts[7].is_string())
            return read;
        auto effort = parts[7].is_null() ? std::optional<ir::Thinking>{}
                                         : model::policy::level_index(parts[7].get<std::string>());
        if (!parts[7].is_null() && !effort)
            return read;
        read.request.emplace(PluginTextRequest{
            parts[0] == "measure" ? TextOperation::measure : TextOperation::generate,
            parts[1].get<std::string>(), parts[2].get<std::string>(), parts[3].get<std::string>(),
            parts[4].get<std::string>(), parts[5].get<std::string>(), parts[6].get<Id>(), effort,
            parts[8].get<std::uint32_t>()});
        return read;
    }
    bool settle(std::string ticket, TextRunResult result) noexcept override {
        auto receipt = text_result(transfer::move(result));
        if (!receipt.is_array())
            return false;
        auto message =
            ir::Json::array({token_, transfer::move(ticket), transfer::move(receipt)}).dump();
        auto reply = lifecycle_request(
            &send_, {"text:" + token_, sidecar::Text::id, transfer::move(message)});
        return reply && reply->empty();
    }
};
}
