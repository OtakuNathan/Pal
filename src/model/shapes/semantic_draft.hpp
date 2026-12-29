#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "shape_validation.hpp"
#include "wire_identity.hpp"
#include <algorithm>
#define SM_DEF "semantic_draft_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
inline ir::Error semantic_error(std::string_view message) noexcept {
    return {ir::ErrorKind::schema, message};
}
inline void append_text_part(std::vector<ir::Part>* parts, std::string_view text) {
    if (text.empty())
        return;
    if (!parts->empty())
        if (auto* previous = std::get_if<ir::Text>(&parts->back())) {
            previous->text.append(text);
            return;
        }
    parts->emplace_back(ir::Text{std::string(text)});
}
inline void append_reasoning_part(std::vector<ir::Part>* parts, std::string_view text,
                                  bool redacted) {
    if (text.empty() && !redacted)
        return;
    if (!parts->empty())
        if (auto* previous = std::get_if<ir::Reasoning>(&parts->back());
            previous && previous->redacted == redacted) {
            previous->text.append(text);
            return;
        }
    parts->emplace_back(ir::Reasoning{std::string(text), redacted});
}
inline bool equivalent_json(ir::Json const* left, ir::Json const* right) {
    if (left->is_object() && right->is_object()) {
        if (left->size() != right->size())
            return false;
        for (auto it = left->begin(); it != left->end(); ++it) {
            auto other = right->find(it.key());
            if (other == right->end() || !equivalent_json(&*it, &*other))
                return false;
        }
        return true;
    }
    if (left->is_array() && right->is_array()) {
        if (left->size() != right->size())
            return false;
        for (std::size_t i = 0; i < left->size(); ++i)
            if (!equivalent_json(&(*left)[i], &(*right)[i]))
                return false;
        return true;
    }
    return *left == *right;
}
inline ir::Result<bool> equal_parts_result(std::span<ir::Part const> left,
                                           std::span<ir::Part const> right) {
    // Only ordinary assistant semantics are supported here. Normalize
    // adjacent text/reasoning segments but never reorder a tool call.
    auto normalize = [](std::span<ir::Part const> source) -> ir::Result<std::vector<ir::Part>> {
        std::vector<ir::Part> out;
        out.reserve(source.size());
        for (auto p = source.begin(); p != source.end(); ++p) {
            if (auto* text = std::get_if<ir::Text>(&*p))
                append_text_part(&out, text->text);
            else if (auto* reason = std::get_if<ir::Reasoning>(&*p))
                append_reasoning_part(&out, reason->text, reason->redacted);
            else if (auto* call = std::get_if<ir::ToolCall>(&*p))
                out.emplace_back(*call);
            else
                return semantic_error("unsupported assistant replay part");
        }
        return out;
    };
    auto ar = normalize(left);
    if (std::holds_alternative<ir::Error>(ar))
        return std::get<ir::Error>(transfer::move(ar));
    auto br = normalize(right);
    if (std::holds_alternative<ir::Error>(br))
        return std::get<ir::Error>(transfer::move(br));
    auto a = std::get<0>(transfer::move(ar)), b = std::get<0>(transfer::move(br));
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].index() != b[i].index())
            return false;
        if (auto* x = std::get_if<ir::Text>(&a[i])) {
            if (x->text != std::get<ir::Text>(b[i]).text)
                return false;
        } else if (auto* x = std::get_if<ir::Reasoning>(&a[i])) {
            auto const* y = &std::get<ir::Reasoning>(b[i]);
            if (x->text != y->text || x->redacted != y->redacted)
                return false;
        } else {
            auto const* call = &std::get<ir::ToolCall>(a[i]);
            auto const* other = &std::get<ir::ToolCall>(b[i]);
            if (call->call_id != other->call_id || call->name != other->name ||
                !equivalent_json(&call->arguments, &other->arguments))
                return false;
        }
    }
    return true;
}
struct SemanticDraftMachine final : jacquard::SemanticDraftPhase::Machine<SemanticDraftMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(SemanticDraftMachine::validate_rulebook());
class SemanticDraftCore {
    SemanticDraftMachine phase_;
    std::optional<ir::Finish> finish_;
    // A draft has no terminal usage or finish reason. Both are authoritative
    // only at seal time.
    struct Pending {
        ir::Message message;
        std::string provider_generation_id, returned_model, actual_provider, service_tier,
            reasoning_context;
    } response;
    [[noreturn]] static void broken() noexcept {
        std::fputs("native semantic draft invariant\n", stderr);
        std::terminate();
    }
    ir::Result<ir::ResponseRef> terminal_refusal(ir::Error error) noexcept {
        if (phase_.state() == SemanticDraftMachine::State::Open ||
            phase_.state() == SemanticDraftMachine::State::Finished)
            if (!phase_.dispatch<SemanticDraftMachine::Event::Refuse>())
                broken();
        return error;
    }
    bool writable() const noexcept {
        return phase_.state() == SemanticDraftMachine::State::Open;
    }
    void write() noexcept {
        if (!phase_.dispatch<SemanticDraftMachine::Event::Write>())
            broken();
    }
    ir::Result<ir::ResponseRef> publish(ir::Usage usage) {
        ir::Response candidate{std::exchange(response.message, {}),
                               *finish_,
                               transfer::move(usage),
                               1,
                               std::exchange(response.provider_generation_id, {}),
                               std::exchange(response.returned_model, {}),
                               std::exchange(response.actual_provider, {}),
                               std::exchange(response.service_tier, {}),
                               {},
                               std::exchange(response.reasoning_context, {})};
        auto result = ir::NativeValues::seal_response(transfer::move(candidate));
        if (std::holds_alternative<ir::Error>(result))
            return terminal_refusal(std::get<ir::Error>(transfer::move(result)));
        if (!phase_.dispatch<SemanticDraftMachine::Event::Seal>())
            broken();
        return std::get<ir::ResponseRef>(transfer::move(result));
    }

  public:
    // One request-local writer, no mutable payload access at the interface.
    // Comparisons use only synchronous, non-escaping borrows of local values.
    SemanticDraftCore(SemanticDraftCore const&) = delete;
    SemanticDraftCore& operator=(SemanticDraftCore const&) = delete;
    explicit SemanticDraftCore(std::string message_id) {
        response.message.role = ir::Role::assistant;
        response.message.message_id.assign(transfer::move(message_id));
        response.message.owner.committed_items.emplace<ir::ProviderItemReceipts>();
    }
    std::string message_id() const {
        return response.message.message_id;
    }
    std::string generation_id() const {
        return response.provider_generation_id;
    }
    void remember_provider_metadata(std::string name, ir::Json value) {
        auto* diagnostics = &response.message.owner.provider_diagnostics;
        if (!*diagnostics)
            diagnostics->emplace(ir::Json::object());
        wire_json::put(&**diagnostics, transfer::move(name), transfer::move(value));
    }
    bool has_parts() const noexcept {
        return !response.message.parts.empty();
    }
    // A detached raw inventory for a model's rare recovery-replay proof.
    // The ordinary replay match does not copy the draft.
    std::vector<ir::Part> recovery_parts() const {
        return response.message.parts;
    }
    ir::Result<bool> matches_result(std::span<ir::Part const> parts) const {
        return equal_parts_result(response.message.parts, parts);
    }
    ir::Result<bool> matches_result(SemanticDraftCore const* other) const {
        return matches_result(other->response.message.parts);
    }
    std::optional<ir::Finish> finish_reason() const noexcept {
        return finish_;
    }
    ir::Result<Observation> append_result(std::string delta) {
        if (delta.empty())
            return Observation(Activity{});
        if (!writable())
            return semantic_error("text after provider finish");
        append_text_part(&response.message.parts, delta);
        write();
        return Observation(TextDelta{transfer::move(delta)});
    }
    ir::Result<Observation> reason_result(std::string delta, bool redacted) {
        if (delta.empty() && !redacted)
            return Observation(Activity{});
        if (!writable())
            return semantic_error("reasoning after provider finish");
        append_reasoning_part(&response.message.parts, delta, redacted);
        write();
        return Observation(ReasoningDelta{transfer::move(delta), redacted});
    }
    bool has_tools() const noexcept {
        for (auto it = response.message.parts.cbegin(); it != response.message.parts.cend(); ++it)
            if (std::holds_alternative<ir::ToolCall>(*it))
                return true;
        return false;
    }
    bool knows_call(std::string_view id) const noexcept {
        for (auto it = response.message.parts.cbegin(); it != response.message.parts.cend(); ++it)
            if (auto* call = std::get_if<ir::ToolCall>(&*it); call && call->call_id == id)
                return true;
        return false;
    }
    ir::Result<ToolDelta> call_result(ir::ToolCall value) {
        if (!writable())
            return semantic_error("tool after provider finish");
        if (blank(value.call_id) || blank(value.name) || !value.arguments.is_object())
            return semantic_error("invalid tool call");
        if (knows_call(value.call_id))
            return semantic_error("duplicate tool call id");
        response.message.parts.emplace_back(value);
        write();
        return ToolDelta{transfer::move(value)};
    }
    ir::Result<ItemCommitted> commit_result(std::string id, ItemKind kind,
                                            std::optional<std::string> call_id) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("commit after semantic settlement");
        if (blank(id) || ((kind == ItemKind::tool_call) != bool(call_id)))
            return semantic_error("invalid item commitment");
        if (call_id && !knows_call(*call_id))
            return semantic_error("unknown tool commitment");
        auto* items =
            std::get_if<ir::ProviderItemReceipts>(&response.message.owner.committed_items);
        if (!items)
            return semantic_error("invalid commitment inventory");
        for (auto item = items->cbegin(); item != items->cend(); ++item)
            if (item->item_id == id)
                return semantic_error("duplicate item identity");
        ir::AssistantItemKind typed;
        switch (kind) {
        case ItemKind::message:
            typed = ir::AssistantItemKind::message;
            break;
        case ItemKind::reasoning:
            typed = ir::AssistantItemKind::reasoning;
            break;
        case ItemKind::tool_call:
            typed = ir::AssistantItemKind::tool_call;
            break;
        case ItemKind::unknown:
            typed = ir::AssistantItemKind::unknown;
            break;
        default:
            return semantic_error("invalid commitment kind");
        }
        items->push_back({id, typed});
        if (!phase_.dispatch<SemanticDraftMachine::Event::Commit>())
            broken();
        return ItemCommitted{transfer::move(id), kind, transfer::move(call_id)};
    }
    ir::Status identity_fields_result(ProviderIdentity identity) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("identity after semantic settlement");
        auto compatible = [](std::string_view prior, std::string_view next) {
            return next.empty() || prior.empty() || prior == next;
        };
        // Service tier is reporting evidence, not generation identity: a stream
        // may start with the requested "auto" and settle with the effective tier.
        // Retain the latest nonempty, typed receipt without relaxing the stable
        // generation/model/provider guard.
        if (!compatible(response.provider_generation_id, identity.generation))
            return semantic_error("provider generation id changed inside stream");
        if (!compatible(response.returned_model, identity.model))
            return semantic_error("provider model changed inside stream");
        if (!compatible(response.actual_provider, identity.provider))
            return semantic_error("provider route changed inside stream");
        if (!identity.generation.empty())
            response.provider_generation_id.assign(std::exchange(identity.generation, {}));
        if (!identity.model.empty())
            response.returned_model.assign(std::exchange(identity.model, {}));
        if (!identity.tier.empty())
            response.service_tier.assign(std::exchange(identity.tier, {}));
        if (!identity.provider.empty())
            response.actual_provider.assign(std::exchange(identity.provider, {}));
        if (!phase_.dispatch<SemanticDraftMachine::Event::Identity>())
            broken();
        return {};
    }
    ir::Status identity_result(ir::Json const* object) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("identity after semantic settlement");
        if (!object->is_object())
            return semantic_error("invalid provider identity object");
        ProviderIdentity identity;
        auto read = [object](char const* name, std::string* target) -> bool {
            auto found = object->find(name);
            if (found == object->end() || found->is_null())
                return true;
            if (!found->is_string())
                return false;
            target->assign(found->get<std::string>());
            return true;
        };
        if (!read("id", &identity.generation) || !read("model", &identity.model) ||
            !read("service_tier", &identity.tier) || !read("provider", &identity.provider))
            return semantic_error("invalid provider identity");
        return identity_fields_result(transfer::move(identity));
    }
    ir::Status reasoning_context_result(std::string value) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("reasoning context after semantic settlement");
        if (!value.empty())
            response.reasoning_context.assign(transfer::move(value));
        if (!phase_.dispatch<SemanticDraftMachine::Event::Identity>())
            broken();
        return {};
    }
    ir::Status mark_result(ir::Finish value) {
        if (finish_ && *finish_ != value)
            return semantic_error("provider finish changed");
        if (!phase_.dispatch<SemanticDraftMachine::Event::Mark>())
            return semantic_error("finish after semantic settlement");
        finish_.emplace(value);
        return {};
    }
    ir::Result<ir::ResponseRef> seal_result(EndpointConfig const* config, ir::Json replay,
                                            ir::Usage usage, std::optional<ir::Json> source,
                                            std::optional<ProviderIdentity> reporting) {
        if (phase_.state() != SemanticDraftMachine::State::Finished || !finish_)
            return terminal_refusal(semantic_error("stream has no semantic finish"));
        if (response.message.parts.empty() && *finish_ == ir::Finish::length) {
            // A documented output limit can be reached before visible content.
            // Retain opaque replay items or explicitly withheld source evidence,
            // but don't manufacture an assistant replay for an empty receipt.
            bool retain = source.has_value();
            for (auto key : {"output", "content", "steps"})
                if (auto field = replay.find(key);
                    field != replay.end() && field->is_array() && !field->empty())
                    retain = true;
            return seal_empty_length_result(config, retain ? transfer::move(replay) : ir::Json{},
                                            transfer::move(usage), transfer::move(reporting),
                                            transfer::move(source));
        }
        if (response.message.parts.empty() && *finish_ != ir::Finish::content_filter)
            return terminal_refusal(semantic_error("stream has no completed assistant parts"));
        // LENGTH may contain closed or speculative calls. Their commitment
        // evidence, not the stop reason, controls output recovery and exposure.
        if (*finish_ != ir::Finish::length && has_tools() != (*finish_ == ir::Finish::tool_calls))
            return terminal_refusal(semantic_error("tool finish contradicts semantic parts"));
        // Reporting identity may be normalized or supplied by a nested/outer
        // provider receipt. It is not the semantic stream identity guard.
        if (reporting) {
            response.provider_generation_id.assign(std::exchange(reporting->generation, {}));
            response.returned_model.assign(std::exchange(reporting->model, {}));
            response.actual_provider.assign(std::exchange(reporting->provider, {}));
            response.service_tier.assign(std::exchange(reporting->tier, {}));
        }
        response.message.state = ir::State::complete;
        response.message.replay.emplace(ir::Replay{config->shape, config->endpoint_id,
                                                   config->model_id, transfer::move(replay),
                                                   transfer::move(source)});
        return publish(transfer::move(usage));
    }
    ir::Result<ir::ResponseRef> seal_empty_length_result(EndpointConfig const* config,
                                                         ir::Json replay, ir::Usage usage,
                                                         std::optional<ProviderIdentity> reporting,
                                                         std::optional<ir::Json> source) {
        if (phase_.state() != SemanticDraftMachine::State::Finished ||
            finish_ != ir::Finish::length || !response.message.parts.empty())
            return terminal_refusal(semantic_error("invalid empty length settlement"));
        if (reporting) {
            response.provider_generation_id.assign(std::exchange(reporting->generation, {}));
            response.returned_model.assign(std::exchange(reporting->model, {}));
            response.actual_provider.assign(std::exchange(reporting->provider, {}));
            response.service_tier.assign(std::exchange(reporting->tier, {}));
        }
        response.message.state = ir::State::complete;
        if (!replay.is_null())
            response.message.replay.emplace(ir::Replay{config->shape, config->endpoint_id,
                                                       config->model_id, transfer::move(replay),
                                                       transfer::move(source)});
        return publish(transfer::move(usage));
    }
};
}
