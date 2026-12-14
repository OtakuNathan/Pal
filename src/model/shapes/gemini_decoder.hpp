#pragma once
#include "codec_values.hpp"
#include "gemini_event_parser.hpp"
#include "provider_reporting.hpp"
#define SM_DEF "interaction_step_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define GEMINI_REQUIRE(condition, diagnostic)                                                      \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return semantic_error(diagnostic);                                                     \
    } while (false)
#define GEMINI_STATUS(expression)                                                                  \
    do {                                                                                           \
        if (auto error = (expression))                                                             \
            return *error;                                                                         \
    } while (false)
#define GEMINI_TRY(name, expression)                                                               \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<ir::Error>(&name##_result))                                      \
        return *error;                                                                             \
    auto name = std::move(std::get<0>(name##_result))

inline bool interaction_evidence(ir::Json const& value, char const* key) {
    auto found = value.find(key);
    return found != value.end() && !found->is_null() && !found->empty();
}
inline ir::Status gemini_signature(ir::Json const& step) {
    GEMINI_REQUIRE(step.is_object() &&
                       (!present(step, "signature") || step.at("signature").is_string()),
                   "invalid interaction signature");
    return {};
}
inline ir::Result<ir::ToolCall> gemini_call(ir::Json const& step) {
    GEMINI_STATUS(require_fields_result(step, {"type", "id", "name", "arguments", "signature"}));
    GEMINI_STATUS(gemini_signature(step));
    GEMINI_REQUIRE(step.contains("type") && step.at("type") == "function_call",
                   "invalid interaction call");
    GEMINI_TRY(id, required_text(step, "id"));
    GEMINI_TRY(name, required_text(step, "name"));
    return typed_call_result(std::move(id), std::move(name),
                             present(step, "arguments") ? step.at("arguments")
                                                        : ir::Json::object());
}
inline ir::Status gemini_annotations(ir::Json const& annotations) {
    GEMINI_REQUIRE(annotations.is_array(), "invalid interaction annotation list");
    for (auto const& annotation : annotations) {
        GEMINI_TRY(type, required_text(annotation, "type"));
        GEMINI_REQUIRE(official_wire::GeminiAnnotation::match(type),
                       "unknown interaction annotation type");
    }
    return {};
}
inline ir::Result<std::string> gemini_block_text(ir::Json const& part) {
    GEMINI_STATUS(require_fields_result(part, {"type", "text", "annotations"}));
    GEMINI_REQUIRE(part.contains("type") && part.at("type") == "text",
                   "unsupported interaction content");
    if (part.contains("annotations"))
        GEMINI_STATUS(gemini_annotations(part.at("annotations")));
    return required_text(part, "text");
}
inline ir::Status gemini_blocks(ir::Json const& step, bool thought) {
    if (thought)
        GEMINI_STATUS(require_fields_result(step, {"type", "id", "summary", "signature"}));
    else
        GEMINI_STATUS(require_fields_result(step, {"type", "id", "content", "signature"}));
    GEMINI_REQUIRE(!present(step, "id") || step.at("id").is_string(), "invalid step id");
    GEMINI_STATUS(gemini_signature(step));
    GEMINI_REQUIRE(step.contains("type") &&
                       step.at("type") == (thought ? "thought" : "model_output"),
                   "unexpected interaction step type");
    auto key = thought ? "summary" : "content";
    GEMINI_REQUIRE(!present(step, key) || step.at(key).is_array(),
                   "invalid interaction block list");
    return {};
}
inline ir::Result<ObservationBatchCore> read_gemini_step(SemanticDraftCore& draft,
                                                         ir::Json const& step, std::size_t index,
                                                         bool commit = true, bool open = false) {
    GEMINI_TRY(kind, required_text(step, "type"));
    ObservationBatchCore observations;
    ItemKind item_kind;
    std::optional<std::string> call_id;
    if (kind == "function_call") {
        GEMINI_TRY(call, gemini_call(step));
        call_id = call.call_id;
        item_kind = ItemKind::tool_call;
        if (!open) {
            GEMINI_TRY(observed, draft.call_result(std::move(call)));
            GEMINI_STATUS(observations.add_result(std::move(observed)));
        }
    } else if (kind == "model_output" || kind == "thought") {
        bool thought = kind == "thought";
        item_kind = thought ? ItemKind::reasoning : ItemKind::message;
        GEMINI_STATUS(gemini_blocks(step, thought));
        auto key = thought ? "summary" : "content";
        if (present(step, key))
            for (auto const& part : step.at(key)) {
                GEMINI_TRY(text, gemini_block_text(part));
                GEMINI_TRY(observed, thought ? draft.reason_result(std::move(text))
                                             : draft.append_result(std::move(text)));
                GEMINI_STATUS(observations.add_result(std::move(observed)));
            }
    } else
        return semantic_error(official_wire::GeminiStep::match(kind)
                                  ? "documented interaction step is outside the admitted profile"
                                  : "unknown interaction step");
    if (commit) {
        GEMINI_TRY(id, item_identity_result(draft, step, index));
        GEMINI_TRY(observed, draft.commit_result(std::move(id), item_kind, std::move(call_id)));
        GEMINI_STATUS(observations.add_result(std::move(observed)));
    }
    return observations;
}
inline ir::Result<bool> same_gemini_content(ir::Json const& left, ir::Json const& right) {
    GEMINI_TRY(kind, required_text(left, "type"));
    GEMINI_TRY(right_kind, required_text(right, "type"));
    if (kind != right_kind)
        return false;
    GEMINI_STATUS(gemini_signature(left));
    GEMINI_STATUS(gemini_signature(right));
    if (present(left, "signature") && !left.at("signature").get_ref<std::string const&>().empty() &&
        (!present(right, "signature") || left.at("signature") != right.at("signature")))
        return false;
    if (kind == "function_call") {
        GEMINI_TRY(a, gemini_call(left));
        GEMINI_TRY(b, gemini_call(right));
        return a.call_id == b.call_id && a.name == b.name &&
               equivalent_json(a.arguments, b.arguments);
    }
    bool thought = kind == "thought";
    GEMINI_STATUS(gemini_blocks(left, thought));
    GEMINI_STATUS(gemini_blocks(right, thought));
    auto key = thought ? "summary" : "content";
    auto n = present(left, key) ? left.at(key).size() : 0,
         m = present(right, key) ? right.at(key).size() : 0;
    if (n != m)
        return false;
    for (std::size_t i = 0; i < n; ++i) {
        GEMINI_TRY(a, gemini_block_text(left.at(key)[i]));
        GEMINI_TRY(b, gemini_block_text(right.at(key)[i]));
        if (a != b)
            return false;
        auto const& part = left.at(key)[i];
        if (present(part, "annotations") && !part.at("annotations").empty()) {
            auto const& final = right.at(key)[i];
            if (!present(final, "annotations"))
                return false;
            auto const& observed = part.at("annotations");
            auto const& complete = final.at("annotations");
            if (observed.size() > complete.size())
                return false;
            for (std::size_t j = 0; j < observed.size(); ++j)
                if (!equivalent_json(observed[j], complete[j]))
                    return false;
        }
    }
    return true;
}
struct InteractionStepMachine final
    : jacquard::InteractionStepPhase::Machine<InteractionStepMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, InteractionStepMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(InteractionStepMachine::validate_rulebook());
class GeminiDecoder final {
    using Phase = InteractionStepMachine;
    Phase phase;
    SemanticDraftCore draft;
    ProviderReporting reporting;
    bool reported_frame = false;
    ir::Json steps = ir::Json::array();
    std::optional<ir::Json> active;
    std::string raw_arguments;
    std::optional<std::string> expected_parent;
    template <Phase::Event E> void transition() noexcept {
        if (!phase.dispatch<E>()) {
            std::fputs("native interaction step phase invariant\n", stderr);
            std::terminate();
        }
    }
    // Provider facts and semantic admission are intentionally separate:
    // even a rejected or truncated interaction can incur reported usage.
    static bool identity_object(ir::Json const& value) {
        return value.contains("output") || value.contains("content") || value.contains("choices") ||
               value.contains("steps");
    }
    void report_json(ir::Json const& value) {
        reported_frame = true;
        if (!value.is_object())
            return;
        if (auto sequence = value.find("sequence_number");
            sequence != value.end() &&
            !reporting.admit(lease::access::make_ro(static_cast<ir::Json const&>(*sequence))))
            return;
        auto event = value.find("event_type");
        bool unnamed = event == value.end() || event->is_null() ||
                       (event->is_string() && event->get_ref<std::string const&>().empty());
        bool terminal = value.contains("steps") ||
                        (event != value.end() && *event == "interaction.completed") ||
                        (unnamed && (value.contains("content") || value.contains("output")));
        if (auto nested = value.find("interaction"); nested != value.end())
            reporting.object(lease::access::make_ro(static_cast<ir::Json const&>(*nested)),
                             terminal, true);
        reporting.object(lease::access::make_ro(std::as_const(value)), terminal,
                         identity_object(value));
    }
    void report_event(gemini_wire::Event const& event) {
        reported_frame = true;
        if (!reporting.admit(lease::access::make_ro(std::as_const(event.sequence))))
            return;
        reporting.object(lease::access::make_ro(
                             std::as_const(event.report_payload ? event.payload : event.nested)),
                         event.terminal, true);
        reporting.identity(lease::access::make_ro(std::as_const(event.identity)));
        reporting.report(lease::access::make_ro(std::as_const(event.usage)),
                         lease::access::make_ro(std::as_const(event.diagnostics)), event.terminal);
    }
    ir::Status observe(ir::Json const& interaction) {
        GEMINI_STATUS(draft.identity_result(interaction));
        if (interaction_evidence(interaction, "previous_interaction_id")) {
            auto parent = interaction.find("previous_interaction_id");
            GEMINI_REQUIRE(expected_parent && parent != interaction.end() && parent->is_string() &&
                               *parent == *expected_parent,
                           "unexpected interaction parent");
        }
        return {};
    }
    ir::Status index_check(std::int64_t index) const {
        GEMINI_REQUIRE(phase.state() == Phase::State::StepOpen && active &&
                           std::uint64_t(index) == steps.size(),
                       "interaction event outside active step");
        return {};
    }
    ir::Result<Observation> settle(EndpointConfig const& config, ir::Json const& interaction) {
        GEMINI_STATUS(observe(interaction));
        GEMINI_REQUIRE(!active && (phase.state() == Phase::State::Waiting ||
                                   phase.state() == Phase::State::BetweenSteps),
                       "interaction terminal with unclosed step");
        GEMINI_TRY(status, required_text(interaction, "status"));
        if (status == "failed" || status == "cancelled" || status == "budget_exceeded" ||
            status == "requires_continuation" || present(interaction, "error") ||
            interaction_evidence(interaction, "errors"))
            return Observation(reporting.failed(provider_failure(interaction)));
        GEMINI_REQUIRE(status == "completed" || status == "incomplete" ||
                           status == "requires_action",
                       "unsupported interaction terminal status");
        if (present(interaction, "steps")) {
            auto const& final = interaction.at("steps");
            GEMINI_REQUIRE(final.is_array(), "invalid interaction steps");
            if (steps.empty()) {
                for (auto const& step : final) {
                    GEMINI_TRY(read, read_gemini_step(draft, step, steps.size()));
                    (void)read;
                    steps.push_back(step);
                }
            } else {
                GEMINI_REQUIRE(steps.size() == final.size(),
                               "interaction final step count mismatch");
                for (std::size_t i = 0; i < steps.size(); ++i) {
                    GEMINI_TRY(a, item_identity_result(draft, steps[i], i));
                    GEMINI_TRY(b, item_identity_result(draft, final[i], i));
                    GEMINI_REQUIRE(a == b, "interaction step identity changed");
                    GEMINI_TRY(same, same_gemini_content(steps[i], final[i]));
                    GEMINI_REQUIRE(same, "interaction final step content mismatch");
                }
                steps = final;
            }
        }
        GEMINI_REQUIRE(status != "requires_action" || draft.has_tools(),
                       "interaction requires action without tool");
        GEMINI_STATUS(draft.mark_result(status == "incomplete" ? ir::Finish::length
                                        : draft.has_tools()    ? ir::Finish::tool_calls
                                                               : ir::Finish::stop));
        // The portable acceptance layer adds an empty object for missing/null
        // function arguments. The shape already proved those semantic arguments
        // are empty. Perform this exact repair here, preserving the original
        // ordered replay as source evidence only when a field actually changes.
        std::optional<ir::Json> source;
        for (auto& step : steps)
            if (step.at("type") == "function_call" && !present(step, "arguments")) {
                if (!source)
                    source = ir::Json{{"steps", steps}};
                step["arguments"] = ir::Json::object();
            }
        auto accounting = reporting.usage();
        auto result = std::move(draft).seal_result(config, {{"steps", std::move(steps)}},
                                                   std::move(accounting), std::move(source),
                                                   reporting.reported_identity());
        if (std::holds_alternative<ir::ResponseRef>(result))
            transition<Phase::Event::Settle>();
        return response_observation(std::move(result), ReplayProof::exact, reporting.take());
    }
    ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config,
                                                 http::SseEvent const& frame) {
        GEMINI_REQUIRE(frame.data != "[DONE]", "interaction stream lacks semantic terminal");
        using enum gemini_wire::Kind;
        GEMINI_TRY(wire, gemini_wire::parse(frame.data));
        if (wire.kind == bare) {
            GEMINI_TRY(value, ir::parse_json(frame.data));
            report_json(value);
            if (present(value, "error") || interaction_evidence(value, "errors"))
                return ObservationBatchCore(reporting.failed(provider_failure(std::move(value))));
            GEMINI_TRY(result, settle(config, value));
            return ObservationBatchCore(std::move(result));
        }
        GEMINI_STATUS(event_identity_result(frame, wire.name));
        if (wire.kind == error) {
            GEMINI_TRY(value, ir::parse_json(frame.data));
            report_json(value);
            return ObservationBatchCore(reporting.failed(provider_failure(std::move(value))));
        }
        report_event(wire);
        if (wire.kind == created || wire.kind == progress) {
            GEMINI_REQUIRE((wire.kind != created || phase.state() == Phase::State::Waiting) &&
                               phase.state() != Phase::State::Settled,
                           "invalid interaction start");
            auto const& interaction = wire.payload;
            if (wire.kind == progress && present(interaction, "id") && interaction.at("id") == "") {
                // Actual store=false interactions can have no server-side ID.
                // An empty value is not a wildcard for a stateful/bound stream.
                auto store = config.model_options.find("store");
                GEMINI_REQUIRE(store != config.model_options.end() && *store == false &&
                                   !expected_parent && draft.generation_id().empty(),
                               "empty interaction status id outside stateless request");
            }
            GEMINI_STATUS(observe(interaction));
            GEMINI_REQUIRE(!interaction_evidence(interaction, "steps"),
                           "unexpected interaction start steps");
            if (wire.kind == created)
                transition<Phase::Event::Start>();
            else
                transition<Phase::Event::Progress>();
            return ObservationBatchCore(Activity{});
        }
        if (wire.kind == completed) {
            GEMINI_TRY(result, settle(config, wire.payload));
            return ObservationBatchCore(std::move(result));
        }
        GEMINI_REQUIRE(phase.state() != Phase::State::Waiting &&
                           phase.state() != Phase::State::Settled,
                       "interaction step event outside active stream");
        if (wire.kind == step_start) {
            GEMINI_REQUIRE(phase.state() == Phase::State::BetweenSteps && !active &&
                               std::uint64_t(wire.index) == steps.size(),
                           "invalid interaction step start");
            auto const& step = wire.payload;
            GEMINI_TRY(observed, read_gemini_step(draft, step, steps.size(), false, true));
            active = step;
            raw_arguments.clear();
            transition<Phase::Event::Open>();
            return observed;
        }
        if (wire.kind == step_delta) {
            GEMINI_STATUS(index_check(wire.index));
            auto step_kind = active->at("type").get<std::string>();
            if (!wire.delta_payload_present) {
                using enum gemini_wire::DeltaKind;
                GEMINI_REQUIRE((step_kind == "thought" &&
                                (wire.delta_kind == summary || wire.delta_kind == signature)) ||
                                   (step_kind == "model_output" && wire.delta_kind == annotation) ||
                                   (step_kind == "function_call" && wire.delta_kind == arguments),
                               "unsupported interaction delta");
                transition<Phase::Event::Delta>();
                return ObservationBatchCore(Activity{});
            }
            Observation observed = Activity{};
            if (wire.delta_kind == gemini_wire::DeltaKind::text && step_kind == "model_output") {
                auto text = std::move(wire.text);
                auto& parts = (*active)["content"];
                if (parts.is_null())
                    parts = ir::Json::array();
                if (parts.empty())
                    parts.push_back({{"type", "text"}, {"text", ""}});
                parts.back().at("text").get_ref<std::string&>() += text;
                GEMINI_TRY(result, draft.append_result(std::move(text)));
                observed = std::move(result);
            } else if (wire.delta_kind == gemini_wire::DeltaKind::annotation &&
                       step_kind == "model_output") {
                GEMINI_STATUS(gemini_annotations(wire.payload));
                if (!wire.payload.empty()) {
                    auto& parts = (*active)["content"];
                    if (parts.is_null())
                        parts = ir::Json::array();
                    if (parts.empty())
                        parts.push_back({{"type", "text"}, {"text", ""}});
                    auto& annotations = parts.back()["annotations"];
                    if (annotations.is_null())
                        annotations = ir::Json::array();
                    for (auto& annotation : wire.payload)
                        annotations.push_back(std::move(annotation));
                }
            } else if (wire.delta_kind == gemini_wire::DeltaKind::summary &&
                       step_kind == "thought") {
                auto const& block = wire.payload;
                GEMINI_TRY(text, gemini_block_text(block));
                auto& summary = (*active)["summary"];
                if (summary.is_null())
                    summary = ir::Json::array();
                summary.push_back(block);
                GEMINI_TRY(result, draft.reason_result(std::move(text)));
                observed = std::move(result);
            } else if (wire.delta_kind == gemini_wire::DeltaKind::signature &&
                       step_kind == "thought") {
                auto signature = std::move(wire.text);
                GEMINI_REQUIRE(!blank(signature) &&
                                   (!present(*active, "signature") ||
                                    active->at("signature").get_ref<std::string const&>().empty() ||
                                    active->at("signature") == signature),
                               "interaction signature changed");
                (*active)["signature"] = std::move(signature);
            } else if (wire.delta_kind == gemini_wire::DeltaKind::arguments &&
                       step_kind == "function_call") {
                GEMINI_REQUIRE(!present(*active, "arguments") || active->at("arguments").empty(),
                               "mixed interaction argument representations");
                raw_arguments += wire.text;
            } else
                return semantic_error("unsupported interaction delta");
            transition<Phase::Event::Delta>();
            return ObservationBatchCore(std::move(observed));
        }
        if (wire.kind == step_stop) {
            GEMINI_STATUS(index_check(wire.index));
            ObservationBatchCore observations;
            auto kind = active->at("type").get<std::string>();
            GEMINI_TRY(item_id, item_identity_result(draft, *active, steps.size()));
            if (kind == "function_call") {
                if (!raw_arguments.empty()) {
                    GEMINI_TRY(args, parse_arguments_result(raw_arguments));
                    (*active)["arguments"] = std::move(args);
                } else if (!present(*active, "arguments"))
                    (*active)["arguments"] = ir::Json::object();
                GEMINI_TRY(call, gemini_call(*active));
                auto id = call.call_id;
                GEMINI_TRY(observed, draft.call_result(std::move(call)));
                GEMINI_STATUS(observations.add_result(std::move(observed)));
                GEMINI_TRY(committed, draft.commit_result(std::move(item_id), ItemKind::tool_call,
                                                          std::move(id)));
                GEMINI_STATUS(observations.add_result(std::move(committed)));
            } else {
                GEMINI_TRY(committed, draft.commit_result(std::move(item_id),
                                                          kind == "thought" ? ItemKind::reasoning
                                                                            : ItemKind::message));
                GEMINI_STATUS(observations.add_result(std::move(committed)));
            }
            steps.push_back(std::move(*active));
            active.reset();
            transition<Phase::Event::Close>();
            return observations;
        }
        return semantic_error("unsupported interaction event");
    }

  public:
    explicit GeminiDecoder(std::string id, std::optional<std::string> parent = {})
        : draft(std::move(id)), expected_parent(std::move(parent)) {}
    ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& frame) {
        reporting.begin_frame();
        reported_frame = false;
        auto result = feed_result(config, frame);
        if (auto* error = std::get_if<ir::Error>(&result)) {
            // A valid JSON envelope rejected by the selective grammar can still
            // carry the last billable facts. Full parsing is only on refusal.
            if (!reported_frame) {
                auto raw = ir::parse_json(frame.data);
                if (auto* value = std::get_if<ir::Json>(&raw))
                    report_json(*value);
            }
            return reporting.failed(ir_protocol_failure(*error));
        }
        auto batch = std::move(std::get<0>(result));
        if (reporting.changed() && !semantic_terminal(batch.first)) {
            if (!std::holds_alternative<Activity>(batch.first))
                batch.tail.insert(batch.tail.begin(), std::move(batch.first));
            batch.first = Activity{{}, {}, reporting.facts()};
        }
        return batch;
    }
    Observation finish(EndpointConfig const&) && {
        return reporting.failed(
            ir_protocol_failure(semantic_error("interaction stream missing semantic terminal")));
    }
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id,
                              std::optional<std::string> parent = {}) {
        GeminiDecoder decoder(std::move(id), std::move(parent));
        decoder.report_json(value);
        if (present(value, "error") || interaction_evidence(value, "errors") ||
            (present(value, "status") && value.at("status") == "failed"))
            return decoder.reporting.failed(provider_failure(std::move(value)));
        auto result = decoder.settle(config, value);
        if (auto* error = std::get_if<ir::Error>(&result))
            return decoder.reporting.failed(ir_protocol_failure(*error));
        return std::move(std::get<0>(result));
    }
};
#undef GEMINI_REQUIRE
#undef GEMINI_STATUS
#undef GEMINI_TRY
}
