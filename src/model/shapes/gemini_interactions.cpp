#include "image_wire.hpp"
#include "replay_repair.hpp"
#include "gemini_decoder.hpp"
#include "tool_wire.hpp"
#include "gemini_lineage.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
    static constexpr char const* shape = "gemini_interactions";
    static constexpr SemanticFeatures features{true, true, false, true, false, false, true};
    static bool validate_model_option(std::string_view key, ir::Json const& value) {
        return (key == "store" && value.is_boolean()) || generation_option(key, value, true);
    }
    struct ProjectionState {
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
        CappedWireLane body_arena, system_arena;
#endif
        WireArray steps;
        WireString system;
        std::optional<InteractionLineage> lineage;
    };
    static ShapeStatus append_projection(EndpointConfig const& config, ProjectionState& state,
                                         ir::MessageRange batch) {
        auto& steps = state.steps.tail;
        if (config.continuation && !state.lineage) {
            state.lineage.emplace();
            if (!state.lineage->initialize())
                return cache_digest_refused();
        }
        std::size_t message_index = 0;
        for (auto const& message : batch) {
            auto first = steps.size();
            bool head = message.role == ir::Role::system ||
                        (message.role == ir::Role::developer &&
                         message.prompt_region != ir::Region::active_dynamic);
            if (head && state.steps.empty()) {
                auto text = message_text(message);
                if (state.lineage)
                    if (auto error = state.lineage->append_system(text))
                        return error;
                state.system.append(text);
            } else if (message.replay) {
                if (auto error = message.read_replay([&](ir::Replay const& value) -> ShapeStatus {
                        auto const& replay = value.payload;
                        if (!replay.is_object() || replay.size() != 1 ||
                            !replay.contains("steps") || !replay.at("steps").is_array())
                            return unsupported_request(
                                "interaction replay.payload must contain only a steps array: " +
                                message_site(message_index, message));
                        SemanticDraftCore semantic(std::string(message.message_id));
                        std::size_t replay_index = 0;
                        for (auto const& step : replay.at("steps")) {
                            auto decoded = read_gemini_step(semantic, step, steps.size(), false);
                            if (auto* error = std::get_if<ir::Error>(&decoded)) {
                                auto refused = request_ir_failure(*error);
                                refused.diagnostic = "interaction replay.payload.steps[" +
                                                     std::to_string(replay_index) + "] invalid: " +
                                                     message_site(message_index, message);
                                return refused;
                            }
                            steps.push_back(step);
                            ++replay_index;
                        }
                        auto matched = semantic.matches_result(message.parts);
                        if (auto* error = std::get_if<ir::Error>(&matched))
                            return request_ir_failure(*error);
                        if (!std::get<0>(matched))
                            return unsupported_request("interaction replay semantics: " +
                                                       message_site(message_index, message) + " " +
                                                       message_shape(message));
                        return {};
                    }))
                    return error;
            } else if (message.role == ir::Role::assistant) {
                for (std::size_t part_index = 0; part_index < message.parts.size(); ++part_index) {
                    auto const& part = message.parts[part_index];
                    if (auto* text = std::get_if<ir::Text>(&part))
                        steps.push_back({{"type", "model_output"},
                                         {"content", ir::Json::array({{{"type", "text"},
                                                                       {"text", text->text}}})}});
                    else if (auto* call = std::get_if<ir::ToolCall>(&part))
                        steps.push_back({{"type", "function_call"},
                                         {"id", call->call_id},
                                         {"name", call->name},
                                         {"arguments", call->arguments}});
                    else
                        return unsupported_request("interaction part without native replay: " +
                                                   part_site(message_index, message, part_index));
                }
            } else if (message.role == ir::Role::tool) {
                for (auto const& part : message.parts) {
                    auto const& result = std::get<ir::ToolResult>(part);
                    steps.push_back({{"type", "function_result"},
                                     {"call_id", result.call_id},
                                     {"name", result.name},
                                     {"result", ir::Json::array({{{"type", "text"},
                                                                  {"text", result.content}}})},
                                     {"is_error", !result.ok}});
                }
            } else {
                ir::Json content = ir::Json::array();
                for (std::size_t part_index = 0; part_index < message.parts.size(); ++part_index) {
                    auto const& part = message.parts[part_index];
                    if (auto* text = std::get_if<ir::Text>(&part))
                        content.push_back({{"type", "text"}, {"text", text->text}});
                    else if (auto* image = std::get_if<ir::Image>(&part)) {
                        auto rendered = gemini_image(lease::access::make_ro(*image));
                        if (auto* error = std::get_if<Failure>(&rendered))
                            return std::move(*error);
                        content.push_back(std::move(std::get<ir::Json>(rendered)));
                    } else
                        return unsupported_request("interaction user content part: " +
                                                   part_site(message_index, message, part_index));
                }
                steps.push_back({{"type", "user_input"}, {"content", std::move(content)}});
            }
            if (state.lineage) {
                for (auto i = first; i < steps.size(); ++i)
                    if (auto error = state.lineage->step(
                            lease::access::make_ro(static_cast<ir::Json const&>(steps[i]))))
                        return error;
                if (message.replay && message.read_replay([](ir::Replay const& replay) {
                        return !replay.source_payload;
                    }) &&
                    first < steps.size())
                    if (auto error = state.lineage->mark(std::string(message.message_id)))
                        return error;
            }
            ++message_index;
        }
        return {};
    }
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
    static bool supports_contiguous_http(EndpointConfig const& config) noexcept {
        return !config.continuation;
    }
    static bool contiguous_main_prefix(ir::Request const& request) noexcept {
        return request.logical_scope_id == "pal:resident";
    }
    static bool owns_contiguous_prefix(ProjectionState const& state) noexcept {
        return bool(state.body_arena || state.system_arena);
    }
#endif
    static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage,
                                         [[maybe_unused]] bool committed_left = false) {
        if (state.lineage) {
            if (auto error = state.lineage->freeze(lease::access::make_rw(state.steps), storage))
                return error;
        } else if (auto error = state.steps.freeze(storage))
            return error;
        if (auto error = state.system.freeze(storage))
            return error;
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
        if (committed_left && !state.lineage) {
            if (auto error = pack_closed_wire_lane(storage, state.body_arena, state.steps.frozen))
                return error;
            return pack_closed_wire_lane(storage, state.system_arena, state.system.frozen);
        }
#endif
        return {};
    }
    static auto projection_splices(ProjectionState&& state) {
        return std::array{std::move(state.steps).take_splice("input"),
                          std::move(state.system).take_splice("system_instruction")};
    }
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config,
                                                    ir::Request const& request,
                                                    ProjectionState& state) {
        ir::Json generation = {{"max_output_tokens", request.policy.max_output_tokens}};
        if (request.policy.thinking_budget_tokens)
            return unsupported_request(
                "interaction thinking budget: request.policy.thinking_budget_tokens=" +
                std::to_string(*request.policy.thinking_budget_tokens));
        bool thinking =
            request.policy.thinking_level && *request.policy.thinking_level != ir::Thinking::off;
        if (thinking) {
            auto effort = thinking_wire(*request.policy.thinking_level);
            if (auto* error = std::get_if<Failure>(&effort))
                return std::move(*error);
            generation["thinking_level"] = std::get<0>(effort);
        }
        if (allows_temperature(config, request.policy, true))
            generation["temperature"] = *request.policy.temperature;
        if (!ir::tool_definitions(request.tools).empty() && request.policy.tool_choice != "omit")
            generation["tool_choice"] =
                request.policy.tool_choice == "required" ? "any" : request.policy.tool_choice;
        // The endpoint declares its store policy. The shape builds full replay;
        // only a bound model policy may authorize a proved parent suffix.
        ir::Json body = {{"model", config.model_id},
                         {"input", std::move(state.steps.tail)},
                         {"generation_config", std::move(generation)},
                         {"store", model_boolean(config, "store", true)}};
        if (!request.request_instructions.empty()) {
            if (!root_instructions_enabled(config))
                return unsupported_request(
                    "interaction request instructions policy: request.request_instructions length=" +
                    std::to_string(request.request_instructions.size()));
            if (state.lineage)
                if (auto error = state.lineage->append_system(request.request_instructions))
                    return std::move(*error);
            state.system.append(request.request_instructions);
        }
        if (!state.system.empty())
            body["system_instruction"] = std::move(state.system.tail);
        if (!ir::tool_definitions(request.tools).empty()) {
            body["tools"] = ir::Json::array();
            for (auto const& tool : ir::tool_definitions(request.tools))
                body["tools"].push_back({{"type", "function"},
                                         {"name", tool.name},
                                         {"description", tool.description},
                                         {"parameters", tool.input_schema}});
        }
        return body;
    }
    static ShapeResult<ir::Json> payload(EndpointConfig const& config, ir::Request const& request) {
        return compose_projection<GeminiConverter>(config, request);
    }
    static http::Request prepare_http(EndpointConfig const& config, ir::Json& body,
                                      bool streaming) {
        auto url = trim_slash(config.base_url);
        if (!url.ends_with("/interactions"))
            url += "/interactions";
        auto headers = config.headers;
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"api-revision", "2026-05-20"});
        if (streaming) {
            body["stream"] = true;
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", std::move(url), std::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    static ShapeResult<http::Request> encode(EndpointConfig const& config,
                                             ir::Request const& request, bool streaming) {
        auto body_result = payload(config, request);
        if (auto* error = std::get_if<Failure>(&body_result))
            return std::move(*error);
        auto body = std::move(std::get<0>(body_result));
        auto lower = prepare_http(config, body, streaming);
        auto encoded = dump_wire(body);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        lower.body = std::move(std::get<0>(encoded));
        return lower;
    }
    struct GenerationState {
        std::unique_ptr<ContinuationPolicy> parents;
    };
    struct GenerationAttempt {
        std::optional<CacheDigest> input;
        std::size_t items = 0;
        std::string scope, root;
        bool remember = true;
        std::optional<ParentChoice> parent;
        std::optional<http::Request> fallback;
    };
    static bool stateful_generation(EndpointConfig const& config) noexcept {
        return bool(config.continuation);
    }
    static std::optional<std::string> decoder_parent(GenerationAttempt const& attempt) {
        return attempt.parent ? std::optional<std::string>(attempt.parent->provider_id)
                              : std::nullopt;
    }
    static ShapeResult<http::Request> render(EndpointConfig const& config, ir::Json root,
                                             std::vector<http::UploadChunk> steps,
                                             std::vector<http::UploadChunk> system, bool streaming,
                                             std::shared_ptr<WireStorage> storage) {
        auto lower = prepare_http(config, root, streaming);
        if (!steps.empty() || !system.empty()) {
            if (!storage)
                return invalid_shape_request("interaction frozen wire storage unavailable");
            std::array splices{
                WireSplice{"input", SpliceKind::array, std::move(steps), {}, {}},
                WireSplice{"system_instruction", SpliceKind::string, std::move(system), {}, {}}};
            auto manifest = assemble_wire(root, splices, *storage);
            if (auto* error = std::get_if<Failure>(&manifest))
                return std::move(*error);
            lower.chunk_body = std::move(std::get<0>(manifest));
        } else {
            auto encoded = dump_wire(root);
            if (auto* error = std::get_if<Failure>(&encoded))
                return std::move(*error);
            lower.body = std::move(std::get<0>(encoded));
        }
        return lower;
    }
    static ShapeResult<http::Request>
    prepare_stateful(EndpointConfig const& config, ir::Request const& request,
                     std::optional<GenerationCacheScope> const& cache_scope,
                     GenerationContext context, bool streaming,
                     ProjectionCache<GeminiConverter>& cache,
                     std::shared_ptr<WireStorage> const& storage, GenerationState& owner,
                     GenerationAttempt& attempt, GenerationEvidence&) {
        if (cache_scope)
            return invalid_shape_request("interaction continuation cannot use cache scope");
        if (!owner.parents)
            owner.parents = (*config.continuation)->create();
        if (!owner.parents)
            return invalid_shape_request("interaction model policy unavailable");
        auto finish = [&](ProjectionState& state, ir::Json& root) -> ShapeResult<http::Request> {
            if (!state.lineage)
                return invalid_shape_request("interaction lineage projection unavailable");
            auto& lineage = *state.lineage;
            if (lineage.items != state.steps.frozen_items + root.at("input").size())
                return invalid_shape_request("interaction lineage input extent");
            auto digest = lineage.root_digest(
                config.model_id, root.contains("tools") ? root.at("tools") : ir::Json{});
            if (auto* error = std::get_if<Failure>(&digest))
                return std::move(*error);
            attempt.input = lineage.input;
            attempt.items = lineage.items;
            attempt.scope = request.logical_scope_id.empty() ? std::move(context.legacy_scope)
                                                             : request.logical_scope_id;
            attempt.remember = context.purpose == GenerationPurpose::conversation;
            attempt.root = std::move(std::get<0>(digest));
            ParentQuery query{attempt.scope, attempt.root, attempt.items, {}};
            for (auto id : owner.parents->known(attempt.scope))
                if (auto point = lineage.find(std::move(id)))
                    query.candidates.push_back(std::move(point->coordinate));
            auto parent = owner.parents->choose(std::move(query));
            auto full =
                render(config, root, state.steps.frozen, state.system.frozen, streaming, storage);
            if (!parent || !std::holds_alternative<http::Request>(full))
                return full;
            auto point = lineage.find(parent->coordinate.message_id);
            if (!point || point->coordinate.items != parent->coordinate.items ||
                point->coordinate.digest != parent->coordinate.digest || !point->coordinate.items ||
                point->coordinate.items >= lineage.items)
                return invalid_shape_request("interaction model returned unproved parent");
            auto suffix = state.steps.frozen;
            if (point->coordinate.items < state.steps.frozen_items) {
                if (!point->cut)
                    return invalid_shape_request("interaction frozen parent coordinate missing");
                auto sliced = wire_parent_suffix(std::move(suffix), *point->cut);
                if (auto* error = std::get_if<Failure>(&sliced))
                    return std::move(*error);
                suffix = std::move(std::get<0>(sliced));
            } else {
                auto skip = point->coordinate.items - state.steps.frozen_items;
                auto& tail = root.at("input");
                if (skip > tail.size())
                    return invalid_shape_request("interaction active parent coordinate missing");
                tail.erase(tail.begin(), tail.begin() + skip);
                suffix.clear();
            }
            root["previous_interaction_id"] = parent->provider_id;
            attempt.parent = std::move(parent);
            attempt.fallback = std::move(std::get<0>(full));
            return render(config, std::move(root), std::move(suffix), state.system.frozen,
                          streaming, storage);
        };
        if (request.has_prefix()) {
            if (!storage)
                return invalid_shape_request("interaction frozen wire storage unavailable");
            return cache.template project<http::Request>(
                config, request, *storage,
                [&](ir::MessageRange batch) { return validate_messages(config, batch, features); },
                false, ProjectionUse::encode, finish);
        }
        ProjectionState state;
        if (auto error = append_projection(config, state, request.messages))
            return std::move(*error);
        auto root = projection_payload(config, request, state);
        if (auto* error = std::get_if<Failure>(&root))
            return std::move(*error);
        return finish(state, std::get<0>(root));
    }
    static void discard_attempt(GenerationState&, GenerationAttempt& attempt) noexcept {
        attempt = {};
    }
    static ShapeStatus finish_generation(GenerationState& owner, GenerationAttempt& attempt,
                                         Completed const& completed) {
        if (!attempt.remember || !attempt.input || !attempt.items || attempt.scope.empty() ||
            !completed.response || completed.replay != ReplayProof::exact)
            return {};
        auto response = completed.response;
        if (response->finish_reason != ir::Finish::stop &&
            response->finish_reason != ir::Finish::tool_calls)
            return {};
        auto const& replay = response->message.replay;
        if (!replay || replay->source_payload || response->provider_generation_id.empty() ||
            replay->shape.value != shape)
            return {};
        auto steps = replay->payload.find("steps");
        if (steps == replay->payload.end() || !steps->is_array() || steps->empty())
            return {};
        if (steps->size() > std::numeric_limits<std::size_t>::max() - attempt.items)
            return invalid_shape_request("interaction accepted prefix extent");
        auto digest = *attempt.input;
        for (auto const& step : *steps)
            if (auto error = InteractionLineage::append_item(lease::access::make_rw(digest),
                                                             lease::access::make_ro(step)))
                return error;
        auto hex = digest.hex();
        if (auto* error = std::get_if<Failure>(&hex))
            return std::move(*error);
        if (!owner.parents->remember({attempt.scope,
                                      attempt.root,
                                      response->provider_generation_id,
                                      {response->message.message_id, attempt.items + steps->size(),
                                       std::move(std::get<0>(hex))}}))
            return invalid_shape_request("interaction accepted parent refused");
        return {};
    }
    static std::optional<http::Request>
    retry_generation(GenerationState& owner, GenerationAttempt& attempt, Failure const& failed) {
        if (!attempt.parent || !attempt.fallback || !failed.http_status ||
            failed.kind != FailureKind::provider || failed.extent != Extent::submitted ||
            !failed.provider_detail.is_object() || !failed.provider_detail.contains("error") ||
            !failed.provider_detail.at("error").is_object())
            return {};
        auto const& detail = failed.provider_detail.at("error");
        auto field = [&](char const* name) {
            auto at = detail.find(name);
            return at != detail.end() && at->is_string() ? at->get<std::string>() : std::string{};
        };
        if (!owner.parents->stale({*failed.http_status, attempt.parent->provider_id,
                                   field("status"), field("message")}))
            return {};
        owner.parents->retire(attempt.parent->provider_id);
        attempt.parent.reset();
        return std::exchange(attempt.fallback, {});
    }
    static ShapeResult<http::Request> encode_count(EndpointConfig const& config,
                                                   ir::Request const& request, CountMode mode) {
        if (mode != CountMode::generation)
            return unsupported_request("interaction compact-source count");
        auto wire_result = payload(config, request);
        if (auto* error = std::get_if<Failure>(&wire_result))
            return std::move(*error);
        auto wire = std::move(std::get<0>(wire_result));
        ir::Json contents = ir::Json::array();
        for (auto const& step : wire.at("input")) {
            auto kind = step.at("type").get<std::string>();
            ir::Json parts = ir::Json::array();
            std::string role;
            auto refuse = [&](std::string reason) {
                auto label = kind == "model_output" || kind == "user_input" || kind == "thought" ||
                                     kind == "function_call" || kind == "function_result"
                                 ? kind
                                 : "other";
                return unsupported_request(std::move(reason) + " at input[" +
                                           std::to_string(contents.size()) + "] type=" + label);
            };
            auto exact_fields = [&](std::initializer_list<std::string_view> fields) -> ShapeStatus {
                for (auto it = step.begin(); it != step.end(); ++it)
                    if (it.key() != "type" && it.key() != "signature" &&
                        std::find(fields.begin(), fields.end(), it.key()) == fields.end())
                        return refuse("interaction count cannot project step field");
                return {};
            };
            if (kind == "model_output" || kind == "user_input" || kind == "thought") {
                bool thought = kind == "thought";
                auto key = thought ? "summary" : "content";
                if (auto error = exact_fields({key}))
                    return std::move(*error);
                role = kind == "user_input" ? "user" : "model";
                auto blocks = step.find(key);
                if (blocks != step.end() && !blocks->is_null() && !blocks->is_array())
                    return refuse("interaction count content");
                if (!thought && !present(step, key))
                    return refuse("interaction count content");
                if (present(step, key))
                    for (auto const& part : *blocks) {
                        if (!part.is_object() || part.size() != 2 || !part.contains("type") ||
                            part.at("type") != "text" || !part.contains("text") ||
                            !part.at("text").is_string())
                            return refuse("interaction count content");
                        parts.push_back({{"text", part.at("text")}});
                        if (thought)
                            parts.back()["thought"] = true;
                    }
                // A signed thought can have no visible summary. Keep its own Part
                // rather than moving the signature onto the next function call.
                if (thought && parts.empty()) {
                    if (!present(step, "signature") || step.at("signature") == "")
                        return refuse("interaction count empty thought");
                    parts.push_back({{"thought", true}});
                }
            } else if (kind == "function_call") {
                if (auto error = exact_fields({"id", "name", "arguments"}))
                    return std::move(*error);
                role = "model";
                auto parsed = gemini_call(step);
                if (auto* error = std::get_if<ir::Error>(&parsed))
                    return request_ir_failure(*error);
                auto call = std::move(std::get<0>(parsed));
                parts.push_back(
                    {{"functionCall",
                      {{"id", call.call_id}, {"name", call.name}, {"args", call.arguments}}}});
            } else if (kind == "function_result") {
                if (auto error = exact_fields({"call_id", "name", "result", "is_error"}))
                    return std::move(*error);
                role = "user";
                auto const& values = step.at("result");
                if (!values.is_array() || values.size() != 1 || values[0].size() != 2 ||
                    values[0].at("type") != "text")
                    return refuse("interaction count result");
                auto key = step.at("is_error").get<bool>() ? "error" : "output";
                parts.push_back({{"functionResponse",
                                  {{"id", step.at("call_id")},
                                   {"name", step.at("name")},
                                   {"response", {{key, values[0].at("text")}}}}}});
            } else
                return refuse("interaction count step");
            if (present(step, "signature")) {
                if (parts.empty())
                    return refuse("interaction count signature without part");
                parts[0]["thoughtSignature"] = step.at("signature");
            }
            contents.push_back({{"role", std::move(role)}, {"parts", std::move(parts)}});
        }
        if (config.model_id.empty() ||
            config.model_id.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") !=
                std::string::npos)
            return unsupported_request("interaction count model path");
        auto model = "models/" + config.model_id;
        ir::Json generate = {{"model", model}, {"contents", std::move(contents)}};
        if (wire.contains("system_instruction") &&
            !wire.at("system_instruction").get_ref<std::string const&>().empty())
            generate["systemInstruction"] = {
                {"parts", ir::Json::array({{{"text", std::move(wire.at("system_instruction"))}}})}};
        if (wire.contains("tools")) {
            ir::Json declarations = ir::Json::array();
            for (auto const& tool : wire.at("tools"))
                declarations.push_back({{"name", tool.at("name")},
                                        {"description", tool.at("description")},
                                        {"parametersJsonSchema", tool.at("parameters")}});
            generate["tools"] =
                ir::Json::array({{{"functionDeclarations", std::move(declarations)}}});
        }
        if (wire.at("generation_config").contains("tool_choice")) {
            auto mode = wire.at("generation_config").at("tool_choice").get<std::string>();
            if (mode == "any")
                mode = "ANY";
            else if (mode == "auto")
                mode = "AUTO";
            else if (mode == "none")
                mode = "NONE";
            else
                return unsupported_request("interaction count tool choice");
            generate["toolConfig"] = {{"functionCallingConfig", {{"mode", std::move(mode)}}}};
        }
        auto url = trim_slash(config.base_url);
        if (url.ends_with("/interactions"))
            url.erase(url.size() - std::string_view("/interactions").size());
        url += "/" + model + ":countTokens";
        auto headers = config.headers;
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"api-revision", "2026-05-20"});
        auto encoded = dump_wire(ir::Json{{"generateContentRequest", std::move(generate)}});
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        return http::Request{"POST", std::move(url), std::move(headers),
                             std::move(std::get<0>(encoded))};
    }
    static CountResult decode_count(ir::Json value) noexcept {
        return decode_count_value(std::move(value), "totalTokens");
    }
    using StreamDecoder = GeminiDecoder;
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id,
                              std::optional<std::string> parent = {}) {
        return StreamDecoder::decode(config, std::move(value), std::move(id), std::move(parent));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const*
pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), GeminiConverter::shape,
                                     create_service<GeminiConverter>, destroy_service};
    return &descriptor;
}

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const*
pal_model_replay_repair_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ReplayRepairV1 descriptor{
        replay_repair_abi, sizeof(ReplayRepairV1), GeminiConverter::shape,
        [](pal::native_v1::ir::Replay source,
           std::vector<std::string> ids) noexcept -> ReplayRepairResult {
            if (source.shape.value != GeminiConverter::shape)
                return {};
            return repair::sequence(std::move(source), ids, "steps", "function_call", "id");
        }};
    return &descriptor;
}
