#pragma once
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
inline ToolFacetInvokeReply receipt(std::string text, Json payload, Effect effect = Effect::none) {
    ToolFacetInvokeReply out;
    out.transport_ok = out.ok = true;
    out.provider_id = "execution";
    out.status = "ok";
    out.content = std::move(text);
    out.structured_json = payload.dump(-1, ' ', false, Json::error_handler_t::replace);
    out.receipt = InvocationReceipt{InvocationKind::complete, effect};
    return out;
}
inline ToolFacetInvokeReply reject(std::string code, std::string reason, std::string recovery,
                                   Effect effect = Effect::not_started,
                                   Retry retry = Retry::correct_input,
                                   Json facts = Json::object()) {
    bool rejected = effect == Effect::not_started;
    facts["error_code"] = code;
    facts["error"] = {{"code", code}, {"message", reason}};
    auto reply = receipt(std::move(reason), std::move(facts), effect);
    reply.ok = false;
    reply.status = rejected ? "rejected" : "error";
    reply.receipt = InvocationReceipt{rejected ? InvocationKind::rejected : InvocationKind::failed,
                                      effect, retry};
    reply.model_metadata_json =
        Json{{"code", std::move(code)}, {"recovery", std::move(recovery)}}.dump();
    return reply;
}
inline ToolFacetInvokeReply invalid(std::string detail) {
    return *invocation_failure("invalid_arguments", "execution", std::move(detail));
}
inline std::string unexpected(Json const& value, std::initializer_list<std::string_view> keys) {
    for (auto const& [key, field] : value.items())
        if (std::ranges::find(keys, key) == keys.end())
            return "Unknown field " + key + ".";
    return {};
}
inline bool number(Json const& object, std::string_view key, Id low, Id high) {
    auto entry = object.find(key);
    return entry == object.end() ||
           (entry->is_number_unsigned() && entry->get<Id>() >= low && entry->get<Id>() <= high);
}
class ProcessHandle {
  public:
    virtual void cancel() const noexcept = 0;
    virtual ~ProcessHandle() = default;
};
using CancelPort = lease::access::shared_access<ProcessHandle const>;
std::optional<CancelPort> run_shell(Loop, Json, Done) noexcept;
}
