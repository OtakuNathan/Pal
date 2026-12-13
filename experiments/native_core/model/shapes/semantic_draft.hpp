#pragma once
#include "shape_validation.hpp"
#include "wire_identity.hpp"
#include <algorithm>
#define SM_DEF "semantic_draft_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
inline ir::Error semantic_error(std::string_view message) noexcept {
    return {ir::ErrorKind::schema, message};
}
inline void append_text_part(std::vector<ir::Part>& parts, std::string_view text) {
    if (text.empty())
        return;
    if (!parts.empty())
        if (auto* previous = std::get_if<ir::Text>(&parts.back())) {
            previous->text.append(text);
            return;
        }
    parts.emplace_back(ir::Text{std::string(text)});
}
inline void append_reasoning_part(std::vector<ir::Part>& parts, std::string_view text,
                                  bool redacted = false) {
    if (text.empty() && !redacted)
        return;
    if (!parts.empty())
        if (auto* previous = std::get_if<ir::Reasoning>(&parts.back());
            previous && previous->redacted == redacted) {
            previous->text.append(text);
            return;
        }
    parts.emplace_back(ir::Reasoning{std::string(text), redacted});
}
inline bool equivalent_json(ir::Json const& left, ir::Json const& right) {
    if (left.is_object() && right.is_object()) {
        if (left.size() != right.size())
            return false;
        for (auto it = left.begin(); it != left.end(); ++it) {
            auto other = right.find(it.key());
            if (other == right.end() || !equivalent_json(*it, *other))
                return false;
        }
        return true;
    }
    if (left.is_array() && right.is_array()) {
        if (left.size() != right.size())
            return false;
        for (std::size_t i = 0; i < left.size(); ++i)
            if (!equivalent_json(left[i], right[i]))
                return false;
        return true;
    }
    return left == right;
}
inline ir::Result<bool> equal_parts_result(std::span<ir::Part const> left,
                                           std::span<ir::Part const> right) {
    // Only ordinary assistant semantics are supported here. Normalize
    // adjacent text/reasoning segments but never reorder a tool call.
    auto normalize = [](std::span<ir::Part const> source) -> ir::Result<std::vector<ir::Part>> {
        std::vector<ir::Part> out;
        out.reserve(source.size());
        for (auto const& p : source) {
            if (auto* text = std::get_if<ir::Text>(&p))
                append_text_part(out, text->text);
            else if (auto* reason = std::get_if<ir::Reasoning>(&p))
                append_reasoning_part(out, reason->text, reason->redacted);
            else if (auto* call = std::get_if<ir::ToolCall>(&p))
                out.emplace_back(*call);
            else
                return semantic_error("unsupported assistant replay part");
        }
        return out;
    };
    auto ar = normalize(left);
    if (auto* error = std::get_if<ir::Error>(&ar))
        return *error;
    auto br = normalize(right);
    if (auto* error = std::get_if<ir::Error>(&br))
        return *error;
    auto a = std::move(std::get<0>(ar)), b = std::move(std::get<0>(br));
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].index() != b[i].index())
            return false;
        if (auto* x = std::get_if<ir::Text>(&a[i])) {
            if (x->text != std::get<ir::Text>(b[i]).text)
                return false;
        } else if (auto* x = std::get_if<ir::Reasoning>(&a[i])) {
            auto const& y = std::get<ir::Reasoning>(b[i]);
            if (x->text != y.text || x->redacted != y.redacted)
                return false;
        } else {
            auto const& call = std::get<ir::ToolCall>(a[i]);
            auto const& other = std::get<ir::ToolCall>(b[i]);
            if (call.call_id != other.call_id || call.name != other.name ||
                !equivalent_json(call.arguments, other.arguments))
                return false;
        }
    }
    return true;
}
struct SemanticDraftMachine final : jacquard::SemanticDraftPhase::Machine<SemanticDraftMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SemanticDraftMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SemanticDraftMachine::validate_rulebook());
class SemanticDraftCore {
    SemanticDraftMachine phase_;
    std::optional<ir::Finish> finish_;
    ir::Response response;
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
    ir::Result<ir::ResponseRef> publish(ir::Response candidate) && {
        auto result = ir::NativeValues::seal_response(std::move(candidate));
        if (auto* failed = std::get_if<ir::Error>(&result))
            return terminal_refusal(*failed);
        if (!phase_.dispatch<SemanticDraftMachine::Event::Seal>())
            broken();
        return std::move(std::get<ir::ResponseRef>(result));
    }

  public:
    // One request-local writer, no mutable payload access at the interface.
    // Comparisons use only synchronous, non-escaping borrows of local values.
    SemanticDraftCore(SemanticDraftCore const&) = delete;
    SemanticDraftCore& operator=(SemanticDraftCore const&) = delete;
    explicit SemanticDraftCore(std::string message_id) {
        response.message.role = ir::Role::assistant;
        response.message.message_id = std::move(message_id);
        response.message.owner.committed_items = ir::ProviderItemReceipts{};
    }
    std::string message_id() const {
        return response.message.message_id;
    }
    std::string generation_id() const {
        return response.provider_generation_id;
    }
    void remember_provider_metadata(std::string name, ir::Json value) {
        auto& diagnostics = response.message.owner.provider_diagnostics;
        if (!diagnostics)
            diagnostics.emplace(ir::Json::object());
        (*diagnostics)[std::move(name)] = std::move(value);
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
    ir::Result<bool> matches_result(SemanticDraftCore const& other) const {
        return matches_result(other.response.message.parts);
    }
    std::optional<ir::Finish> finish_reason() const noexcept {
        return finish_;
    }
    ir::Result<Observation> append_result(std::string delta) {
        if (delta.empty())
            return Observation(Activity{});
        if (!writable())
            return semantic_error("text after provider finish");
        append_text_part(response.message.parts, delta);
        write();
        return Observation(TextDelta{std::move(delta)});
    }
    ir::Result<Observation> reason_result(std::string delta, bool redacted = false) {
        if (delta.empty() && !redacted)
            return Observation(Activity{});
        if (!writable())
            return semantic_error("reasoning after provider finish");
        append_reasoning_part(response.message.parts, delta, redacted);
        write();
        return Observation(ReasoningDelta{std::move(delta), redacted});
    }
    bool has_tools() const noexcept {
        return std::any_of(response.message.parts.begin(), response.message.parts.end(),
                           [](auto const& p) { return std::holds_alternative<ir::ToolCall>(p); });
    }
    ir::Result<ToolDelta> call_result(ir::ToolCall value) {
        if (!writable())
            return semantic_error("tool after provider finish");
        if (blank(value.call_id) || blank(value.name) || !value.arguments.is_object())
            return semantic_error("invalid tool call");
        for (auto const& part : response.message.parts)
            if (auto* tool = std::get_if<ir::ToolCall>(&part);
                tool && tool->call_id == value.call_id)
                return semantic_error("duplicate tool call id");
        response.message.parts.emplace_back(value);
        write();
        return ToolDelta{std::move(value)};
    }
    ir::Result<ItemCommitted> commit_result(std::string id, ItemKind kind,
                                            std::optional<std::string> call_id = {}) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("commit after semantic settlement");
        if (blank(id) || ((kind == ItemKind::tool_call) != bool(call_id)))
            return semantic_error("invalid item commitment");
        if (call_id && !std::any_of(response.message.parts.begin(), response.message.parts.end(),
                                    [&](auto const& part) {
                                        auto* call = std::get_if<ir::ToolCall>(&part);
                                        return call && call->call_id == *call_id;
                                    }))
            return semantic_error("unknown tool commitment");
        auto* items =
            std::get_if<ir::ProviderItemReceipts>(&response.message.owner.committed_items);
        if (!items)
            return semantic_error("invalid commitment inventory");
        if (std::any_of(items->begin(), items->end(),
                        [&](auto const& item) { return item.item_id == id; }))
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
        return ItemCommitted{std::move(id), kind, std::move(call_id)};
    }
    ir::Status identity_fields_result(ProviderIdentity identity) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("identity after semantic settlement");
        auto compatible = [](std::string const& prior, std::string const& next) {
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
            response.provider_generation_id = std::move(identity.generation);
        if (!identity.model.empty())
            response.returned_model = std::move(identity.model);
        if (!identity.tier.empty())
            response.service_tier = std::move(identity.tier);
        if (!identity.provider.empty())
            response.actual_provider = std::move(identity.provider);
        if (!phase_.dispatch<SemanticDraftMachine::Event::Identity>())
            broken();
        return {};
    }
    ir::Status identity_result(ir::Json const& object) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("identity after semantic settlement");
        if (!object.is_object())
            return semantic_error("invalid provider identity object");
        ProviderIdentity identity;
        auto read = [&](char const* name, std::string& target) -> ir::Status {
            auto found = object.find(name);
            if (found == object.end() || found->is_null())
                return {};
            if (!found->is_string())
                return semantic_error("invalid provider identity");
            target = found->get<std::string>();
            return {};
        };
        if (auto error = read("id", identity.generation))
            return error;
        if (auto error = read("model", identity.model))
            return error;
        if (auto error = read("service_tier", identity.tier))
            return error;
        if (auto error = read("provider", identity.provider))
            return error;
        return identity_fields_result(std::move(identity));
    }
    ir::Status reasoning_context_result(std::string value) {
        if (phase_.state() != SemanticDraftMachine::State::Open &&
            phase_.state() != SemanticDraftMachine::State::Finished)
            return semantic_error("reasoning context after semantic settlement");
        if (!value.empty())
            response.reasoning_context = std::move(value);
        if (!phase_.dispatch<SemanticDraftMachine::Event::Identity>())
            broken();
        return {};
    }
    ir::Status mark_result(ir::Finish value) {
        if (finish_ && *finish_ != value)
            return semantic_error("provider finish changed");
        if (!phase_.dispatch<SemanticDraftMachine::Event::Mark>())
            return semantic_error("finish after semantic settlement");
        finish_ = value;
        return {};
    }
    ir::Result<ir::ResponseRef> seal_result(EndpointConfig const& config, ir::Json replay,
                                            ir::Usage usage, std::optional<ir::Json> source = {},
                                            std::optional<ProviderIdentity> reporting = {}) && {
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
            return std::move(*this).seal_empty_length_result(
                config, retain ? std::move(replay) : ir::Json{}, std::move(usage),
                std::move(reporting), std::move(source));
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
            response.provider_generation_id = std::move(reporting->generation);
            response.returned_model = std::move(reporting->model);
            response.actual_provider = std::move(reporting->provider);
            response.service_tier = std::move(reporting->tier);
        }
        response.finish_reason = *finish_;
        response.message.state = ir::State::complete;
        response.message.replay = ir::Replay{config.shape, config.endpoint_id, config.model_id,
                                             std::move(replay), std::move(source)};
        response.usage = std::move(usage);
        return std::move(*this).publish(std::move(response));
    }
    ir::Result<ir::ResponseRef>
    seal_empty_length_result(EndpointConfig const& config, ir::Json replay, ir::Usage usage,
                             std::optional<ProviderIdentity> reporting = {},
                             std::optional<ir::Json> source = {}) && {
        if (phase_.state() != SemanticDraftMachine::State::Finished ||
            finish_ != ir::Finish::length || !response.message.parts.empty())
            return terminal_refusal(semantic_error("invalid empty length settlement"));
        if (reporting) {
            response.provider_generation_id = std::move(reporting->generation);
            response.returned_model = std::move(reporting->model);
            response.actual_provider = std::move(reporting->provider);
            response.service_tier = std::move(reporting->tier);
        }
        response.finish_reason = ir::Finish::length;
        response.message.state = ir::State::complete;
        if (!replay.is_null())
            response.message.replay = ir::Replay{config.shape, config.endpoint_id, config.model_id,
                                                 std::move(replay), std::move(source)};
        response.usage = std::move(usage);
        return std::move(*this).publish(std::move(response));
    }
};
}
