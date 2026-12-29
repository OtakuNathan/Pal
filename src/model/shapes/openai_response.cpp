#include "closed_receipt.hpp"
#include "../../include/pal_native/drain.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "image_wire.hpp"
#include "replay_repair.hpp"
#include "cache_affinity.hpp"
#include "cache_marker.hpp"
#include "wire_diagnostic_projection.hpp"
#include "responses_decoder.hpp"
#include "tool_wire.hpp"
#include "responses_keepalive.hpp"
#include "socket_generation_backend.hpp"
#include <cstdio>
#include <cstdlib>

namespace pal::native_v1::model::shapes {
struct ResponsesConverter {
    static constexpr char const* shape = "openai_response";
    static constexpr SemanticFeatures features{true, true, true, true, true, false, true};
    static bool conditional_schema(ir::Json const* schema) {
        if (!schema->is_object())
            return false;
        if (schema->contains("if") || schema->contains("then") || schema->contains("else"))
            return true;
        for (auto it = schema->begin(); it != schema->end(); ++it) {
            auto const* key = &it.key();
            auto const* value = &*it;
            if (*key == "properties" || *key == "patternProperties" || *key == "$defs" ||
                *key == "definitions" || *key == "dependentSchemas" || *key == "dependencies") {
                if (value->is_object())
                    for (auto child = (*value).cbegin(); child != (*value).cend(); ++child)
                        if (conditional_schema(&*child))
                            return true;
            } else if (*key == "items" || *key == "additionalItems" ||
                       *key == "additionalProperties" || *key == "unevaluatedProperties" ||
                       *key == "unevaluatedItems" || *key == "contains" ||
                       *key == "propertyNames" || *key == "not" || *key == "contentSchema" ||
                       *key == "allOf" || *key == "anyOf" || *key == "oneOf" ||
                       *key == "prefixItems") {
                if (value->is_array()) {
                    for (auto child = (*value).cbegin(); child != (*value).cend(); ++child)
                        if (conditional_schema(&*child))
                            return true;
                } else if (conditional_schema(value))
                    return true;
            }
        }
        return false;
    }
    static bool known_effort(ir::Json const* value) {
        return *value == "off" || *value == "minimal" || *value == "low" || *value == "medium" ||
               *value == "high" || *value == "xhigh" || *value == "max";
    }
    static bool compact_marker_option(ir::Json const* value) noexcept {
        return value->is_object() && value->size() == 3 && value->contains("lookup_limit") &&
               value->at("lookup_limit").is_number_integer() &&
               (value->at("lookup_limit") == 4 || value->at("lookup_limit") == 52) &&
               value->contains("profile") && value->at("profile").is_string() &&
               value->contains("empty_scope") && value->at("empty_scope").is_string() &&
               !value->at("empty_scope").get_ref<std::string const&>().empty();
    }
    static ProjectionPurpose count_projection_purpose(EndpointConfig const* config) noexcept {
        return config->model_options.contains("cache_marker_policy")
                   ? ProjectionPurpose::raw_marker_auxiliary
                   : ProjectionPurpose::ordinary;
    }
    static ProjectionPurpose compact_projection_purpose(EndpointConfig const* config) noexcept {
        return config->model_options.contains("compact_cache_marker_policy")
                   ? ProjectionPurpose::compact_markers
                   : count_projection_purpose(config);
    }
    static bool validate_model_option(std::string_view key, ir::Json const* value) {
        if (key == "verified_replay") {
            if (!value->is_array())
                return false;
            for (auto it = value->cbegin(); it != value->cend(); ++it)
                if (!it->is_array() || it->size() != 6 || !(*it)[0].is_string() ||
                    !(*it)[1].is_string() || !(*it)[2].is_string() || !(*it)[3].is_boolean() ||
                    !(*it)[4].is_boolean() || !(*it)[5].is_boolean())
                    return false;
            return true;
        }
        if (key == "response_keepalive")
            return value->is_boolean();
        if (key == "cache_affinity")
            return cache_affinity_option(value);
        if (key == "cache_marker_policy")
            return parse_marker_policy(value).has_value();
        if (key == "compact_cache_marker_policy")
            return compact_marker_option(value);
        if (key == "vision" || key == "instructions_are_suffix")
            return value->is_boolean();
        if (key == "effort_updates" || key == "instructions" || key == "reasoning_context" ||
            key == "send_store" || key == "send_include" || key == "send_temperature")
            return value->is_boolean();
        if (key == "sampling_policy")
            return *value == "unsupported" || *value == "requires_no_reasoning" ||
                   *value == "standard";
        if (key == "thinking_levels") {
            if (!value->is_array())
                return false;
            for (auto it = value->begin(); it != value->end(); ++it)
                if (!known_effort(&*it))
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
        return false;
    }
    static bool enabled(EndpointConfig const* config, char const* key, bool fallback) {
        auto it = config->model_options.find(key);
        return it == config->model_options.end() ? fallback : it->is_boolean() && it->get<bool>();
    }
    // Opt-in diagnostic: never enabled unless the resident environment asks
    // for it, and only ever asks the provider to explain cache reuse.
    static bool prompt_cache_diagnostics_enabled() noexcept {
        auto const* value = std::getenv("PAL_PROMPT_CACHE_DIAGNOSTICS");
        return value && std::string_view(value) == "1";
    }
    static bool declared(EndpointConfig const* config, ir::Json const* value) {
        auto it = config->model_options.find("thinking_levels");
        return known_effort(value) && (it == config->model_options.end() ||
                                       std::find(it->begin(), it->end(), *value) != it->end());
    }
    static bool logical_preamble(ir::Json const* item) {
        if (!item->is_object() || item->size() != 2 || !item->contains("role") ||
            !item->contains("content"))
            return false;
        auto const* role = &item->at("role");
        auto const* blocks = &item->at("content");
        // The compatibility encoder's all-empty preamble uses this sentinel.
        if (*role == "user" && *blocks == "Continue.")
            return true;
        return (*role == "system" || *role == "developer") && blocks->is_array() &&
               blocks->size() == 1 && (*blocks)[0].is_object() && (*blocks)[0].size() == 2 &&
               (*blocks)[0].contains("type") && (*blocks)[0].at("type") == "input_text" &&
               (*blocks)[0].contains("text") && (*blocks)[0].at("text").is_string();
    }
    static bool opaque_output(ir::Json const* output) {
        if (!output->is_array() || output->empty())
            return false;
        bool encrypted = false;
        for (auto item = (*output).cbegin(); item != (*output).cend(); ++item) {
            if (!item->is_object())
                return false;
            if (item->contains("type") && item->at("type") == "compaction") {
                if (!present(&*item, "encrypted_content") ||
                    !item->at("encrypted_content").is_string() ||
                    blank(item->at("encrypted_content").get_ref<std::string const&>()))
                    return false;
                encrypted = true;
            }
        }
        return encrypted;
    }
    static bool configuration_update(ir::Json const* item) {
        return item->is_object() && item->contains("type") &&
               item->at("type") == "configuration_update";
    }
    struct EffortEvidence {
        std::optional<std::string> last;
        bool invalid = false;
        void observe(EndpointConfig const* config, ir::Json const* item) {
            auto reasoning = item->find("reasoning");
            if (reasoning == item->end() || !reasoning->is_object())
                return;
            auto effort = reasoning->find("effort");
            if (effort == reasoning->end() || effort->is_null() || *effort == "")
                return;
            if (!declared(config, &*effort))
                invalid = true;
            else
                last.emplace(effort->get<std::string>());
        }
    };
    struct ProjectionState {
        WireArray input;
        auto take_splices() {
            return std::array{input.take_splice("input")};
        }
        std::optional<WireInputLineage> lineage;
        std::optional<ir::Thinking> thinking;
        bool omit_updates = false;
        EffortEvidence effort;
        std::size_t suppressible = 0;
        // These are immutable semantic comparison pins shared by the cached
        // L and its request-local derived projection. The corresponding sealed
        // wire chunks are independently droppable from the *local* manifest.
        std::vector<flux_foundry::lite_ptr<ir::Json const>> frozen_preamble;
        std::optional<MarkerProjection> markers;
        bool transferable = true;
        bool placeholder = false;
        std::optional<WireDiagnosticProjection> diagnostics;
        ir::WireComponent diagnostic_owner = ir::WireComponent::history;
        ProjectionPurpose purpose = ProjectionPurpose::ordinary;
        bool compact_preamble = true;
        std::optional<ir::Region> marker_region;
        std::size_t message_start = 0;
        bool first_omitted = false;
        std::uint64_t compact_wire_markers = 0;
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
        // Shared by projection states only. Transports own the individual
        // resident byte allocation, not this append authority.
        CappedWireLane prefix_arena;
#endif
        bool raw_controls_removed = false;
        bool compact_markers() const noexcept {
            return purpose == ProjectionPurpose::compact_markers;
        }
        bool raw_auxiliary() const noexcept {
            return purpose == ProjectionPurpose::raw_marker_auxiliary;
        }
    };
    // Bump when ordinary closed input bytes or their semantic validation change.
    static constexpr auto closed_contract = "openai_response/input-v1";
    static bool plain_input(EndpointConfig const* config) noexcept {
        return !config->wire_policy && !config->continuation && owns_cache_affinity(config) &&
               !config->model_options.contains("cache_marker_policy") &&
               config->generation_transport == GenerationTransport::http;
    }
    static std::size_t adopt_input(EndpointConfig const* config, ir::Request const* request,
                                   std::optional<ProjectionState>* incoming, WireStorage* storage,
                                   std::size_t local) {
        auto* exchange = storage ? storage->exchange_slot() : nullptr;
        if (!exchange || !exchange->latest || !plain_input(config))
            return 0;
        auto const* last = &*exchange->latest;
        if (last->contract != closed_contract || last->endpoint == config->endpoint_id ||
            last->thinking != request->policy.thinking_level ||
            !replay_binding(config, shape, last->endpoint, last->model) ||
            last->ranges.size() <= local)
            return 0;
        auto slices = request->frozen_input->slices();
        if (last->ranges.size() > slices.size() ||
            !std::ranges::equal(last->ranges, slices | std::views::take(last->ranges.size()),
                                &ir::MessageSlice::Identity::matches))
            return 0;
        auto* state =
            &incoming->emplace(projection_state(request, false, ProjectionPurpose::ordinary));
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
        state->prefix_arena.packed = last->chunks.size();
#endif
        state->input.frozen.assign(last->chunks.begin(), last->chunks.end());
        state->input.frozen_items = last->items;
        return last->ranges.size();
    }
    static void publish_input(EndpointConfig const* config, ir::Request const* request,
                              ProjectionState const* state, WireStorage* storage,
                              std::size_t adopted) {
        auto* exchange = storage ? storage->exchange_slot() : nullptr;
        if (!exchange)
            return;
        // Diagnostic contains only counts, and reports actual backing identity
        // after packing, never just a successful replay admission.
        if (adopted && exchange->latest && std::getenv("PAL_TRACE_CLOSED_INPUT")) {
            auto const* previous = &exchange->latest->chunks;
            bool shared = previous->size() <= state->input.frozen.size() &&
                          std::ranges::equal(
                              *previous, state->input.frozen | std::views::take(previous->size()),
                              [](auto a, auto b) { return a.shares_backing(b); });
            std::fputs(("closed-input adopted=" + std::to_string(adopted) +
                        (shared ? " shared=1\n" : " shared=0\n"))
                           .c_str(),
                       stderr);
        }
        if (!plain_input(config) || !state->transferable || state->suppressible ||
            state->input.seam || !state->input.frozen_items || state->markers || state->lineage ||
            state->diagnostics) {
            exchange->latest.reset();
            return;
        }
        ClosedInput next{
            closed_contract,     config->endpoint_id,      config->model_id, state->thinking, {},
            state->input.frozen, state->input.frozen_items};
        next.ranges.reserve(request->frozen_input->slices().size());
        for (auto slice : request->frozen_input->slices())
            next.ranges.push_back(slice.identity());
        exchange->latest.emplace(transfer::move(next));
    }
    static bool can_inspect_projection(ProjectionState const* state,
                                       ProjectionPurpose purpose) noexcept {
        return purpose == ProjectionPurpose::raw_marker_auxiliary &&
               state->purpose == ProjectionPurpose::ordinary && state->markers.has_value() &&
               !state->raw_controls_removed;
    }
    static void adapt_projection_inspection(ProjectionState* state,
                                            ProjectionPurpose purpose) noexcept {
        // Only request-local copies are modified. Unmarked generation chunks
        // are already the exact raw Count wire when no replay controls were removed.
        state->purpose = purpose;
        state->markers.reset();
        state->diagnostics.reset();
    }
    static void clean_replay(EndpointConfig const* config, ProjectionState* state, ir::Json* item) {
        if (state->raw_auxiliary())
            return;
        if (state->markers && (protocol_control_count(item, "prompt_cache_breakpoint") ||
                               protocol_control_count(item, "cache_control")))
            state->raw_controls_removed = true;
        strip_cache_envelope(config, item, state->compact_markers());
    }
    static auto projection_key(ir::Request const* request) {
        return request->policy.thinking_level;
    }
    static ProjectionState projection_state(ir::Request const* request, bool omit_updates,
                                            ProjectionPurpose purpose) {
        ProjectionState state;
        if (request->policy.thinking_level)
            state.thinking.emplace(*request->policy.thinking_level);
        state.omit_updates = omit_updates;
        state.purpose = purpose;
        return state;
    }
    // The local immutable replay source is the portable span/diagnostic
    // contract. Cleanup changes transmitted controls, not raw attribution
    // or preamble equivalence. The borrow never leaves this call.
    struct InputItem {
        ir::Json item;
        ShapeStatus append(EndpointConfig const* config, ProjectionState* state,
                           std::optional<ir::WireComponent> attribution, ir::Json const* raw) {
            auto const* original = raw ? raw : &item;
            // Preserve barriers in the original logical sequence even when the
            // compact schema omits a configuration_update from transmitted bytes.
            auto removable = logical_preamble(original);
            if (removable)
                ++state->suppressible;
            else {
                state->suppressible = 0;
                state->frozen_preamble.clear();
            }
            if (state->omit_updates && configuration_update(&item)) {
                if (state->compact_markers() &&
                    state->input.frozen_items + state->input.tail.size() == state->message_start)
                    state->first_omitted = true;
                if (state->thinking)
                    state->effort.observe(config, &item);
                return {};
            }
            if (state->omit_updates && !state->compact_markers()) {
                auto added = protocol_control_count(&item, "prompt_cache_breakpoint");
                if (added > std::numeric_limits<std::uint64_t>::max() - state->compact_wire_markers)
                    return invalid_shape_request("compact marker count overflow");
                state->compact_wire_markers += added;
            }
            if (state->diagnostics)
                if (auto error = state->diagnostics->append(
                        original, attribution.value_or(state->diagnostic_owner), removable))
                    return error;
            if (state->lineage)
                if (auto error = state->lineage->step(&item))
                    return error;
            state->input.tail.push_back(std::exchange(item, {}));
            return {};
        }
    };
    static ShapeStatus push(EndpointConfig const* config, ProjectionState* state, ir::Json item,
                            std::optional<ir::WireComponent> attribution, ir::Json const* raw) {
        if (config->wire_policy) {
            auto adapted = (*config->wire_policy)->input_item(transfer::move(item));
            if (auto* error = std::get_if<ir::Error>(&adapted))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            return InputItem{std::get<0>(transfer::move(adapted))}.append(config, state,
                                                                          attribution, raw);
        }
        return InputItem{transfer::move(item)}.append(config, state, attribution, raw);
    }
    static ShapeStatus update(EndpointConfig const* config, ProjectionState* state,
                              ir::Json effort) {
        return push(
            config, state,
            {{"type", "configuration_update"}, {"reasoning", {{"effort", transfer::move(effort)}}}},
            {}, nullptr);
    }
    static ShapeResult<bool> append_native_window(EndpointConfig const* config,
                                                  ProjectionState* state, ir::Replay const* item) {
        auto payload = &item->payload;
        bool preserves_spans = true;
        auto marker = payload->find("_pal_compaction"), output = payload->find("output");
        auto origin = config->model_options.find("native_origin");
        if (marker == payload->end() || !marker->is_object() || output == payload->end() ||
            !opaque_output(&*output) || !marker->contains("version") ||
            !marker->at("version").is_number_integer() || marker->at("version") != 1 ||
            origin == config->model_options.end() || !marker->contains("origin") ||
            (marker->at("origin") != *origin && !verified_replay(item, config)))
            return unsupported_request("responses native window lineage or schema");
        auto prefix = marker->find("covered_prefix");
        if (prefix != marker->end()) {
            if (!prefix->is_array())
                return invalid_shape_request("responses native window covered preamble");
            for (auto entry = prefix->begin(); entry != prefix->end(); ++entry)
                if (!logical_preamble(&*entry))
                    return invalid_shape_request("responses native window covered preamble");
        }
        auto pin = marker->find("pal_effort_pin");
        bool emit_pin = false;
        if (pin != marker->end() && !pin->is_null()) {
            if (!pin->is_object() || !pin->contains("base") || !pin->contains("effective") ||
                !declared(config, &pin->at("base")) || !declared(config, &pin->at("effective")))
                return invalid_shape_request("responses native window effort pin");
            if (pin->at("effective") != pin->at("base")) {
                if (!enabled(config, "effort_updates", false) || pin->at("effective") == "off")
                    return unsupported_request("responses native window effort policy");
                if (!state->thinking)
                    emit_pin = true;
                else {
                    auto level = thinking_wire(*state->thinking);
                    if (std::holds_alternative<Failure>(level))
                        return std::get<Failure>(transfer::move(level));
                    emit_pin = pin->at("base") == std::get<0>(level);
                }
            }
        }
        auto* items = &state->input.tail;
        std::optional<std::vector<ir::WireComponent>> previous_owners;
        if (prefix != marker->end() && !prefix->empty() && prefix->size() <= state->suppressible) {
            auto frozen = state->frozen_preamble.size();
            if (frozen > state->suppressible || state->suppressible - frozen > items->size())
                return invalid_shape_request("responses covered preamble extent");
            auto tail = state->suppressible - frozen;
            auto start = state->suppressible - prefix->size();
            bool matches = true;
            for (std::size_t i = 0; i < prefix->size(); ++i) {
                auto index = start + i;
                auto const* previous =
                    &(index < frozen ? *state->frozen_preamble[index]
                                     : (*items)[items->size() - tail + index - frozen]);
                if (!equivalent_json(previous, &((*prefix)[i]))) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                if (state->diagnostics) {
                    auto erased = state->diagnostics->discard(prefix->size());
                    if (std::holds_alternative<Failure>(erased))
                        return std::get<Failure>(transfer::move(erased));
                    previous_owners.emplace(std::get<0>(transfer::move(erased)));
                }
                auto remove_tail = std::min(tail, prefix->size());
                items->erase(items->end() - static_cast<ir::Json::difference_type>(remove_tail),
                             items->end());
                auto remove_frozen = prefix->size() - remove_tail;
                if (remove_frozen > frozen || remove_frozen > state->input.frozen.size() ||
                    remove_frozen > state->input.frozen_items)
                    return invalid_shape_request("responses frozen preamble extent");
                state->frozen_preamble.resize(frozen - remove_frozen);
                state->input.frozen.resize(state->input.frozen.size() - remove_frozen);
                state->input.frozen_items -= remove_frozen;
                state->suppressible -= prefix->size();
                auto first_removed = state->input.frozen_items + items->size();
                if (state->markers)
                    if (auto error =
                            state->markers->discard_from(first_removed, state->input.frozen_items))
                        return *transfer::move(error);
                preserves_spans = output->size() >= prefix->size();
                if (preserves_spans)
                    for (std::size_t i = 0; i < prefix->size(); ++i)
                        if (!equivalent_json(&((*output)[i]), &((*prefix)[i]))) {
                            preserves_spans = false;
                            break;
                        }
            }
        }
        if (state->diagnostics && !preserves_spans)
            if (auto error = state->diagnostics->invalidate_prior())
                return *transfer::move(error);
        state->message_start = state->input.frozen_items + items->size();
        // Opaque provider output is carried verbatim. It is not decoded into
        // executable semantic items or treated as a new response.
        std::size_t position = 0;
        for (auto item = (*output).cbegin(); item != (*output).cend(); ++item) {
            auto emitted = *item;
            clean_replay(config, state, &emitted);
            std::optional<ir::WireComponent> owner;
            if (preserves_spans && previous_owners && position < previous_owners->size() &&
                (*previous_owners)[position] != state->diagnostic_owner)
                owner.emplace(ir::WireComponent::unknown);
            if (auto error = push(config, state, transfer::move(emitted), owner, &*item))
                return *transfer::move(error);
            ++position;
        }
        if (emit_pin)
            if (auto error = update(config, state, pin->at("effective")))
                return *transfer::move(error);
        return preserves_spans;
    }
    static ShapeStatus append_user_effort(EndpointConfig const* config, ProjectionState* state,
                                          ir::EffortUpdate const* marker, bool has_content) {
        ir::Json requested_effort = marker->effort;
        if (!enabled(config, "effort_updates", false) || !declared(config, &requested_effort) ||
            !effort_binding(config, marker))
            return unsupported_request("responses effort update policy");
        if (!marker->route_origin.empty()) {
            auto actual = config->model_options.find("native_origin");
            if (actual == config->model_options.end() || *actual != marker->route_origin)
                return unsupported_request("responses effort update lineage");
        }
        if (has_content && marker->effort != "off")
            return update(config, state, ir::Json(marker->effort));
        return {};
    }
    static std::optional<MarkerPath> continuity_path(ProjectionState const* state,
                                                     ir::MessageView message, std::size_t first) {
        if (state->first_omitted || !message.continuity_start() ||
            first < state->input.frozen_items ||
            first - state->input.frozen_items >= state->input.tail.size())
            return {};
        auto const* item = &(state->input.tail[first - state->input.frozen_items]);
        auto content = item->find("content");
        if (content == item->end() || !content->is_array() || content->empty() ||
            !marker_block(&content->front()))
            return {};
        return MarkerPath{first, MarkerLane::content, 0};
    }
    static void observe_marker(ProjectionState* state, ir::MessageView message, std::size_t first,
                               std::optional<MarkerPath> last) {
        if (state->markers)
            state->markers->observe(message, last, continuity_path(state, message, first),
                                    state->marker_region);
    }
    static ShapeStatus append_projection(EndpointConfig const* config, ProjectionState* state,
                                         ir::MessageRange batch) {
        if (config->continuation && !state->lineage) {
            state->lineage.emplace();
            if (!state->lineage->initialize())
                return cache_digest_refused();
        }

        if (state->compact_markers() && !state->markers) {
            auto option = config->model_options.find("compact_cache_marker_policy");
            if (!state->omit_updates || option == config->model_options.end() ||
                !compact_marker_option(&*option))
                return invalid_shape_request("invalid responses compact marker policy");
            state->markers.emplace(MarkerPolicy{MarkerMode::explicit_tail, false,
                                                option->at("lookup_limit").get<std::size_t>()},
                                   *config->strategy);
            if (auto error = state->markers->begin(false, false))
                return error;
        } else if (!state->omit_updates && !state->raw_auxiliary() && !state->markers) {
            auto option = config->model_options.find("cache_marker_policy");
            if (option != config->model_options.end()) {
                auto policy = parse_marker_policy(&*option);
                if (!policy)
                    return invalid_shape_request("invalid responses marker policy");
                state->markers.emplace(*policy, *config->strategy);
                if (auto error = state->markers->begin(enabled(config, "send_include", true), true))
                    return error;
                state->diagnostics.emplace();
                if (auto error = state->diagnostics->begin())
                    return error;
            }
        }
        auto* input = &state->input.tail;
        for (auto message : batch) {
            state->diagnostic_owner = diagnostic_region(message.prompt_region);
            auto first = state->input.frozen_items + input->size();
            state->message_start = first;
            state->first_omitted = false;
            if (state->compact_markers()) {
                state->compact_preamble =
                    state->compact_preamble &&
                    (message.role == ir::Role::system || message.role == ir::Role::developer);
                state->marker_region.emplace(state->compact_preamble ? ir::Region::stable_system
                                                                     : ir::Region::settled_history);
            }
            std::optional<MarkerPath> last;
            if (message.replay) {
                if (auto error = message.read_replay(
                        [config, state, input, first, role_state = message.state,
                         region = message.prompt_region, id = message.message_id,
                         parts = message.parts](ir::Replay const* wire_replay) -> ShapeStatus {
                            auto const* payload = &wire_replay->payload;
                            if (payload->is_object() && payload->contains("_pal_compaction")) {
                                state->transferable = false;
                                if (state->lineage)
                                    return unsupported_request(
                                        "socket continuation requires semantic checkpoint history");
                                auto window = append_native_window(config, state, wire_replay);
                                if (std::holds_alternative<Failure>(window))
                                    return std::get<Failure>(transfer::move(window));
                                bool preserves_spans = std::get<bool>(window);
                                if (state->markers) {

                                    if (!preserves_spans)
                                        state->markers->invalidate_spans();
                                    if (role_state == ir::State::complete &&
                                        state->marker_region.value_or(region) !=
                                            ir::Region::active_dynamic)
                                        state->markers->window(preserves_spans);
                                }

                                return {};
                            }
                            if (!payload->is_object() || payload->size() != 1 ||
                                !payload->contains("output") || !payload->at("output").is_array())
                                return unsupported_request("responses replay envelope");
                            SemanticDraftCore replay{std::string(id)};
                            auto const* output = &payload->at("output");
                            for (auto item = output->cbegin(); item != output->cend(); ++item) {
                                auto emitted = *item;
                                clean_replay(config, state, &emitted);
                                // The raw Count/ordinary Compact schema preserves replay control
                                // fields. Semantic validation ignores only those protocol-owned
                                // controls, without accepting arbitrary unknown response fields.
                                std::optional<ir::Json> semantic;
                                if ((state->raw_auxiliary() || !owns_cache_affinity(config)) &&
                                    !state->compact_markers() &&
                                    (protocol_control_count(&emitted, "prompt_cache_breakpoint") ||
                                     protocol_control_count(&emitted, "cache_control"))) {
                                    semantic.emplace(emitted);
                                    strip_cache_envelope(config, &*semantic, true);
                                }
                                auto decoded = read_response_item(config, &replay,
                                                                  semantic ? &*semantic : &emitted,
                                                                  input->size(), false, false);
                                if (auto* error = std::get_if<DecodeIssue>(&decoded))
                                    return request_ir_failure(error->kind,
                                                              std::string(error->diagnostic));
                                if (auto error =
                                        push(config, state, transfer::move(emitted), {}, &*item))
                                    return error;
                            }
                            auto matched = replay.matches_result(parts);
                            if (auto* error = std::get_if<ir::Error>(&matched))
                                return request_ir_failure(error->kind,
                                                          std::string(error->diagnostic));
                            if (!std::get<0>(matched))
                                return unsupported_request("responses replay semantics");
                            if (state->lineage && !wire_replay->source_payload &&
                                first < state->lineage->items)
                                if (auto error = state->lineage->mark(std::string(id)))
                                    return error;

                            return {};
                        }))
                    return error;
                observe_marker(state, message, state->message_start, {});
                continue;
            }
            if (message.role == ir::Role::assistant) {
                auto text = message_text(message);
                if (!text.empty())
                    if (auto error =
                            push(config, state,
                                 {{"type", "message"},
                                  {"role", "assistant"},
                                  {"content", ir::Json::array({{{"type", "output_text"},
                                                                {"text", transfer::move(text)}}})}},
                                 {}, nullptr))
                        return error;
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                        auto arguments = argument_string(&call->arguments);
                        if (std::holds_alternative<Failure>(arguments))
                            return std::get<Failure>(transfer::move(arguments));
                        if (auto error =
                                push(config, state,
                                     {{"type", "function_call"},
                                      {"call_id", call->call_id},
                                      {"name", call->name},
                                      {"arguments", std::get<0>(transfer::move(arguments))}},
                                     {}, nullptr))
                            return error;
                    }
            } else if (message.role == ir::Role::tool) {
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                    auto const* result = &std::get<ir::ToolResult>(*part);
                    if (auto error =
                            push(config, state,
                                 {{"type", "function_call_output"},
                                  {"call_id", result->call_id},
                                  {"output", ir::Json::array({{{"type", "input_text"},
                                                               {"text", result->content}}})}},
                                 {}, nullptr))
                        return error;
                    // An explicit breakpoint on empty input_text can disable both reads and writes.
                    // Keep the output and close the call, but never anchor inside an unfinished batch.
                    if (result->content.empty())
                        last.reset();
                    else
                        last.emplace(MarkerPath{state->input.frozen_items + input->size() - 1,
                                                MarkerLane::output, 0});
                }
            } else if (message.role == ir::Role::system || message.role == ir::Role::developer) {
                auto text = message_text(message);
                if (!text.empty()) {
                    if (auto error = push(
                            config, state,
                            {{"role", message.role == ir::Role::system ? "system" : "developer"},
                             {"content", ir::Json::array({{{"type", "input_text"},
                                                           {"text", transfer::move(text)}}})}},
                            {}, nullptr))
                        return error;
                    last.emplace(MarkerPath{state->input.frozen_items + input->size() - 1,
                                            MarkerLane::content, 0});
                }
            } else {
                ir::Json content = ir::Json::array();
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                    if (auto* text = std::get_if<ir::Text>(&*part)) {
                        if (!text->text.empty())
                            content.push_back({{"type", "input_text"}, {"text", text->text}});
                    } else if (auto* image = std::get_if<ir::Image>(&*part))
                        content.push_back(response_image(lease::access::make_ro(*image)));
                    else
                        return unsupported_request("responses user content part");
                }
                if (auto error = message.read_effort(
                        ShapeStatus{}, [config, state, has_content = !content.empty()](
                                           ir::EffortUpdate const* marker) {
                            state->transferable = false;
                            return append_user_effort(config, state, marker, has_content);
                        }))
                    return error;
                if (!content.empty()) {
                    auto block = content.size() - 1;
                    if (auto error = push(config, state,
                                          {{"role", "user"}, {"content", transfer::move(content)}},
                                          {}, nullptr))
                        return error;
                    last.emplace(MarkerPath{state->input.frozen_items + input->size() - 1,
                                            MarkerLane::content, block});
                }
            }
            observe_marker(state, message, first, last);
        }
        return {};
    }
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
    static bool supports_contiguous_http(EndpointConfig const* config) noexcept {
        return stateful_generation(config) || plain_input(config);
    }
    static bool contiguous_main_prefix(ir::Request const* request) noexcept {
        return request->logical_scope_id == "pal:resident";
    }
    static bool owns_contiguous_prefix(ProjectionState const* state) noexcept {
        return bool(state->prefix_arena);
    }
    static ShapeStatus pack_committed_prefix(ProjectionState* state, WireStorage* storage) {
        auto* chunks = &state->input.frozen;
        // Suppressible preamble items remain individually droppable.
        if (state->frozen_preamble.size() > chunks->size())
            return invalid_shape_request("responses frozen preamble extent");
        const auto count = chunks->size() - state->frozen_preamble.size();
        if (!count)
            return {};
        auto result = pack_frozen_run(storage, &state->prefix_arena,
                                      std::span<http::UploadChunk const>(*chunks).first(count),
                                      wire_prefix_block_limit);
        if (std::holds_alternative<Failure>(result))
            return std::get<Failure>(transfer::move(result));
        auto* packed = &std::get<std::optional<PackedWireSuffix>>(result);
        if (!*packed)
            return {};
        if (state->markers)
            if (auto error = state->markers->pack_prefix(*chunks, (*packed)->first, count,
                                                         (*packed)->blocks))
                return error;
        commit_wire_suffix(&state->prefix_arena, chunks, count,
                           *std::exchange(*packed, std::nullopt));
        return {};
    }
#endif
    static ShapeStatus freeze_projection(ProjectionState* state, WireStorage* storage,
                                         [[maybe_unused]] bool committed_left) {
        if (state->lineage) {
            if (state->markers || state->omit_updates)
                return invalid_shape_request("socket lineage cannot freeze altered input");
            return state->lineage->freeze(&state->input, storage);
        }

        // Seal all L bytes, including the suppressible suffix. Each suffix item
        // owns its exact independent chunk (with its preceding comma), so an R
        // window can drop matching chunks without mutating or reencoding L.
        auto* wire = &state->input;
        auto frozen = state->frozen_preamble.size();
        if (frozen > state->suppressible || state->suppressible - frozen > wire->tail.size() ||
            wire->seam)
            return invalid_shape_request("responses frozen preamble extent");
        auto keep = state->suppressible - frozen;
        auto count = wire->tail.size() - keep;
        if (state->markers) {
            if (auto error = state->markers->freeze(&wire->frozen, &wire->frozen_items, &wire->tail,
                                                    0, count, storage, false))
                return error;
        } else if (auto error = freeze_array_values(&wire->frozen, &wire->frozen_items, &wire->tail,
                                                    count, storage))
            return error;
        for (std::size_t i = count; i < wire->tail.size(); ++i) {
            if (state->markers) {
                if (auto error = state->markers->freeze(&wire->frozen, &wire->frozen_items,
                                                        &wire->tail, i, 1, storage, true))
                    return error;
            } else {
                if (wire->frozen_items == std::numeric_limits<std::size_t>::max())
                    return invalid_shape_request("responses wire item count overflow");
                auto bytes = dump_wire(&wire->tail[i]);
                if (std::holds_alternative<Failure>(bytes))
                    return std::get<Failure>(transfer::move(bytes));
                auto encoded = std::get<0>(transfer::move(bytes));
                if (wire->frozen_items)
                    encoded.insert(encoded.begin(), ',');
                auto chunk = seal_bytes(storage, transfer::move(encoded));
                if (std::holds_alternative<Failure>(chunk))
                    return std::get<Failure>(transfer::move(chunk));
                wire->frozen.push_back(std::get<0>(transfer::move(chunk)));
                ++wire->frozen_items;
            }
            state->frozen_preamble.push_back(
                flux_foundry::make_lite_ptr<ir::Json const>(std::exchange(wire->tail[i], {})));
        }
        wire_json::replace(&wire->tail, ir::Json::array());
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
        if (committed_left && state->purpose == ProjectionPurpose::ordinary)
            if (auto error = pack_committed_prefix(state, storage))
                return error;
#endif
        if (state->diagnostics)
            if (auto error = state->diagnostics->freeze())
                return error;
        return {};
    }
    static auto projection_splices(ProjectionState state) {
        return state.take_splices();
    }
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const* config,
                                                    ir::Request const* request,
                                                    ProjectionState* state) {
        auto* input = &state->input.tail;
        state->placeholder = state->input.empty();
        if (state->placeholder) {
            input->push_back({{"role", "user"}, {"content", "Continue."}});
            if (state->lineage)
                if (auto error = state->lineage->step(&input->back()))
                    return *transfer::move(error);
        }
        ir::Json body = {{"model", config->model_id},
                         {"input", std::exchange(state->input.tail, {})},
                         {"max_output_tokens", request->policy.max_output_tokens}};
        if (!request->request_instructions.empty()) {
            if (!enabled(config, "instructions", false))
                return unsupported_request("responses request instructions policy");
            wire_json::put(&body, "instructions", request->request_instructions);
        }
        if (enabled(config, "send_store", true))
            wire_json::put(&body, "store", false);
        if (enabled(config, "send_include", true))
            wire_json::put(&body, "include", ir::Json::array({"reasoning.encrypted_content"}));
        if (request->policy.thinking_budget_tokens)
            return unsupported_request("responses thinking budget");
        if (allows_temperature(config, &request->policy, false))
            wire_json::put(&body, "temperature", *request->policy.temperature);
        if (request->policy.thinking_level) {
            auto effort = thinking_wire(*request->policy.thinking_level);
            if (std::holds_alternative<Failure>(effort))
                return std::get<Failure>(transfer::move(effort));
            auto value = std::get<0>(effort);
            ir::Json requested_effort = value;
            if (!declared(config, &requested_effort))
                return unsupported_request("responses thinking policy");
            if (value != "off")
                wire_json::put(&body, "reasoning", {{"effort", value}});
            else if (sampling_policy(config) == SamplingPolicy::requires_no_reasoning)
                wire_json::put(&body, "reasoning", {{"effort", "none"}});
        }
        if (request->policy.reasoning_context) {
            if (!enabled(config, "reasoning_context", false))
                return unsupported_request("responses reasoning context policy");
            switch (*request->policy.reasoning_context) {
            case ir::ReasoningContext::automatic:
                wire_json::put(&body["reasoning"], "context", "auto");
                break;
            case ir::ReasoningContext::current_turn:
                wire_json::put(&body["reasoning"], "context", "current_turn");
                break;
            case ir::ReasoningContext::all_turns:
                wire_json::put(&body["reasoning"], "context", "all_turns");
                break;
            default:
                return invalid_shape_request("invalid reasoning context");
            }
        }
        if (!ir::tool_definitions(&request->tools).empty()) {
            wire_json::put(&body, "tools", ir::Json::array());
            auto tools = ir::tool_definitions(&request->tools);
            for (auto tool = tools.begin(); tool != tools.end(); ++tool) {
                ir::Json definition = {{"type", "function"},
                                       {"name", tool->name},
                                       {"description", tool->description},
                                       {"parameters", tool->input_schema}};
                if (conditional_schema(&tool->input_schema))
                    wire_json::put(&definition, "strict", false);
                body["tools"].push_back(transfer::move(definition));
            }
            if (request->policy.tool_choice != "omit")
                wire_json::put(&body, "tool_choice", request->policy.tool_choice);
        }
        if (config->wire_policy) {
            auto adapted = (*config->wire_policy)->request_root(transfer::move(body));
            if (auto* error = std::get_if<ir::Error>(&adapted))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            return std::get<0>(transfer::move(adapted));
        }
        return body;
    }
    static ShapeResult<ir::Json> payload(EndpointConfig const* config, ir::Request const* request) {
        return compose_projection<ResponsesConverter>(config, request, false);
    }
    static ShapeStatus finalize_projection_generation(EndpointConfig const* config,
                                                      ir::Request const* request,
                                                      ProjectionState* state, ir::Json* payload,
                                                      EvidenceDraft* evidence) {
        if (auto error = apply_cache_affinity(config, request, payload))
            return error;
        if (!state->markers)
            return {};
        auto policy = state->markers->policy();
        if (!payload->contains("prompt_cache_key") ||
            (policy.gateway && (!payload->contains("session_id") ||
                                payload->at("session_id") != payload->at("prompt_cache_key"))) ||
            (!policy.gateway && payload->contains("session_id")))
            return invalid_shape_request("responses marker affinity mismatch");
        if (!policy.gateway || policy.mode == MarkerMode::explicit_tail)
            wire_json::put(
                payload, "prompt_cache_options",
                {{"mode", policy.mode == MarkerMode::explicit_tail ? "explicit" : "implicit"},
                 {"ttl", "30m"}});
        if (evidence) {
            auto receipt = state->markers->describe(
                payload, state->input.frozen_items,
                enabled(config, "instructions_are_suffix", false), state->placeholder);
            if (std::holds_alternative<Failure>(receipt))
                return std::get<Failure>(transfer::move(receipt));
            evidence->markers.emplace(std::get<0>(transfer::move(receipt)));
            if (!state->diagnostics)
                return invalid_shape_request("missing native wire diagnostics");
            auto description = state->diagnostics->finish(
                payload, state->input.frozen_items,
                enabled(config, "instructions_are_suffix", false), state->placeholder);
            if (std::holds_alternative<Failure>(description))
                return std::get<Failure>(transfer::move(description));
            evidence->wire_description.emplace(std::get<0>(transfer::move(description)));
        }
        return state->markers->apply(&payload->at("input"), &state->input.frozen,
                                     state->input.frozen_items);
    }
    static http::Request prepare_http(EndpointConfig const* config, ir::Json* body,
                                      bool streaming) {
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        if (streaming) {
            wire_json::put(body, "stream", true);
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", transfer::move(url), transfer::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    struct ComparisonBaseline {
        std::string response_id;
        ir::WireDescriptionRef wire;
        std::string key_hash;
    };
    struct GenerationState {
        std::optional<responses_keepalive::Carrier> carrier;
        std::uint64_t sequence = 0;
        // Diagnostic baseline: the most recent completed provider response id.
        std::optional<ComparisonBaseline> last;
    };
    struct GenerationAttempt {
        std::optional<responses_keepalive::Carrier> carrier;
        std::uint64_t capture = 0;
        bool diagnostics_enabled = false;
        std::optional<ir::Json> cache_report;
        std::optional<ir::WireDescriptionRef> wire;
        std::string key_hash;
    };
    static void configure_generation(GenerationAttempt* attempt, bool native_owned) noexcept {
        attempt->diagnostics_enabled = native_owned && prompt_cache_diagnostics_enabled();
    }
    static bool stateful_generation(EndpointConfig const* config) noexcept {
        return enabled(config, "response_keepalive", false);
    }
    static bool keepalive_current(GenerationState const* state,
                                  KeepaliveTicket const* ticket) noexcept {
        auto* marker = std::get_if<MarkerCarrierTicket>(ticket);
        return marker && state->carrier && state->carrier->ticket == *marker;
    }
    static ShapeResult<http::Request> prepare_keepalive(GenerationState const* state,
                                                        KeepaliveTicket const* ticket) {
        if (!keepalive_current(state, ticket))
            return failure(FailureKind::closed, Extent::not_submitted,
                           "Responses keepalive carrier retired");
        return state->carrier->heartbeat;
    }
    static void drop_keepalive(GenerationState* state, KeepaliveTicket const* ticket) noexcept {
        if (keepalive_current(state, ticket))
            state->carrier.reset();
    }
    static void discard_attempt(GenerationState*, GenerationAttempt* attempt) noexcept {
        attempt->carrier.reset();
    }
    static ShapeStatus join_attempt(GenerationState*, GenerationAttempt*) noexcept {
        return {};
    }
    static bool diagnostic_identifier(std::string_view value) noexcept {
        return !value.empty() && value.size() <= 256 &&
               value.find_first_not_of(
                   "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:/") ==
                   value.npos;
    }
    static void observe_headers(GenerationAttempt* attempt, std::span<const http::Header> headers) {
        if (!attempt->cache_report)
            return;
        for (auto field = headers.begin(); field != headers.end(); ++field) {
            if (field->name.size() != 12)
                continue;
            auto name = field->name;
            for (auto c = name.begin(); c != name.end(); ++c)
                if (*c >= 'A' && *c <= 'Z')
                    *c += 'a' - 'A';
            if (name == "x-request-id" && diagnostic_identifier(field->value))
                wire_json::put(&*attempt->cache_report, "request_id", field->value);
        }
    }
    static std::string diagnostic_hex(ir::WireHash hash) {
        constexpr char digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (auto byte : hash) {
            out += digits[byte >> 4];
            out += digits[byte & 15];
        }
        return out;
    }
    static void describe_cache_input(GenerationState const* owner, GenerationAttempt* attempt,
                                     EvidenceDraft const* evidence, std::size_t frozen) {
        auto* report = &*attempt->cache_report;
        wire_json::put(report, "request_id", nullptr);
        wire_json::put(report, "frozen_items", frozen);
        wire_json::put(report, "cache_key_hash", nullptr);
        wire_json::put(report, "cache_key_changed", nullptr);
        auto key = diagnostic_digest(evidence->markers->cache_key);
        if (auto* digest = std::get_if<ir::WireDigest>(&key)) {
            attempt->key_hash.assign(diagnostic_hex(digest->hash));
            wire_json::put(report, "cache_key_hash", attempt->key_hash);
            if (owner->last && !owner->last->key_hash.empty())
                wire_json::put(report, "cache_key_changed",
                               owner->last->key_hash != attempt->key_hash);
        }
        if (!evidence->wire_description || !*evidence->wire_description)
            return;
        attempt->wire.emplace(*evidence->wire_description);
        // Share frozen digest slices. Never retain input text or request headers.
        auto summary = (*attempt->wire)->summary();
        constexpr std::array components{"stable", "history", "dynamic", "unknown", "tools"};
        static_assert(components.size() == static_cast<size_t>(ir::WireComponent::count));
        for (std::size_t i = 0; i < components.size(); ++i)
            wire_json::put(&(*report)["component_hashes"], components[i],
                           diagnostic_hex(summary.components[i].hash));
        wire_json::put(&(*report)["component_hashes"], "parameters",
                       diagnostic_hex(summary.parameters));
        auto cmp = ir::compare_wire_descriptions(
            owner->last ? owner->last->wire : ir::WireDescriptionRef{}, *attempt->wire);
        constexpr std::array changes{"first_request",  "tools_changed",   "parameters_changed",
                                     "prefix_changed", "dynamic_changed", "history_appended",
                                     "unchanged"};
        wire_json::put(report, "wire_change", changes[static_cast<size_t>(cmp.reason)]);
        wire_json::put(report, "input_items", summary.count);
        wire_json::put(report, "common_input_items", nullptr);
        if (owner->last && owner->last->wire) {
            wire_json::put(report, "common_input_items",
                           cmp.first_different_item.value_or(summary.count));
            wire_json::put(report, "prefix_preserved", cmp.prefix_preserved);
            if (cmp.first_different_component)
                wire_json::put(report, "first_changed_component",
                               components[static_cast<size_t>(*cmp.first_different_component)]);
        }
    }
    static void observe_generation(EndpointConfig const* config, GenerationState* owner,
                                   GenerationAttempt* attempt, Observation const* result) {
        if (!attempt->cache_report)
            return;
        auto* completed = std::get_if<Completed>(result);
        auto* failed = std::get_if<Failure>(result);
        if (!completed && !failed)
            return;
        auto event = std::exchange(*attempt->cache_report, {});
        attempt->cache_report.reset();
        auto const* facts = &(completed ? completed->evidence : failed->evidence);
        wire_json::put(&event, "event", "prompt_cache_diagnostics");
        wire_json::put(&event, "endpoint", config->endpoint_id);
        wire_json::put(&event, "model", config->model_id);
        wire_json::put(&event, "status", completed ? "completed" : "failed");
        if (failed) {
            wire_json::put(&event, "failure_kind", static_cast<int>(failed->kind));
            if (failed->http_status)
                wire_json::put(&event, "http_status", *failed->http_status);
        }
        if (completed && completed->response)
            wire_json::put(&event, "finish_reason",
                           static_cast<int>(completed->response->finish_reason));
        if (facts->generation_id && diagnostic_identifier(*facts->generation_id))
            wire_json::put(&event, "response_id", *facts->generation_id);
        if (completed && completed->response && facts->generation_id &&
            diagnostic_identifier(*facts->generation_id) &&
            (completed->response->finish_reason == ir::Finish::stop ||
             completed->response->finish_reason == ir::Finish::tool_calls)) {
            owner->last.emplace(ComparisonBaseline{
                *facts->generation_id,
                std::exchange(attempt->wire, std::nullopt).value_or(ir::WireDescriptionRef{}),
                std::exchange(attempt->key_hash, {})});
        }
        auto const* usage = facts->usage                       ? &*facts->usage
                            : completed && completed->response ? &completed->response->usage
                                                               : nullptr;
        auto count = [usage, report = &event](char const* key, std::int64_t ir::Usage::* member) {
            wire_json::put(report, key, nullptr);
            if (usage &&
                std::ranges::find(usage->reported_fields, key) != usage->reported_fields.end())
                wire_json::put(report, key, usage->*member);
        };
        count("input_tokens", &ir::Usage::input_tokens);
        count("cached_input_tokens", &ir::Usage::cached_input_tokens);
        count("cache_write_input_tokens", &ir::Usage::cache_write_input_tokens);
        count("output_tokens", &ir::Usage::output_tokens);
        wire_json::put(&event, "raw_usage", ir::Json::object());
        if (usage)
            for (auto raw = usage->raw_counters.cbegin(); raw != usage->raw_counters.cend(); ++raw)
                std::visit([raw, report = &event["raw_usage"]](
                               auto n) { wire_json::put(report, raw->name, n); },
                           raw->value);
        wire_json::put(&event, "prompt_cache_diagnostics", nullptr);
        if (facts->cache_diagnostics) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto it = facts->cache_diagnostics->find(key);
                    it != facts->cache_diagnostics->end() && it->is_string() &&
                    diagnostic_identifier(it->get_ref<std::string const&>()))
                    wire_json::put(&safe, key, *it);
            for (auto key : {"comparison_reusable_tokens", "cache_missed_tokens"})
                if (auto it = facts->cache_diagnostics->find(key);
                    it != facts->cache_diagnostics->end())
                    wire_json::put(&safe, key, *it);
            wire_json::put(&event, "prompt_cache_diagnostics", transfer::move(safe));
        }
        std::fputs(("pal-diag " + event.dump() + "\n").c_str(), stderr);
    }
    static std::optional<KeepaliveTicket>
    accept_carrier(GenerationState* state, GenerationAttempt* attempt, bool authorized) noexcept {
        if (!authorized || !attempt->carrier || !attempt->capture ||
            attempt->capture != state->sequence)
            return {};
        state->carrier.emplace(*std::exchange(attempt->carrier, std::nullopt));
        return KeepaliveTicket(state->carrier->ticket);
    }
    struct HttpProjection {
        ProjectionDraft<ResponsesConverter> projected;
        ShapeResult<http::Request> prepare(EndpointConfig const* config, ir::Request const* request,
                                           bool streaming, WireStorage* storage,
                                           GenerationState* owner, GenerationAttempt* attempt,
                                           EvidenceDraft* evidence,
                                           std::optional<responses_keepalive::Carrier> claim) {
            auto* body = &projected.root;
            auto* state = &projected.state;
            if (auto error = finalize_projection_generation(config, request, state, body, evidence))
                return *transfer::move(error);
            if (attempt->diagnostics_enabled && evidence->markers && !evidence->markers->gateway) {
                auto points = ir::Json::array();
                for (auto point = evidence->markers->points.begin();
                     point != evidence->markers->points.end(); ++point)
                    points.push_back({{"item", point->item},
                                      {"lane", static_cast<int>(point->lane)},
                                      {"block", point->block},
                                      {"estimated_prefix_tokens", point->prefix_tokens},
                                      {"fingerprint", point->fingerprint},
                                      {"continuity_only", point->continuity_only}});
                attempt->cache_report.emplace(
                    ir::Json{{"comparison_response_id", nullptr},
                             {"marker_scan_stopped", state->markers->stopped()},
                             {"markers", transfer::move(points)}});
                describe_cache_input(owner, attempt, evidence, state->input.frozen_items);
                if (owner->last && !owner->last->response_id.empty()) {
                    wire_json::put(&body->at("prompt_cache_options"), "comparison_response_id",
                                   owner->last->response_id);
                    wire_json::put(&*attempt->cache_report, "comparison_response_id",
                                   owner->last->response_id);
                }
            }
            if (claim) {
                if (!evidence->markers)
                    return unsupported_request("Responses compact marker proof missing");
                if (auto error = responses_keepalive::compact_proof_error(&claim->markers,
                                                                          &*evidence->markers))
                    return unsupported_request(*transfer::move(error));
            }
            auto lower = prepare_http(config, body, streaming);
            bool offer = attempt->capture && evidence->markers &&
                         responses_keepalive::eligible(&*evidence->markers, body);
            if (offer) {
                if (!storage)
                    return unsupported_request("Responses keepalive requires sealed wire storage");
                auto splices = state->take_splices();
                auto pair = responses_keepalive::assemble(body, splices, storage);
                if (std::holds_alternative<Failure>(pair))
                    return std::get<Failure>(transfer::move(pair));
                auto manifests = std::get<0>(transfer::move(pair));
                auto heartbeat = prepare_http(config, body, false);
                heartbeat.chunk_body.emplace(std::exchange(manifests.heartbeat, {}));
                attempt->carrier.emplace(responses_keepalive::Carrier{
                    {attempt->capture}, transfer::move(heartbeat), *evidence->markers});
                lower.chunk_body.emplace(transfer::move(manifests).generation);
            } else if (request->has_prefix()) {
                if (!storage)
                    return invalid_shape_request("Responses frozen projection storage missing");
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
            return lower;
        }
    };
    static ShapeResult<http::Request>
    prepare_stateful(EndpointConfig const* config, ir::Request const* request,
                     std::optional<GenerationCacheScope> const* scope, GenerationContext context,
                     bool streaming, ProjectionCache<ResponsesConverter>* projection,
                     IoPort<WireStorage> storage, GenerationState* owner,
                     GenerationAttempt* attempt, EvidenceDraft* evidence) {
        std::optional<responses_keepalive::Carrier> claim;
        attempt->diagnostics_enabled =
            attempt->diagnostics_enabled && context.purpose == GenerationPurpose::conversation &&
            request->logical_scope_id == "pal:resident" && !(*scope && (*scope)->compact_claim);
        if (*scope && (*scope)->compact_claim) {
            if (!(*scope)->keepalive_requested || request->logical_scope_id != "pal:resident" ||
                !keepalive_current(owner, &*(*scope)->compact_claim))
                return failure(FailureKind::closed, Extent::not_submitted,
                               "Responses compact carrier retired");
            claim.emplace(*std::exchange(owner->carrier, std::nullopt));
        }
        if (*scope && (*scope)->keepalive_requested &&
            request->logical_scope_id == "pal:resident") {
            if (owner->sequence == std::numeric_limits<std::uint64_t>::max())
                return failure(FailureKind::unavailable);
            attempt->capture = ++owner->sequence;
            owner->carrier.reset();
        }
        auto finish =
            ProjectionFinish{transfer::move(claim),
                             [config, request, streaming, storage, owner, attempt, evidence](
                                 auto carrier, ProjectionDraft<ResponsesConverter> projected) {
                                 return HttpProjection{transfer::move(projected)}.prepare(
                                     config, request, streaming, storage.get(), owner, attempt,
                                     evidence, transfer::move(carrier));
                             }};
        if (request->has_prefix()) {
            if (!storage)
                return invalid_shape_request("Responses frozen projection storage missing");
            return projection->project<http::Request>(
                config, request, &*storage.get(),
                [config](ir::MessageRange batch) {
                    return validate_messages(config, ir::MessageRange(batch), features);
                },
                false, ProjectionUse::encode, transfer::move(finish), ProjectionPurpose::ordinary,
                context.purpose == GenerationPurpose::conversation);
        }
        ProjectionDraft<ResponsesConverter> draft{
            projection_state(request, false, ProjectionPurpose::ordinary)};
        if (auto error = draft.populate(config, request))
            return *transfer::move(error);
        return finish(transfer::move(draft));
    }
    static Observation decode_keepalive(EndpointConfig const* config, ir::Json value) {
        auto result = ResponsesDecoder::decode(config, transfer::move(value), "keepalive");
        if (auto* completed = std::get_if<Completed>(&result); completed && completed->response) {
            // A heartbeat has no semantic response receipt. Transfer the exact
            // usage snapshot that ordinary completion keeps on ResponseRef.
            completed->evidence.usage.emplace(completed->response->usage);
            if (completed->response->finish_reason != ir::Finish::error &&
                completed->response->message.state == ir::State::complete)
                return KeepaliveCompleted{std::get<Completed>(transfer::move(result)).evidence};
            auto error = invalid_shape_response("invalid Responses keepalive completion");
            return reported_failure(transfer::move(error),
                                    std::get<Completed>(transfer::move(result)).evidence);
        }
        if (std::holds_alternative<Failure>(result))
            return result;
        return invalid_shape_response("invalid Responses keepalive response");
    }
    struct SocketProjection {
        ProjectionDraft<ResponsesConverter> projected;
        EvidenceDraft evidence{};
        std::uint32_t timeout_ms;
        ShapeResult<std::pair<ws::Send, std::uint64_t>>
        render(WireStorage* storage, std::span<WireSplice const> splices) const {
            auto manifest = assemble_wire(&projected.root, splices, storage);
            if (std::holds_alternative<Failure>(manifest))
                return std::get<Failure>(transfer::move(manifest));
            auto body = std::get<0>(transfer::move(manifest));
            std::uint64_t size = 0;
            for (auto chunk = body.chunks.cbegin(); chunk != body.chunks.cend(); ++chunk) {
                if (!*chunk ||
                    chunk->bytes().size() > std::numeric_limits<std::uint64_t>::max() - size)
                    return invalid_shape_request("invalid socket wire extent");
                size += chunk->bytes().size();
            }
            if (!size)
                return invalid_shape_request("empty socket wire");
            return std::pair{
                ws::Send{{ws::MessageKind::text, {}}, timeout_ms, transfer::move(body)}, size};
        }

        ShapeResult<PreparedSocketGeneration>
        prepare(EndpointConfig const* config, ir::Request const* request, WireStorage* storage,
                std::string url,
                std::optional<lease::access::shared_access<ContinuationPolicy const>> policy,
                GenerationContext context) {
            auto* root = &projected.root;
            auto* state = &projected.state;
            if (auto error =
                    finalize_projection_generation(config, request, state, root, &evidence))
                return *transfer::move(error);
            for (auto field : {"stream", "background", "previous_response_id"})
                root->erase(field);
            wire_json::put(root, "type", "response.create");
            std::optional<SocketParentAttempt> attempt;
            std::optional<ParentChoice> chosen;
            std::optional<WireParentPoint> point;
            auto frozen_items = state->input.frozen_items;
            if (policy) {
                if (!state->lineage ||
                    state->lineage->items != frozen_items + root->at("input").size())
                    return invalid_shape_request("socket lineage projection extent");
                auto* lineage = &*state->lineage;
                bool suffix_instructions = enabled(config, "instructions_are_suffix", false);
                auto digest =
                    WireParentRoot{
                        ir::Json::array({config->model_id, suffix_instructions, ir::Json{},
                                         suffix_instructions || !root->contains("instructions")
                                             ? ir::Json{}
                                             : root->at("instructions"),
                                         root->contains("tools") ? root->at("tools") : ir::Json{}})}
                        .digest();
                if (std::holds_alternative<Failure>(digest))
                    return std::get<Failure>(transfer::move(digest));
                attempt.emplace();
                auto checkpoint = lineage->input.checkpoint();
                if (!checkpoint)
                    return cache_digest_refused();
                attempt->input.emplace(*transfer::move(checkpoint));
                attempt->items = lineage->items;
                attempt->scope.assign(request->logical_scope_id.empty()
                                          ? std::exchange(context.legacy_scope, {})
                                          : request->logical_scope_id);
                attempt->remember = context.purpose == GenerationPurpose::conversation;
                attempt->root.assign(std::get<0>(transfer::move(digest)));
                ParentQuery query{attempt->scope, attempt->root, attempt->items, {}};
                for (auto id : (*policy)->known(attempt->scope))
                    if (auto candidate = lineage->find(transfer::move(id)))
                        query.candidates.push_back((*transfer::move(candidate)).coordinate);
                if (auto candidate = (*policy)->choose(transfer::move(query))) {
                    chosen.emplace(*transfer::move(candidate));
                    if (auto match = lineage->find(chosen->coordinate.message_id))
                        point.emplace(*transfer::move(match));
                    if (!point || point->coordinate.items != chosen->coordinate.items ||
                        point->coordinate.digest != chosen->coordinate.digest ||
                        !point->coordinate.items || point->coordinate.items >= lineage->items ||
                        chosen->provider_id.empty())
                        return invalid_shape_request("socket model returned unproved parent");
                }
            }
            auto splices = state->take_splices();
            auto full = render(storage, splices);
            if (std::holds_alternative<Failure>(full))
                return std::get<Failure>(transfer::move(full));
            auto full_wire = std::get<0>(transfer::move(full));
            if (chosen) {
                auto suffix = [point = &*point, frozen_items,
                               root](auto prefix) -> ShapeResult<std::vector<http::UploadChunk>> {
                    if (point->coordinate.items < frozen_items) {
                        if (!point->cut)
                            return invalid_shape_request("socket frozen parent coordinate missing");
                        return wire_parent_suffix(transfer::move(prefix), *point->cut);
                    }
                    auto skip = point->coordinate.items - frozen_items;
                    auto* tail = &root->at("input");
                    if (skip > tail->size())
                        return invalid_shape_request("socket active parent coordinate missing");
                    tail->erase(tail->begin(), tail->begin() + static_cast<std::ptrdiff_t>(skip));
                    return std::vector<http::UploadChunk>{};
                }(std::exchange(splices[0].prefix, {}));
                if (std::holds_alternative<Failure>(suffix))
                    return std::get<Failure>(transfer::move(suffix));
                wire_json::put(root, "previous_response_id", chosen->provider_id);
                std::array delta_splices{WireSplice{
                    "input", SpliceKind::array, std::get<0>(transfer::move(suffix)), {}, {}}};
                auto delta = render(storage, delta_splices);
                if (std::holds_alternative<Failure>(delta))
                    return std::get<Failure>(transfer::move(delta));
                auto selected = std::get<0>(transfer::move(delta));
                attempt->suffix.emplace(PreparedParentWire{std::exchange(chosen->provider_id, {}),
                                                           std::exchange(selected.first, {}),
                                                           selected.second});
            }
            ws::Connect connection;
            connection.url.assign(url);
            connection.headers.assign(config->headers.begin(), config->headers.end());
            connection.timeout_ms = std::min<std::uint32_t>(timeout_ms, 10000);
            return PreparedSocketGeneration{
                transfer::move(connection), std::exchange(full_wire.first, {}),
                full_wire.second,           evidence.finish(),
                transfer::move(attempt),    {}};
        }
    };
    static ShapeResult<PreparedSocketGeneration>
    prepare_socket(EndpointConfig const* config, ir::Request const* request,
                   std::uint32_t timeout_ms, ProjectionCache<ResponsesConverter>* cache,
                   WireStorage* storage,
                   std::optional<lease::access::shared_access<ContinuationPolicy const>> policy,
                   GenerationContext context) {
        auto url = trim_slash(config->base_url);
        if (url.starts_with("https://"))
            url.replace(0, 5, "wss");
        else if (url.starts_with("http://"))
            url.replace(0, 4, "ws");
        else if (!url.starts_with("ws://") && !url.starts_with("wss://"))
            return invalid_shape_request("invalid WebSocket endpoint scheme");
        auto authority = url.find("://") + 3;
        auto path = url.find('/', authority);
        auto host =
            url.substr(authority, path == std::string::npos ? std::string::npos : path - authority);
        if (host.empty() || host.find('@') != std::string::npos ||
            url.find_first_of("?#") != std::string::npos)
            return invalid_shape_request("invalid WebSocket endpoint authority");
        if (!url.ends_with("/responses"))
            url += "/responses";
        struct SocketInputs {
            std::string url;
            std::optional<lease::access::shared_access<ContinuationPolicy const>> policy;
            GenerationContext context;
        };
        auto finish = ProjectionFinish{
            SocketInputs{transfer::move(url), transfer::move(policy), transfer::move(context)},
            [config, request, storage, timeout_ms](SocketInputs inputs,
                                                   ProjectionDraft<ResponsesConverter> projected) {
                return SocketProjection{transfer::move(projected), {}, timeout_ms}.prepare(
                    config, request, storage, std::exchange(inputs.url, {}),
                    std::exchange(inputs.policy, std::nullopt), std::exchange(inputs.context, {}));
            }};
        if (request->has_prefix())
            return cache->template project<PreparedSocketGeneration>(
                config, request, storage,
                [config](ir::MessageRange batch) {
                    return validate_messages(config, ir::MessageRange(batch), features);
                },
                false, ProjectionUse::encode, transfer::move(finish), ProjectionPurpose::ordinary,
                false);
        ProjectionDraft<ResponsesConverter> draft{
            projection_state(request, false, ProjectionPurpose::ordinary)};
        if (auto error = draft.populate(config, request))
            return *transfer::move(error);
        return finish(transfer::move(draft));
    }
    static std::optional<ParentRejection> socket_parent_rejection(std::string_view bytes,
                                                                  std::string parent) {
        // Use the shape DFA to identify an error envelope; only that cold
        // path needs its complete provider error detail for model classification.
        auto event = responses_wire::parse(bytes);
        auto* typed = std::get_if<responses_wire::Event>(&event);
        if (!typed || typed->kind != responses_wire::Kind::error)
            return {};
        auto parsed = ir::parse_json(bytes);
        auto* root = std::get_if<ir::Json>(&parsed);
        if (!root || !root->is_object() || !root->contains("type") || root->at("type") != "error")
            return {};
        auto detail = root->find("error");
        auto const* error = &(detail != root->end() && detail->is_object() ? *detail : *root);
        auto code = error->find("code");
        if (code == error->end() || !code->is_string())
            return {};
        auto message = error->find("message");
        return ParentRejection{0, transfer::move(parent), code->get<std::string>(),
                               message != error->end() && message->is_string()
                                   ? message->get<std::string>()
                                   : std::string{}};
    }
    static bool socket_parent_terminal(bool output_proven, Completed const* completed) {
        if (!output_proven || !completed->response || completed->replay != ReplayProof::exact)
            return false;
        auto const* replay = &completed->response->message.replay;
        return *replay && !(*replay)->source_payload && (*replay)->payload.contains("output") &&
               (*replay)->payload.at("output").is_array() &&
               !(*replay)->payload.at("output").empty();
    }
    static ShapeStatus
    remember_socket_parent(lease::access::exclusive_access<ContinuationPolicy> access,
                           SocketParentAttempt attempt, Completed const* completed) {
        if (!attempt.remember || !attempt.input || !attempt.items || attempt.scope.empty() ||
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
        auto output = (*replay)->payload.find("output");
        if (output == (*replay)->payload.end() || !output->is_array() || output->empty())
            return {};
        if (output->size() > std::numeric_limits<std::size_t>::max() - attempt.items)
            return invalid_shape_request("socket accepted parent extent");
        WireInputLineage accepted{
            CacheDigest(*std::exchange(attempt.input, {})), attempt.items, {}, {}};
        for (auto item = (*output).cbegin(); item != (*output).cend(); ++item)
            if (auto error = accepted.step(&*item))
                return error;
        auto hex = accepted.input.hex();
        if (std::holds_alternative<Failure>(hex))
            return std::get<Failure>(transfer::move(hex));
        ParentRecord record{
            std::exchange(attempt.scope, {}),
            std::exchange(attempt.root, {}),
            response->provider_generation_id,
            {response->message.message_id, accepted.items, std::get<0>(transfer::move(hex))}};
        if (!access->remember(transfer::move(record)))
            return invalid_shape_request("socket accepted parent refused");
        return {};
    }
    static ShapeResult<http::Request> encode(EndpointConfig const* config,
                                             ir::Request const* request, bool streaming,
                                             EvidenceDraft* evidence) {
        auto body_result = compose_projection_with<ResponsesConverter>(
            config, request, false,
            [config, request, evidence](ProjectionState* state, ir::Json* body) {
                return finalize_projection_generation(config, request, state, body, evidence);
            },
            ProjectionPurpose::ordinary);
        if (std::holds_alternative<Failure>(body_result))
            return std::get<Failure>(transfer::move(body_result));
        return ProjectedBody{std::get<0>(transfer::move(body_result))}.post(
            [config, streaming](ir::Json* body) -> ShapeResult<http::Request> {
                return prepare_http(config, body, streaming);
            });
    }
    static ir::Json compact_source(ir::Json* body) {
        ir::Json projected = {{"model", body->at("model")},
                              {"input", std::exchange(body->at("input"), {})}};
        if (body->contains("tools"))
            wire_json::put(&projected, "tools", std::exchange(body->at("tools"), {}));
        return projected;
    }
    static ShapeResult<http::Request> prepare_count_http(EndpointConfig const* config,
                                                         ir::Json* body, CountMode mode) {
        if (mode != CountMode::generation && mode != CountMode::compact_source)
            return invalid_shape_request("invalid responses count mode");
        auto projected = compact_source(body);
        if (mode == CountMode::generation)
            for (auto key : {"tool_choice", "reasoning", "instructions"})
                if (body->contains(key))
                    wire_json::put(&projected, key, std::exchange(body->at(key), {}));
        wire_json::replace(body, transfer::move(projected));
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        url += "/input_tokens";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        return http::Request{"POST", transfer::move(url), transfer::move(headers), std::nullopt};
    }
    static ShapeStatus finalize_compact_payload(EndpointConfig const* config,
                                                ir::Request const* request, ProjectionState* state,
                                                ir::Json* body) {
        wire_json::replace(body, compact_source(body));
        if (!state->compact_markers()) {
            if (auto error = apply_cache_affinity(config, request, body))
                return error;
            body->erase("session_id");
            return {};
        }
        auto option = config->model_options.find("compact_cache_marker_policy");
        if (option == config->model_options.end() || !compact_marker_option(&*option) ||
            !state->markers)
            return invalid_shape_request("missing responses compact marker projection");
        if (auto error =
                append_cache_affinity(config, request, body, CacheAffinityKind::key,
                                      option->at("profile").get_ref<std::string const&>(),
                                      option->at("empty_scope").get_ref<std::string const&>()))
            return error;
        wire_json::put(body, "prompt_cache_options", {{"mode", "explicit"}, {"ttl", "30m"}});
        if (auto error = state->markers->apply(&body->at("input"), &state->input.frozen,
                                               state->input.frozen_items))
            return error;
        state->compact_wire_markers = state->markers->selected_count();
        return {};
    }
    static http::Request compact_http(EndpointConfig const* config) {
        auto url = trim_slash(config->base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        url += "/compact";
        auto headers = config->headers;
        headers.push_back({"Content-Type", "application/json"});
        return http::Request{"POST", transfer::move(url), transfer::move(headers), std::nullopt};
    }
    static ShapeResult<http::Request> prepare_compact_http(EndpointConfig const* config,
                                                           ir::Request const* request,
                                                           ProjectionState* state, ir::Json* body,
                                                           std::uint64_t* marker_count) {
        if (auto error = finalize_compact_payload(config, request, state, body))
            return *transfer::move(error);
        if (marker_count)
            *marker_count = state->compact_wire_markers;
        return compact_http(config);
    }
    template <class Prepare>
    static ShapeResult<http::Request> encode_auxiliary(EndpointConfig const* config,
                                                       ir::Request const* request, Prepare prepare,
                                                       bool omit_updates) {
        auto value = compose_projection_with<ResponsesConverter>(
            config, request, omit_updates, [](auto*, auto*) -> ShapeStatus { return {}; },
            count_projection_purpose(config));
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        return ProjectedBody{std::get<0>(transfer::move(value))}.post(transfer::move(prepare));
    }
    static ShapeResult<http::Request> encode_count(EndpointConfig const* config,
                                                   ir::Request const* request, CountMode mode) {
        return encode_auxiliary(
            config, request,
            [config, mode](ir::Json* body) { return prepare_count_http(config, body, mode); },
            mode == CountMode::compact_source);
    }
    static ShapeResult<http::Request> encode_compact(EndpointConfig const* config,
                                                     ir::Request const* request,
                                                     std::uint64_t* marker_count) {
        auto value = compose_projection_with<ResponsesConverter>(
            config, request, true,
            [config, request, marker_count](ProjectionState* state, ir::Json* body) -> ShapeStatus {
                if (auto error = finalize_compact_payload(config, request, state, body))
                    return error;
                if (marker_count)
                    *marker_count = state->compact_wire_markers;
                return {};
            },
            compact_projection_purpose(config));
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        auto encoded = ProjectedBody{std::get<0>(transfer::move(value))}.encode();
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        auto result = compact_http(config);
        result.body.emplace(std::get<0>(transfer::move(encoded)));
        return result;
    }
    static ShapeResult<http::Request> encode_compact(EndpointConfig const* config,
                                                     ir::Request const* request) {
        return encode_compact(config, request, nullptr);
    }
    static DescribeCompactResult describe_compact(EndpointConfig const* config,
                                                  ir::Request const* request) {
        auto projected = compose_projection_with<ResponsesConverter>(
            config, request, false, [](auto*, auto*) -> ShapeStatus { return {}; },
            count_projection_purpose(config));
        if (std::holds_alternative<Failure>(projected))
            return std::get<Failure>(transfer::move(projected));
        EffortEvidence effort;
        if (request->policy.thinking_level) {
            auto const* input = &std::get<0>(projected).at("input");
            for (auto item = input->cbegin(); item != input->cend(); ++item)
                if (configuration_update(&*item))
                    effort.observe(config, &*item);
        }
        return compact_evidence(request, transfer::move(effort));
    }
    static DescribeCompactResult compact_evidence(ir::Request const* request,
                                                  EffortEvidence effort) {
        if (effort.invalid)
            return invalid_shape_request("invalid compact effort evidence");
        struct Preamble {
            CompactionEvidence evidence;
            bool has_preamble = false, leading = true;
            void visit(ir::MessageRange segment) {
                for (auto message : segment) {
                    if (message.role != ir::Role::system && message.role != ir::Role::developer) {
                        leading = false;
                        break;
                    }
                    has_preamble = true;
                    auto text = message_text(message);
                    if (!text.empty())
                        evidence.covered_prefix.push_back(
                            {{"role", message.role == ir::Role::system ? "system" : "developer"},
                             {"content", ir::Json::array({{{"type", "input_text"},
                                                           {"text", transfer::move(text)}}})}});
                }
            }
        } preamble;
        for (auto batch : transfer::Drain{left_segments(request->left)}) {
            if (!preamble.leading)
                break;
            preamble.visit(ir::MessageRange(batch));
        }
        if (request->frozen_input)
            for (auto slice : request->frozen_input->slices()) {
                if (!preamble.leading)
                    break;
                preamble.visit(slice.messages());
            }
        if (request->active_input)
            for (auto slice : request->active_input->slices()) {
                if (!preamble.leading)
                    break;
                preamble.visit(slice.messages());
            }
        if (preamble.leading)
            preamble.visit(ir::MessageRange(request->messages));
        if (preamble.has_preamble && preamble.evidence.covered_prefix.empty())
            preamble.evidence.covered_prefix.push_back(
                {{"role", "user"}, {"content", "Continue."}});
        auto evidence = transfer::move(preamble).evidence;
        if (auto error = validate_wire_json(&evidence.covered_prefix))
            return request_ir_failure(error->kind, std::string(error->diagnostic));
        if (effort.last)
            evidence.effective_effort.emplace(*transfer::move(effort).last);
        return evidence;
    }
    static DescribeCompactResult describe_projection(ir::Request const* request,
                                                     ProjectionState const* state) {
        return compact_evidence(request, state->effort);
    }
    static void report_compact_failure(Failure const* error, std::optional<unsigned> status,
                                       http::ReceivedFraming framing, std::size_t bytes) noexcept {
        // Only locally defined categories are loggable. Never copy the body or a provider diagnostic.
        if (error->kind != FailureKind::protocol)
            return;
        auto reason = framing == http::ReceivedFraming::sse                    ? "unexpected_sse"
                      : error->diagnostic == "invalid compact response object" ? "envelope"
                      : error->diagnostic == "invalid opaque compact output"   ? "output"
                      : error->diagnostic == "invalid compact usage"           ? "usage"
                      : error->ir_error                                        ? "json"
                                                                               : "protocol";
        ir::Json event{{"event", "compact_protocol_failed"},
                       {"http_status", status.value_or(0)},
                       {"reason", reason},
                       {"body_bytes", bytes},
                       {"ir_error", error->ir_error ? static_cast<int>(*error->ir_error) : -1}};
        std::fputs(("pal-diag " + event.dump() + "\n").c_str(), stderr);
    }
    static CompactResult decode_compact(ir::Json value) noexcept {
        if (!value.is_object())
            return invalid_shape_response("invalid compact response object");
        if (present(&value, "error") ||
            (present(&value, "status") && value.at("status") == "failed"))
            return provider_failure(transfer::move(value));
        if (!value.contains("output") || !opaque_output(&value.at("output")))
            return invalid_shape_response("invalid opaque compact output");
        if (present(&value, "usage") && !value.at("usage").is_object())
            return invalid_shape_response("invalid compact usage");
        bool usage_reported = present(&value, "usage");
        auto usage = usage_reported ? std::exchange(value.at("usage"), {}) : ir::Json::object();
        ir::Json diagnostics = ir::Json::object();
        for (auto key : {"id", "model", "provider", "service_tier"})
            if (auto field = value.find(key); field != value.end() && field->is_string())
                wire_json::put(&diagnostics, key, *field);
        if (auto reasoning = value.find("reasoning");
            reasoning != value.end() && reasoning->is_object()) {
            if (auto mode = reasoning->find("context");
                mode != reasoning->end() && mode->is_string())
                wire_json::put(&diagnostics, "reasoning_context", *mode);
        }
        if (auto transforms = value.find("input_transformations");
            transforms != value.end() && transforms->is_array()) {
            auto safe = ir::Json::array();
            for (auto item = (*transforms).cbegin(); item != (*transforms).cend(); ++item) {
                if (!item->is_object())
                    continue;
                auto fields = ir::Json::object();
                for (auto key : {"id", "action", "reason", "type"})
                    if (auto field = item->find(key); field != item->end() && field->is_string())
                        wire_json::put(&fields, key, *field);
                safe.push_back(transfer::move(fields));
            }
            wire_json::put(&diagnostics, "input_transformations", transfer::move(safe));
        }
        auto reasoning_ids = ir::Json::array();
        auto const* output = &value.at("output");
        for (auto item = output->cbegin(); item != output->cend(); ++item)
            if (item->contains("type") && item->at("type") == "reasoning" && item->contains("id") &&
                item->at("id").is_string())
                reasoning_ids.push_back(item->at("id"));
        wire_json::put(&diagnostics, "output_reasoning_ids", transfer::move(reasoning_ids));
        ResponsesUsage normalized;
        if (usage_reported)
            normalized.observe(lease::access::make_ro(std::as_const(usage)), true);
        return CompactionProposal{std::exchange(value.at("output"), {}), transfer::move(usage),
                                  transfer::move(diagnostics), normalized.snapshot()};
    }
    static CountResult decode_count(ir::Json value) noexcept {
        return decode_count_value(transfer::move(value), "input_tokens");
    }
    using StreamDecoder = ResponsesDecoder;
    static Observation decode(EndpointConfig const* config, ir::Json value, std::string id) {
        return StreamDecoder::decode(config, transfer::move(value), transfer::move(id));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const*
pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{
        module_abi, sizeof(ModuleV1), ResponsesConverter::shape,
        [](EndpointConfig config, IoPorts io) noexcept -> Service* {
            if (config.generation_transport == GenerationTransport::websocket)
                return create_socket_service<ResponsesConverter>(
                    pal::native_v1::transfer::move(config), pal::native_v1::transfer::move(io));
            return create_service<ResponsesConverter>(pal::native_v1::transfer::move(config),
                                                      pal::native_v1::transfer::move(io));
        },
        destroy_service};
    return &descriptor;
}

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const*
pal_model_replay_repair_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ReplayRepairV1 descriptor{
        replay_repair_abi, sizeof(ReplayRepairV1), ResponsesConverter::shape,
        [](pal::native_v1::ir::Replay source,
           std::vector<std::string> ids) noexcept -> ReplayRepairResult {
            if (source.shape.value != ResponsesConverter::shape)
                return {};
            return repair::sequence(pal::native_v1::transfer::move(source), ids, "output",
                                    "function_call", "call_id", true);
        }};
    return &descriptor;
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_closed_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::ResponsesConverter,
                                      closed_receipt::Layout::responses>();
}

extern "C"
    __attribute__((visibility("default"))) pal::native_v1::model::closed_receipt::Image const*
    pal_model_round_receipt_v1() noexcept {
    using namespace pal::native_v1::model;
    return closed_receipt::descriptor<shapes::ResponsesConverter, closed_receipt::Layout::responses,
                                      true>();
}
