#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../bootstrap/builtin_service.hpp"
#include "../bootstrap/tool_failure.hpp"
#include "../bootstrap/sidecar_once.hpp"
#include "pal_native/text_trim.hpp"
#include <map>

namespace pal::native_v1::bootstrap::basic_tools {
using Json = ir::Json;
using Loop = sidecar_host::Loop;
using Id = sidecar_host::Id;
using Done = sidecar_host::Once<ToolFacetInvokeReply>;
using execution::Retry;
using ir::Effect;
inline ToolFacetInvokeReply receipt(std::string text, Json payload, Effect effect) {
    ToolFacetInvokeReply out;
    out.ok = true;
    out.transport_ok = true;
    out.provider_id.assign("execution");
    out.status.assign("ok");
    out.content.assign(transfer::move(text));
    out.structured_json.assign(payload.dump(-1, ' ', false, Json::error_handler_t::replace));
    out.receipt.emplace(InvocationReceipt{InvocationKind::complete, effect});
    return out;
}
inline ToolFacetInvokeReply receipt(std::string text, Json payload) {
    return receipt(transfer::move(text), transfer::move(payload), Effect::none);
}

inline ToolFacetInvokeReply reject(std::string code, std::string reason, std::string recovery,
                                   Effect effect, Retry retry, Json facts) {
    bool rejected = effect == Effect::not_started;
    wire_json::put(&facts, "error_code", code);
    wire_json::put(&facts, "error", {{"code", code}, {"message", reason}});
    auto reply = receipt(transfer::move(reason), transfer::move(facts), effect);
    reply.ok = false;
    reply.status.assign(rejected ? "rejected" : "error");
    reply.receipt.emplace(InvocationReceipt{
        rejected ? InvocationKind::rejected : InvocationKind::failed, effect, retry});
    reply.model_metadata_json.assign(
        Json{{"code", transfer::move(code)}, {"recovery", transfer::move(recovery)}}.dump());
    return reply;
}
inline ToolFacetInvokeReply reject(std::string code, std::string reason, std::string recovery) {
    return reject(transfer::move(code), transfer::move(reason), transfer::move(recovery),
                  Effect::not_started, Retry::correct_input, Json::object());
}

inline ToolFacetInvokeReply reject(std::string code, std::string reason, std::string recovery,
                                   Effect effect, Retry retry) {
    return reject(transfer::move(code), transfer::move(reason), transfer::move(recovery),
                  transfer::move(effect), transfer::move(retry), Json::object());
}

inline ToolFacetInvokeReply invalid(std::string detail) {
    return *invocation_failure("invalid_arguments", "execution", transfer::move(detail));
}
inline std::string unexpected(Json const* value, std::initializer_list<std::string_view> keys) {
    for (auto [key, field] : value->items())
        if (std::ranges::find(keys, key) == keys.end())
            return "Unknown field " + key + ".";
    return {};
}
inline bool number(Json const* object, std::string_view key, Id low, Id high) {
    auto entry = object->find(key);
    return entry == object->end() ||
           (entry->is_number_unsigned() && entry->get<Id>() >= low && entry->get<Id>() <= high);
}
class Child;
class ProcessHandle final {
    Child* const child_;
    friend class Child;
    explicit ProcessHandle(Child* child) noexcept : child_(child) {}

  public:
    ProcessHandle(ProcessHandle const&) = delete;
    void cancel() const noexcept;
};
using CancelPort = lease::access::shared_access<ProcessHandle const>;
std::optional<CancelPort> run_shell(Loop, Json, Done) noexcept;
}
