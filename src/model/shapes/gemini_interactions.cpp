#include "closed_receipt.hpp"
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include <utility>
#include "image_wire.hpp"
#include "replay_repair.hpp"
#include "gemini_decoder.hpp"
#include "tool_wire.hpp"
#include "gemini_lineage.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
    static constexpr char const* shape = "gemini_interactions";
    static constexpr SemanticFeatures features{true, true, false, true, false, false, true};
    static bool validate_model_option(std::string_view key, ir::Json const* value) {
        return (key == "store" && value->is_boolean()) || generation_option(key, value, true);
    }
    struct ProjectionState {
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
        CappedWireLane body_arena, system_arena;
#endif
        WireArray steps;
        WireString system;
        std::optional<InteractionLineage> lineage;
    };
    static ShapeStatus append_projection(EndpointConfig const* config, ProjectionState* state,
                                         ir::MessageRange batch) {
        auto* steps = &state->steps.tail;
        if (config->continuation && !state->lineage) {
            state->lineage.emplace();
            if (!state->lineage->initialize())
                return cache_digest_refused();
        }
        std::size_t message_index = 0;
        for (auto message : batch) {
            auto first = steps->size();
            bool head = message.role == ir::Role::system ||
                        (message.role == ir::Role::developer &&
                         message.prompt_region != ir::Region::active_dynamic);
            if (head && state->steps.empty()) {
                auto text = message_text(message);
                if (state->lineage)
                    if (auto error = state->lineage->append_system(text))
                        return error;
                state->system.append(text);
            } else if (message.replay) {
                if (auto error = message.read_replay([message_index, id = message.message_id,
                                                      role = message.role, parts = message.parts,
                                                      steps](
                                                         ir::Replay const* value) -> ShapeStatus {
                        auto const* replay = &value->payload;
                        if (!replay->is_object() || replay->size() != 1 ||
                            !replay->contains("steps") || !replay->at("steps").is_array())
                            return unsupported_request(
                                "interaction replay.payload must contain only a steps array: " +
                                message_site(message_index, role));
                        SemanticDraftCore semantic{std::string(id)};
                        std::size_t replay_index = 0;
                        auto const* records = &replay->at("steps");
                        for (auto step = records->cbegin(); step != records->cend(); ++step) {
                            auto decoded =
                                read_gemini_step(&semantic, &*step, steps->size(), false, false);
                            if (auto* error = std::get_if<DecodeIssue>(&decoded)) {
                                auto refused =
                                    request_ir_failure(error->kind, std::string(error->diagnostic));
                                refused.diagnostic.assign(
                                    "interaction replay.payload.steps[" +
                                    std::to_string(replay_index) +
                                    "] invalid: " + message_site(message_index, role));
                                return refused;
                            }
                            steps->push_back(*step);
                            ++replay_index;
                        }
                        auto matched = semantic.matches_result(parts);
                        if (auto* error = std::get_if<ir::Error>(&matched))
                            return request_ir_failure(error->kind, std::string(error->diagnostic));
                        if (!std::get<0>(matched))
                            return unsupported_request("interaction replay semantics: " +
                                                       message_site(message_index, role) + " " +
                                                       message_shape(parts));
                        return {};
                    }))
                    return error;
            } else if (message.role == ir::Role::assistant) {
                for (std::size_t part_index = 0; part_index < message.parts.size(); ++part_index) {
                    auto const* part = &message.parts[part_index];
                    if (auto* text = std::get_if<ir::Text>(part))
                        steps->push_back({{"type", "model_output"},
                                          {"content", ir::Json::array({{{"type", "text"},
                                                                        {"text", text->text}}})}});
                    else if (auto* call = std::get_if<ir::ToolCall>(part))
                        steps->push_back({{"type", "function_call"},
                                          {"id", call->call_id},
                                          {"name", call->name},
                                          {"arguments", call->arguments}});
                    else
                        return unsupported_request("interaction part without native replay: " +
                                                   part_site(message_index, &message, part_index));
                }
            } else if (message.role == ir::Role::tool) {
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                    auto const* result = &std::get<ir::ToolResult>(*part);
                    steps->push_back({{"type", "function_result"},
                                      {"call_id", result->call_id},
                                      {"name", result->name},
                                      {"result", ir::Json::array({{{"type", "text"},
                                                                   {"text", result->content}}})},
                                      {"is_error", !result->ok}});
                }
            } else {
                ir::Json content = ir::Json::array();
                std::size_t part_index = 0;
                for (auto it = message.parts.begin(); it != message.parts.end();
                     ++it, ++part_index) {
                    auto const* part = &*it;
                    if (auto* text = std::get_if<ir::Text>(part))
                        content.push_back({{"type", "text"}, {"text", text->text}});
                    else if (auto* image = std::get_if<ir::Image>(part)) {
                        auto rendered = gemini_image(lease::access::make_ro(*image));
                        if (std::holds_alternative<Failure>(rendered))
                            return std::get<Failure>(transfer::move(rendered));
                        content.push_back(std::get<ir::Json>(transfer::move(rendered)));
                    } else
                        return unsupported_request("interaction user content part: " +
                                                   part_site(message_index, &message, part_index));
                }
                steps->push_back({{"type", "user_input"}, {"content", transfer::move(content)}});
            }
            if (state->lineage) {
                for (auto i = first; i < steps->size(); ++i)
                    if (auto error = state->lineage->step(&(*steps)[i]))
                        return error;
                if (message.replay && message.read_replay([](ir::Replay const* replay) {
                        return !replay->source_payload;
                    }) &&
                    first < steps->size())
                    if (auto error = state->lineage->mark(std::string(message.message_id)))
                        return error;
            }
            ++message_index;
        }
        return {};
    }
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
    static bool supports_contiguous_http(EndpointConfig const* config) noexcept {
        return !config->continuation;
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
        if (state->lineage) {
            if (auto error = state->lineage->freeze(&state->steps, storage))
                return error;
        } else if (auto error = state->steps.freeze(storage, false, false))
            return error;
        if (auto error = state->system.freeze(storage))
            return error;
#if defined(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
        if (committed_left && !state->lineage) {
            if (auto error =
                    pack_closed_wire_lane(storage, &state->body_arena, &state->steps.frozen, false))
                return error;
            return pack_closed_wire_lane(storage, &state->system_arena, &state->system.frozen,
                                         false);
        }
#endif
        return {};
    }
    static auto projection_splices(ProjectionState state) {
        return std::array{state.steps.take_splice("input"),
                          state.system.take_splice("system_instruction")};
    }
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                    ir::Request const* request,
                                                    ProjectionState* state) {
        ir::Json generation = {{"max_output_tokens", request->policy.max_output_tokens}};
        if (request->policy.thinking_budget_tokens)
            return unsupported_request(
                "interaction thinking budget: request.policy.thinking_budget_tokens=" +
                std::to_string(*request->policy.thinking_budget_tokens));
        bool thinking =
            request->policy.thinking_level && *request->policy.thinking_level != ir::Thinking::off;
        if (thinking) {
            auto effort = thinking_wire(*request->policy.thinking_level);
            if (std::holds_alternative<Failure>(effort))
                return std::get<Failure>(transfer::move(effort));
            wire_json::put(&generation, "thinking_level", std::get<0>(effort));
        }
        if (allows_temperature(config, &request->policy, true))
            wire_json::put(&generation, "temperature", *request->policy.temperature);
        if (!ir::tool_definitions(&request->tools).empty() && request->policy.tool_choice != "omit")
            wire_json::put(&generation, "tool_choice",
                           request->policy.tool_choice == "required" ? "any"
                                                                     : request->policy.tool_choice);
        // The endpoint declares its store policy. The shape builds full replay;
        // only a bound model policy may authorize a proved parent suffix.
        ir::Json body = {{"model", config->model_id},
                         {"input", std::exchange(state->steps.tail, {})},
                         {"generation_config", transfer::move(generation)},
                         {"store", model_boolean(config, "store", true)}};
        if (!request->request_instructions.empty()) {
            if (!root_instructions_enabled(config))
                return unsupported_request(
                    "interaction request instructions policy: request.request_instructions length=" +
                    std::to_string(request->request_instructions.size()));
            if (state->lineage)
                if (auto error = state->lineage->append_system(request->request_instructions))
                    return *transfer::move(error);
            state->system.append(request->request_instructions);
        }
        if (!state->system.empty())
            wire_json::put(&body, "system_instruction", std::exchange(state->system.tail, {}));
        if (!ir::tool_definitions(&request->tools).empty()) {
            wire_json::put(&body, "tools", ir::Json::array());
            auto tools = ir::tool_definitions(&request->tools);
            for (auto tool = tools.begin(); tool != tools.end(); ++tool)
                body["tools"].push_back({{"type", "function"},
                                         {"name", tool->name},
                                         {"description", tool->description},
                                         {"parameters", tool->input_schema}});
        }
        return body;
    }
    static ShapeResult<ir::Json> payload(EndpointConfig const* config, ir::Request const* request) {
        return compose_projection<GeminiConverter>(config, request, false);
    }
    static http::Request prepare_http(EndpointConfig const* config, ir::Json* body,
                                      bool streaming) {
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/interactions"))
            url += "/interactions";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"api-revision", "2026-05-20"});
        if (streaming) {
            wire_json::put(body, "stream", true);
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", transfer::move(url), transfer::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    static ShapeResult<http::Request> encode(EndpointConfig const* config,
                                             ir::Request const* request, bool streaming) {
        auto body_result = payload(config, request);
        if (std::holds_alternative<Failure>(body_result))
            return std::get<Failure>(transfer::move(body_result));
        return render(config, std::get<0>(transfer::move(body_result)), {}, {}, streaming, {});
    }
    struct GenerationState {
        ContinuationOwner parents;
    };
    struct GenerationAttempt {
        std::optional<CacheDigest> input;
        std::size_t items = 0;
        std::string scope, root;
        bool remember = true;
        std::optional<ParentChoice> parent;
        std::optional<http::Request> fallback;
    };
    static bool stateful_generation(EndpointConfig const* config) noexcept {
        return bool(config->continuation);
    }
    static std::optional<std::string> decoder_parent(GenerationAttempt const* attempt) {
        return attempt->parent ? std::optional<std::string>(attempt->parent->provider_id)
                               : std::nullopt;
    }
    static ShapeResult<http::Request> render(EndpointConfig const* config, ir::Json root,
                                             std::vector<http::UploadChunk> steps,
                                             std::vector<http::UploadChunk> system, bool streaming,
                                             IoPort<WireStorage> storage) {
        ProjectedBody body{transfer::move(root)};
        auto lower = body.prepare(config, streaming, prepare_http);
        if (!steps.empty() || !system.empty()) {
            if (!storage)
                return invalid_shape_request("interaction frozen wire storage unavailable");
            std::array splices{
                WireSplice{"input", SpliceKind::array, transfer::move(steps), {}, {}},
                WireSplice{
                    "system_instruction", SpliceKind::string, transfer::move(system), {}, {}}};
            auto manifest = body.assemble(splices, storage.get());
            if (std::holds_alternative<Failure>(manifest))
                return std::get<Failure>(transfer::move(manifest));
            lower.chunk_body.emplace(std::get<0>(transfer::move(manifest)));
        } else {
            auto encoded = body.encode();
            if (std::holds_alternative<Failure>(encoded))
                return std::get<Failure>(transfer::move(encoded));
            lower.body.emplace(std::get<0>(transfer::move(encoded)));
        }
        return lower;
    }
    static ShapeResult<http::Request>
    prepare_stateful(EndpointConfig const* config, ir::Request const* request,
                     std::optional<GenerationCacheScope> const* cache_scope,
                     GenerationContext context, bool streaming,
                     ProjectionCache<GeminiConverter>* cache, IoPort<WireStorage> storage,
                     GenerationState* owner, GenerationAttempt* attempt, EvidenceDraft*) {
        if (*cache_scope)
            return invalid_shape_request("interaction continuation cannot use cache scope");
        if (!owner->parents)
            owner->parents.reset((*config->continuation)->create().release());
        if (!owner->parents)
            return invalid_shape_request("interaction model policy unavailable");
        auto finish = ProjectionFinish{
            request->logical_scope_id.empty() ? std::exchange(context.legacy_scope, {})
                                              : request->logical_scope_id,
            [config, owner, attempt, remember = context.purpose == GenerationPurpose::conversation,
             streaming,
             storage](std::string scope,
                      ProjectionDraft<GeminiConverter> projected) -> ShapeResult<http::Request> {
                auto root = std::exchange(projected.root, {});
                auto state = transfer::move(projected).state;
                if (!state.lineage)
                    return invalid_shape_request("interaction lineage projection unavailable");
                auto* lineage = &*state.lineage;
                if (lineage->items != state.steps.frozen_items + root.at("input").size())
                    return invalid_shape_request("interaction lineage input extent");
                auto digest = lineage->root_digest(
                    config->model_id, root.contains("tools") ? root.at("tools") : ir::Json{});
                if (std::holds_alternative<Failure>(digest))
                    return std::get<Failure>(transfer::move(digest));
                attempt->input.emplace(lineage->input);
                attempt->items = lineage->items;
                attempt->scope.assign(transfer::move(scope));
                attempt->remember = remember;
                attempt->root.assign(std::get<0>(transfer::move(digest)));
                ParentQuery query{attempt->scope, attempt->root, attempt->items, {}};
                for (auto id : owner->parents->known(attempt->scope))
                    if (auto point = lineage->find(transfer::move(id)))
                        query.candidates.push_back((*transfer::move(point)).coordinate);
                auto parent = owner->parents->choose(transfer::move(query));
                auto full = render(config, root, state.steps.frozen, state.system.frozen, streaming,
                                   storage);
                if (!parent || !std::holds_alternative<http::Request>(full))
                    return full;
                auto point = lineage->find(parent->coordinate.message_id);
                if (!point || point->coordinate.items != parent->coordinate.items ||
                    point->coordinate.digest != parent->coordinate.digest ||
                    !point->coordinate.items || point->coordinate.items >= lineage->items)
                    return invalid_shape_request("interaction model returned unproved parent");
                std::optional<std::vector<http::UploadChunk>> suffix;
                if (point->coordinate.items < state.steps.frozen_items) {
                    if (!point->cut)
                        return invalid_shape_request(
                            "interaction frozen parent coordinate missing");
                    auto sliced =
                        wire_parent_suffix(std::exchange(state.steps.frozen, {}), *point->cut);
                    if (std::holds_alternative<Failure>(sliced))
                        return std::get<Failure>(transfer::move(sliced));
                    suffix.emplace(std::get<0>(transfer::move(sliced)));
                } else {
                    auto skip = point->coordinate.items - state.steps.frozen_items;
                    auto* tail = &root.at("input");
                    if (skip > tail->size())
                        return invalid_shape_request(
                            "interaction active parent coordinate missing");
                    tail->erase(tail->begin(), tail->begin() + static_cast<std::ptrdiff_t>(skip));
                }
                wire_json::put(&root, "previous_interaction_id", parent->provider_id);
                attempt->parent.emplace(*transfer::move(parent));
                attempt->fallback.emplace(std::get<0>(transfer::move(full)));
                return render(config, transfer::move(root),
                              transfer::move(suffix).value_or(std::vector<http::UploadChunk>{}),
                              state.system.frozen, streaming, storage);
            }};
        if (request->has_prefix()) {
            if (!storage)
                return invalid_shape_request("interaction frozen wire storage unavailable");
            return cache->project<http::Request>(
                config, request, &*storage.get(),
                [config](ir::MessageRange batch) {
                    return validate_messages(config, ir::MessageRange(batch), features);
                },
                false, ProjectionUse::encode, transfer::move(finish), ProjectionPurpose::ordinary,
                false);
        }
        ProjectionDraft<GeminiConverter> draft{};
        if (auto error = draft.populate(config, request))
            return *transfer::move(error);
        return finish(transfer::move(draft));
    }
    static void discard_attempt(GenerationState*, GenerationAttempt* attempt) noexcept {
        attempt->input.reset();
        attempt->items = 0;
        attempt->scope.clear();
        attempt->root.clear();
        attempt->remember = true;
        attempt->parent.reset();
        attempt->fallback.reset();
    }
    static ShapeStatus finish_generation(GenerationState* owner, GenerationAttempt* attempt,
                                         Completed const* completed) {
        if (!attempt->remember || !attempt->input || !attempt->items || attempt->scope.empty() ||
            !completed->response || completed->replay != ReplayProof::exact)
            return {};
        auto response = completed->response;
        if (response->finish_reason != ir::Finish::stop &&
            response->finish_reason != ir::Finish::tool_calls)
            return {};
        auto const* replay = &response->message.replay;
        if (!*replay || (*replay)->source_payload || response->provider_generation_id.empty() ||
            (*replay)->shape.value != shape)
            return {};
        auto steps = (*replay)->payload.find("steps");
        if (steps == (*replay)->payload.end() || !steps->is_array() || steps->empty())
            return {};
        if (steps->size() > std::numeric_limits<std::size_t>::max() - attempt->items)
            return invalid_shape_request("interaction accepted prefix extent");
        WireInputLineage accepted{*attempt->input, attempt->items, {}, {}};
        for (auto step = (*steps).cbegin(); step != (*steps).cend(); ++step)
            if (auto error = accepted.step(&*step))
                return error;
        auto hex = accepted.input.hex();
        if (std::holds_alternative<Failure>(hex))
            return std::get<Failure>(transfer::move(hex));
        if (!owner->parents->remember(
                {attempt->scope,
                 attempt->root,
                 response->provider_generation_id,
                 {response->message.message_id, accepted.items, std::get<0>(transfer::move(hex))}}))
            return invalid_shape_request("interaction accepted parent refused");
        return {};
    }
    static std::optional<http::Request>
    retry_generation(GenerationState* owner, GenerationAttempt* attempt, Failure const* failed) {
        if (!attempt->parent || !attempt->fallback || !failed->http_status ||
            failed->kind != FailureKind::provider || failed->extent != Extent::submitted ||
            !failed->provider_detail.is_object() || !failed->provider_detail.contains("error") ||
            !failed->provider_detail.at("error").is_object())
            return {};
        auto const* detail = &failed->provider_detail.at("error");
        auto field = [detail](char const* name) {
            auto at = detail->find(name);
            return at != detail->end() && at->is_string() ? at->get<std::string>() : std::string{};
        };
        if (!owner->parents->stale({*failed->http_status, attempt->parent->provider_id,
                                    field("status"), field("message")}))
            return {};
        owner->parents->retire(attempt->parent->provider_id);
        attempt->parent.reset();
        return std::exchange(attempt->fallback, {});
    }
    static ShapeResult<http::Request> encode_count(EndpointConfig const* config,
                                                   ir::Request const* request, CountMode mode) {
        if (mode != CountMode::generation)
            return unsupported_request("interaction compact-source count");
        auto wire_result = payload(config, request);
        if (std::holds_alternative<Failure>(wire_result))
            return std::get<Failure>(transfer::move(wire_result));
        auto wire = std::get<0>(transfer::move(wire_result));
        ir::Json contents = ir::Json::array();
        auto const* input = &wire.at("input");
        for (auto item = input->cbegin(); item != input->cend(); ++item) {
            auto const* step = &*item;
            auto kind = step->at("type").get<std::string>();
            ir::Json parts = ir::Json::array();
            std::string role;
            auto refuse = [kind = std::string_view(kind),
                           position = contents.size()](std::string reason) {
                auto label = kind == "model_output" || kind == "user_input" || kind == "thought" ||
                                     kind == "function_call" || kind == "function_result"
                                 ? kind
                                 : "other";
                return unsupported_request(transfer::move(reason) + " at input[" +
                                           std::to_string(position) +
                                           "] type=" + std::string(label));
            };
            auto exact_fields =
                [step, refuse](std::initializer_list<std::string_view> fields) -> ShapeStatus {
                for (auto it = step->begin(); it != step->end(); ++it)
                    if (it.key() != "type" && it.key() != "signature" &&
                        std::find(fields.begin(), fields.end(), it.key()) == fields.end())
                        return refuse("interaction count cannot project step field");
                return {};
            };
            if (kind == "model_output" || kind == "user_input" || kind == "thought") {
                bool thought = kind == "thought";
                auto key = thought ? "summary" : "content";
                if (auto error = exact_fields({key}))
                    return *transfer::move(error);
                role.assign(kind == "user_input" ? "user" : "model");
                auto blocks = step->find(key);
                if (blocks != step->end() && !blocks->is_null() && !blocks->is_array())
                    return refuse("interaction count content");
                if (!thought && !present(step, key))
                    return refuse("interaction count content");
                if (present(step, key))
                    for (auto part = (*blocks).cbegin(); part != (*blocks).cend(); ++part) {
                        if (!part->is_object() || part->size() != 2 || !part->contains("type") ||
                            part->at("type") != "text" || !part->contains("text") ||
                            !part->at("text").is_string())
                            return refuse("interaction count content");
                        parts.push_back({{"text", part->at("text")}});
                        if (thought)
                            wire_json::put(&parts.back(), "thought", true);
                    }
                // A signed thought can have no visible summary. Keep its own Part
                // rather than moving the signature onto the next function call.
                if (thought && parts.empty()) {
                    if (!present(step, "signature") || step->at("signature") == "")
                        return refuse("interaction count empty thought");
                    parts.push_back({{"thought", true}});
                }
            } else if (kind == "function_call") {
                if (auto error = exact_fields({"id", "name", "arguments"}))
                    return *transfer::move(error);
                role.assign("model");
                auto parsed = gemini_call(step);
                if (auto* error = std::get_if<DecodeIssue>(&parsed))
                    return request_ir_failure(error->kind, std::string(error->diagnostic));
                auto call = std::get<0>(transfer::move(parsed));
                parts.push_back(
                    {{"functionCall",
                      {{"id", call.call_id}, {"name", call.name}, {"args", call.arguments}}}});
            } else if (kind == "function_result") {
                if (auto error = exact_fields({"call_id", "name", "result", "is_error"}))
                    return *transfer::move(error);
                role.assign("user");
                auto const* values = &step->at("result");
                if (!values->is_array() || values->size() != 1 || (*values)[0].size() != 2 ||
                    (*values)[0].at("type") != "text")
                    return refuse("interaction count result");
                auto key = step->at("is_error").get<bool>() ? "error" : "output";
                parts.push_back({{"functionResponse",
                                  {{"id", step->at("call_id")},
                                   {"name", step->at("name")},
                                   {"response", {{key, (*values)[0].at("text")}}}}}});
            } else
                return refuse("interaction count step");
            if (present(step, "signature")) {
                if (parts.empty())
                    return refuse("interaction count signature without part");
                wire_json::put(&parts[0], "thoughtSignature", step->at("signature"));
            }
            contents.push_back({{"role", transfer::move(role)}, {"parts", transfer::move(parts)}});
        }
        if (config->model_id.empty() ||
            config->model_id.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") !=
                std::string::npos)
            return unsupported_request("interaction count model path");
        auto model = "models/" + config->model_id;
        ir::Json generate = {{"model", model}, {"contents", transfer::move(contents)}};
        if (wire.contains("system_instruction") &&
            !wire.at("system_instruction").get_ref<std::string const&>().empty())
            wire_json::put(
                &generate, "systemInstruction",
                {{"parts", ir::Json::array(
                               {{{"text", std::exchange(wire.at("system_instruction"), {})}}})}});
        if (wire.contains("tools")) {
            ir::Json declarations = ir::Json::array();
            auto const* tools = &wire.at("tools");
            for (auto tool = tools->cbegin(); tool != tools->cend(); ++tool)
                declarations.push_back({{"name", tool->at("name")},
                                        {"description", tool->at("description")},
                                        {"parametersJsonSchema", tool->at("parameters")}});
            wire_json::put(
                &generate, "tools",
                ir::Json::array({{{"functionDeclarations", transfer::move(declarations)}}}));
        }
        if (wire.at("generation_config").contains("tool_choice")) {
            auto mode = wire.at("generation_config").at("tool_choice").get<std::string>();
            if (mode == "any")
                mode.assign("ANY");
            else if (mode == "auto")
                mode.assign("AUTO");
            else if (mode == "none")
                mode.assign("NONE");
            else
                return unsupported_request("interaction count tool choice");
            wire_json::put(&generate, "toolConfig",
                           {{"functionCallingConfig", {{"mode", transfer::move(mode)}}}});
        }
        auto url = trim_slash(config->base_url);
        if (url.ends_with("/interactions"))
            url.erase(url.size() - std::string_view("/interactions").size());
        url += "/" + model + ":countTokens";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"api-revision", "2026-05-20"});
        ir::Json token = {{"generateContentRequest", transfer::move(generate)}};
        auto encoded = ProjectedBody{transfer::move(token)}.encode();
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        return http::Request{"POST", transfer::move(url), transfer::move(headers),
                             std::get<0>(transfer::move(encoded))};
    }
    static CountResult decode_count(ir::Json value) noexcept {
        return decode_count_value(transfer::move(value), "totalTokens");
    }
    using StreamDecoder = GeminiDecoder;
    static Observation decode(EndpointConfig const* config, ir::Json value, std::string id,
                              std::optional<std::string> parent) {
        return StreamDecoder::decode(config, transfer::move(value), transfer::move(id),
                                     transfer::move(parent));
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
            return repair::sequence(pal::native_v1::transfer::move(source), ids, "steps",
                                    "function_call", "id", false);
        }};
    return &descriptor;
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_closed_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::GeminiConverter,
                                      closed_receipt::Layout::interactions>();
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_round_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::GeminiConverter, closed_receipt::Layout::interactions,
                                      true>();
}
