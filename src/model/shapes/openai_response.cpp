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
    static bool conditional_schema(ir::Json const& schema) {
        if (!schema.is_object())
            return false;
        if (schema.contains("if") || schema.contains("then") || schema.contains("else"))
            return true;
        for (auto it = schema.begin(); it != schema.end(); ++it) {
            auto const& key = it.key();
            auto const& value = *it;
            if (key == "properties" || key == "patternProperties" || key == "$defs" ||
                key == "definitions" || key == "dependentSchemas" || key == "dependencies") {
                if (value.is_object())
                    for (auto const& child : value)
                        if (conditional_schema(child))
                            return true;
            } else if (key == "items" || key == "additionalItems" ||
                       key == "additionalProperties" || key == "unevaluatedProperties" ||
                       key == "unevaluatedItems" || key == "contains" || key == "propertyNames" ||
                       key == "not" || key == "contentSchema" || key == "allOf" || key == "anyOf" ||
                       key == "oneOf" || key == "prefixItems") {
                if (value.is_array()) {
                    for (auto const& child : value)
                        if (conditional_schema(child))
                            return true;
                } else if (conditional_schema(value))
                    return true;
            }
        }
        return false;
    }
    static bool known_effort(ir::Json const& value) {
        return value == "off" || value == "minimal" || value == "low" || value == "medium" ||
               value == "high" || value == "xhigh" || value == "max";
    }
    static bool compact_marker_option(ir::Json const& value) noexcept {
        return value.is_object() && value.size() == 3 && value.contains("lookup_limit") &&
               value.at("lookup_limit").is_number_integer() &&
               (value.at("lookup_limit") == 4 || value.at("lookup_limit") == 52) &&
               value.contains("profile") && value.at("profile").is_string() &&
               value.contains("empty_scope") && value.at("empty_scope").is_string() &&
               !value.at("empty_scope").get_ref<std::string const&>().empty();
    }
    static ProjectionPurpose count_projection_purpose(EndpointConfig const& config) noexcept {
        return config.model_options.contains("cache_marker_policy")
                   ? ProjectionPurpose::raw_marker_auxiliary
                   : ProjectionPurpose::ordinary;
    }
    static ProjectionPurpose compact_projection_purpose(EndpointConfig const& config) noexcept {
        return config.model_options.contains("compact_cache_marker_policy")
                   ? ProjectionPurpose::compact_markers
                   : count_projection_purpose(config);
    }
    static bool validate_model_option(std::string_view key, ir::Json const& value) {
        if (key == "response_keepalive")
            return value.is_boolean();
        if (key == "cache_affinity")
            return cache_affinity_option(value);
        if (key == "cache_marker_policy")
            return parse_marker_policy(value).has_value();
        if (key == "compact_cache_marker_policy")
            return compact_marker_option(value);
        if (key == "vision" || key == "instructions_are_suffix")
            return value.is_boolean();
        if (key == "effort_updates" || key == "instructions" || key == "reasoning_context" ||
            key == "send_store" || key == "send_include" || key == "send_temperature")
            return value.is_boolean();
        if (key == "sampling_policy")
            return value == "unsupported" || value == "requires_no_reasoning" ||
                   value == "standard";
        if (key == "thinking_levels") {
            if (!value.is_array())
                return false;
            return std::all_of(value.begin(), value.end(), known_effort);
        }
        if (key == "native_origin") {
            if (!value.is_string())
                return false;
            auto const& origin = value.get_ref<std::string const&>();
            return origin.size() == 64 &&
                   origin.find_first_not_of("0123456789abcdef") == origin.npos;
        }
        return false;
    }
    static bool enabled(EndpointConfig const& config, char const* key, bool fallback = false) {
        auto it = config.model_options.find(key);
        return it == config.model_options.end() ? fallback : it->is_boolean() && it->get<bool>();
    }
    // Opt-in diagnostic: never enabled unless the resident environment asks
    // for it, and only ever asks the provider to explain cache reuse.
    static bool prompt_cache_diagnostics_enabled() noexcept {
        auto const* value = std::getenv("PAL_PROMPT_CACHE_DIAGNOSTICS");
        return value && std::string_view(value) == "1";
    }
    static bool declared(EndpointConfig const& config, ir::Json const& value) {
        auto it = config.model_options.find("thinking_levels");
        return known_effort(value) && (it == config.model_options.end() ||
                                       std::find(it->begin(), it->end(), value) != it->end());
    }
    static bool logical_preamble(ir::Json const& item) {
        if (!item.is_object() || item.size() != 2 || !item.contains("role") ||
            !item.contains("content"))
            return false;
        auto const& role = item.at("role");
        auto const& blocks = item.at("content");
        // The compatibility encoder's all-empty preamble uses this sentinel.
        if (role == "user" && blocks == "Continue.")
            return true;
        return (role == "system" || role == "developer") && blocks.is_array() &&
               blocks.size() == 1 && blocks[0].is_object() && blocks[0].size() == 2 &&
               blocks[0].contains("type") && blocks[0].at("type") == "input_text" &&
               blocks[0].contains("text") && blocks[0].at("text").is_string();
    }
    static bool opaque_output(ir::Json const& output) {
        if (!output.is_array() || output.empty())
            return false;
        bool encrypted = false;
        for (auto const& item : output) {
            if (!item.is_object())
                return false;
            if (item.contains("type") && item.at("type") == "compaction") {
                if (!present(item, "encrypted_content") ||
                    !item.at("encrypted_content").is_string() ||
                    blank(item.at("encrypted_content").get_ref<std::string const&>()))
                    return false;
                encrypted = true;
            }
        }
        return encrypted;
    }
    static bool configuration_update(ir::Json const& item) {
        return item.is_object() && item.contains("type") &&
               item.at("type") == "configuration_update";
    }
    struct EffortEvidence {
        std::optional<std::string> last;
        bool invalid = false;
        void observe(EndpointConfig const& config, ir::Json const& item) {
            auto reasoning = item.find("reasoning");
            if (reasoning == item.end() || !reasoning->is_object())
                return;
            auto effort = reasoning->find("effort");
            if (effort == reasoning->end() || effort->is_null() || *effort == "")
                return;
            if (!declared(config, *effort))
                invalid = true;
            else
                last = effort->get<std::string>();
        }
    };
    struct ProjectionState {
        WireArray input;
        std::optional<WireInputLineage> lineage;
        std::optional<ir::Thinking> thinking;
        bool omit_updates = false;
        EffortEvidence effort;
        std::size_t suppressible = 0;
        // These are immutable semantic comparison pins shared by the cached
        // L and its request-local derived projection. The corresponding sealed
        // wire chunks are independently droppable from the *local* manifest.
        std::vector<std::shared_ptr<ir::Json const>> frozen_preamble;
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
    static bool plain_input(EndpointConfig const& config) noexcept {
        return !config.wire_policy && !config.continuation && owns_cache_affinity(config) &&
               !config.model_options.contains("cache_marker_policy") &&
               config.generation_transport == GenerationTransport::http;
    }
    static std::size_t adopt_input(EndpointConfig const& config, ir::Request const& request,
                                   std::optional<ProjectionState>& incoming, WireStorage& storage,
                                   std::size_t local) {
        auto* exchange = dynamic_cast<ExchangeStorage*>(&storage);
        if (!exchange || !exchange->latest || !plain_input(config))
            return 0;
        auto const& last = *exchange->latest;
        if (last.contract != closed_contract || last.endpoint == config.endpoint_id ||
            last.thinking != request.policy.thinking_level ||
            !replay_binding(config, shape, last.endpoint, last.model) ||
            last.ranges.size() <= local)
            return 0;
        auto slices = request.frozen_input->slices();
        if (last.ranges.size() > slices.size() ||
            !std::ranges::equal(last.ranges, slices | std::views::take(last.ranges.size()),
                                [](auto const& id, auto slice) { return id.matches(slice); }))
            return 0;
        auto& state =
            incoming.emplace(projection_state(request, false, ProjectionPurpose::ordinary));
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
        state.prefix_arena.packed = last.chunks.size();
#endif
        state.input.frozen = last.chunks;
        state.input.frozen_items = last.items;
        return last.ranges.size();
    }
    static void publish_input(EndpointConfig const& config, ir::Request const& request,
                              ProjectionState const& state, WireStorage& storage,
                              std::size_t adopted) {
        auto* exchange = dynamic_cast<ExchangeStorage*>(&storage);
        if (!exchange)
            return;
        // Diagnostic contains only counts, and reports actual backing identity
        // after packing, never just a successful replay admission.
        if (adopted && exchange->latest && std::getenv("PAL_TRACE_CLOSED_INPUT")) {
            auto const& previous = exchange->latest->chunks;
            bool shared =
                previous.size() <= state.input.frozen.size() &&
                std::ranges::equal(previous, state.input.frozen | std::views::take(previous.size()),
                                   [](auto a, auto b) { return a.shares_backing(b); });
            std::fprintf(stderr, "closed-input adopted=%zu shared=%d\n", adopted, shared);
        }
        if (!plain_input(config) || !state.transferable || state.suppressible || state.input.seam ||
            !state.input.frozen_items || state.markers || state.lineage || state.diagnostics) {
            exchange->latest.reset();
            return;
        }
        ClosedInput next{
            closed_contract,    config.endpoint_id,      config.model_id, state.thinking, {},
            state.input.frozen, state.input.frozen_items};
        next.ranges.reserve(request.frozen_input->slices().size());
        for (auto slice : request.frozen_input->slices())
            next.ranges.push_back(slice.identity());
        exchange->latest.emplace(std::move(next));
    }
    static bool can_inspect_projection(ProjectionState const& state,
                                       ProjectionPurpose purpose) noexcept {
        return purpose == ProjectionPurpose::raw_marker_auxiliary &&
               state.purpose == ProjectionPurpose::ordinary && state.markers.has_value() &&
               !state.raw_controls_removed;
    }
    static void adapt_projection_inspection(ProjectionState& state,
                                            ProjectionPurpose purpose) noexcept {
        // Only request-local copies are modified. Unmarked generation chunks
        // are already the exact raw Count wire when no replay controls were removed.
        state.purpose = purpose;
        state.markers.reset();
        state.diagnostics.reset();
    }
    static void clean_replay(EndpointConfig const& config, ProjectionState& state, ir::Json& item) {
        if (state.raw_auxiliary())
            return;
        if (state.markers && (protocol_control_count(item, "prompt_cache_breakpoint") ||
                              protocol_control_count(item, "cache_control")))
            state.raw_controls_removed = true;
        strip_cache_envelope(config, item, state.compact_markers());
    }
    static auto projection_key(ir::Request const& request) {
        return request.policy.thinking_level;
    }
    static ProjectionState projection_state(ir::Request const& request, bool omit_updates,
                                            ProjectionPurpose purpose) {
        ProjectionState state;
        state.thinking = request.policy.thinking_level;
        state.omit_updates = omit_updates;
        state.purpose = purpose;
        return state;
    }
    static ShapeStatus push(EndpointConfig const& config, ProjectionState& state, ir::Json item,
                            std::optional<ir::WireComponent> attribution = {},
                            std::optional<lease::access::shared_access<ir::Json const>> raw = {}) {
        if (config.wire_policy) {
            auto adapted = (*config.wire_policy)->input_item(std::move(item));
            if (auto* error = std::get_if<ir::Error>(&adapted))
                return request_ir_failure(*error);
            item = std::move(std::get<0>(adapted));
        }
        // The local immutable replay source is the portable span/diagnostic
        // contract. Cleanup changes transmitted controls, not raw attribution
        // or preamble equivalence. The borrow never leaves this call.
        auto apply_original = [&](ir::Json const& original) -> ShapeStatus {
            // Preserve barriers in the original logical sequence even when the
            // compact schema omits a configuration_update from transmitted bytes.
            auto removable = logical_preamble(original);
            if (removable)
                ++state.suppressible;
            else {
                state.suppressible = 0;
                state.frozen_preamble.clear();
            }
            if (state.omit_updates && configuration_update(item)) {
                if (state.compact_markers() &&
                    state.input.frozen_items + state.input.tail.size() == state.message_start)
                    state.first_omitted = true;
                if (state.thinking)
                    state.effort.observe(config, item);
                return {};
            }
            if (state.omit_updates && !state.compact_markers()) {
                auto added = protocol_control_count(item, "prompt_cache_breakpoint");
                if (added > std::numeric_limits<std::uint64_t>::max() - state.compact_wire_markers)
                    return invalid_shape_request("compact marker count overflow");
                state.compact_wire_markers += added;
            }
            if (state.diagnostics)
                if (auto error = state.diagnostics->append(
                        original, attribution.value_or(state.diagnostic_owner), removable))
                    return error;
            if (state.lineage)
                if (auto error = state.lineage->step(
                        lease::access::make_ro(static_cast<ir::Json const&>(item))))
                    return error;
            state.input.tail.push_back(std::move(item));
            return {};
        };
        return raw ? raw->read(apply_original) : apply_original(item);
    }
    static ShapeStatus update(EndpointConfig const& config, ProjectionState& state,
                              ir::Json effort) {
        return push(
            config, state,
            {{"type", "configuration_update"}, {"reasoning", {{"effort", std::move(effort)}}}});
    }
    static ShapeStatus append_native_window(EndpointConfig const& config, ProjectionState& state,
                                            ir::Json const& payload, std::size_t& first_item,
                                            bool& preserves_spans) {
        auto marker = payload.find("_pal_compaction"), output = payload.find("output");
        auto origin = config.model_options.find("native_origin");
        if (marker == payload.end() || !marker->is_object() || output == payload.end() ||
            !opaque_output(*output) || !marker->contains("version") ||
            !marker->at("version").is_number_integer() || marker->at("version") != 1 ||
            origin == config.model_options.end() || !marker->contains("origin") ||
            marker->at("origin") != *origin)
            return unsupported_request("responses native window lineage or schema");
        auto prefix = marker->find("covered_prefix");
        if (prefix != marker->end() &&
            (!prefix->is_array() || !std::all_of(prefix->begin(), prefix->end(), logical_preamble)))
            return invalid_shape_request("responses native window covered preamble");
        auto pin = marker->find("pal_effort_pin");
        bool emit_pin = false;
        if (pin != marker->end() && !pin->is_null()) {
            if (!pin->is_object() || !pin->contains("base") || !pin->contains("effective") ||
                !declared(config, pin->at("base")) || !declared(config, pin->at("effective")))
                return invalid_shape_request("responses native window effort pin");
            if (pin->at("effective") != pin->at("base")) {
                if (!enabled(config, "effort_updates") || pin->at("effective") == "off")
                    return unsupported_request("responses native window effort policy");
                if (!state.thinking)
                    emit_pin = true;
                else {
                    auto level = thinking_wire(*state.thinking);
                    if (auto* error = std::get_if<Failure>(&level))
                        return std::move(*error);
                    emit_pin = pin->at("base") == std::get<0>(level);
                }
            }
        }
        auto& items = state.input.tail;
        std::vector<ir::WireComponent> previous_owners;
        if (prefix != marker->end() && !prefix->empty() && prefix->size() <= state.suppressible) {
            auto frozen = state.frozen_preamble.size();
            if (frozen > state.suppressible || state.suppressible - frozen > items.size())
                return invalid_shape_request("responses covered preamble extent");
            auto tail = state.suppressible - frozen;
            auto start = state.suppressible - prefix->size();
            bool matches = true;
            for (std::size_t i = 0; i < prefix->size(); ++i) {
                auto index = start + i;
                auto const& previous = index < frozen ? *state.frozen_preamble[index]
                                                      : items[items.size() - tail + index - frozen];
                if (!equivalent_json(previous, (*prefix)[i])) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                if (state.diagnostics) {
                    auto erased = state.diagnostics->discard(prefix->size());
                    if (auto* error = std::get_if<Failure>(&erased))
                        return std::move(*error);
                    previous_owners = std::move(std::get<0>(erased));
                }
                auto remove_tail = std::min(tail, prefix->size());
                items.erase(items.end() - static_cast<ir::Json::difference_type>(remove_tail),
                            items.end());
                auto remove_frozen = prefix->size() - remove_tail;
                if (remove_frozen > frozen || remove_frozen > state.input.frozen.size() ||
                    remove_frozen > state.input.frozen_items)
                    return invalid_shape_request("responses frozen preamble extent");
                state.frozen_preamble.resize(frozen - remove_frozen);
                state.input.frozen.resize(state.input.frozen.size() - remove_frozen);
                state.input.frozen_items -= remove_frozen;
                state.suppressible -= prefix->size();
                auto first_removed = state.input.frozen_items + items.size();
                if (state.markers)
                    if (auto error =
                            state.markers->discard_from(first_removed, state.input.frozen_items))
                        return error;
                preserves_spans = output->size() >= prefix->size();
                if (preserves_spans)
                    for (std::size_t i = 0; i < prefix->size(); ++i)
                        if (!equivalent_json((*output)[i], (*prefix)[i])) {
                            preserves_spans = false;
                            break;
                        }
            }
        }
        if (state.diagnostics && !preserves_spans)
            if (auto error = state.diagnostics->invalidate_prior())
                return error;
        first_item = state.input.frozen_items + items.size();
        state.message_start = first_item;
        // Opaque provider output is carried verbatim. It is not decoded into
        // executable semantic items or treated as a new response.
        std::size_t position = 0;
        for (auto const& item : *output) {
            auto emitted = item;
            clean_replay(config, state, emitted);
            std::optional<ir::WireComponent> owner;
            if (preserves_spans && position < previous_owners.size() &&
                previous_owners[position] != state.diagnostic_owner)
                owner = ir::WireComponent::unknown;
            if (auto error = push(config, state, std::move(emitted), owner,
                                  lease::access::make_ro(static_cast<ir::Json const&>(item))))
                return error;
            ++position;
        }
        if (emit_pin)
            if (auto error = update(config, state, pin->at("effective")))
                return error;
        return {};
    }
    static ShapeStatus append_user_effort(EndpointConfig const& config, ProjectionState& state,
                                          ir::EffortUpdate const& marker, bool has_content) {
        if (!enabled(config, "effort_updates") || !declared(config, ir::Json(marker.effort)) ||
            !effort_binding(config, marker))
            return unsupported_request("responses effort update policy");
        if (!marker.route_origin.empty()) {
            auto actual = config.model_options.find("native_origin");
            if (actual == config.model_options.end() || *actual != marker.route_origin)
                return unsupported_request("responses effort update lineage");
        }
        if (has_content && marker.effort != "off")
            return update(config, state, ir::Json(marker.effort));
        return {};
    }
    static std::optional<MarkerPath> continuity_path(ProjectionState const& state,
                                                     ir::MessageView message, std::size_t first) {
        if (state.first_omitted || !message.continuity_start() ||
            first < state.input.frozen_items ||
            first - state.input.frozen_items >= state.input.tail.size())
            return {};
        auto const& item = state.input.tail[first - state.input.frozen_items];
        auto content = item.find("content");
        if (content == item.end() || !content->is_array() || content->empty() ||
            !marker_block(content->front()))
            return {};
        return MarkerPath{first, MarkerLane::content, 0};
    }
    static void observe_marker(ProjectionState& state, ir::MessageView message, std::size_t first,
                               std::optional<MarkerPath> last = {}) {
        if (state.markers)
            state.markers->index().observe(message, last, continuity_path(state, message, first),
                                           state.marker_region);
    }
    static ShapeStatus append_projection(EndpointConfig const& config, ProjectionState& state,
                                         ir::MessageRange batch) {
        if (config.continuation && !state.lineage) {
            state.lineage.emplace();
            if (!state.lineage->initialize())
                return cache_digest_refused();
        }

        if (state.compact_markers() && !state.markers) {
            auto option = config.model_options.find("compact_cache_marker_policy");
            if (!state.omit_updates || option == config.model_options.end() ||
                !compact_marker_option(*option))
                return invalid_shape_request("invalid responses compact marker policy");
            state.markers.emplace(MarkerPolicy{MarkerMode::explicit_tail, false,
                                               option->at("lookup_limit").get<std::size_t>()},
                                  *config.strategy);
            if (auto error = state.markers->begin(false, false))
                return error;
        } else if (!state.omit_updates && !state.raw_auxiliary() && !state.markers) {
            auto option = config.model_options.find("cache_marker_policy");
            if (option != config.model_options.end()) {
                auto policy = parse_marker_policy(*option);
                if (!policy)
                    return invalid_shape_request("invalid responses marker policy");
                state.markers.emplace(*policy, *config.strategy);
                if (auto error = state.markers->begin(enabled(config, "send_include", true)))
                    return error;
                state.diagnostics.emplace();
                if (auto error = state.diagnostics->begin())
                    return error;
            }
        }
        auto& input = state.input.tail;
        for (auto const& message : batch) {
            state.diagnostic_owner = diagnostic_region(message.prompt_region);
            auto first = state.input.frozen_items + input.size();
            state.message_start = first;
            state.first_omitted = false;
            if (state.compact_markers()) {
                state.compact_preamble =
                    state.compact_preamble &&
                    (message.role == ir::Role::system || message.role == ir::Role::developer);
                state.marker_region = state.compact_preamble ? ir::Region::stable_system
                                                             : ir::Region::settled_history;
            }
            std::optional<MarkerPath> last;
            if (message.replay) {
                if (auto error = message.read_replay([&](ir::Replay const& wire_replay)
                                                         -> ShapeStatus {
                        auto const& payload = wire_replay.payload;
                        if (payload.is_object() && payload.contains("_pal_compaction")) {
                            state.transferable = false;
                            if (state.lineage)
                                return unsupported_request(
                                    "socket continuation requires semantic checkpoint history");
                            bool preserves_spans = true;
                            if (auto error = append_native_window(config, state, payload, first,
                                                                  preserves_spans))
                                return error;
                            if (state.markers) {
                                auto& index = state.markers->index();
                                if (!preserves_spans)
                                    index.invalidate_spans();
                                if (message.state == ir::State::complete &&
                                    state.marker_region.value_or(message.prompt_region) !=
                                        ir::Region::active_dynamic)
                                    index.window(preserves_spans);
                            }
                            observe_marker(state, message, first);
                            return {};
                        }
                        if (!payload.is_object() || payload.size() != 1 ||
                            !payload.contains("output") || !payload.at("output").is_array())
                            return unsupported_request("responses replay envelope");
                        SemanticDraftCore replay(std::string(message.message_id));
                        for (auto const& item : payload.at("output")) {
                            auto emitted = item;
                            clean_replay(config, state, emitted);
                            // The raw Count/ordinary Compact schema preserves replay control
                            // fields. Semantic validation ignores only those protocol-owned
                            // controls, without accepting arbitrary unknown response fields.
                            auto decoded = [&] {
                                if ((state.raw_auxiliary() || !owns_cache_affinity(config)) &&
                                    !state.compact_markers() &&
                                    (protocol_control_count(emitted, "prompt_cache_breakpoint") ||
                                     protocol_control_count(emitted, "cache_control"))) {
                                    auto semantic = emitted;
                                    strip_cache_envelope(config, semantic, true);
                                    return read_response_item(config, replay, semantic,
                                                              input.size(), false);
                                }
                                return read_response_item(config, replay, emitted, input.size(),
                                                          false);
                            }();
                            if (auto* error = std::get_if<ir::Error>(&decoded))
                                return request_ir_failure(*error);
                            if (auto error = push(
                                    config, state, std::move(emitted), {},
                                    lease::access::make_ro(static_cast<ir::Json const&>(item))))
                                return error;
                        }
                        auto matched = replay.matches_result(message.parts);
                        if (auto* error = std::get_if<ir::Error>(&matched))
                            return request_ir_failure(*error);
                        if (!std::get<0>(matched))
                            return unsupported_request("responses replay semantics");
                        if (state.lineage && !wire_replay.source_payload &&
                            first < state.lineage->items)
                            if (auto error = state.lineage->mark(std::string(message.message_id)))
                                return error;
                        observe_marker(state, message, first);
                        return {};
                    }))
                    return error;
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
                                                                {"text", std::move(text)}}})}}))
                        return error;
                for (auto const& part : message.parts)
                    if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                        auto arguments = argument_string(call->arguments);
                        if (auto* error = std::get_if<Failure>(&arguments))
                            return std::move(*error);
                        if (auto error = push(config, state,
                                              {{"type", "function_call"},
                                               {"call_id", call->call_id},
                                               {"name", call->name},
                                               {"arguments", std::move(std::get<0>(arguments))}}))
                            return error;
                    }
            } else if (message.role == ir::Role::tool) {
                for (auto const& part : message.parts) {
                    auto const& result = std::get<ir::ToolResult>(part);
                    if (auto error =
                            push(config, state,
                                 {{"type", "function_call_output"},
                                  {"call_id", result.call_id},
                                  {"output", ir::Json::array({{{"type", "input_text"},
                                                               {"text", result.content}}})}}))
                        return error;
                    // An explicit breakpoint on empty input_text can disable both reads and writes.
                    // Keep the output and close the call, but never anchor inside an unfinished batch.
                    if (result.content.empty())
                        last.reset();
                    else
                        last = MarkerPath{state.input.frozen_items + input.size() - 1,
                                          MarkerLane::output, 0};
                }
            } else if (message.role == ir::Role::system || message.role == ir::Role::developer) {
                auto text = message_text(message);
                if (!text.empty()) {
                    if (auto error = push(
                            config, state,
                            {{"role", message.role == ir::Role::system ? "system" : "developer"},
                             {"content", ir::Json::array({{{"type", "input_text"},
                                                           {"text", std::move(text)}}})}}))
                        return error;
                    last = MarkerPath{state.input.frozen_items + input.size() - 1,
                                      MarkerLane::content, 0};
                }
            } else {
                ir::Json content = ir::Json::array();
                for (auto const& part : message.parts) {
                    if (auto* text = std::get_if<ir::Text>(&part)) {
                        if (!text->text.empty())
                            content.push_back({{"type", "input_text"}, {"text", text->text}});
                    } else if (auto* image = std::get_if<ir::Image>(&part))
                        content.push_back(response_image(lease::access::make_ro(*image)));
                    else
                        return unsupported_request("responses user content part");
                }
                if (auto error =
                        message.read_effort(ShapeStatus{}, [&](ir::EffortUpdate const& marker) {
                            state.transferable = false;
                            return append_user_effort(config, state, marker, !content.empty());
                        }))
                    return error;
                if (!content.empty()) {
                    auto block = content.size() - 1;
                    if (auto error = push(config, state,
                                          {{"role", "user"}, {"content", std::move(content)}}))
                        return error;
                    last = MarkerPath{state.input.frozen_items + input.size() - 1,
                                      MarkerLane::content, block};
                }
            }
            observe_marker(state, message, first, last);
        }
        return {};
    }
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
    static bool supports_contiguous_http(EndpointConfig const& config) noexcept {
        return stateful_generation(config) || plain_input(config);
    }
    static bool contiguous_main_prefix(ir::Request const& request) noexcept {
        return request.logical_scope_id == "pal:resident";
    }
    static bool owns_contiguous_prefix(ProjectionState const& state) noexcept {
        return bool(state.prefix_arena);
    }
    static ShapeStatus pack_committed_prefix(ProjectionState& state, WireStorage& storage) {
        auto& chunks = state.input.frozen;
        // Suppressible preamble items remain individually droppable.
        if (state.frozen_preamble.size() > chunks.size())
            return invalid_shape_request("responses frozen preamble extent");
        const auto count = chunks.size() - state.frozen_preamble.size();
        if (!count)
            return {};
        auto result = pack_frozen_run(storage, state.prefix_arena,
                                      std::span<http::UploadChunk const>(chunks).first(count));
        if (auto* error = std::get_if<Failure>(&result))
            return std::move(*error);
        auto& packed = std::get<std::optional<PackedWireSuffix>>(result);
        if (!packed)
            return {};
        if (state.markers)
            if (auto error =
                    state.markers->pack_prefix(chunks, packed->first, count, packed->blocks))
                return error;
        commit_wire_suffix(state.prefix_arena, chunks, count, std::move(*packed));
        return {};
    }
#endif
    static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage,
                                         [[maybe_unused]] bool committed_left = false) {
        if (state.lineage) {
            if (state.markers || state.omit_updates)
                return invalid_shape_request("socket lineage cannot freeze altered input");
            return state.lineage->freeze(lease::access::make_rw(state.input), storage);
        }

        // Seal all L bytes, including the suppressible suffix. Each suffix item
        // owns its exact independent chunk (with its preceding comma), so an R
        // window can drop matching chunks without mutating or reencoding L.
        auto& wire = state.input;
        auto frozen = state.frozen_preamble.size();
        if (frozen > state.suppressible || state.suppressible - frozen > wire.tail.size() ||
            wire.seam)
            return invalid_shape_request("responses frozen preamble extent");
        auto keep = state.suppressible - frozen;
        auto count = wire.tail.size() - keep;
        if (state.markers) {
            if (auto error = state.markers->freeze(wire.frozen, wire.frozen_items, wire.tail, 0,
                                                   count, storage))
                return error;
        } else if (auto error = freeze_array_values(wire.frozen, wire.frozen_items, wire.tail,
                                                    count, storage))
            return error;
        for (std::size_t i = count; i < wire.tail.size(); ++i) {
            if (state.markers) {
                if (auto error = state.markers->freeze(wire.frozen, wire.frozen_items, wire.tail, i,
                                                       1, storage, true))
                    return error;
            } else {
                if (wire.frozen_items == std::numeric_limits<std::size_t>::max())
                    return invalid_shape_request("responses wire item count overflow");
                auto bytes = dump_wire(wire.tail[i]);
                if (auto* error = std::get_if<Failure>(&bytes))
                    return std::move(*error);
                auto encoded = std::move(std::get<0>(bytes));
                if (wire.frozen_items)
                    encoded.insert(encoded.begin(), ',');
                auto chunk = seal_bytes(storage, std::move(encoded));
                if (auto* error = std::get_if<Failure>(&chunk))
                    return std::move(*error);
                wire.frozen.push_back(std::move(std::get<0>(chunk)));
                ++wire.frozen_items;
            }
            state.frozen_preamble.push_back(
                std::make_shared<ir::Json const>(std::move(wire.tail[i])));
        }
        wire.tail = ir::Json::array();
#if PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX
        if (committed_left && state.purpose == ProjectionPurpose::ordinary)
            if (auto error = pack_committed_prefix(state, storage))
                return error;
#endif
        if (state.diagnostics)
            if (auto error = state.diagnostics->freeze())
                return error;
        return {};
    }
    static auto projection_splices(ProjectionState&& state) {
        return std::array{std::move(state.input).take_splice("input")};
    }
    static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config,
                                                    ir::Request const& request,
                                                    ProjectionState& state) {
        auto& input = state.input.tail;
        state.placeholder = state.input.empty();
        if (state.placeholder) {
            input.push_back({{"role", "user"}, {"content", "Continue."}});
            if (state.lineage)
                if (auto error = state.lineage->step(
                        lease::access::make_ro(static_cast<ir::Json const&>(input.back()))))
                    return std::move(*error);
        }
        ir::Json body = {{"model", config.model_id},
                         {"input", std::move(state.input.tail)},
                         {"max_output_tokens", request.policy.max_output_tokens}};
        if (!request.request_instructions.empty()) {
            if (!enabled(config, "instructions"))
                return unsupported_request("responses request instructions policy");
            body["instructions"] = request.request_instructions;
        }
        if (enabled(config, "send_store", true))
            body["store"] = false;
        if (enabled(config, "send_include", true))
            body["include"] = ir::Json::array({"reasoning.encrypted_content"});
        if (request.policy.thinking_budget_tokens)
            return unsupported_request("responses thinking budget");
        if (allows_temperature(config, request.policy))
            body["temperature"] = *request.policy.temperature;
        if (request.policy.thinking_level) {
            auto effort = thinking_wire(*request.policy.thinking_level);
            if (auto* error = std::get_if<Failure>(&effort))
                return std::move(*error);
            auto value = std::get<0>(effort);
            if (!declared(config, value))
                return unsupported_request("responses thinking policy");
            if (value != "off")
                body["reasoning"] = {{"effort", value}};
            else if (sampling_policy(config) == SamplingPolicy::requires_no_reasoning)
                body["reasoning"] = {{"effort", "none"}};
        }
        if (request.policy.reasoning_context) {
            if (!enabled(config, "reasoning_context"))
                return unsupported_request("responses reasoning context policy");
            switch (*request.policy.reasoning_context) {
            case ir::ReasoningContext::automatic:
                body["reasoning"]["context"] = "auto";
                break;
            case ir::ReasoningContext::current_turn:
                body["reasoning"]["context"] = "current_turn";
                break;
            case ir::ReasoningContext::all_turns:
                body["reasoning"]["context"] = "all_turns";
                break;
            default:
                return invalid_shape_request("invalid reasoning context");
            }
        }
        if (!ir::tool_definitions(request.tools).empty()) {
            body["tools"] = ir::Json::array();
            for (auto const& tool : ir::tool_definitions(request.tools)) {
                ir::Json definition = {{"type", "function"},
                                       {"name", tool.name},
                                       {"description", tool.description},
                                       {"parameters", tool.input_schema}};
                if (conditional_schema(tool.input_schema))
                    definition["strict"] = false;
                body["tools"].push_back(std::move(definition));
            }
            if (request.policy.tool_choice != "omit")
                body["tool_choice"] = request.policy.tool_choice;
        }
        if (config.wire_policy) {
            auto adapted = (*config.wire_policy)->request_root(std::move(body));
            if (auto* error = std::get_if<ir::Error>(&adapted))
                return request_ir_failure(*error);
            return std::move(std::get<0>(adapted));
        }
        return body;
    }
    static ShapeResult<ir::Json> payload(EndpointConfig const& config, ir::Request const& request) {
        return compose_projection<ResponsesConverter>(config, request);
    }
    static ShapeStatus finalize_projection_generation(EndpointConfig const& config,
                                                      ir::Request const& request,
                                                      ProjectionState& state, ir::Json& payload,
                                                      GenerationEvidence* evidence) {
        if (auto error = apply_cache_affinity(config, request, payload))
            return error;
        if (!state.markers)
            return {};
        auto policy = state.markers->index().policy();
        if (!payload.contains("prompt_cache_key") ||
            (policy.gateway && (!payload.contains("session_id") ||
                                payload.at("session_id") != payload.at("prompt_cache_key"))) ||
            (!policy.gateway && payload.contains("session_id")))
            return invalid_shape_request("responses marker affinity mismatch");
        if (!policy.gateway || policy.mode == MarkerMode::explicit_tail)
            payload["prompt_cache_options"] = {
                {"mode", policy.mode == MarkerMode::explicit_tail ? "explicit" : "implicit"},
                {"ttl", "30m"}};
        if (evidence) {
            auto receipt = state.markers->describe(payload, state.input.frozen_items,
                                                   enabled(config, "instructions_are_suffix"),
                                                   state.placeholder);
            if (auto* error = std::get_if<Failure>(&receipt))
                return std::move(*error);
            evidence->markers.emplace(std::move(std::get<0>(receipt)));
            if (!state.diagnostics)
                return invalid_shape_request("missing native wire diagnostics");
            auto description = state.diagnostics->finish(payload, state.input.frozen_items,
                                                         enabled(config, "instructions_are_suffix"),
                                                         state.placeholder);
            if (auto* error = std::get_if<Failure>(&description))
                return std::move(*error);
            evidence->wire_description = std::move(std::get<0>(description));
        }
        return state.markers->apply(payload.at("input"), state.input.frozen,
                                    state.input.frozen_items);
    }
    static http::Request prepare_http(EndpointConfig const& config, ir::Json& body,
                                      bool streaming) {
        auto url = trim_slash(config.base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        auto headers = config.headers;
        headers.push_back({"Content-Type", "application/json"});
        if (streaming) {
            body["stream"] = true;
            headers.push_back({"Accept", "text/event-stream"});
        }
        return {"POST", std::move(url), std::move(headers), std::nullopt,
                streaming ? http::Framing::auto_sse : http::Framing::bytes};
    }
    struct GenerationState {
        std::optional<responses_keepalive::Carrier> carrier;
        std::uint64_t sequence = 0;
        // Diagnostic baseline: the most recent completed provider response id.
        std::string last_response_id;
        ir::WireDescriptionRef last_wire{};
        std::string last_key_hash;
    };
    struct GenerationAttempt {
        std::optional<responses_keepalive::Carrier> carrier;
        std::uint64_t capture = 0;
        bool diagnostics_enabled = false;
        std::optional<ir::Json> cache_report;
        ir::WireDescriptionRef wire{};
        std::string key_hash;
    };
    static void configure_generation(GenerationAttempt& attempt, bool native_owned) noexcept {
        attempt.diagnostics_enabled = native_owned && prompt_cache_diagnostics_enabled();
    }
    static bool stateful_generation(EndpointConfig const& config) noexcept {
        return enabled(config, "response_keepalive");
    }
    static bool keepalive_current(GenerationState const& state,
                                  KeepaliveTicket const& ticket) noexcept {
        auto* marker = std::get_if<MarkerCarrierTicket>(&ticket);
        return marker && state.carrier && state.carrier->ticket == *marker;
    }
    static ShapeResult<http::Request> prepare_keepalive(GenerationState const& state,
                                                        KeepaliveTicket const& ticket) {
        if (!keepalive_current(state, ticket))
            return failure(FailureKind::closed, Extent::not_submitted,
                           "Responses keepalive carrier retired");
        return state.carrier->heartbeat;
    }
    static void drop_keepalive(GenerationState& state, KeepaliveTicket const& ticket) noexcept {
        if (keepalive_current(state, ticket))
            state.carrier.reset();
    }
    static void discard_attempt(GenerationState&, GenerationAttempt& attempt) noexcept {
        attempt.carrier.reset();
    }
    static ShapeStatus join_attempt(GenerationState&, GenerationAttempt&) noexcept {
        return {};
    }
    static bool diagnostic_identifier(std::string_view value) noexcept {
        return !value.empty() && value.size() <= 256 &&
               value.find_first_not_of(
                   "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:/") ==
                   value.npos;
    }
    static void observe_headers(GenerationAttempt& attempt, std::span<const http::Header> headers) {
        if (!attempt.cache_report)
            return;
        for (auto const& field : headers) {
            if (field.name.size() != 12)
                continue;
            auto name = field.name;
            for (auto& c : name)
                if (c >= 'A' && c <= 'Z')
                    c += 'a' - 'A';
            if (name == "x-request-id" && diagnostic_identifier(field.value))
                (*attempt.cache_report)["request_id"] = field.value;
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
    static void describe_cache_input(GenerationState const& owner, GenerationAttempt& attempt,
                                     GenerationEvidence const& evidence, std::size_t frozen) {
        auto& report = *attempt.cache_report;
        report["request_id"] = nullptr;
        report["frozen_items"] = frozen;
        report["cache_key_hash"] = nullptr;
        report["cache_key_changed"] = nullptr;
        auto key = diagnostic_digest(evidence.markers->cache_key);
        if (auto* digest = std::get_if<ir::WireDigest>(&key)) {
            attempt.key_hash = diagnostic_hex(digest->hash);
            report["cache_key_hash"] = attempt.key_hash;
            if (!owner.last_key_hash.empty())
                report["cache_key_changed"] = owner.last_key_hash != attempt.key_hash;
        }
        attempt.wire = evidence.wire_description;
        if (!attempt.wire)
            return;
        // Share frozen digest slices. Never retain input text or request headers.
        auto summary = attempt.wire->read([](auto const& data) {
            return ir::WireDescriptionSummary{data.components, data.parameters, data.count,
                                              data.non_dynamic};
        });
        constexpr std::array components{"stable", "history", "dynamic", "unknown", "tools"};
        static_assert(components.size() == static_cast<size_t>(ir::WireComponent::count));
        for (std::size_t i = 0; i < components.size(); ++i)
            report["component_hashes"][components[i]] = diagnostic_hex(summary.components[i].hash);
        report["component_hashes"]["parameters"] = diagnostic_hex(summary.parameters);
        auto cmp = ir::compare_wire_descriptions(owner.last_wire, attempt.wire);
        constexpr std::array changes{"first_request",  "tools_changed",   "parameters_changed",
                                     "prefix_changed", "dynamic_changed", "history_appended",
                                     "unchanged"};
        report["wire_change"] = changes[static_cast<size_t>(cmp.reason)];
        report["input_items"] = summary.count;
        report["common_input_items"] = nullptr;
        if (owner.last_wire) {
            report["common_input_items"] = cmp.first_different_item.value_or(summary.count);
            report["prefix_preserved"] = cmp.prefix_preserved;
            if (cmp.first_different_component)
                report["first_changed_component"] =
                    components[static_cast<size_t>(*cmp.first_different_component)];
        }
    }
    static void observe_generation(EndpointConfig const& config, GenerationState& owner,
                                   GenerationAttempt& attempt, Observation const& result) {
        if (!attempt.cache_report)
            return;
        auto* completed = std::get_if<Completed>(&result);
        auto* failed = std::get_if<Failure>(&result);
        if (!completed && !failed)
            return;
        auto event = std::move(*attempt.cache_report);
        attempt.cache_report.reset();
        auto const& facts = completed ? completed->evidence : failed->evidence;
        event["event"] = "prompt_cache_diagnostics";
        event["endpoint"] = config.endpoint_id;
        event["model"] = config.model_id;
        event["status"] = completed ? "completed" : "failed";
        if (failed) {
            event["failure_kind"] = static_cast<int>(failed->kind);
            if (failed->http_status)
                event["http_status"] = *failed->http_status;
        }
        if (completed && completed->response)
            event["finish_reason"] = static_cast<int>(completed->response->finish_reason);
        if (facts.generation_id && diagnostic_identifier(*facts.generation_id))
            event["response_id"] = *facts.generation_id;
        if (completed && completed->response && facts.generation_id &&
            diagnostic_identifier(*facts.generation_id) &&
            (completed->response->finish_reason == ir::Finish::stop ||
             completed->response->finish_reason == ir::Finish::tool_calls)) {
            owner.last_response_id = *facts.generation_id;
            owner.last_wire = std::move(attempt.wire);
            owner.last_key_hash = std::move(attempt.key_hash);
        }
        auto const* usage = facts.usage                        ? &*facts.usage
                            : completed && completed->response ? &completed->response->usage
                                                               : nullptr;
        auto count = [&](char const* key, std::int64_t ir::Usage::* member) {
            event[key] = nullptr;
            if (usage &&
                std::ranges::find(usage->reported_fields, key) != usage->reported_fields.end())
                event[key] = usage->*member;
        };
        count("input_tokens", &ir::Usage::input_tokens);
        count("cached_input_tokens", &ir::Usage::cached_input_tokens);
        count("cache_write_input_tokens", &ir::Usage::cache_write_input_tokens);
        count("output_tokens", &ir::Usage::output_tokens);
        event["raw_usage"] = ir::Json::object();
        if (usage)
            for (auto const& raw : usage->raw_counters)
                std::visit([&](auto n) { event["raw_usage"][raw.name] = n; }, raw.value);
        event["prompt_cache_diagnostics"] = nullptr;
        if (facts.cache_diagnostics) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto it = facts.cache_diagnostics->find(key);
                    it != facts.cache_diagnostics->end() && it->is_string() &&
                    diagnostic_identifier(it->get_ref<std::string const&>()))
                    safe[key] = *it;
            for (auto key : {"comparison_reusable_tokens", "cache_missed_tokens"})
                if (auto it = facts.cache_diagnostics->find(key);
                    it != facts.cache_diagnostics->end())
                    safe[key] = *it;
            event["prompt_cache_diagnostics"] = std::move(safe);
        }
        std::fprintf(stderr, "pal-diag %s\n", event.dump().c_str());
    }
    static std::optional<KeepaliveTicket>
    accept_carrier(GenerationState& state, GenerationAttempt& attempt, bool authorized) noexcept {
        if (!authorized || !attempt.carrier || !attempt.capture ||
            attempt.capture != state.sequence)
            return {};
        state.carrier = std::move(attempt.carrier);
        return KeepaliveTicket(state.carrier->ticket);
    }
    static ShapeResult<http::Request>
    prepare_stateful(EndpointConfig const& config, ir::Request const& request,
                     std::optional<GenerationCacheScope> scope, GenerationContext context,
                     bool streaming, ProjectionCache<ResponsesConverter>& projection,
                     std::shared_ptr<WireStorage> const& storage, GenerationState& owner,
                     GenerationAttempt& attempt, GenerationEvidence& evidence) {
        std::optional<responses_keepalive::Carrier> claim;
        attempt.diagnostics_enabled =
            attempt.diagnostics_enabled && context.purpose == GenerationPurpose::conversation &&
            request.logical_scope_id == "pal:resident" && !(scope && scope->compact_claim);
        if (scope && scope->compact_claim) {
            if (!scope->keepalive_requested || request.logical_scope_id != "pal:resident" ||
                !keepalive_current(owner, *scope->compact_claim))
                return failure(FailureKind::closed, Extent::not_submitted,
                               "Responses compact carrier retired");
            claim = std::move(owner.carrier);
            owner.carrier.reset();
        }
        if (scope && scope->keepalive_requested && request.logical_scope_id == "pal:resident") {
            if (owner.sequence == std::numeric_limits<std::uint64_t>::max())
                return failure(FailureKind::unavailable);
            attempt.capture = ++owner.sequence;
            owner.carrier.reset();
        }
        auto finish = [&](ProjectionState& state, ir::Json& body) -> ShapeResult<http::Request> {
            if (auto error =
                    finalize_projection_generation(config, request, state, body, &evidence))
                return std::move(*error);
            if (attempt.diagnostics_enabled && evidence.markers && !evidence.markers->gateway) {
                auto points = ir::Json::array();
                for (auto const& point : evidence.markers->points)
                    points.push_back({{"item", point.item},
                                      {"lane", static_cast<int>(point.lane)},
                                      {"block", point.block},
                                      {"estimated_prefix_tokens", point.prefix_tokens},
                                      {"fingerprint", point.fingerprint},
                                      {"continuity_only", point.continuity_only}});
                attempt.cache_report =
                    ir::Json{{"comparison_response_id", nullptr},
                             {"marker_scan_stopped", state.markers->index().stopped()},
                             {"markers", std::move(points)}};
                describe_cache_input(owner, attempt, evidence, state.input.frozen_items);
                if (!owner.last_response_id.empty()) {
                    body.at("prompt_cache_options")["comparison_response_id"] =
                        owner.last_response_id;
                    (*attempt.cache_report)["comparison_response_id"] = owner.last_response_id;
                }
            }
            if (claim) {
                if (!evidence.markers)
                    return unsupported_request("Responses compact marker proof missing");
                if (auto error =
                        responses_keepalive::compact_proof_error(claim->markers, *evidence.markers))
                    return unsupported_request(std::move(*error));
            }
            auto lower = prepare_http(config, body, streaming);
            bool offer = attempt.capture && evidence.markers &&
                         responses_keepalive::eligible(*evidence.markers, body);
            if (offer) {
                if (!storage)
                    return unsupported_request("Responses keepalive requires sealed wire storage");
                auto splices = projection_splices(std::move(state));
                auto pair = responses_keepalive::assemble(body, splices, *storage);
                if (auto* error = std::get_if<Failure>(&pair))
                    return std::move(*error);
                auto manifests = std::move(std::get<0>(pair));
                auto heartbeat = prepare_http(config, body, false);
                heartbeat.chunk_body = std::move(manifests.heartbeat);
                attempt.carrier.emplace(responses_keepalive::Carrier{
                    {attempt.capture}, std::move(heartbeat), *evidence.markers});
                lower.chunk_body = std::move(manifests.generation);
            } else if (request.has_prefix()) {
                if (!storage)
                    return invalid_shape_request("Responses frozen projection storage missing");
                auto splices = projection_splices(std::move(state));
                auto manifest = assemble_wire(body, splices, *storage);
                if (auto* error = std::get_if<Failure>(&manifest))
                    return std::move(*error);
                lower.chunk_body = std::move(std::get<0>(manifest));
            } else {
                auto encoded = dump_wire(body);
                if (auto* error = std::get_if<Failure>(&encoded))
                    return std::move(*error);
                lower.body = std::move(std::get<0>(encoded));
            }
            return lower;
        };
        if (request.has_prefix()) {
            if (!storage)
                return invalid_shape_request("Responses frozen projection storage missing");
            return projection.template project<http::Request>(
                config, request, *storage,
                [&](ir::MessageRange batch) { return validate_messages(config, batch, features); },
                false, ProjectionUse::encode, finish, ProjectionPurpose::ordinary,
                context.purpose == GenerationPurpose::conversation);
        }
        auto state = projection_state(request, false, ProjectionPurpose::ordinary);
        if (auto error = append_projection(config, state, request.messages))
            return std::move(*error);
        auto payload = projection_payload(config, request, state);
        if (auto* error = std::get_if<Failure>(&payload))
            return std::move(*error);
        return finish(state, std::get<0>(payload));
    }
    static Observation decode_keepalive(EndpointConfig const& config, ir::Json value) {
        auto result = ResponsesDecoder::decode(config, std::move(value), "keepalive");
        if (auto* completed = std::get_if<Completed>(&result); completed && completed->response) {
            // A heartbeat has no semantic response receipt. Transfer the exact
            // usage snapshot that ordinary completion keeps on ResponseRef.
            completed->evidence.usage = completed->response->usage;
            if (completed->response->finish_reason != ir::Finish::error &&
                completed->response->message.state == ir::State::complete)
                return KeepaliveCompleted{std::move(completed->evidence)};
            auto error = invalid_shape_response("invalid Responses keepalive completion");
            error.evidence = std::move(completed->evidence);
            return error;
        }
        if (std::holds_alternative<Failure>(result))
            return result;
        return invalid_shape_response("invalid Responses keepalive response");
    }
    static ShapeResult<PreparedSocketGeneration>
    prepare_socket(EndpointConfig const& config, ir::Request const& request,
                   std::uint32_t timeout_ms, ProjectionCache<ResponsesConverter>& cache,
                   WireStorage& storage,
                   std::optional<lease::access::shared_access<ContinuationPolicy const>> policy,
                   GenerationContext context) {
        auto url = trim_slash(config.base_url);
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
        auto render = [&](ir::Json const& root, std::span<WireSplice const> splices)
            -> ShapeResult<std::pair<ws::Send, std::uint64_t>> {
            auto manifest = assemble_wire(root, splices, storage);
            if (auto* error = std::get_if<Failure>(&manifest))
                return std::move(*error);
            auto body = std::move(std::get<0>(manifest));
            std::uint64_t size = 0;
            for (auto const& chunk : body.chunks) {
                if (!chunk ||
                    chunk.bytes().size() > std::numeric_limits<std::uint64_t>::max() - size)
                    return invalid_shape_request("invalid socket wire extent");
                size += chunk.bytes().size();
            }
            if (!size)
                return invalid_shape_request("empty socket wire");
            return std::pair{ws::Send{{ws::MessageKind::text, {}}, timeout_ms, std::move(body)},
                             size};
        };
        auto finish = [&](ProjectionState& state,
                          ir::Json& root) -> ShapeResult<PreparedSocketGeneration> {
            GenerationEvidence evidence;
            if (auto error =
                    finalize_projection_generation(config, request, state, root, &evidence))
                return std::move(*error);
            for (auto field : {"stream", "background", "previous_response_id"})
                root.erase(field);
            root["type"] = "response.create";
            std::optional<SocketParentAttempt> attempt;
            std::optional<ParentChoice> chosen;
            std::optional<WireParentPoint> point;
            auto frozen_items = state.input.frozen_items;
            if (policy) {
                if (!state.lineage ||
                    state.lineage->items != frozen_items + root.at("input").size())
                    return invalid_shape_request("socket lineage projection extent");
                auto& lineage = *state.lineage;
                bool suffix_instructions = enabled(config, "instructions_are_suffix");
                auto digest = wire_parent_root(
                    ir::Json::array({config.model_id, suffix_instructions, ir::Json{},
                                     suffix_instructions || !root.contains("instructions")
                                         ? ir::Json{}
                                         : root.at("instructions"),
                                     root.contains("tools") ? root.at("tools") : ir::Json{}}));
                if (auto* error = std::get_if<Failure>(&digest))
                    return std::move(*error);
                attempt.emplace();
                attempt->input = lineage.input;
                attempt->items = lineage.items;
                attempt->scope = request.logical_scope_id.empty() ? std::move(context.legacy_scope)
                                                                  : request.logical_scope_id;
                attempt->remember = context.purpose == GenerationPurpose::conversation;
                attempt->root = std::move(std::get<0>(digest));
                ParentQuery query{attempt->scope, attempt->root, attempt->items, {}};
                for (auto id : (*policy)->known(attempt->scope))
                    if (auto candidate = lineage.find(std::move(id)))
                        query.candidates.push_back(std::move(candidate->coordinate));
                chosen = (*policy)->choose(std::move(query));
                if (chosen) {
                    point = lineage.find(chosen->coordinate.message_id);
                    if (!point || point->coordinate.items != chosen->coordinate.items ||
                        point->coordinate.digest != chosen->coordinate.digest ||
                        !point->coordinate.items || point->coordinate.items >= lineage.items ||
                        chosen->provider_id.empty())
                        return invalid_shape_request("socket model returned unproved parent");
                }
            }
            auto splices = projection_splices(std::move(state));
            auto full = render(root, splices);
            if (auto* error = std::get_if<Failure>(&full))
                return std::move(*error);
            auto full_wire = std::move(std::get<0>(full));
            if (chosen) {
                auto suffix = std::move(splices[0].prefix);
                if (point->coordinate.items < frozen_items) {
                    if (!point->cut)
                        return invalid_shape_request("socket frozen parent coordinate missing");
                    auto sliced = wire_parent_suffix(std::move(suffix), *point->cut);
                    if (auto* error = std::get_if<Failure>(&sliced))
                        return std::move(*error);
                    suffix = std::move(std::get<0>(sliced));
                } else {
                    auto skip = point->coordinate.items - frozen_items;
                    auto& tail = root.at("input");
                    if (skip > tail.size())
                        return invalid_shape_request("socket active parent coordinate missing");
                    tail.erase(tail.begin(), tail.begin() + skip);
                    suffix.clear();
                }
                root["previous_response_id"] = chosen->provider_id;
                std::array delta_splices{
                    WireSplice{"input", SpliceKind::array, std::move(suffix), {}, {}}};
                auto delta = render(root, delta_splices);
                if (auto* error = std::get_if<Failure>(&delta))
                    return std::move(*error);
                auto selected = std::move(std::get<0>(delta));
                attempt->suffix.emplace(PreparedParentWire{
                    std::move(chosen->provider_id), std::move(selected.first), selected.second});
            }
            ws::Connect connection;
            connection.url = url;
            connection.headers = config.headers;
            connection.timeout_ms = std::min<std::uint32_t>(timeout_ms, 10000);
            return PreparedSocketGeneration{std::move(connection), std::move(full_wire.first),
                                            full_wire.second, std::move(evidence),
                                            std::move(attempt)};
        };
        if (request.has_prefix())
            return cache.template project<PreparedSocketGeneration>(
                config, request, storage,
                [&](ir::MessageRange batch) { return validate_messages(config, batch, features); },
                false, ProjectionUse::encode, finish);
        auto state = projection_state(request, false, ProjectionPurpose::ordinary);
        if (auto error = append_projection(config, state, request.messages))
            return std::move(*error);
        auto root = projection_payload(config, request, state);
        if (auto* error = std::get_if<Failure>(&root))
            return std::move(*error);
        return finish(state, std::get<0>(root));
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
        auto const& error = detail != root->end() && detail->is_object() ? *detail : *root;
        auto code = error.find("code");
        if (code == error.end() || !code->is_string())
            return {};
        auto message = error.find("message");
        return ParentRejection{0, std::move(parent), code->get<std::string>(),
                               message != error.end() && message->is_string()
                                   ? message->get<std::string>()
                                   : std::string{}};
    }
    static bool socket_parent_terminal(bool output_proven, Completed const& completed) {
        if (!output_proven || !completed.response || completed.replay != ReplayProof::exact)
            return false;
        auto const& replay = completed.response->message.replay;
        return replay && !replay->source_payload && replay->payload.contains("output") &&
               replay->payload.at("output").is_array() && !replay->payload.at("output").empty();
    }
    static ShapeStatus
    remember_socket_parent(lease::access::exclusive_access<ContinuationPolicy> access,
                           SocketParentAttempt attempt, Completed const& completed) {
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
        auto output = replay->payload.find("output");
        if (output == replay->payload.end() || !output->is_array() || output->empty())
            return {};
        if (output->size() > std::numeric_limits<std::size_t>::max() - attempt.items)
            return invalid_shape_request("socket accepted parent extent");
        auto digest = std::move(*attempt.input);
        for (auto const& item : *output)
            if (auto error = WireInputLineage::append_item(lease::access::make_rw(digest),
                                                           lease::access::make_ro(item)))
                return error;
        auto hex = digest.hex();
        if (auto* error = std::get_if<Failure>(&hex))
            return std::move(*error);
        ParentRecord record{std::move(attempt.scope),
                            std::move(attempt.root),
                            response->provider_generation_id,
                            {response->message.message_id, attempt.items + output->size(),
                             std::move(std::get<0>(hex))}};
        if (!access.write([record = std::move(record)](auto& policy) mutable {
                return policy.remember(std::move(record));
            }))
            return invalid_shape_request("socket accepted parent refused");
        return {};
    }
    static ShapeResult<http::Request> encode(EndpointConfig const& config,
                                             ir::Request const& request, bool streaming,
                                             GenerationEvidence& evidence) {
        auto body_result = compose_projection_with<ResponsesConverter>(
            config, request, false, [&](ProjectionState& state, ir::Json& body) {
                return finalize_projection_generation(config, request, state, body, &evidence);
            });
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
    static ShapeResult<http::Request> prepare_count_http(EndpointConfig const& config,
                                                         ir::Json& body, CountMode mode) {
        if (mode != CountMode::generation && mode != CountMode::compact_source)
            return invalid_shape_request("invalid responses count mode");
        ir::Json projected = {{"model", body.at("model")}, {"input", std::move(body.at("input"))}};
        if (mode == CountMode::generation)
            for (auto key : {"tools", "tool_choice", "reasoning", "instructions"})
                if (body.contains(key))
                    projected[key] = std::move(body.at(key));
        body = std::move(projected);
        auto url = trim_slash(config.base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        url += "/input_tokens";
        auto headers = config.headers;
        headers.push_back({"Content-Type", "application/json"});
        return http::Request{"POST", std::move(url), std::move(headers), std::nullopt};
    }
    static ShapeStatus finalize_compact_payload(EndpointConfig const& config,
                                                ir::Request const& request, ProjectionState& state,
                                                ir::Json& body) {
        // The standalone compact schema has its own controls; never inherit
        // generation tools, reasoning, instructions or hybrid anchors.
        body = ir::Json{{"model", body.at("model")}, {"input", std::move(body.at("input"))}};
        if (!state.compact_markers())
            return {};
        auto option = config.model_options.find("compact_cache_marker_policy");
        if (option == config.model_options.end() || !compact_marker_option(*option) ||
            !state.markers)
            return invalid_shape_request("missing responses compact marker projection");
        if (auto error =
                append_cache_affinity(config, request, body, CacheAffinityKind::key,
                                      option->at("profile").get_ref<std::string const&>(),
                                      option->at("empty_scope").get_ref<std::string const&>()))
            return error;
        body["prompt_cache_options"] = {{"mode", "explicit"}, {"ttl", "30m"}};
        if (auto error = state.markers->apply(body.at("input"), state.input.frozen,
                                              state.input.frozen_items))
            return error;
        state.compact_wire_markers = state.markers->index().select().paths.size();
        return {};
    }
    static http::Request compact_http(EndpointConfig const& config) {
        auto url = trim_slash(config.base_url);
        if (!url.ends_with("/responses"))
            url += "/responses";
        url += "/compact";
        auto headers = config.headers;
        headers.push_back({"Content-Type", "application/json"});
        return http::Request{"POST", std::move(url), std::move(headers), std::nullopt};
    }
    static ShapeResult<http::Request> prepare_compact_http(EndpointConfig const& config,
                                                           ir::Request const& request,
                                                           ProjectionState& state, ir::Json& body,
                                                           std::uint64_t& marker_count) {
        if (auto error = finalize_compact_payload(config, request, state, body))
            return std::move(*error);
        marker_count = state.compact_wire_markers;
        return compact_http(config);
    }
    template <class Prepare>
    static ShapeResult<http::Request> encode_auxiliary(EndpointConfig const& config,
                                                       ir::Request const& request, Prepare prepare,
                                                       bool omit_updates) {
        auto value = compose_projection_with<ResponsesConverter>(
            config, request, omit_updates, [](auto&, auto&) -> ShapeStatus { return {}; },
            count_projection_purpose(config));
        if (auto* error = std::get_if<Failure>(&value))
            return std::move(*error);
        auto body = std::move(std::get<0>(value));
        auto lower = prepare(config, body);
        if (auto* error = std::get_if<Failure>(&lower))
            return std::move(*error);
        auto encoded = dump_wire(body);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto result = std::move(std::get<0>(lower));
        result.body = std::move(std::get<0>(encoded));
        return result;
    }
    static ShapeResult<http::Request> encode_count(EndpointConfig const& config,
                                                   ir::Request const& request, CountMode mode) {
        return encode_auxiliary(
            config, request,
            [mode](EndpointConfig const& c, ir::Json& body) {
                return prepare_count_http(c, body, mode);
            },
            mode == CountMode::compact_source);
    }
    static ShapeResult<http::Request> encode_compact(EndpointConfig const& config,
                                                     ir::Request const& request,
                                                     std::uint64_t& marker_count) {
        auto value = compose_projection_with<ResponsesConverter>(
            config, request, true,
            [&](ProjectionState& state, ir::Json& body) -> ShapeStatus {
                if (auto error = finalize_compact_payload(config, request, state, body))
                    return error;
                marker_count = state.compact_wire_markers;
                return {};
            },
            compact_projection_purpose(config));
        if (auto* error = std::get_if<Failure>(&value))
            return std::move(*error);
        auto encoded = dump_wire(std::get<0>(value));
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto result = compact_http(config);
        result.body = std::move(std::get<0>(encoded));
        return result;
    }
    static ShapeResult<http::Request> encode_compact(EndpointConfig const& config,
                                                     ir::Request const& request) {
        std::uint64_t marker_count = 0;
        return encode_compact(config, request, marker_count);
    }
    static DescribeCompactResult describe_compact(EndpointConfig const& config,
                                                  ir::Request const& request) {
        auto projected = compose_projection_with<ResponsesConverter>(
            config, request, false, [](auto&, auto&) -> ShapeStatus { return {}; },
            count_projection_purpose(config));
        if (auto* error = std::get_if<Failure>(&projected))
            return std::move(*error);
        EffortEvidence effort;
        if (request.policy.thinking_level)
            for (auto const& item : std::get<0>(projected).at("input"))
                if (configuration_update(item))
                    effort.observe(config, item);
        return compact_evidence(request, effort);
    }
    static DescribeCompactResult compact_evidence(ir::Request const& request,
                                                  EffortEvidence const& effort) {
        if (effort.invalid)
            return invalid_shape_request("invalid compact effort evidence");
        CompactionEvidence evidence;
        bool has_preamble = false, leading = true;
        auto visit = [&](ir::MessageRange segment) {
            for (auto const& message : segment) {
                if (message.role != ir::Role::system && message.role != ir::Role::developer) {
                    leading = false;
                    break;
                }
                has_preamble = true;
                auto text = message_text(message);
                if (!text.empty())
                    evidence.covered_prefix.push_back(
                        {{"role", message.role == ir::Role::system ? "system" : "developer"},
                         {"content",
                          ir::Json::array({{{"type", "input_text"}, {"text", std::move(text)}}})}});
            }
        };
        std::vector<ir::FrozenLeftRef> chain;
        for (auto left = request.left; left;
             left = left->read([](ir::FrozenLeftData const& data) { return data.parent; }))
            chain.push_back(left);
        for (auto it = chain.rbegin(); leading && it != chain.rend(); ++it) {
            auto batch = (*it)->read([](ir::FrozenLeftData const& data) { return data.segment; });
            visit(batch);
        }
        if (request.frozen_input)
            for (auto const& slice : request.frozen_input->slices()) {
                if (!leading)
                    break;
                visit(slice.messages());
            }
        if (request.active_input)
            for (auto const& slice : request.active_input->slices()) {
                if (!leading)
                    break;
                visit(slice.messages());
            }
        if (leading)
            visit(request.messages);
        if (has_preamble && evidence.covered_prefix.empty())
            evidence.covered_prefix.push_back({{"role", "user"}, {"content", "Continue."}});
        if (auto error = validate_wire_json(evidence.covered_prefix))
            return request_ir_failure(*error);
        evidence.effective_effort = effort.last;
        return evidence;
    }
    static DescribeCompactResult describe_projection(ir::Request const& request,
                                                     ProjectionState const& state) {
        return compact_evidence(request, state.effort);
    }
    static void report_compact_failure(Failure const& error, std::optional<unsigned> status,
                                       http::ReceivedFraming framing, std::size_t bytes) noexcept {
        // Only locally defined categories are loggable. Never copy the body or a provider diagnostic.
        if (error.kind != FailureKind::protocol)
            return;
        auto reason = framing == http::ReceivedFraming::sse                   ? "unexpected_sse"
                      : error.diagnostic == "invalid compact response object" ? "envelope"
                      : error.diagnostic == "invalid opaque compact output"   ? "output"
                      : error.diagnostic == "invalid compact usage"           ? "usage"
                      : error.ir_error                                        ? "json"
                                                                              : "protocol";
        std::fprintf(
            stderr,
            "pal-diag {\"event\":\"compact_protocol_failed\",\"http_status\":%u,\"reason\":\"%s\",\"body_bytes\":%zu,\"ir_error\":%d}\n",
            status.value_or(0), reason, bytes,
            error.ir_error ? static_cast<int>(*error.ir_error) : -1);
    }
    static CompactResult decode_compact(ir::Json value) noexcept {
        if (!value.is_object())
            return invalid_shape_response("invalid compact response object");
        if (present(value, "error") || (present(value, "status") && value.at("status") == "failed"))
            return provider_failure(std::move(value));
        if (!value.contains("output") || !opaque_output(value.at("output")))
            return invalid_shape_response("invalid opaque compact output");
        if (present(value, "usage") && !value.at("usage").is_object())
            return invalid_shape_response("invalid compact usage");
        bool usage_reported = present(value, "usage");
        auto usage = usage_reported ? std::move(value.at("usage")) : ir::Json::object();
        ir::Json diagnostics = ir::Json::object();
        for (auto key : {"id", "model", "provider", "service_tier"})
            if (auto field = value.find(key); field != value.end() && field->is_string())
                diagnostics[key] = *field;
        if (auto reasoning = value.find("reasoning");
            reasoning != value.end() && reasoning->is_object()) {
            if (auto mode = reasoning->find("context");
                mode != reasoning->end() && mode->is_string())
                diagnostics["reasoning_context"] = *mode;
        }
        if (auto transforms = value.find("input_transformations");
            transforms != value.end() && transforms->is_array()) {
            auto safe = ir::Json::array();
            for (auto const& item : *transforms) {
                if (!item.is_object())
                    continue;
                auto fields = ir::Json::object();
                for (auto key : {"id", "action", "reason", "type"})
                    if (auto field = item.find(key); field != item.end() && field->is_string())
                        fields[key] = *field;
                safe.push_back(std::move(fields));
            }
            diagnostics["input_transformations"] = std::move(safe);
        }
        auto reasoning_ids = ir::Json::array();
        for (auto const& item : value.at("output"))
            if (item.contains("type") && item.at("type") == "reasoning" && item.contains("id") &&
                item.at("id").is_string())
                reasoning_ids.push_back(item.at("id"));
        diagnostics["output_reasoning_ids"] = std::move(reasoning_ids);
        ResponsesUsage normalized;
        if (usage_reported)
            normalized.observe(lease::access::make_ro(static_cast<ir::Json const&>(usage)), true);
        return CompactionProposal{std::move(value.at("output")), std::move(usage),
                                  std::move(diagnostics), normalized.snapshot()};
    }
    static CountResult decode_count(ir::Json value) noexcept {
        return decode_count_value(std::move(value), "input_tokens");
    }
    using StreamDecoder = ResponsesDecoder;
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
        return StreamDecoder::decode(config, std::move(value), std::move(id));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const*
pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{
        module_abi, sizeof(ModuleV1), ResponsesConverter::shape,
        [](EndpointConfig const& config, IoPorts io) noexcept -> Service* {
            if (config.generation_transport == GenerationTransport::websocket)
                return create_socket_service<ResponsesConverter>(config, std::move(io));
            return create_service<ResponsesConverter>(config, std::move(io));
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
            return repair::sequence(std::move(source), ids, "output", "function_call", "call_id",
                                    true);
        }};
    return &descriptor;
}
