#include "closed_receipt.hpp"
#include "../../include/pal_native/drain.hpp"
#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "image_wire.hpp"
#include "../replay_guard.hpp"
#include "replay_repair.hpp"
#include "cache_affinity.hpp"
#include "tool_wire.hpp"
#include "anthropic_decoder.hpp"
#include "anthropic_wire_sites.hpp"
#include "anthropic_wire_diagnostics.hpp"
#include "anthropic_keepalive.hpp"
#include <chrono>
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
    static constexpr char const* shape = "anthropic_messages";
    using CachePolicy = anthropic_cache::Economics;
    static constexpr SemanticFeatures features{true, true, true, true, false, true, true};
    static bool valid_effort(ir::Json const* value) {
        return *value == "off" || *value == "minimal" || *value == "low" || *value == "medium" ||
               *value == "high" || *value == "xhigh" || *value == "max";
    }
    struct EconomicPolicy {
        CachePolicy economics;
        bool gateway;
    };
    static std::optional<EconomicPolicy> economic_policy(ir::Json const* value) {
        if (!value->is_object() || value->size() != 6 || !value->contains("gateway") ||
            !value->at("gateway").is_boolean())
            return {};
        auto integer = [value](char const* key) -> std::optional<std::uint64_t> {
            auto it = value->find(key);
            if (it == value->end() || !it->is_number_integer())
                return {};
            if (it->is_number_unsigned())
                return it->get<std::uint64_t>();
            auto n = it->get<std::int64_t>();
            return n < 0 ? std::nullopt : std::optional(static_cast<std::uint64_t>(n));
        };
        auto real = [value](char const* key) -> std::optional<double> {
            auto it = value->find(key);
            if (it == value->end() || !it->is_number())
                return {};
            auto n = it->get<double>();
            return std::isfinite(n) && n >= 0 ? std::optional(n) : std::nullopt;
        };
        auto min = integer("minimum"), threshold = integer("threshold");
        auto read = real("read"), anchor = real("anchor_write"), frontier = real("frontier_write");
        if (!min || !threshold || !read || !anchor || !frontier)
            return {};
        return EconomicPolicy{{*min, *threshold, *read, *anchor, *frontier},
                              value->at("gateway").get<bool>()};
    }
    static bool stateful_generation(EndpointConfig const* config) noexcept {
        return config->model_options.contains("anthropic_cache_policy");
    }
    static bool validate_model_option(std::string_view key, ir::Json const* value) {
        if (key == "cache_affinity")
            return cache_affinity_option(value);
        if (key == "anthropic_keepalive")
            return value->is_boolean();
        if (key == "anthropic_cache_binding")
            return value->is_string() && !value->get_ref<std::string const&>().empty();
        if (key == "anthropic_cache_policy")
            return bool(economic_policy(value));
        if (key == "always_adaptive" || key == "turn_scoped_instructions" ||
            key == "effort_updates")
            return value->is_boolean();
        if (key == "thinking_levels") {
            if (!value->is_array())
                return false;
            for (auto it = value->begin(); it != value->end(); ++it)
                if (!valid_effort(&*it))
                    return false;
            return true;
        }
        if (key == "native_origin") {
            if (!value->is_string())
                return false;
            auto const* origin = &value->get_ref<std::string const&>();
            return origin->size() == 64 &&
                   origin->find_first_not_of("0123456789abcdef") == origin->npos;
        }
        return generation_option(key, value, true);
    }

    struct EconomicProjection {
        anthropic_cache::SpanAudit audit;
        anthropic_cache::WireSites messages, system;
    };
    struct ProjectionState {
        auto take_splices() {
            return std::array{messages.take_splice("messages"), system.take_splice("system")};
        }
#if defined(PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX)
        CappedWireLane body_arena, system_arena;
#endif
        WireArray messages, system;
        std::optional<EconomicProjection> economic;
        ReplayReviewSlot recovery;
    };
    static ProjectionState projection_state(ir::Request const*, bool, ProjectionPurpose purpose) {
        ProjectionState state;
        if (purpose == ProjectionPurpose::anthropic_economic)
            state.economic.emplace();
        return state;
    }
    template <class State>
    static ShapeStatus append_projection(EndpointConfig const* config, State* state,
                                         ir::MessageRange batch) {
        auto* messages = &state->messages.tail;
        auto* system = &state->system.tail;
        auto* audit = [](State* projection) -> anthropic_cache::SpanAudit* {
            if constexpr (requires { projection->economic; })
                return projection->economic ? &projection->economic->audit : nullptr;
            return nullptr;
        }(state);
        auto* diagnostics = [](State* projection) -> anthropic_cache::WireDiagnostics* {
            if constexpr (requires { projection->diagnostics; })
                return &projection->diagnostics;
            return nullptr;
        }(state);
        if (audit)
            if (auto error = audit->begin())
                return error;
        for (auto m : batch) {
            bool hidden_fragment = m.recovery_replay() == ir::RecoveryReplay::preserve;
            // Ordinary history never allocates or calls a replay-review object.
            // Only the first private R fragment opens the model-owned fold.
            if (hidden_fragment && config->response_hooks && !state->recovery.bound()) {
                state->recovery.bind((*config->response_hooks)->replay_review());
                if (!state->recovery.bound())
                    return invalid_shape_request("model replay review unavailable");
            }
            if (state->recovery.bound() && !hidden_fragment) {
                auto reviewed = state->recovery.consume({m.role,
                                                         m.prompt_region,
                                                         m.semantic_kind == "output_continuation",
                                                         false,
                                                         false,
                                                         {},
                                                         {},
                                                         {}});
                if (reviewed)
                    return request_ir_failure(*reviewed);
            }
            ir::Json blocks = ir::Json::array();
            if (m.instruction_scope == ir::Scope::next_user_message) {
                if (!model_boolean(config, "turn_scoped_instructions", false) ||
                    messages->empty() ||
                    (messages->back()["role"] != "user" && messages->back()["role"] != "system"))
                    return unsupported_request(
                        "Messages scoped instruction requires a preceding user or tool result");
                for (auto part = m.parts.begin(); part != m.parts.end(); ++part)
                    blocks.push_back({{"type", "text"}, {"text", std::get<ir::Text>(*part).text}});
                messages->push_back({{"role", "system"},
                                     {"clear_at", "next_user_message"},
                                     {"content", transfer::move(blocks)}});
                if (diagnostics)
                    if (auto error = diagnostics->row(&messages->back(), m.prompt_region))
                        return error;
                if (audit) {
                    if (auto error = audit->start_row(&messages->back()))
                        return error;
                    if (auto error = audit->body(m, false, true))
                        return error;
                }
                continue;
            }
            auto text = message_text(m);
            if (state->messages.empty() &&
                (m.role == ir::Role::system || (m.role == ir::Role::developer &&
                                                m.prompt_region != ir::Region::active_dynamic))) {
                if (!text.empty()) {
                    system->push_back({{"type", "text"}, {"text", transfer::move(text)}});
                    if (diagnostics)
                        if (auto error = diagnostics->system(&system->back(), m.prompt_region))
                            return error;
                    if (audit)
                        if (auto error = audit->system(&system->back(), m))
                            return error;
                } else if (audit)
                    if (auto error = audit->empty(m))
                        return error;
                continue;
            }
            std::string role = m.role == ir::Role::assistant ? "assistant" : "user";
            if (m.replay) {
                auto recovered = m.read_replay([state, config, hidden_fragment,
                                                source_role = m.role, region = m.prompt_region,
                                                id = m.message_id,
                                                parts = m.parts](ir::Replay const* wire_replay)
                                                   -> ShapeResult<ir::Json> {
                    auto const* payload = &wire_replay->payload;
                    if (payload->contains("_pal_compaction")) {
                        if (!model_boolean(config, "compact", false) || !state->messages.empty() ||
                            source_role != ir::Role::assistant || !parts.empty() ||
                            wire_replay->shape.value != shape ||
                            !replay::window_schema(wire_replay))
                            return unsupported_request("invalid signed messages compact window");
                        return payload->at("output");
                    }
                    if (!payload->is_object() || payload->size() != 1 ||
                        !payload->contains("content") || !payload->at("content").is_array())
                        return unsupported_request("messages replay envelope");
                    auto blocks = payload->at("content");
                    if (owns_cache_affinity(config) && !stateful_generation(config))
                        for (auto block = blocks.begin(); block != blocks.end(); ++block)
                            strip_cache_control(&*block);
                    SemanticDraftCore replay{std::string(id)};
                    for (std::size_t i = 0; i < blocks.size(); ++i) {
                        std::optional<ir::Json> stripped;
                        if (stateful_generation(config) &&
                            (blocks[i].contains("cache_control") ||
                             blocks[i].contains("prompt_cache_breakpoint"))) {
                            stripped.emplace(blocks[i]);
                            strip_cache_control(&*stripped);
                        }
                        auto decoded = read_anthropic_block(
                            config, &replay, stripped ? &*stripped : &blocks[i], i, false);
                        if (auto* error = std::get_if<DecodeIssue>(&decoded))
                            return request_ir_failure(error->kind, std::string(error->diagnostic));
                    }
                    if (hidden_fragment) {
                        if (!state->recovery.bound())
                            return invalid_shape_request("private replay without model review");
                        auto reviewed = state->recovery.consume(
                            {source_role, region, false, true,
                             wire_replay->endpoint_id == config->endpoint_id &&
                                 wire_replay->model_id == config->model_id &&
                                 wire_replay->shape.value == config->shape.value,
                             std::string(id), replay.recovery_parts(),
                             std::vector<ir::Part>(parts.begin(), parts.end())});
                        if (reviewed)
                            return request_ir_failure(*reviewed);
                    } else {
                        auto matched = replay.matches_result(parts);
                        if (auto* error = std::get_if<ir::Error>(&matched))
                            return request_ir_failure(error->kind, std::string(error->diagnostic));
                        if (!std::get<0>(matched) ||
                            (config->response_hooks && wire_replay->source_payload)) {
                            if (!config->response_hooks)
                                return unsupported_request("messages replay semantics");
                            AcceptedReplayInput proof{
                                wire_replay->endpoint_id == config->endpoint_id &&
                                    wire_replay->model_id == config->model_id &&
                                    wire_replay->shape.value == config->shape.value,
                                std::string(id),
                                *wire_replay,
                                replay.recovery_parts(),
                                std::vector<ir::Part>(parts.begin(), parts.end()),
                                {},
                                false};
                            if (wire_replay->source_payload) {
                                auto source = *wire_replay->source_payload;
                                std::vector<ir::Json> attempts;
                                if (source.is_object() && source.size() == 1 &&
                                    source.contains("attempts") &&
                                    source.at("attempts").is_array()) {
                                    proof.merged_source = true;
                                    auto* records = &source.at("attempts");
                                    for (auto it = records->begin(); it != records->end(); ++it)
                                        attempts.push_back(std::exchange(*it, {}));
                                    if (attempts.size() < 2)
                                        return invalid_shape_request(
                                            "invalid merged replay source");
                                } else
                                    attempts.push_back(transfer::move(source));
                                for (auto attempt : transfer::Drain{transfer::move(attempts)}) {
                                    if (!attempt.is_object() || attempt.size() != 1 ||
                                        !attempt.contains("content") ||
                                        !attempt.at("content").is_array())
                                        return invalid_shape_request(
                                            "invalid Messages replay source");
                                    SemanticDraftCore source_draft{std::string(id)};
                                    auto const* source_blocks = &attempt.at("content");
                                    for (std::size_t i = 0; i < source_blocks->size(); ++i) {
                                        auto semantic = (*source_blocks)[i];
                                        if (owns_cache_affinity(config) ||
                                            stateful_generation(config))
                                            strip_cache_control(&semantic);
                                        auto decoded = read_anthropic_block(config, &source_draft,
                                                                            &semantic, i, false);
                                        if (auto* error = std::get_if<DecodeIssue>(&decoded))
                                            return request_ir_failure(
                                                error->kind, std::string(error->diagnostic));
                                    }
                                    proof.source.push_back(
                                        {transfer::move(attempt), source_draft.recovery_parts()});
                                }
                            }
                            if (auto error = (*config->response_hooks)
                                                 ->verify_accepted_replay(transfer::move(proof)))
                                return request_ir_failure(error->kind,
                                                          std::string(error->diagnostic));
                        }
                    }
                    return blocks;
                });
                if (std::holds_alternative<Failure>(recovered))
                    return std::get<Failure>(transfer::move(recovered));
                wire_json::replace(&blocks, std::get<0>(transfer::move(recovered)));
            } else if (role == "assistant") {
                if (!text.empty())
                    blocks.push_back({{"type", "text"}, {"text", transfer::move(text)}});
                for (auto part = m.parts.begin(); part != m.parts.end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part))
                        blocks.push_back({{"type", "tool_use"},
                                          {"id", call->call_id},
                                          {"name", call->name},
                                          {"input", call->arguments}});
            } else if (m.role == ir::Role::tool) {
                for (auto part = m.parts.begin(); part != m.parts.end(); ++part) {
                    auto const* result = &std::get<ir::ToolResult>(*part);
                    blocks.push_back({{"type", "tool_result"},
                                      {"tool_use_id", result->call_id},
                                      {"content", result->content},
                                      {"is_error", !result->ok}});
                }
            } else {
                for (auto part = m.parts.begin(); part != m.parts.end(); ++part) {
                    if (auto* text = std::get_if<ir::Text>(&*part)) {
                        if (!text->text.empty())
                            blocks.push_back({{"type", "text"}, {"text", text->text}});
                    } else if (auto* image = std::get_if<ir::Image>(&*part))
                        blocks.push_back(anthropic_image(lease::access::make_ro(*image)));
                    else
                        return unsupported_request("Messages user content part");
                }
            }
            auto effort_update = m.read_effort(
                ShapeStatus{},
                [config, has_blocks = !blocks.empty(), messages, diagnostics, audit,
                 region = m.prompt_region](ir::EffortUpdate const* marker) -> ShapeStatus {
                    auto levels = config->model_options.find("thinking_levels");
                    ir::Json requested_effort = marker->effort;
                    if (!model_boolean(config, "effort_updates", false) ||
                        !valid_effort(&requested_effort) || !effort_binding(config, &*marker) ||
                        (levels != config->model_options.end() &&
                         std::find(levels->begin(), levels->end(), marker->effort) ==
                             levels->end()))
                        return unsupported_request("Messages effort update policy");
                    if (!marker->route_origin.empty()) {
                        auto actual = config->model_options.find("native_origin");
                        if (actual == config->model_options.end() ||
                            *actual != marker->route_origin)
                            return unsupported_request("Messages effort update lineage");
                    }
                    if (has_blocks && marker->effort != "off") {
                        messages->push_back({{"role", "system"},
                                             {"content", ir::Json::array()},
                                             {"output_config", {{"effort", marker->effort}}}});
                        if (diagnostics)
                            if (auto error = diagnostics->row(&messages->back(), region))
                                return error;
                        if (audit)
                            if (auto error = audit->start_row(&messages->back()))
                                return error;
                    }
                    return {};
                });
            if (effort_update)
                return effort_update;
            if (blocks.empty() && !(stateful_generation(config) && m.replay)) {
                if (audit)
                    if (auto error = audit->empty(m))
                        return error;
                continue;
            }
            bool merged = !messages->empty() && messages->back()["role"] == role;
            if (merged) {
                struct Merge {
                    ir::Json blocks;
                    ShapeStatus append(ir::Json* messages,
                                       anthropic_cache::WireDiagnostics* diagnostics,
                                       anthropic_cache::SpanAudit* audit, ir::Region region) {
                        if (diagnostics) {
                            if (auto error = diagnostics->blocks(&blocks))
                                return error;
                            diagnostics->claim(region);
                        }
                        if (audit)
                            if (auto error = audit->append_blocks(&blocks))
                                return error;
                        for (auto b = blocks.begin(); b != blocks.end(); ++b)
                            messages->back()["content"].push_back(std::exchange(*b, {}));
                        return {};
                    }
                };
                if (auto error = Merge{transfer::move(blocks)}.append(messages, diagnostics, audit,
                                                                      m.prompt_region))
                    return error;
            } else {
                messages->push_back({{"role", role}, {"content", transfer::move(blocks)}});
                if (diagnostics)
                    if (auto error = diagnostics->row(&messages->back(), m.prompt_region))
                        return error;
                if (audit)
                    if (auto error = audit->start_row(&messages->back()))
                        return error;
            }
            if (audit)
                if (auto error = audit->body(m, true, !merged))
                    return error;
        }
        return {};
    }
#if defined(PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX)
    static bool supports_contiguous_http(EndpointConfig const* config) noexcept {
        return !stateful_generation(config);
    }
    static bool contiguous_main_prefix(ir::Request const* request) noexcept {
        return request->logical_scope_id == "pal:resident";
    }
    static bool owns_contiguous_prefix(ProjectionState const* state) noexcept {
        return bool(state->body_arena || state->system_arena);
    }
#endif
    static ShapeStatus freeze_projection(ProjectionState* state, WireStorage* storage,
                                         [[maybe_unused]] bool committed_left) {
        if (state->economic) {
            if (auto error = state->economic->messages.freeze(
                    &state->messages, anthropic_cache::Root::messages, storage))
                return error;
            if (auto error = state->economic->system.freeze(&state->system,
                                                            anthropic_cache::Root::system, storage))
                return error;
            return state->economic->audit.freeze(storage);
        }
        if (auto error = state->messages.freeze(storage, true, false))
            return error;
        if (auto error = state->system.freeze(storage, false, false))
            return error;
#if defined(PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX)
        if (committed_left && !state->economic) {
            if (auto error = pack_closed_wire_lane(storage, &state->body_arena,
                                                   &state->messages.frozen, false))
                return error;
            return pack_closed_wire_lane(storage, &state->system_arena, &state->system.frozen,
                                         false);
        }
#endif
        return {};
    }
    static auto projection_splices(ProjectionState state) {
        return state.take_splices();
    }
    template <class State>
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                    ir::Request const* r, State* state) {
        if (auto error = state->recovery.finish())
            return request_ir_failure(error->kind, std::string(error->diagnostic));
        auto* messages = &state->messages.tail;
        bool economic = false;
        if constexpr (requires { state->economic; })
            economic = bool(state->economic);
        if (state->messages.empty())
            messages->push_back({{"role", "user"}, {"content", "Continue."}});
        ir::Json body = {
            {"model", config->model_id},
            {"messages", economic ? ir::Json::array() : std::exchange(state->messages.tail, {})},
            {"max_tokens", r->policy.max_output_tokens}};
        if (!r->request_instructions.empty()) {
            if (!root_instructions_enabled(config))
                return unsupported_request("messages request instructions policy");
            state->system.tail.push_back({{"type", "text"}, {"text", r->request_instructions}});
        }
        if (!state->system.empty())
            wire_json::put(&body, "system",
                           economic ? ir::Json::array() : std::exchange(state->system.tail, {}));
        auto const* policy = &r->policy;
        bool thinking = policy->thinking_level && *policy->thinking_level != ir::Thinking::off;
        bool const adaptive = model_boolean(config, "always_adaptive", false);
        if (!adaptive && allows_temperature(config, policy, true))
            wire_json::put(&body, "temperature", *policy->temperature);
        if (policy->thinking_level == ir::Thinking::minimal)
            return unsupported_request("messages minimal thinking");
        if (policy->thinking_budget_tokens &&
            (!thinking || *policy->thinking_budget_tokens < 1024 ||
             *policy->thinking_budget_tokens >= policy->max_output_tokens))
            return unsupported_request("messages manual thinking budget");
        if (adaptive &&
            (policy->thinking_level == ir::Thinking::off || policy->thinking_budget_tokens))
            return unsupported_request("always adaptive messages thinking");
        if (policy->thinking_level == ir::Thinking::off)
            wire_json::put(&body, "thinking", {{"type", "disabled"}});
        else if (thinking) {
            auto effort = thinking_wire(*policy->thinking_level);
            if (std::holds_alternative<Failure>(effort))
                return std::get<Failure>(transfer::move(effort));
            wire_json::put(&body, "output_config", {{"effort", std::get<0>(effort)}});
            if (!adaptive) {
                if (policy->thinking_budget_tokens)
                    wire_json::put(
                        &body, "thinking",
                        {{"type", "enabled"}, {"budget_tokens", *policy->thinking_budget_tokens}});
                else
                    wire_json::put(&body, "thinking", {{"type", "adaptive"}});
            }
        }
        if (!ir::tool_definitions(&r->tools).empty()) {
            wire_json::put(&body, "tools", ir::Json::array());
            auto tools = ir::tool_definitions(&r->tools);
            for (auto tool = tools.begin(); tool != tools.end(); ++tool)
                body["tools"].push_back({{"name", tool->name},
                                         {"description", tool->description},
                                         {"input_schema", tool->input_schema}});
            if (policy->tool_choice != "auto" && policy->tool_choice != "omit") {
                auto const choice = policy->tool_choice == "required" ? "any" : policy->tool_choice;
                if (!thinking || choice != "any")
                    wire_json::put(&body, "tool_choice", {{"type", choice}});
            }
        }
        return body;
    }
    static ShapeResult<ir::Json> payload(EndpointConfig const* config, ir::Request const* r) {
        return compose_projection<AnthropicConverter>(config, r, false);
    }
    static ShapeStatus finalize_generation(EndpointConfig const* config, ir::Request const* request,
                                           ir::Json* payload) {
        return apply_cache_affinity(config, request, payload);
    }
    static auto messages_headers(EndpointConfig const* config) {
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"anthropic-version", "2023-06-01"});
        auto add_beta = [list = &headers](std::string_view beta) {
            auto same_name = [](std::string_view name) {
                constexpr std::string_view key = "anthropic-beta";
                return name.size() == key.size() &&
                       std::equal(key.begin(), key.end(), name.begin(), [](char a, char b) {
                           return a ==
                                  (b >= 'A' && b <= 'Z' ? static_cast<char>(b + 'a' - 'A') : b);
                       });
            };
            auto found = std::ranges::find_if(*list, same_name, &http::Header::name);
            if (found == list->end()) {
                list->push_back({"anthropic-beta", std::string(beta)});
                return;
            }
            std::string_view values = found->value;
            while (!values.empty()) {
                auto split = values.find(',');
                auto item = values.substr(0, split);
                auto nonblank = item.find_first_not_of(" \t");
                if (nonblank != item.npos &&
                    item.substr(nonblank, item.find_last_not_of(" \t") - nonblank + 1) == beta)
                    return;
                if (split == values.npos)
                    break;
                values.remove_prefix(split + 1);
            }
            if (!found->value.empty())
                found->value += ',';
            found->value += beta;
        };
        if (model_boolean(config, "compact", false))
            add_beta("compact-2026-09-04");
        if (model_boolean(config, "turn_scoped_instructions", false))
            add_beta("mid-conversation-system-clear-at-2026-08-21");
        if (model_boolean(config, "effort_updates", false))
            add_beta("mid-conversation-output-config-2026-07-01");
        return headers;
    }
    static http::Request prepare_http(EndpointConfig const* config, ir::Json* body,
                                      bool streaming) {
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/v1"))
            url += "/v1";
        url += "/messages";
        auto headers = messages_headers(config);
        if (streaming) {
            wire_json::put(body, "stream", true);
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", transfer::move(url), transfer::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    // Diagnostic hashes are sensitive to root guidance inserted before the
    // body. Keep a separate cache of SHA/unit pins keyed by that guidance,
    // never invalidate or duplicate the actual frozen upload projection.
    // Both consumers use the same raw row author above. A changed root
    // requires a cold diagnostic rebuild, not a wire or Python rematerialization.
    struct DiagnosticConverter {
        struct ProjectionState {
            WireArray messages, system;
            anthropic_cache::WireDiagnostics diagnostics;
            ReplayReviewSlot recovery;
            explicit ProjectionState(std::string guidance)
                : diagnostics(transfer::move(guidance)) {}
        };
        static std::string projection_key(ir::Request const* request) {
            return request->request_instructions;
        }
        static ProjectionState projection_state(ir::Request const* request, bool,
                                                ProjectionPurpose) {
            return ProjectionState(request->request_instructions);
        }
        static ShapeStatus append_projection(EndpointConfig const* config, ProjectionState* state,
                                             ir::MessageRange batch) {
            return AnthropicConverter::append_projection(config, state, ir::MessageRange(batch));
        }
        static ShapeStatus freeze_projection(ProjectionState* state, WireStorage*) {
            if (auto error = state->diagnostics.freeze())
                return error;
            auto system_count = state->system.tail.size();
            auto message_count = state->messages.tail.size();
            auto frozen_rows = message_count ? message_count - 1 : 0;
            if (system_count >
                    std::numeric_limits<std::size_t>::max() - state->system.frozen_items ||
                frozen_rows >
                    std::numeric_limits<std::size_t>::max() - state->messages.frozen_items)
                return invalid_shape_request("Anthropic diagnostic lane extent");
            state->system.frozen_items += system_count;
            wire_json::replace(&state->system.tail, ir::Json::array());
            state->messages.frozen_items += frozen_rows;
            if (message_count) {
                // The author only requires the final row's role on the next
                // append. The exact mutable target is in the diagnostic state.
                auto role = std::exchange(state->messages.tail.back().at("role"), {});
                wire_json::replace(&state->messages.tail,
                                   ir::Json::array({{{"role", transfer::move(role)},
                                                     {"content", ir::Json::array()}}}));
            }
            return {};
        }
        static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                        ir::Request const* request,
                                                        ProjectionState* state) {
            return AnthropicConverter::projection_payload(config, request, state);
        }
    };
    struct GenerationState {
        anthropic_cache::Book book;
        std::unique_ptr<ProjectionCache<DiagnosticConverter>> diagnostics;
        std::optional<anthropic_cache::KeepaliveCarrier> keepalive;
        std::uint64_t keepalive_epoch = 0;
    };
    struct GenerationAttempt {
        std::optional<anthropic_cache::Ticket> ticket;
        std::array<std::string, 4> applied;
        std::size_t count = 0;
        std::uint64_t capture_epoch = 0;
        std::optional<anthropic_cache::KeepaliveCarrier> keepalive;
    };
    static bool keepalive_current(GenerationState const* state,
                                  KeepaliveTicket const* ticket) noexcept {
        auto* value = std::get_if<anthropic_cache::Ticket>(ticket);
        return value && state->keepalive && state->keepalive->ticket == *value;
    }
    static ShapeResult<http::Request> prepare_keepalive(GenerationState const* state,
                                                        KeepaliveTicket const* ticket) {
        if (!keepalive_current(state, ticket))
            return failure(FailureKind::closed, Extent::not_submitted,
                           "Anthropic keepalive carrier retired");
        return state->keepalive->heartbeat;
    }
    static void drop_keepalive(GenerationState* state, KeepaliveTicket const* ticket) noexcept {
        if (keepalive_current(state, ticket))
            state->keepalive.reset();
    }
    static Observation decode_keepalive(ir::Json value) {
        return AnthropicDecoder::decode_keepalive(transfer::move(value));
    }
    static std::uint64_t cache_now() noexcept {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }
    static std::uint64_t retire_cache_turn(GenerationState* state, std::string_view turn) {
        return state->book.retire_turn(turn);
    }
    static void discard_attempt(GenerationState* state, GenerationAttempt* attempt) noexcept {
        if (attempt->ticket)
            (void)state->book.fail(&*attempt->ticket);
        attempt->ticket.reset();
        attempt->keepalive.reset();
    }
    static ShapeStatus admit_attempt(GenerationState* state, GenerationAttempt* attempt) noexcept {
        if (!attempt->ticket)
            return {};
        auto admitted = state->book.admit(&*attempt->ticket);
        if (admitted == anthropic_cache::Settlement::stale)
            return {};
        if (admitted != anthropic_cache::Settlement::accepted)
            return invalid_shape_request("Anthropic marker admission phase");
        return {};
    }
    static ShapeStatus join_attempt(GenerationState* state, GenerationAttempt* attempt) noexcept {
        if (!attempt->ticket)
            return {};
        auto joined = state->book.join(&*attempt->ticket);
        if (joined == anthropic_cache::Settlement::stale)
            return {};
        if (joined != anthropic_cache::Settlement::accepted) {
            discard_attempt(state, attempt);
            return invalid_shape_request("Anthropic marker physical join phase");
        }
        return {};
    }
    static ShapeResult<std::optional<anthropic_cache::SettlementEvidence>>
    accept_attempt(GenerationState* state, GenerationAttempt* attempt, bool keepalive_authorized) {
        if (!attempt->ticket)
            return std::optional<anthropic_cache::SettlementEvidence>{};
        auto now = cache_now();
        auto result = state->book.succeed(&*attempt->ticket,
                                          std::span(attempt->applied.data(), attempt->count), now);
        if (std::holds_alternative<Failure>(result))
            return std::get<Failure>(transfer::move(result));
        auto kind = std::get<0>(result);
        if (kind != anthropic_cache::Settlement::accepted &&
            kind != anthropic_cache::Settlement::stale)
            return invalid_shape_request("Anthropic marker settlement receipt");
        auto observation = kind == anthropic_cache::Settlement::accepted
                               ? state->book.observe(&*attempt->ticket, now)
                               : std::nullopt;
        if (kind == anthropic_cache::Settlement::accepted && !observation)
            return invalid_shape_request("Anthropic accepted economic observation unavailable");
        bool available = false;
        if (kind == anthropic_cache::Settlement::accepted && keepalive_authorized &&
            attempt->capture_epoch && attempt->capture_epoch == state->keepalive_epoch) {
            if (attempt->keepalive)
                state->keepalive.emplace(*std::exchange(attempt->keepalive, std::nullopt));
            else
                state->keepalive.reset();
            available = bool(state->keepalive);
        }
        auto receipt =
            anthropic_cache::SettlementEvidence{*std::exchange(attempt->ticket, std::nullopt),
                                                kind == anthropic_cache::Settlement::accepted
                                                    ? anthropic_cache::SettlementKind::credited
                                                    : anthropic_cache::SettlementKind::stale,
                                                transfer::move(observation), available};
        return std::optional<anthropic_cache::SettlementEvidence>(transfer::move(receipt));
    }
    static ShapeResult<ir::WireDescriptionRef> describe_raw(EndpointConfig const* config,
                                                            ir::Request const* request,
                                                            IoPort<WireStorage> storage,
                                                            GenerationState* owner) {
        auto finish = [](ProjectionDraft<DiagnosticConverter> projected) {
            return projected.render(
                [](auto* state, ir::Json* body) { return state->diagnostics.finish(body); });
        };
        if (request->has_prefix()) {
            if (!storage)
                return invalid_shape_request("Anthropic diagnostic storage missing");
            if (!owner->diagnostics)
                owner->diagnostics.reset(
                    storage::try_owner<ProjectionCache<DiagnosticConverter>>().release());
            if (!owner->diagnostics)
                return failure(FailureKind::unavailable);
            return owner->diagnostics->template project<ir::WireDescriptionRef>(
                config, request, &*storage.get(),
                [config](ir::MessageRange segment) {
                    return validate_messages(config, segment, features);
                },
                false, ProjectionUse::encode, finish, ProjectionPurpose::ordinary, false);
        }
        ProjectionDraft<DiagnosticConverter> draft{
            DiagnosticConverter::projection_state(request, false, ProjectionPurpose::ordinary)};
        if (auto error = draft.populate(config, request))
            return *transfer::move(error);
        return finish(transfer::move(draft));
    }
    // A pricing pass pins one audit only until it has emitted owned evidence.
    // It cannot survive into wire assembly or the transport.
    struct Pricing {
        anthropic_cache::SpanAudit::BoundIndex index;
        std::array<std::pair<anthropic_cache::Path, anthropic_cache::Ttl>, 4> selected{};
        ShapeStatus apply(ProjectionState* state, ir::Request const* request,
                          std::optional<GenerationCacheScope> const* scope, EconomicPolicy policy,
                          WireStorage* storage, GenerationState* owner, GenerationAttempt* attempt,
                          EvidenceDraft* evidence) {
            auto plan = owner->book.prepare(
                {request->logical_scope_id.empty() ? "default" : request->logical_scope_id,
                 *scope ? (*scope)->turn : ""},
                *scope ? (*scope)->frontier_turn : "", policy.economics, &index, cache_now());
            if (std::holds_alternative<Failure>(plan))
                return std::get<Failure>(transfer::move(plan));
            auto value = std::get<0>(transfer::move(plan));
            attempt->ticket.emplace(value.ticket);

            std::size_t count = 0;
            for (auto point = value.points.begin(); point != value.points.end(); ++point) {
                if (!point->span.target)
                    continue;
                if (attempt->count >= attempt->applied.size())
                    return invalid_shape_request("Anthropic marker capacity");
                attempt->applied[attempt->count++].assign(point->span.message_id);
                auto selected_paths = std::span(selected).first(count);
                auto found = std::ranges::find(selected_paths, *point->span.target,
                                               &decltype(selected)::value_type::first);
                if (found == selected_paths.end()) {
                    if (count >= selected.size())
                        return invalid_shape_request("Anthropic marker selection capacity");
                    auto* slot = &selected[count++];
                    slot->first.root = point->span.target->root;
                    slot->first.item = point->span.target->item;
                    if (point->span.target->block)
                        slot->first.block.emplace(*point->span.target->block);
                    slot->second = point->ttl;
                } else
                    found->second = point->ttl;
            }
            auto paths = std::span(selected.data(), count);
            if (auto error = state->economic->messages.apply(
                    &state->messages, anthropic_cache::Root::messages, paths, storage))
                return *transfer::move(error);
            if (auto error = state->economic->system.apply(
                    &state->system, anthropic_cache::Root::system, paths, storage))
                return *transfer::move(error);
            auto context = index.context_tokens();
            if (std::holds_alternative<Failure>(context))
                return std::get<Failure>(transfer::move(context));
            auto observation = owner->book.observe(&*attempt->ticket, cache_now());
            if (!observation)
                return invalid_shape_request("Anthropic prepared economic observation unavailable");
            evidence->anthropic.emplace(anthropic_cache::Evidence{
                transfer::move(value), attempt->applied, attempt->count, std::get<0>(context),
                index.probes(), *observation, policy.gateway});
            return {};
        }
    };
    struct EconomicWire {
        std::optional<anthropic_cache::KeepaliveCarrier> claim;
        std::optional<anthropic_cache::CompactBoundaries> boundaries{};

        ShapeResult<http::Request> render(EndpointConfig const* config, ir::Request const* request,
                                          bool streaming, EconomicPolicy policy,
                                          WireStorage* storage, GenerationAttempt* attempt,
                                          EvidenceDraft* evidence, ProjectionState* state,
                                          ir::Json* body) {
            wire_json::put(body, "messages", std::exchange(state->messages.tail, {}));
            if (body->contains("system"))
                wire_json::put(body, "system", std::exchange(state->system.tail, {}));
            if (auto error = finalize_generation(config, request, body))
                return *transfer::move(error);
            if (policy.gateway != body->contains("session_id") ||
                body->contains("prompt_cache_key"))
                return invalid_shape_request("Anthropic marker affinity mismatch");
            auto lower = prepare_http(config, body, streaming);
            bool offer = attempt->capture_epoch && attempt->count &&
                         anthropic_cache::keepalive_eligible(body);
            if (offer || claim)
                boundaries.emplace(anthropic_cache::compact_boundaries(
                    &evidence->anthropic->plan, state->economic->audit.raw_controls(), body));
            if (offer) {
                if (!storage)
                    return unsupported_request(
                        "Anthropic keepalive requires resident sealed wire storage");
                auto splices = state->take_splices();
                auto pair = anthropic_cache::assemble_keepalive_pair(body, splices, storage,
                                                                     policy.gateway);
                if (std::holds_alternative<Failure>(pair))
                    return std::get<Failure>(transfer::move(pair));
                auto manifests = std::get<0>(transfer::move(pair));
                auto heartbeat = prepare_http(config, body, false);
                heartbeat.chunk_body.emplace(std::exchange(manifests.heartbeat, {}));
                // Copy only immutable chunk pins, not a single byte of the original wire.
                attempt->keepalive.emplace(
                    anthropic_cache::KeepaliveCarrier{*attempt->ticket, transfer::move(heartbeat),
                                                      manifests.generation, *boundaries});
                lower.chunk_body.emplace(transfer::move(manifests).generation);
            } else if (request->has_prefix() || claim) {
                if (!storage)
                    return unsupported_request(
                        "Anthropic compact proof requires sealed wire storage");
                auto splices = state->take_splices();
                auto manifest = assemble_wire(body, splices, storage);
                if (std::holds_alternative<Failure>(manifest))
                    return std::get<Failure>(transfer::move(manifest));
                lower.chunk_body.emplace(std::get<0>(transfer::move(manifest)));
            } else {
                auto encoded = dump_wire(body);
                if (std::holds_alternative<Failure>(encoded))
                    return std::get<Failure>(transfer::move(encoded));
                lower.body.emplace(std::get<0>(transfer::move(encoded)));
            }
            if (claim) {
                auto proof = anthropic_cache::prove_compact(&claim->boundaries, &*boundaries,
                                                            &claim->original, &*lower.chunk_body);
                if (std::holds_alternative<Failure>(proof))
                    return std::get<Failure>(transfer::move(proof));
                if (!std::get<0>(proof))
                    return unsupported_request("Anthropic compact marked prefix changed");
            }
            return lower;
        }
    };
    static ShapeResult<http::Request>
    prepare_stateful(EndpointConfig const* config, ir::Request const* request,
                     std::optional<GenerationCacheScope> const* scope, GenerationContext,
                     bool streaming, ProjectionCache<AnthropicConverter>* projection,
                     IoPort<WireStorage> storage, GenerationState* owner,
                     GenerationAttempt* attempt, EvidenceDraft* evidence) {
        auto policy = economic_policy(&config->model_options.at("anthropic_cache_policy"));
        std::optional<anthropic_cache::KeepaliveCarrier> claim;
        if (*scope && (*scope)->compact_claim) {
            if (!(*scope)->keepalive_requested || request->logical_scope_id != "pal:resident" ||
                !model_boolean(config, "anthropic_keepalive", false) ||
                !keepalive_current(owner, &*(*scope)->compact_claim))
                return failure(FailureKind::closed, Extent::not_submitted,
                               "Anthropic compact carrier retired");
            claim.emplace(*std::exchange(owner->keepalive, std::nullopt));
        }
        if (*scope && (*scope)->keepalive_requested &&
            request->logical_scope_id == "pal:resident" &&
            model_boolean(config, "anthropic_keepalive", false)) {
            if (owner->keepalive_epoch == std::numeric_limits<std::uint64_t>::max())
                return failure(FailureKind::unavailable);
            attempt->capture_epoch = ++owner->keepalive_epoch;
            owner->keepalive.reset();
        }
        if (!policy)
            return invalid_shape_request("invalid Anthropic cache policy");
        auto description = describe_raw(config, request, storage, owner);
        if (std::holds_alternative<Failure>(description))
            return std::get<Failure>(transfer::move(description));
        evidence->wire_description.emplace(std::get<0>(transfer::move(description)));
        auto finish = ProjectionFinish{
            EconomicWire{transfer::move(claim)},
            [config, request, scope, streaming, storage, owner, attempt, evidence,
             policy = *policy](EconomicWire wire, ProjectionDraft<AnthropicConverter> projected)
                -> ShapeResult<http::Request> {
                return projected.render(
                    [config, request, scope, streaming, storage, owner, attempt, evidence,
                     policy](ProjectionState* state, ir::Json* body,
                             EconomicWire carrier) -> ShapeResult<http::Request> {
                        if (!state->economic)
                            return invalid_shape_request("missing Anthropic economic projection");
                        {
                            Pricing pricing{anthropic_cache::SpanAudit::BoundIndex(
                                lease::access::make_ro(std::as_const(state->economic->audit)), body,
                                request->request_instructions)};
                            if (auto error = pricing.apply(state, request, scope, policy,
                                                           storage.get(), owner, attempt, evidence))
                                return *transfer::move(error);
                        }
                        return carrier.render(config, request, streaming, policy, storage.get(),
                                              attempt, evidence, state, body);
                    },
                    transfer::move(wire));
            }};
        ShapeResult<http::Request> result;
        if (request->has_prefix()) {
            if (!storage)
                return invalid_shape_request("Anthropic frozen economic storage missing");
            transfer::install(&result, projection->project<http::Request>(
                                           config, request, &*storage.get(),
                                           [config](ir::MessageRange segment) {
                                               return validate_messages(config, segment, features);
                                           },
                                           false, ProjectionUse::encode, transfer::move(finish),
                                           ProjectionPurpose::anthropic_economic, false));
        } else {
            ProjectionDraft<AnthropicConverter> draft{
                projection_state(request, false, ProjectionPurpose::anthropic_economic)};
            if (auto error = draft.populate(config, request))
                return *transfer::move(error);
            transfer::install(&result, finish(transfer::move(draft)));
        }
        if (std::holds_alternative<Failure>(result))
            discard_attempt(owner, attempt);
        return result;
    }
    static ShapeResult<http::Request> encode(EndpointConfig const* config, ir::Request const* r,
                                             bool streaming) {
        auto body_result = payload(config, r);
        if (std::holds_alternative<Failure>(body_result))
            return std::get<Failure>(transfer::move(body_result));
        return ProjectedBody{std::get<0>(transfer::move(body_result))}.post(
            [config, r, streaming](ir::Json* body) -> ShapeResult<http::Request> {
                if (auto error = finalize_generation(config, r, body))
                    return *transfer::move(error);
                return prepare_http(config, body, streaming);
            });
    }
    // The Messages API retains system and tools outside the signed summary.
    static DescribeCompactResult describe_compact(EndpointConfig const*, ir::Request const*) {
        return CompactionEvidence{};
    }
    static ShapeResult<http::Request> prepare_compact_http(EndpointConfig const* config,
                                                           ir::Json* body) {
        if (!model_boolean(config, "compact", false))
            return unsupported_request("messages compact disabled");
        body->erase("tool_choice");
        wire_json::put(body, "compaction", {{"type", "summarize"}});
        return prepare_http(config, body, false);
    }
    static ShapeResult<http::Request> encode_compact(EndpointConfig const* config,
                                                     ir::Request const* request) {
        auto body = payload(config, request);
        if (std::holds_alternative<Failure>(body))
            return std::get<Failure>(transfer::move(body));
        return ProjectedBody{std::get<0>(transfer::move(body))}.post(
            [config](ir::Json* value) { return prepare_compact_http(config, value); });
    }
    static CompactResult decode_compact(ir::Json value) noexcept {
        if (!value.is_object())
            return invalid_shape_response("invalid messages compact response");
        if (present(&value, "error"))
            return provider_failure(transfer::move(value));
        auto usage =
            value.contains("usage") ? std::exchange(value.at("usage"), {}) : ir::Json::object();
        if (!usage.is_object() || !usage.contains("iterations") ||
            !usage.at("iterations").is_array())
            return invalid_shape_response("missing messages compact iterations");
        // The outer message has no generated reply. Only the iterations are billable.
        ir::Json totals = ir::Json::object();
        auto const* iterations = &usage.at("iterations");
        for (auto row = iterations->cbegin(); row != iterations->cend(); ++row) {
            if (!row->is_object() || !row->contains("type") || row->at("type") != "compaction" ||
                !row->contains("input_tokens") || !row->contains("output_tokens"))
                return invalid_shape_response("invalid messages compact iteration");
            for (auto key : {"input_tokens", "output_tokens", "cache_creation_input_tokens",
                             "cache_read_input_tokens"}) {
                if (!row->contains(key))
                    continue;
                auto const* count = &row->at(key);
                auto previous = totals.value(key, std::int64_t{0});
                if (!count->is_number_integer() || *count < 0 ||
                    count->get<std::uint64_t>() >
                        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() -
                                                   previous))
                    return invalid_shape_response("invalid messages compact token count");
                wire_json::put(&totals, key, previous + count->get<std::int64_t>());
            }
        }
        ResponsesUsage normalized;
        normalized.observe(lease::access::make_ro(std::as_const(totals)), true);
        auto accounting = normalized.exclusive_snapshot();
        if (std::holds_alternative<ir::Error>(accounting))
            return invalid_shape_response("invalid messages compact accounting");
        if (!value.contains("type") || value.at("type") != "message" || !value.contains("role") ||
            value.at("role") != "assistant" || !value.contains("stop_reason") ||
            value.at("stop_reason") != "compaction" || !value.contains("content") ||
            !replay::window_output(&value.at("content"), shape) || usage.at("iterations").empty()) {
            auto failed = invalid_shape_response("invalid signed messages compact output");
            failed.evidence.usage.emplace(std::get<0>(transfer::move(accounting)));
            return failed;
        }
        ir::Json diagnostics = ir::Json::object();
        for (auto key : {"id", "model"})
            if (value.contains(key) && value.at(key).is_string())
                wire_json::put(&diagnostics, key, value.at(key));
        return CompactionProposal{std::exchange(value.at("content"), {}), transfer::move(usage),
                                  transfer::move(diagnostics),
                                  std::get<0>(transfer::move(accounting))};
    }
    static ProjectionPurpose count_projection_purpose(EndpointConfig const* config) noexcept {
        return stateful_generation(config) ? ProjectionPurpose::raw_marker_auxiliary
                                           : ProjectionPurpose::ordinary;
    }
    static ShapeResult<http::Request> prepare_count_http(EndpointConfig const* config,
                                                         ir::Json* body, CountMode mode) {
        if (mode != CountMode::generation && !model_boolean(config, "compact", false))
            return unsupported_request("messages compact-source count");
        body->erase("max_tokens");
        body->erase("temperature");
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/v1"))
            url += "/v1";
        url += "/messages/count_tokens";
        auto headers = messages_headers(config);
        return http::Request{"POST", transfer::move(url), transfer::move(headers), std::nullopt};
    }
    static ShapeResult<http::Request> encode_count(EndpointConfig const* config,
                                                   ir::Request const* request, CountMode mode) {
        auto value = payload(config, request);
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        return ProjectedBody{std::get<0>(transfer::move(value))}.post(
            [config, mode](ir::Json* body) { return prepare_count_http(config, body, mode); });
    }
    static CountResult decode_count(ir::Json value) noexcept {
        return decode_count_value(transfer::move(value), "input_tokens");
    }
    using StreamDecoder = AnthropicDecoder;
    static Observation decode(EndpointConfig const* config, ir::Json value,
                              std::string message_id) {
        return StreamDecoder::decode(config, transfer::move(value), transfer::move(message_id));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const*
pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), AnthropicConverter::shape,
                                     create_service<AnthropicConverter>, destroy_service};
    return &descriptor;
}

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const*
pal_model_replay_repair_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ReplayRepairV1 descriptor{
        replay_repair_abi, sizeof(ReplayRepairV1), AnthropicConverter::shape,
        [](pal::native_v1::ir::Replay source,
           std::vector<std::string> ids) noexcept -> ReplayRepairResult {
            if (source.shape.value != AnthropicConverter::shape)
                return {};
            return repair::sequence(pal::native_v1::transfer::move(source), ids, "content",
                                    "tool_use", "id", false);
        }};
    return &descriptor;
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_closed_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::AnthropicConverter,
                                      closed_receipt::Layout::messages>();
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_round_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::AnthropicConverter, closed_receipt::Layout::messages,
                                      true>();
}
