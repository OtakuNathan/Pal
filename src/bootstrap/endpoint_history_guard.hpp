#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "checkpoint.hpp"
#include "../persistence/journal.hpp"
#include "../model/replay_guard.hpp"

namespace pal::native_v1::bootstrap {
// Detached observation of replay/effort identities only, never a history
// export, provider request, or claim that a role checkpoint was inspected.
enum class EndpointHistoryCode { ok, journal, schema, message };
struct EndpointHistoryReceipt {
    EndpointHistoryCode code = EndpointHistoryCode::ok;
    persistence::Failure journal{};
    std::uint64_t sequence{};
    std::set<std::string, std::less<>> bindings;
    explicit operator bool() const noexcept {
        return code == EndpointHistoryCode::ok;
    }
};
inline EndpointHistoryReceipt observe_endpoint_snapshot(persistence::Json snapshot,
                                                        std::uint64_t sequence) {
    namespace p = persistence;
    EndpointHistoryReceipt result{EndpointHistoryCode::ok, {}, sequence, {}};
    auto fail = [sequence](EndpointHistoryCode code) {
        return EndpointHistoryReceipt{code, {}, sequence, {}};
    };
    if (!snapshot.is_object())
        return fail(EndpointHistoryCode::schema);
    auto lookup = [](p::Json const* obj, char const* key) -> p::Json const* {
        if (!obj->is_object())
            return nullptr;
        auto value = obj->find(key);
        return value == obj->end() ? nullptr : std::addressof(*value);
    };
    auto schema = lookup(&snapshot, "schema_version");
    auto modules = lookup(&snapshot, "modules");
    auto memory = modules ? lookup(modules, "memory") : nullptr;
    auto memory_schema = memory ? lookup(memory, "schema_version") : nullptr;
    if (!schema || *schema != "1" || !memory_schema || !memory_schema->is_string())
        return fail(EndpointHistoryCode::schema);
    auto version = std::string_view(memory_schema->get_ref<std::string const&>());
    if (version.size() != 1 || version.front() < '1' || version.front() > '6')
        return fail(EndpointHistoryCode::schema);
    auto payload = memory ? lookup(memory, "payload") : nullptr;
    auto turns = payload ? lookup(payload, "l1_turns") : nullptr;
    if (!turns || !turns->is_array())
        return fail(EndpointHistoryCode::schema);
    auto effort = [lookup, bindings = &result.bindings](p::Json const* metadata, char const* key) {
        auto marker = lookup(metadata, key);
        if (!marker || !marker->is_object())
            return true;
        auto endpoint = lookup(marker, "endpoint_id");
        if (!endpoint || endpoint->is_null())
            return true;
        if (!endpoint->is_string())
            return false;
        if (!endpoint->get_ref<std::string const&>().empty())
            bindings->insert(endpoint->get<std::string>());
        return true;
    };
    for (auto turn = (*turns).cbegin(); turn != (*turns).cend(); ++turn) {
        auto metadata = lookup(&*turn, "metadata"), messages = lookup(&*turn, "messages");
        if (!metadata || !metadata->is_object() || !messages || !messages->is_array() ||
            !effort(metadata, "pal_effort_pin"))
            return fail(EndpointHistoryCode::schema);
        for (auto raw = (*messages).cbegin(); raw != (*messages).cend(); ++raw) {
            auto local = lookup(&*raw, "metadata");
            // The cold legacy converter retains even malformed route markers;
            // a partial old binding is not silently treated as absent.
            if (!local || !local->is_object() || !effort(local, "pal_effort_update"))
                return fail(EndpointHistoryCode::schema);
            auto message = ir::decode_message(ir::Json(*raw));
            if (auto* value = std::get_if<ir::Message>(&message)) {
                if (value->replay && model::replay::has_opaque(ir::MessageView(
                                         lease::access::make_ro(std::as_const(*value)))))
                    result.bindings.insert(value->replay->endpoint_id);
            } else
                return fail(EndpointHistoryCode::message);
        }
    }
    return result;
}
inline EndpointHistoryReceipt observe_endpoint_history(persistence::Reply receipt) {
    namespace p = persistence;
    if (!receipt.failure.ok())
        return {EndpointHistoryCode::journal, receipt.failure, receipt.sequence, {}};
    if (!receipt.sequence)
        return {};
    auto decoded = p::decode_value(std::exchange(receipt.snapshot, {}));
    if (!decoded.failure.ok())
        return {EndpointHistoryCode::schema, decoded.failure, receipt.sequence, {}};
    return observe_endpoint_snapshot(transfer::move(decoded).value, receipt.sequence);
}
inline EndpointHistoryReceipt read_endpoint_history(std::string root) {
    return observe_endpoint_history(read_checkpoint(transfer::move(root)));
}
}
