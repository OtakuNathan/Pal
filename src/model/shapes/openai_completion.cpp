#include "closed_receipt.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "image_wire.hpp"
#include "replay_repair.hpp"
#include "cache_affinity.hpp"
#include "tool_wire.hpp"
#include "completion_decoder.hpp"
#include "chat_marker_projection.hpp"
#include "chat_prefix_audit.hpp"
namespace pal::native_v1::model::shapes {
struct CompletionConverter {
    static constexpr char const* shape = "openai_completion";
    static constexpr SemanticFeatures features{true, true, false, true, false, false, true};
    static bool validate_model_option(std::string_view key, ir::Json const* value) {
        if (key == "cache_affinity")
            return cache_affinity_option(value);
        if (key == "cache_marker_policy") {
            auto policy = parse_marker_policy(value);
            return policy && policy->limit <= 4;
        }
        return generation_option(key, value, false);
    }

    static ShapeResult<ir::Json> call_wire(ir::ToolCall const* call) {
        auto argument = argument_string(&call->arguments);
        if (std::holds_alternative<Failure>(argument))
            return std::get<Failure>(transfer::move(argument));
        return ir::Json{
            {"id", call->call_id},
            {"type", "function"},
            {"function",
             {{"name", call->name}, {"arguments", std::get<0>(transfer::move(argument))}}}};
    }
    struct ProjectionState {
#if PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX
        CappedWireLane prefix_arena;
#endif
        WireArray head, messages;
        bool leading = true;
        std::optional<ChatMarkerProjection> markers;
        std::size_t marker_original_head = 0;
    };
    static std::size_t rows(WireArray const* lane) noexcept {
        return lane->frozen_items + lane->tail.size();
    }
    using MarkerTargets = ChatMarkerTargets;
    // Both the wire and evidence owner use the same semantic row compiler.
    // The callback is synchronous; no message borrow or row escapes it.
    template <class Emit>
    static ShapeStatus render_message(EndpointConfig const* config, bool leading, ir::MessageView m,
                                      Emit emit) {
        if (m.role == ir::Role::tool) {
            for (auto part = m.parts.begin(); part != m.parts.end(); ++part) {
                auto const* result = &std::get<ir::ToolResult>(*part);
                if (auto error =
                        emit(ir::Json{{"role", "tool"},
                                      {"tool_call_id", result->call_id},
                                      {"content", ir::Json::array({{{"type", "text"},
                                                                    {"text", result->content}}})}},
                             false, nullptr))
                    return error;
            }
            return {};
        }
        std::string role;
        switch (m.role) {
        case ir::Role::system:
            role.assign("system");
            break;
        case ir::Role::developer:
            role.assign(m.prompt_region == ir::Region::stable_system ||
                                (leading && m.prompt_region != ir::Region::active_dynamic)
                            ? "system"
                            : "user");
            break;
        case ir::Role::user:
            role.assign("user");
            break;
        case ir::Role::assistant:
            role.assign("assistant");
            break;
        default:
            return unsupported_request("invalid completion role");
        }
        if (m.replay)
            return m.read_replay([config, id = m.message_id, parts = m.parts,
                                  emit](ir::Replay const* wire_replay) -> ShapeStatus {
                auto const* payload = &wire_replay->payload;
                if (!payload->is_object() || payload->size() != 1)
                    return unsupported_request("completion replay envelope");
                struct ReplayWriter {
                    SemanticDraftCore draft;
                    ShapeStatus send(EndpointConfig const* config, Emit emit, ir::Json const* raw) {
                        auto emitted = *raw;
                        strip_cache_envelope(config, &emitted, false);
                        if (auto error = read_completion_message(&draft, &emitted))
                            return request_ir_failure(error->kind, std::string(error->diagnostic));
                        return emit(transfer::move(emitted), false, raw);
                    }
                } replay{SemanticDraftCore{std::string(id)}};
                if (auto batch = payload->find("messages");
                    batch != payload->end() && batch->is_array() && !batch->empty()) {
                    for (auto message = (*batch).cbegin(); message != (*batch).cend(); ++message)
                        if (auto error = replay.send(config, emit, &*message))
                            return error;
                } else if (auto message = payload->find("message"); message != payload->end()) {
                    if (auto error = replay.send(config, emit, &*message))
                        return error;
                } else
                    return unsupported_request("completion replay envelope");
                auto matched = replay.draft.matches_result(parts);
                if (auto* error = std::get_if<ir::Error>(&matched))
                    return request_ir_failure(error->kind, std::string(error->diagnostic));
                if (!std::get<0>(matched))
                    return unsupported_request("completion replay semantics");
                return {};
            });
        ir::Json blocks = ir::Json::array(), calls = ir::Json::array();
        for (auto p = m.parts.begin(); p != m.parts.end(); ++p) {
            if (auto* text = std::get_if<ir::Text>(&*p)) {
                if (!text->text.empty())
                    blocks.push_back({{"type", "text"}, {"text", text->text}});
            } else if (auto* image = std::get_if<ir::Image>(&*p)) {
                blocks.push_back(completion_image(lease::access::make_ro(*image)));
            } else if (auto* call = std::get_if<ir::ToolCall>(&*p)) {
                auto encoded = call_wire(&*call);
                if (std::holds_alternative<Failure>(encoded))
                    return std::get<Failure>(transfer::move(encoded));
                calls.push_back(std::get<0>(transfer::move(encoded)));
            } else
                return unsupported_request("completion part without native replay");
        }
        ir::Json content = transfer::move(blocks);
        if (role != "user") {
            if (content.empty())
                wire_json::replace(&content, "");
            else if (content.size() == 1) {
                auto rendered_text = std::exchange(content[0]["text"], {});
                wire_json::replace(&content, transfer::move(rendered_text));
            }
        }
        ir::Json message = {{"role", role}, {"content", transfer::move(content)}};
        if (!calls.empty())
            wire_json::put(&message, "tool_calls", transfer::move(calls));
        return emit(transfer::move(message), true, nullptr);
    }
    static ShapeStatus append_wire_row(ProjectionState* state, ir::Json row, bool mergeable,
                                       MarkerTargets* targets) {
        auto const* role = &row.at("role");
        if (*role != "system")
            state->leading = false;
        auto* lane = &(state->leading ? state->head : state->messages);
        auto* messages = &lane->tail;
        auto base = state->leading ? std::size_t{0} : rows(&state->head);
        auto content = row.find("content");
        if (mergeable && !messages->empty() && messages->back()["role"] == *role &&
            *role == "user" && content != row.end() && content->is_array() &&
            messages->back()["content"].is_array()) {
            if (state->markers && !content->empty()) {
                auto start = messages->back()["content"].size();
                if (messages->size() == 1 && lane->seam && lane->seam->kind == SpliceKind::array)
                    start += lane->seam->blocks;
                auto item = base + rows(lane) - 1;
                targets->add({item, MarkerLane::content, start});
                targets->add({item, MarkerLane::content, start + content->size() - 1});
            }
            for (auto block = (*content).begin(); block != (*content).end(); ++block)
                messages->back()["content"].push_back(std::exchange(*block, {}));
        } else if (mergeable && !messages->empty() && messages->back()["role"] == *role &&
                   *role == "system" && content != row.end() && content->is_string() &&
                   messages->back()["content"].is_string()) {
            auto* left = &messages->back()["content"].get_ref<std::string&>();
            auto right = std::exchange(content->get_ref<std::string&>(), {});
            bool frozen_seam =
                messages->size() == 1 && lane->seam && lane->seam->kind == SpliceKind::string;
            auto left_end = seam_trim_end(*left);
            auto right_begin = seam_trim_begin(right);
            bool is_blank = left_end == 0 && (!frozen_seam || !lane->seam->nonblank);
            bool is_empty = left->empty() &&
                            (!frozen_seam || (lane->seam->frozen.empty() && !lane->seam->trailing));
            if (!is_blank && right_begin < right.size()) {
                if (frozen_seam)
                    lane->seam->trailing.reset();
                left->erase(left_end);
                right.erase(0, right_begin);
                *left += "\n\n";
                *left += right;
            } else if (is_empty)
                left->assign(transfer::move(right));
            else if (!ir::valid_utf8(right))
                return request_ir_failure(
                    ir::Error{ir::ErrorKind::schema, "invalid chat merge UTF-8"});
            if (state->markers)
                targets->add({base + rows(lane) - 1, MarkerLane::content, 0});
        } else {
            if (state->markers)
                chat_row_targets(&row, base + rows(lane), targets);
            messages->push_back(transfer::move(row));
        }
        return {};
    }
    // All rows produced for one semantic message contribute to one marker
    // selection. Both writers share the same replay and tool-call checks.
    struct MessageRows {
        MarkerTargets targets;
        ShapeStatus write(EndpointConfig const* config, ProjectionState* state,
                          ir::MessageView message) {
            return render_message(config, state->leading, message,
                                  [this, state](ir::Json row, bool mergeable, ir::Json const*) {
                                      return append_wire_row(state, transfer::move(row), mergeable,
                                                             &targets);
                                  });
        }
        ShapeStatus audit(EndpointConfig const* config, ChatPrefixAudit* sink,
                          ir::MessageView message) {
            struct AuditedRow {
                ir::Json row;
                ShapeStatus emit(ChatPrefixAudit* sink, bool mergeable, MarkerTargets* targets,
                                 ir::Region region, ir::Json const* raw) const {
                    return sink->row(&row, mergeable, targets, region, raw);
                }
            };
            return render_message(config, sink->leading(), message,
                                  [this, sink, region = message.prompt_region](
                                      ir::Json row, bool mergeable, ir::Json const* raw) {
                                      return AuditedRow{transfer::move(row)}.emit(
                                          sink, mergeable, &targets, region, raw);
                                  });
        }
    };
    static ShapeStatus append_projection(EndpointConfig const* config, ProjectionState* state,
                                         ir::MessageRange batch) {
        if (!state->markers) {
            auto option = config->model_options.find("cache_marker_policy");
            if (option != config->model_options.end()) {
                auto policy = parse_marker_policy(&*option);
                if (!policy || policy->limit > 4)
                    return invalid_shape_request("invalid chat marker policy");
                state->markers.emplace(*policy, *config->strategy);
            }
        }
        for (auto m : batch) {
            if (m.role == ir::Role::tool)
                state->leading = false;
            MessageRows rows;
            if (auto error = rows.write(config, state, m))
                return error;
            if (state->markers)
                state->markers->observe(m, rows.targets.last,
                                        m.continuity_start() ? rows.targets.first : std::nullopt,
                                        {});
        }
        return {};
    }
#if PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX
    static bool supports_contiguous_http(EndpointConfig const* config) noexcept {
        // Marker-bearing Chat projections have separate seam coordinates.
        // This pilot covers ordinary implicit-cache Chat/DeepSeek only.
        return !config->model_options.contains("cache_marker_policy");
    }
    static bool contiguous_main_prefix(ir::Request const* request) noexcept {
        return request->logical_scope_id == "pal:resident";
    }
    static bool owns_contiguous_prefix(ProjectionState const* state) noexcept {
        return bool(state->prefix_arena);
    }
#endif
    static ShapeStatus freeze_projection(ProjectionState* state, WireStorage* storage,
                                         [[maybe_unused]] bool committed_left) {
        // Keep the last leading system item amendable; its existing content is
        // still held as a sealed seam, independent from the rest of the messages.
        auto const* tail = &state->messages.tail;
        bool seam = !tail->empty() &&
                    (tail->back().at("role") == "user" || tail->back().at("role") == "system");
        if (state->markers)
            return state->markers->freeze(&state->head, &state->messages, storage, seam);
        if (auto error = state->head.freeze(storage, true, true))
            return error;
        if (auto error = state->messages.freeze(storage, seam, true))
            return error;
#if PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX
        if (committed_left) {
            // Only closed chronological rows enter the contiguous run.
            // WireArray retains the amendable last user/system item's sealed
            // content and emits its closing delimiters per request.
            if (auto error = pack_closed_wire_lane(storage, &state->prefix_arena,
                                                   &state->messages.frozen, true))
                return error;
        }
#endif
        return {};
    }
    static auto projection_splices(ProjectionState state) {
        auto splice = state.messages.take_splice("messages");
        if (!state.head.empty())
            splice.head.emplace(state.head.take_head());
        return std::array{transfer::move(splice)};
    }
    static ShapeStatus append_instructions(EndpointConfig const* config, WireArray* head,
                                           std::string const* instructions) {
        if (instructions->empty())
            return {};
        if (!root_instructions_enabled(config))
            return unsupported_request("completion request instructions policy");
        if (head->empty()) {
            head->tail.push_back({{"role", "system"}, {"content", *instructions}});
            return {};
        }
        auto* content = &head->tail.back().at("content");
        if (content->is_array()) {
            content->push_back({{"type", "text"}, {"text", *instructions}});
            return {};
        }
        if (!content->is_string())
            return invalid_shape_request("completion instruction head content");
        auto* text = &content->get_ref<std::string&>();
        // The portable root-instruction codec preserves trailing whitespace. A
        // frozen string seam's trailing chunk must precede this request's suffix.
        bool existing = !text->empty();
        if (head->tail.size() == 1 && head->seam) {
            auto* seam = &*head->seam;
            existing = existing || !seam->frozen.empty() || seam->trailing.has_value();
            if (seam->trailing) {
                if (!text->empty())
                    return invalid_shape_request("completion instruction seam order");
                seam->frozen.push_back(*std::exchange(seam->trailing, std::nullopt));
            }
        }
        if (existing)
            *text += "\n\n";
        *text += *instructions;
        return {};
    }
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                    ir::Request const* r, ProjectionState* state) {
        if (r->policy.thinking_budget_tokens)
            return unsupported_request("completion thinking budget");
        auto* messages = &state->messages.tail;
        if (state->head.empty() && state->messages.empty())
            messages->push_back({{"role", "user"}, {"content", "Continue."}});
        state->marker_original_head = rows(&state->head);
        if (auto error = append_instructions(config, &state->head, &r->request_instructions))
            return *transfer::move(error);
        // The contiguous codec has no pinned chunks; otherwise the independent
        // head travels as a splice and the chronological body stays untouched.
        if (!state->markers && !state->head.sealed() && !state->messages.sealed()) {
            auto head = std::exchange(state->head.tail, {});
            for (auto message = messages->begin(); message != messages->end(); ++message)
                head.push_back(std::exchange(*message, {}));
            wire_json::replace(messages, transfer::move(head));
            wire_json::replace(&state->head.tail, ir::Json::array());
        }
        return generation_root(config, r,
                               state->markers ? ir::Json::array()
                                              : std::exchange(state->messages.tail, {}));
    }
    static ShapeResult<ir::Json> generation_root(EndpointConfig const* config, ir::Request const* r,
                                                 ir::Json messages) {
        ir::Json body = {{"model", config->model_id},
                         {"messages", transfer::move(messages)},
                         {"max_tokens", r->policy.max_output_tokens}};
        if (allows_temperature(config, &r->policy, false))
            wire_json::put(&body, "temperature", *r->policy.temperature);
        if (r->policy.thinking_level && *r->policy.thinking_level != ir::Thinking::off) {
            auto effort = thinking_wire(*r->policy.thinking_level);
            if (std::holds_alternative<Failure>(effort))
                return std::get<Failure>(transfer::move(effort));
            wire_json::put(&body, "reasoning_effort", std::get<0>(effort));
        } else if (r->policy.thinking_level == ir::Thinking::off &&
                   sampling_policy(config) == SamplingPolicy::requires_no_reasoning)
            wire_json::put(&body, "reasoning_effort", "none");
        if (!ir::tool_definitions(&r->tools).empty()) {
            wire_json::put(&body, "tools", ir::Json::array());
            auto tools = ir::tool_definitions(&r->tools);
            for (auto tool = tools.begin(); tool != tools.end(); ++tool)
                body["tools"].push_back({{"type", "function"},
                                         {"function",
                                          {{"name", tool->name},
                                           {"description", tool->description},
                                           {"parameters", tool->input_schema}}}});
            if (r->policy.tool_choice != "omit")
                wire_json::put(&body, "tool_choice", r->policy.tool_choice);
        }
        return body;
    }
    static ShapeStatus finalize_marker_root(EndpointConfig const* config,
                                            ir::Request const* request,
                                            std::optional<MarkerPolicy> marker, ir::Json* payload) {
        if (auto error = apply_cache_affinity(config, request, payload))
            return error;
        if (!marker)
            return {};
        auto policy = *marker;
        if (!payload->contains("prompt_cache_key") ||
            (policy.gateway && (!payload->contains("session_id") ||
                                payload->at("session_id") != payload->at("prompt_cache_key"))) ||
            (!policy.gateway && payload->contains("session_id")))
            return invalid_shape_request("chat marker affinity mismatch");
        if (!policy.gateway || policy.mode == MarkerMode::explicit_tail)
            wire_json::put(
                payload, "prompt_cache_options",
                {{"mode", policy.mode == MarkerMode::explicit_tail ? "explicit" : "implicit"},
                 {"ttl", "30m"}});
        return {};
    }
    static ShapeStatus finalize_generation(EndpointConfig const* config, ir::Request const* request,
                                           ProjectionState* state, ir::Json* payload) {
        return finalize_marker_root(
            config, request,
            state->markers ? std::optional(state->markers->policy()) : std::nullopt, payload);
    }
    struct AuditConverter {
        using ProjectionState = ChatPrefixAudit;
        static std::string projection_key(ir::Request const* request) {
            return request->request_instructions;
        }
        static ProjectionState projection_state(ir::Request const* request, bool) {
            return ProjectionState(request->request_instructions);
        }
        static ShapeStatus append_projection(EndpointConfig const* config, ProjectionState* audit,
                                             ir::MessageRange batch) {
            auto option = config->model_options.find("cache_marker_policy");
            auto policy = option != config->model_options.end() ? parse_marker_policy(&*option)
                                                                : std::nullopt;
            if (!policy || policy->limit > 4)
                return invalid_shape_request("missing chat audit marker policy");
            if (auto error = audit->begin(*policy, *config->strategy))
                return error;
            for (auto m : batch) {
                if (m.role == ir::Role::tool)
                    if (auto error = audit->leave_head())
                        return error;
                MessageRows rows;
                if (auto error = rows.audit(config, audit, m))
                    return error;
                audit->observe(m, rows.targets);
            }
            return {};
        }
        static ShapeStatus freeze_projection(ProjectionState* state, WireStorage*) {
            state->freeze();
            return state->freeze_units();
        }
        static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                        ir::Request const* request,
                                                        ProjectionState*) {
            return generation_root(config, request, ir::Json::array());
        }
    };
    using EvidenceCache = ProjectionCache<AuditConverter>;
    static ShapeStatus prepare_evidence(EvidenceCache* cache, EndpointConfig const* config,
                                        ir::Request const* request, IoPort<WireStorage> storage,
                                        EvidenceDraft* evidence) {
        if (!config->model_options.contains("cache_marker_policy"))
            return {};
        ShapeResult<GenerationEvidence> value;
        auto finish = [config, request](ProjectionDraft<AuditConverter> projected) {
            return projected.render([config,
                                     request](ChatPrefixAudit* state,
                                              ir::Json* root) -> ShapeResult<GenerationEvidence> {
                auto option = config->model_options.find("cache_marker_policy");
                if (auto error =
                        finalize_marker_root(config, request, parse_marker_policy(&*option), root))
                    return *transfer::move(error);
                return state->finish(root);
            });
        };
        if (request->has_prefix()) {
            if (!storage)
                return invalid_shape_request("missing chat audit storage");
            transfer::install(&value, cache->project<GenerationEvidence>(
                                          config, request, storage.get(),
                                          [config](ir::MessageRange segment) {
                                              return validate_messages(config, segment, features);
                                          },
                                          false, ProjectionUse::encode, finish,
                                          ProjectionPurpose::ordinary, false));
        } else {
            ProjectionDraft<AuditConverter> draft{AuditConverter::projection_state(request, false)};
            if (auto error = draft.populate(config, request))
                return error;
            transfer::install(&value, finish(transfer::move(draft)));
        }
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        auto audit = std::get<0>(transfer::move(value));
        if (audit.markers)
            evidence->markers.emplace(*std::exchange(audit.markers, {}));
        if (audit.wire_description)
            evidence->wire_description.emplace(transfer::move(audit).wire_description);
        return {};
    }
    static ShapeStatus finalize_projection_generation(EndpointConfig const* config,
                                                      ir::Request const* request,
                                                      ProjectionState* state, ir::Json* payload,
                                                      EvidenceDraft*, WireStorage* storage) {
        if (auto error = finalize_generation(config, request, state, payload))
            return error;
        if (!state->markers)
            return {};
        return state->markers->finish_frozen(&state->head, &state->messages,
                                             state->marker_original_head, storage);
    }
    static http::Request prepare_http(EndpointConfig const* config, ir::Json* body,
                                      bool streaming) {
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/chat/completions"))
            url += "/chat/completions";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        if (streaming) {
            wire_json::put(body, "stream", true);
            wire_json::put(body, "stream_options", {{"include_usage", true}});
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", transfer::move(url), transfer::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    static ShapeResult<http::Request> encode(EndpointConfig const* config, ir::Request const* r,
                                             bool streaming) {
        ProjectionDraft<CompletionConverter> draft{};
        if (auto error = draft.populate(config, r))
            return *transfer::move(error);
        return draft.render([config, r, streaming](ProjectionState* state,
                                                   ir::Json* body) -> ShapeResult<http::Request> {
            if (auto error = finalize_generation(config, r, state, body))
                return *transfer::move(error);
            if (state->markers)
                if (auto error = state->markers->finish_contiguous(&body->at("messages"),
                                                                   &state->head, &state->messages,
                                                                   state->marker_original_head))
                    return *transfer::move(error);
            auto request = prepare_http(config, body, streaming);
            auto encoded = dump_wire(body);
            if (std::holds_alternative<Failure>(encoded))
                return std::get<Failure>(transfer::move(encoded));
            request.body.emplace(std::get<0>(transfer::move(encoded)));
            return request;
        });
    }
    using StreamDecoder = CompletionDecoder;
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
    static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), CompletionConverter::shape,
                                     create_service<CompletionConverter>, destroy_service};
    return &descriptor;
}

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const*
pal_model_replay_repair_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ReplayRepairV1 descriptor{
        replay_repair_abi, sizeof(ReplayRepairV1), CompletionConverter::shape,
        [](pal::native_v1::ir::Replay source,
           std::vector<std::string> ids) noexcept -> ReplayRepairResult {
            if (source.shape.value != CompletionConverter::shape)
                return {};
            return repair::completion(pal::native_v1::transfer::move(source), ids);
        }};
    return &descriptor;
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_closed_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::CompletionConverter, closed_receipt::Layout::chat>();
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_round_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::CompletionConverter, closed_receipt::Layout::chat,
                                      true>();
}
