#pragma once
#include "output_recovery.hpp"
#if defined(PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native shape must compile with exceptions disabled"
#endif
#include "pal_native/model_service.hpp"
#include "codec_values.hpp"
#include <new>
#include "shape_validation.hpp"
#include "frozen_projection.hpp"
#include "json_exchange.hpp"
#include "count_cache.hpp"
#include <concepts>
#include <limits>
#include <algorithm>
#include <map>
#include <set>
#include <functional>
#define SM_DEF "shape_stream_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
template <class Result, class Done, class Value>
portal::async_submission complete(Done& done, Value value) noexcept {
    done.finish(portal::async_result<Result>(Result(std::move(value))));
    return portal::async_submission::accept();
}

inline std::string trim_slash(std::string value) {
    while (!value.empty() && value.back() == '/')
        value.pop_back();
    return value;
}
// JSON object key order is not provider semantics. Array order and
// string-valued wire fields (including raw tool arguments) remain exact.
inline bool wire_equal(ir::Json const& left, ir::Json const& right) {
    if (left.is_object() && right.is_object()) {
        if (left.size() != right.size())
            return false;
        for (auto it = left.begin(); it != left.end(); ++it) {
            auto found = right.find(it.key());
            if (found == right.end() || !wire_equal(it.value(), found.value()))
                return false;
        }
        return true;
    }
    if (left.is_array() && right.is_array()) {
        return left.size() == right.size() &&
               std::equal(left.begin(), left.end(), right.begin(), wire_equal);
    }
    return left == right;
}
struct ShapeStreamMachine final : jacquard::ShapeStreamPhase::Machine<ShapeStreamMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, ShapeStreamMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(ShapeStreamMachine::validate_rulebook());
[[noreturn]] inline void shape_stream_invariant() noexcept {
    std::fputs("native shape stream phase invariant violated\n", stderr);
    std::terminate();
}
template <class Converter, class = void> struct GenerationEvidenceCache {
    struct type {};
};
template <class Converter>
struct GenerationEvidenceCache<Converter, std::void_t<typename Converter::EvidenceCache>> {
    using type = typename Converter::EvidenceCache;
};
template <class Converter, class = void> struct GenerationPolicyOwner {
    struct State {};
    struct Attempt {};
};
template <class Converter>
struct GenerationPolicyOwner<Converter, std::void_t<typename Converter::GenerationState,
                                                    typename Converter::GenerationAttempt>> {
    using State = typename Converter::GenerationState;
    using Attempt = typename Converter::GenerationAttempt;
};
template <class Converter>
struct BasicHttpBackend : portal::backend_base<BasicHttpBackend<Converter>> {
    using PolicyOwner = GenerationPolicyOwner<Converter>;
    using PolicyAttempt = typename PolicyOwner::Attempt;
    struct GenerateOp {};
    struct CountOp {
        CountDigest digest;
    };
    struct CompactOp {};
    struct KeepaliveOp {
        KeepaliveTicket ticket;
    };
    using Operation = std::variant<GenerateOp, CountOp, CompactOp, KeepaliveOp>;
    struct Stream {
        ShapeStreamMachine phase;
        Operation operation;
        std::optional<http::Request> prepared;
        http::RequestId lower{0};
        std::string response_message_id;
        std::optional<unsigned> status;
        http::ReceivedFraming framing = http::ReceivedFraming::bytes;
        std::string body;
        std::optional<BoundedDiagnosticFrames> diagnostic_frames;
        std::optional<typename Converter::StreamDecoder> decoder;
        std::unique_ptr<ResponseHook> response_hook;
        std::optional<Observation> terminal_candidate;
        std::vector<Observation> pending;
        std::size_t pending_index = 0;
        bool pulling = false;
        std::uint32_t timeout_ms = 0;
        bool streaming = false;
        std::optional<WireSendReceipt> wire_send;
        [[no_unique_address]] PolicyAttempt policy_attempt;
        Stream(http::Request request, std::string message_id, bool streaming,
               PolicyAttempt attempt = {}, std::unique_ptr<ResponseHook> hook = {})
            : prepared(std::move(request)), response_message_id(std::move(message_id)),
              response_hook(std::move(hook)), policy_attempt(std::move(attempt)) {
            timeout_ms = prepared->timeout_ms;
            this->streaming = streaming;
            reset_decoder();
        }
        void reset_decoder() {
            decoder.reset();
            if (streaming) {
                if constexpr (requires { Converter::decoder_parent(policy_attempt); })
                    decoder.emplace(response_message_id, Converter::decoder_parent(policy_attempt));
                else
                    decoder.emplace(response_message_id);
            }
        }
        Stream(http::Request request, Operation op)
            : operation(std::move(op)), prepared(std::move(request)) {}
        Stream(Stream const&) = delete;
        Stream& operator=(Stream const&) = delete;
    };
    struct context {
        using backend_t = BasicHttpBackend;
        EndpointConfig config;
        std::shared_ptr<HttpIo> io;
        std::shared_ptr<WireStorage> wire_storage;
        ProjectionCache<Converter> projection;
        [[no_unique_address]]
        typename GenerationEvidenceCache<Converter>::type generation_evidence_cache;
        [[no_unique_address]] typename PolicyOwner::State generation_policy_owner;
        ProjectionCache<Converter> compact_projection;
        // Allocate a separate raw Count projection only for divergent wire or
        // a cold Count preceding any compatible generation prefix.
        std::unique_ptr<ProjectionCache<Converter>> raw_count_projection;
        std::map<std::uint64_t, Stream> streams;
        std::map<std::uint64_t, std::unique_ptr<JsonExchangeBase>> auxiliaries;
        CountCache count_cache;
        std::uint64_t next_id = 1, next_aux = 1;
        static constexpr bool supports_count =
            requires(EndpointConfig const& c, ir::Request const& r, ir::Json value) {
                {
                    Converter::encode_count(c, r, CountMode::generation)
                } -> std::same_as<ShapeResult<http::Request>>;
                { Converter::decode_count(std::move(value)) } -> std::same_as<CountResult>;
            };
        static constexpr bool supports_compact =
            requires(EndpointConfig const& c, ir::Request const& r, ir::Json value) {
                { Converter::encode_compact(c, r) } -> std::same_as<ShapeResult<http::Request>>;
                { Converter::decode_compact(std::move(value)) } -> std::same_as<CompactResult>;
            };
        struct ModelPolicy {
            bool count = false, compact = false;
        };
        static std::optional<ModelPolicy> bind_policy(EndpointConfig const& config) {
            auto const& options = config.model_options;
            if (!options.is_object())
                return {};
            if ((options.contains("cache_marker_policy") ||
                 options.contains("compact_cache_marker_policy")) &&
                !config.strategy)
                return {};
            ModelPolicy policy;
            for (auto it = options.begin(); it != options.end(); ++it) {
                if (it.key() == "count_input" && supports_count && it->is_boolean())
                    policy.count = it->get<bool>();
                else if (it.key() == "compact" && supports_compact && it->is_boolean())
                    policy.compact = it->get<bool>();
                else if (it.key() == "replay_bindings" || it.key() == "replay_aliases") {
                    if (!replay_binding_option(config, it.key(), *it))
                        return {};
                } else if constexpr (requires {
                                         Converter::validate_model_option(it.key(), *it);
                                     }) {
                    if (!Converter::validate_model_option(it.key(), *it))
                        return {};
                } else
                    return {};
            }
            return policy;
        }
        ModelPolicy const policy;
        context(EndpointConfig c, std::shared_ptr<HttpIo> p, std::shared_ptr<WireStorage> storage,
                ModelPolicy value)
            : config(std::move(c)), io(std::move(p)), wire_storage(std::move(storage)),
              policy(value) {}
        static constexpr SemanticFeatures features = [] {
            if constexpr (requires { Converter::features; })
                return Converter::features;
            else
                return SemanticFeatures{};
        }();
        bool quiescent() const noexcept {
            return streams.empty() && auxiliaries.empty();
        }
        static ShapeResult<std::uint64_t> wire_size(http::Request const& request) {
            if (bool(request.body) == bool(request.chunk_body))
                return invalid_shape_request("invalid model wire body");
            std::uint64_t bytes = request.body ? request.body->size() : 0;
            if (request.chunk_body) {
                for (auto const& chunk : request.chunk_body->chunks) {
                    if (!chunk ||
                        chunk.bytes().size() > std::numeric_limits<std::uint64_t>::max() - bytes)
                        return invalid_shape_request("invalid wire extent");
                    bytes += chunk.bytes().size();
                }
            }
            return bytes;
        }
        static bool failed_generation(Stream const& stream, Observation const& result) noexcept {
            if (!std::holds_alternative<GenerateOp>(stream.operation))
                return false;
            if (std::holds_alternative<Failure>(result))
                return true;
            auto* completed = std::get_if<Completed>(&result);
            return completed && completed->response &&
                   completed->response->finish_reason == ir::Finish::error;
        }
        static void retain_diagnostic_frame(Stream& stream, std::string data) {
            if (!std::holds_alternative<GenerateOp>(stream.operation))
                return;
            if (!stream.diagnostic_frames)
                stream.diagnostic_frames.emplace();
            stream.diagnostic_frames->observe(std::move(data));
        }
        static void finish_diagnostic(Stream& stream, Observation& result) {
            if (failed_generation(stream, result)) {
                if (!stream.diagnostic_frames)
                    stream.diagnostic_frames.emplace();
                auto pin = std::move(*stream.diagnostic_frames).detach();
                if (auto* failure = std::get_if<Failure>(&result))
                    failure->diagnostic_frames = std::move(pin);
                else
                    std::get<Completed>(result).diagnostic_frames = std::move(pin);
            }
            stream.diagnostic_frames.reset();
        }
        Observation decode_body(Stream& stream, ir::Json value) {
            if (std::holds_alternative<KeepaliveOp>(stream.operation)) {
                if constexpr (requires { Converter::decode_keepalive(config, std::move(value)); })
                    return Converter::decode_keepalive(config, std::move(value));
                else if constexpr (requires { Converter::decode_keepalive(std::move(value)); })
                    return Converter::decode_keepalive(std::move(value));
                else
                    return failure(FailureKind::unsupported, Extent::submitted,
                                   "shape keepalive decoder unavailable");
            }
            if (std::holds_alternative<CountOp>(stream.operation)) {
                if constexpr (supports_count) {
                    auto counted = Converter::decode_count(std::move(value));
                    if (auto* result = std::get_if<Counted>(&counted))
                        return *result;
                    return std::move(std::get<Failure>(counted));
                } else
                    shape_stream_invariant();
            }
            if (std::holds_alternative<CompactOp>(stream.operation)) {
                if constexpr (supports_compact) {
                    auto compact = Converter::decode_compact(std::move(value));
                    if (auto* proposal = std::get_if<CompactionProposal>(&compact))
                        return std::move(*proposal);
                    return std::move(std::get<Failure>(compact));
                } else
                    shape_stream_invariant();
            }
            if constexpr (requires { Converter::decoder_parent(stream.policy_attempt); })
                return Converter::decode(config, std::move(value),
                                         std::move(stream.response_message_id),
                                         Converter::decoder_parent(stream.policy_attempt));
            else
                return Converter::decode(config, std::move(value),
                                         std::move(stream.response_message_id));
        }
        static ObservationBatchCore adapt_batch(Stream& stream, ObservationBatchCore batch) {
            if (!stream.response_hook)
                return batch;
            ObservationBatchCore out;
            bool first = true;
            bool invalid = false;
            auto stopped = [&] {
                return !first && semantic_terminal(out.tail.empty() ? out.first : out.tail.back());
            };
            auto append = [&](Observation value) {
                if (stopped()) {
                    invalid = true;
                    return;
                }
                if (first) {
                    out.first = std::move(value);
                    first = false;
                } else
                    out.tail.push_back(std::move(value));
            };
            auto adapt = [&](Observation value) {
                if (stopped()) {
                    // A typed hook refusal may terminate earlier than the source batch.
                    // A successful terminal may never silently discard further receipts.
                    if (!std::holds_alternative<Failure>(out.tail.empty() ? out.first
                                                                          : out.tail.back()))
                        invalid = true;
                    return;
                }
                auto changed = stream.response_hook->observe(std::move(value));
                append(std::move(changed.first));
                for (auto& part : changed.tail)
                    append(std::move(part));
            };
            adapt(std::move(batch.first));
            for (auto& part : batch.tail)
                adapt(std::move(part));
            if (invalid)
                return ObservationBatchCore(
                    invalid_shape_response("model hook observations after terminal"));
            return out;
        }
        static Observation adapt_end(Stream& stream, Observation value) {
            if (!stream.response_hook)
                return value;
            auto result = stream.response_hook->observe(std::move(value));
            auto terminal =
                result.tail.empty() ? std::move(result.first) : std::move(result.tail.back());
            if (!semantic_terminal(terminal))
                return invalid_shape_response("model hook did not complete terminal");
            return terminal;
        }
        void discard_policy(PolicyAttempt& attempt) noexcept {
            if constexpr (requires {
                              Converter::discard_attempt(generation_policy_owner, attempt);
                          })
                Converter::discard_attempt(generation_policy_owner, attempt);
        }
        ShapeStatus admit_policy(PolicyAttempt& attempt) {
            if constexpr (requires { Converter::admit_attempt(generation_policy_owner, attempt); })
                return Converter::admit_attempt(generation_policy_owner, attempt);
            else
                return {};
        }
        ShapeResult<bool> join_policy(PolicyAttempt& attempt, Observation const& result) {
            if constexpr (requires {
                              Converter::finish_generation(generation_policy_owner, attempt,
                                                           std::declval<Completed const&>());
                          }) {
                if (auto* completed = std::get_if<Completed>(&result))
                    if (auto error = Converter::finish_generation(generation_policy_owner, attempt,
                                                                  *completed))
                        return std::move(*error);
                discard_policy(attempt);
            }
            if constexpr (requires { Converter::join_attempt(generation_policy_owner, attempt); }) {
                if constexpr (requires {
                                  Converter::observe_generation(config, generation_policy_owner,
                                                                attempt, result);
                              })
                    Converter::observe_generation(config, generation_policy_owner, attempt, result);
                auto* completed = std::get_if<Completed>(&result);
                if (Converter::stateful_generation(config) && completed && completed->response &&
                    completed->response->finish_reason != ir::Finish::error) {
                    if (auto error = Converter::join_attempt(generation_policy_owner, attempt))
                        return std::move(*error);
                    return true;
                }
                discard_policy(attempt);
            }
            return false;
        }
        ShapeResult<Joined> accept_policy(PolicyAttempt& attempt, bool keepalive_authorized) {
            Joined receipt;
            if constexpr (requires {
                              Converter::accept_attempt(generation_policy_owner, attempt,
                                                        keepalive_authorized);
                          }) {
                auto accepted = Converter::accept_attempt(generation_policy_owner, attempt,
                                                          keepalive_authorized);
                if (auto* error = std::get_if<Failure>(&accepted))
                    return std::move(*error);
                receipt.anthropic = std::move(std::get<0>(accepted));
                if (receipt.anthropic && receipt.anthropic->keepalive_available)
                    receipt.carrier.emplace(receipt.anthropic->ticket);
            }
            if constexpr (requires {
                              Converter::accept_carrier(generation_policy_owner, attempt,
                                                        keepalive_authorized);
                          }) {
                receipt.carrier = Converter::accept_carrier(generation_policy_owner, attempt,
                                                            keepalive_authorized);
                receipt.carrier_requires_current_left = bool(receipt.carrier);
            }
            return receipt;
        }
        template <class Done>
        portal::async_submission execute(RecoveryTransform command, Done done) {
            return complete<RecoveryResult>(done, recovery::transform<Converter>(std::move(command),
                                                                                 config.endpoint_id,
                                                                                 config.model_id));
        }
        template <class Done> portal::async_submission execute(Generate cmd, Done done) {
            if (cmd.authorization)
                return complete<GenerateResult>(
                    done, unsupported_request(
                              "dynamic authorization is not bound for this HTTP backend"));
            if (cmd.response_message_id.empty() || !cmd.timeout_ms)
                return complete<GenerateResult>(
                    done, invalid_shape_request("invalid generation admission"));
            if (config.wire_policy && (*config.wire_policy)->requires_completed_event() &&
                !cmd.streaming)
                return complete<GenerateResult>(
                    done, unsupported_request("model requires a completed streaming event"));
            if (auto failed = validate_basic(config, cmd.request, features))
                return complete<GenerateResult>(done, std::move(*failed));
            if (!next_id || streams.size() + auxiliaries.size() >= 8)
                return complete<GenerateResult>(done, failure(FailureKind::unavailable));
            ShapeResult<http::Request> prepared;
            GenerationEvidence evidence;
            PolicyAttempt attempt;
            struct Unpublished {
                context* owner;
                PolicyAttempt* attempt;
                ~Unpublished() {
                    if (attempt)
                        owner->discard_policy(*attempt);
                }
            } unpublished{this, &attempt};
            // Keep the history/admission/recovery request intact. Only the
            // supported wire encoder sees completed rounds on its left side.
            bool contiguous = false;
            std::optional<ir::Request> sealed_round_layout;
            if constexpr (requires { Converter::supports_contiguous_http(config); }) {
                contiguous = cmd.context.purpose == GenerationPurpose::conversation &&
                             Converter::supports_contiguous_http(config);
                if (contiguous && cmd.request->logical_scope_id == "pal:resident" &&
                    !(cmd.cache_scope && cmd.cache_scope->compact_claim))
                    sealed_round_layout =
                        sealed_round_wire_layout(*cmd.request, cmd.context.sealed_round_through);
            }
            auto const& wire_input = sealed_round_layout ? *sealed_round_layout : *cmd.request;
            bool stateful = false;
            if constexpr (requires {
                              Converter::stateful_generation(config);
                              Converter::prepare_stateful(
                                  config, *cmd.request, cmd.cache_scope, std::move(cmd.context),
                                  cmd.streaming, projection, wire_storage, generation_policy_owner,
                                  attempt, evidence);
                          }) {
                stateful = Converter::stateful_generation(config);
                if (stateful) {
                    if constexpr (requires {
                                      Converter::configure_generation(attempt, !cmd.expected_wire);
                                  })
                        Converter::configure_generation(attempt, !cmd.expected_wire);
                    prepared = Converter::prepare_stateful(
                        config, wire_input, cmd.cache_scope, std::move(cmd.context), cmd.streaming,
                        projection, wire_storage, generation_policy_owner, attempt, evidence);
                }
            }
            if (!stateful && cmd.cache_scope)
                return complete<GenerateResult>(
                    done, invalid_shape_request("cache scope requires a stateful native shape"));
            if (!stateful) {
                if (cmd.request->has_prefix()) {
                    if (!wire_storage)
                        return complete<GenerateResult>(
                            done, failure(FailureKind::unsupported, Extent::not_submitted,
                                          "frozen projection requires resident wire storage"));
                    prepared = projection.encode(
                        config, wire_input, cmd.streaming, *wire_storage,
                        [&](ir::MessageRange segment) {
                            return validate_messages(config, segment, features);
                        },
                        &evidence, contiguous);
                } else if constexpr (requires {
                                         Converter::encode(config, *cmd.request, cmd.streaming,
                                                           evidence);
                                     })
                    prepared = Converter::encode(config, *cmd.request, cmd.streaming, evidence);
                else
                    prepared = Converter::encode(config, *cmd.request, cmd.streaming);
            }
            if (auto* failed = std::get_if<Failure>(&prepared))
                return complete<GenerateResult>(done, std::move(*failed));
            auto request = std::move(std::get<http::Request>(prepared));
            request.timeout_ms = cmd.timeout_ms;
            request.timeout_mode = http::TimeoutMode::network_inactivity;
            auto measured = wire_size(request);
            if (auto* error = std::get_if<Failure>(&measured))
                return complete<GenerateResult>(done, std::move(*error));
            auto wire_bytes = std::get<0>(measured);
            if (cmd.expected_wire) {
                // The transitional compatibility proof is explicitly optional;
                // it may materialize the chunk manifest for exact semantic parity.
                // Native-owned projections omit the proof and never copy L bytes.
                std::string proof_body;
                std::string_view proof_view;
                if (request.chunk_body) {
                    if (wire_bytes > std::numeric_limits<std::size_t>::max())
                        return complete<GenerateResult>(done,
                                                        failure(FailureKind::invalid_request));
                    proof_body.reserve(static_cast<std::size_t>(wire_bytes));
                    for (auto const& chunk : request.chunk_body->chunks)
                        proof_body.append(chunk.bytes());
                    proof_view = proof_body;
                } else if (request.body)
                    proof_view = *request.body;
                else
                    return complete<GenerateResult>(done, failure(FailureKind::invalid_request));
                auto actual = ir::parse_json(proof_view);
                if (!std::holds_alternative<ir::Json>(actual) ||
                    !wire_equal(std::get<ir::Json>(actual), *cmd.expected_wire))
                    return complete<GenerateResult>(
                        done,
                        failure(FailureKind::unsupported, Extent::not_submitted,
                                "native wire projection differs from the compatibility proof"));
            }
            if constexpr (requires {
                              Converter::prepare_evidence(generation_evidence_cache, config,
                                                          *cmd.request, wire_storage, evidence);
                          })
                if (auto error = Converter::prepare_evidence(generation_evidence_cache, config,
                                                             *cmd.request, wire_storage, evidence))
                    return complete<GenerateResult>(done, std::move(*error));
            std::unique_ptr<ResponseHook> hook;
            if (config.response_hooks) {
                auto started = (*config.response_hooks)->start(cmd.request);
                if (auto* error = std::get_if<Failure>(&started))
                    return complete<GenerateResult>(done, std::move(*error));
                hook = std::move(std::get<0>(started));
                if (!hook)
                    return complete<GenerateResult>(
                        done, invalid_shape_request("model response hook did not bind"));
            }
            // Prepare the entire stream slot before issuing external I/O.
            auto id = next_id;
            // Construct the immovable semantic writer in its stable owner slot.
            auto [where, inserted] =
                streams.try_emplace(id, std::move(request), std::move(cmd.response_message_id),
                                    cmd.streaming, std::move(attempt), std::move(hook));
            if (!inserted)
                return complete<GenerateResult>(done, failure(FailureKind::unavailable));
            if constexpr (requires { Converter::decoder_parent(where->second.policy_attempt); })
                if (stateful)
                    where->second.wire_send = WireSendReceipt{
                        wire_bytes, bool(Converter::decoder_parent(where->second.policy_attempt))};
            unpublished.attempt = nullptr;
            ++next_id;
            return complete<GenerateResult>(done,
                                            StreamOpened{{id}, wire_bytes, std::move(evidence)});
        }
        template <class Done> portal::async_submission execute(PrepareKeepalive cmd, Done done) {
            if constexpr (requires {
                              Converter::prepare_keepalive(generation_policy_owner, cmd.ticket);
                          }) {
                if (!cmd.timeout_ms)
                    return complete<GenerateResult>(
                        done, invalid_shape_request("invalid keepalive timeout"));
                if (!next_id || streams.size() + auxiliaries.size() >= 8)
                    return complete<GenerateResult>(done, failure(FailureKind::unavailable));
                auto prepared = Converter::prepare_keepalive(generation_policy_owner, cmd.ticket);
                if (auto* error = std::get_if<Failure>(&prepared))
                    return complete<GenerateResult>(done, std::move(*error));
                auto request = std::move(std::get<0>(prepared));
                request.timeout_ms = cmd.timeout_ms;
                request.timeout_mode = http::TimeoutMode::total;
                auto size = wire_size(request);
                if (auto* error = std::get_if<Failure>(&size))
                    return complete<GenerateResult>(done, std::move(*error));
                auto id = next_id;
                if (!streams
                         .try_emplace(id, std::move(request),
                                      Operation(KeepaliveOp{std::move(cmd.ticket)}))
                         .second)
                    return complete<GenerateResult>(done, failure(FailureKind::unavailable));
                ++next_id;
                return complete<GenerateResult>(done, StreamOpened{{id}, std::get<0>(size)});
            } else
                return complete<GenerateResult>(done,
                                                unsupported_request("shape keepalive unavailable"));
        }
        template <class Done> portal::async_submission execute(DropKeepalive cmd, Done done) {
            if constexpr (requires {
                              Converter::drop_keepalive(generation_policy_owner, cmd.ticket);
                          })
                Converter::drop_keepalive(generation_policy_owner, cmd.ticket);
            return complete<CloseResult>(done, Joined{});
        }
        template <class Done> portal::async_submission execute(Next cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end())
                return complete<Observation>(done, failure(FailureKind::closed));
            auto& s = it->second;
            if (s.phase.state() == ShapeStreamMachine::State::Joined)
                return complete<Observation>(done, failure(FailureKind::closed));
            if (s.pulling)
                return complete<Observation>(done, failure(FailureKind::unavailable));
            if (s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                discard_policy(s.policy_attempt);
                if (!s.phase.template dispatch<ShapeStreamMachine::Event::Join>())
                    shape_stream_invariant();
                streams.erase(it);
                return complete<Observation>(done, Cancelled{});
            }
            if (s.phase.state() == ShapeStreamMachine::State::Prepared) {
                if (!s.prepared)
                    shape_stream_invariant();
                if (auto* heartbeat = std::get_if<KeepaliveOp>(&s.operation)) {
                    bool current = false;
                    if constexpr (requires {
                                      Converter::keepalive_current(generation_policy_owner,
                                                                   heartbeat->ticket);
                                  })
                        current = Converter::keepalive_current(generation_policy_owner,
                                                               heartbeat->ticket);
                    if (!current) {
                        if (!s.phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                            shape_stream_invariant();
                        streams.erase(it);
                        return complete<Observation>(done, failure(FailureKind::closed,
                                                                   Extent::not_submitted,
                                                                   "retired keepalive carrier"));
                    }
                }
                if (auto error = admit_policy(s.policy_attempt)) {
                    discard_policy(s.policy_attempt);
                    if (!s.phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                        shape_stream_invariant();
                    streams.erase(it);
                    return complete<Observation>(done, std::move(*error));
                }
                auto admitted = io->submit(std::move(*s.prepared));
                s.prepared.reset();
                if (auto* failed = std::get_if<http::Failure>(&admitted)) {
                    discard_policy(s.policy_attempt);
                    if (!s.phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                        shape_stream_invariant();
                    streams.erase(it);
                    return complete<Observation>(done, lower_failure(*failed));
                }
                s.lower = std::get<http::RequestId>(admitted);
                if (!s.phase.template dispatch<ShapeStreamMachine::Event::Submit>())
                    shape_stream_invariant();
            }
            if ((s.phase.state() == ShapeStreamMachine::State::Submitted ||
                 s.phase.state() == ShapeStreamMachine::State::TerminalStaged) &&
                s.pending_index < s.pending.size()) {
                auto value = std::move(s.pending[s.pending_index++]);
                if (s.pending_index == s.pending.size()) {
                    s.pending.clear();
                    s.pending_index = 0;
                }
                return complete<Observation>(done, std::move(value));
            }
            auto receiver = http::owned_receiver([this, id = cmd.id.value, done](
                                                     http::Observation&& value) mutable noexcept {
                auto it = streams.find(id);
                if (it == streams.end())
                    std::terminate();
                auto& s = it->second;
                if (!s.pulling)
                    shape_stream_invariant();
                s.pulling = false;
                bool terminal = std::holds_alternative<http::End>(value) ||
                                std::holds_alternative<http::Failure>(value) ||
                                std::holds_alternative<http::Cancelled>(value);
                Observation result = Activity{};
                // A semantic terminal marker is not the lower request's
                // joined receipt. Stage it, cancel unread tail, then consume
                // the actual physical terminal on a later pull.
                auto stage = [&](Observation value) {
                    if (!s.phase.template dispatch<ShapeStreamMachine::Event::Stage>())
                        shape_stream_invariant();
                    s.terminal_candidate.emplace(std::move(value));
                    if (!io->cancel(s.lower))
                        s.terminal_candidate.emplace(
                            failure(FailureKind::transport, Extent::unknown));
                };
                if (auto* f = std::get_if<http::Failure>(&value))
                    result = lower_failure(*f);
                else if (terminal && s.phase.state() == ShapeStreamMachine::State::Cancelling)
                    result = Cancelled{};
                else if (terminal && s.phase.state() == ShapeStreamMachine::State::TerminalStaged) {
                    if (!s.terminal_candidate)
                        shape_stream_invariant();
                    result = std::move(*s.terminal_candidate);
                } else if (std::holds_alternative<http::Cancelled>(value))
                    result = Cancelled{};
                else if (s.phase.state() == ShapeStreamMachine::State::Cancelling ||
                         s.phase.state() == ShapeStreamMachine::State::TerminalStaged)
                    result = Activity{};
                else if (auto* h = std::get_if<http::Head>(&value)) {
                    s.status = h->status;
                    s.framing = h->framing;
                    if constexpr (requires {
                                      Converter::observe_headers(
                                          s.policy_attempt,
                                          std::span<const http::Header>(h->headers));
                                  })
                        Converter::observe_headers(s.policy_attempt,
                                                   std::span<const http::Header>(h->headers));
                    result = Activity{h->status, std::move(h->headers), {}, s.wire_send};
                } else if (auto* c = std::get_if<http::Chunk>(&value))
                    s.body.append(c->bytes);
                else if (std::holds_alternative<http::End>(value)) {
                    if (!s.status)
                        result = failure(FailureKind::protocol, Extent::unknown);
                    else if (*s.status < 200 || *s.status >= 300) {
                        auto f = failure(FailureKind::provider, Extent::submitted);
                        f.http_status = s.status;
                        attach_provider_detail(f, ir::parse_json(s.body));
                        result = std::move(f);
                    } else if (s.framing == http::ReceivedFraming::sse) {
                        if (!s.decoder)
                            result = failure(FailureKind::protocol, Extent::submitted);
                        else
                            result = adapt_end(s, std::move(*s.decoder).finish(config));
                    } else {
                        auto parsed = ir::parse_json(s.body);
                        if (auto* error = std::get_if<ir::Error>(&parsed))
                            result = ir_protocol_failure(*error);
                        else
                            result = adapt_end(s, decode_body(s, std::get<0>(std::move(parsed))));
                    }
                } else if (auto* event = std::get_if<http::SseEvent>(&value)) {
                    if (!s.status || !s.decoder)
                        stage(failure(FailureKind::protocol, Extent::submitted));
                    else if (*s.status < 200 || *s.status >= 300) {
                        auto f = failure(FailureKind::provider, Extent::submitted);
                        f.http_status = s.status;
                        attach_provider_detail(f, ir::parse_json(event->data));
                        stage(std::move(f));
                    } else {
                        auto decoded = adapt_batch(s, s.decoder->feed(config, *event));
                        if (semantic_terminal(decoded.first)) {
                            if (!decoded.tail.empty())
                                stage(invalid_shape_response("observations after terminal"));
                            else
                                stage(std::move(decoded.first));
                        } else {
                            auto end = decoded.tail.end();
                            bool last_terminal =
                                !decoded.tail.empty() && semantic_terminal(decoded.tail.back());
                            if (last_terminal)
                                --end;
                            if (std::any_of(decoded.tail.begin(), end, semantic_terminal))
                                stage(invalid_shape_response("terminal inside observation batch"));
                            else {
                                if (last_terminal) {
                                    stage(std::move(decoded.tail.back()));
                                    decoded.tail.pop_back();
                                }
                                result = std::move(decoded.first);
                                s.pending = std::move(decoded.tail);
                                s.pending_index = 0;
                            }
                        }
                    }
                    if (s.status && *s.status >= 200 && *s.status < 300 && event->data != "[DONE]")
                        retain_diagnostic_frame(s, std::move(event->data));
                }
                if (terminal) {
                    // Retry only a specifically classified stale provider parent,
                    // after the original lower request physically joined. The model
                    // removes that parent and transfers its exact full-wire fallback
                    // once. No new engine, credentials or endpoint are consulted.
                    if constexpr (requires {
                                      Converter::retry_generation(generation_policy_owner,
                                                                  s.policy_attempt,
                                                                  std::declval<Failure const&>());
                                  }) {
                        if (auto* rejected = std::get_if<Failure>(&result);
                            rejected && s.status && *s.status == 404 &&
                            s.phase.state() != ShapeStreamMachine::State::Cancelling &&
                            s.pending.empty()) {
                            if (auto retry = Converter::retry_generation(
                                    generation_policy_owner, s.policy_attempt, *rejected)) {
                                retry->timeout_ms = s.timeout_ms;
                                retry->timeout_mode = http::TimeoutMode::network_inactivity;
                                auto measured = wire_size(*retry);
                                if (auto* error = std::get_if<Failure>(&measured)) {
                                    error->extent = Extent::submitted;
                                    result = std::move(*error);
                                } else {
                                    if (!s.phase
                                             .template dispatch<ShapeStreamMachine::Event::Retry>())
                                        shape_stream_invariant();
                                    s.prepared.emplace(std::move(*retry));
                                    s.lower = {0};
                                    s.status.reset();
                                    s.body.clear();
                                    s.terminal_candidate.reset();
                                    s.diagnostic_frames.reset();
                                    s.pending_index = 0;
                                    s.wire_send = WireSendReceipt{std::get<0>(measured), false};
                                    s.reset_decoder();
                                    (void)complete<Observation>(done, Activity{});
                                    return;
                                }
                            }
                        }
                    }
                    if (!s.phase.template dispatch<ShapeStreamMachine::Event::Join>())
                        shape_stream_invariant();
                    if (auto* counted = std::get_if<Counted>(&result)) {
                        auto* operation = std::get_if<CountOp>(&s.operation);
                        if (!operation)
                            shape_stream_invariant();
                        count_cache.remember(operation->digest, *counted);
                    }
                    auto policy_join = join_policy(s.policy_attempt, result);
                    if (auto* error = std::get_if<Failure>(&policy_join)) {
                        error->extent = Extent::submitted;
                        result = std::move(*error);
                    }
                    if (failed_generation(s, result) && std::holds_alternative<http::End>(value) &&
                        s.status && *s.status >= 200 && *s.status < 300 &&
                        s.framing != http::ReceivedFraming::sse)
                        retain_diagnostic_frame(s, std::move(s.body));
                    if constexpr (requires(Failure const& error) {
                                      Converter::report_compact_failure(error, s.status, s.framing,
                                                                        s.body.size());
                                  }) {
                        if (auto* error = std::get_if<Failure>(&result);
                            error && std::holds_alternative<CompactOp>(s.operation))
                            Converter::report_compact_failure(*error, s.status, s.framing,
                                                              s.body.size());
                    }
                    finish_diagnostic(s, result);
                    if (std::holds_alternative<Failure>(policy_join) || !std::get<0>(policy_join))
                        streams.erase(it);
                    else {
                        // Only the bounded acceptance receipt survives physical join.
                        // Provider buffers, parser and staged semantic values are done.
                        s.lower = {0};
                        s.decoder.reset();
                        s.response_hook.reset();
                        s.terminal_candidate.reset();
                        std::string{}.swap(s.body);
                        std::vector<Observation>{}.swap(s.pending);
                        s.pending_index = 0;
                    }
                }
                (void)complete<Observation>(done, std::move(result));
            });
            if (!receiver)
                return complete<Observation>(done,
                                             failure(FailureKind::unavailable, Extent::unknown));
            s.pulling = true;
            if (io->next(s.lower, std::move(receiver)) != http::NextAdmission::queued) {
                s.pulling = false;
                Observation failed = failure(FailureKind::unavailable, Extent::unknown);
                finish_diagnostic(s, failed);
                return complete<Observation>(done, std::move(failed));
            }
            return portal::async_submission::accept();
        }
        template <class Done> portal::async_submission execute(Cancel cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end()) {
                if (cmd.id.value && cmd.id.value < next_id)
                    return complete<CancelResult>(done, CancelSignalled{});
                return complete<CancelResult>(done, failure(FailureKind::closed));
            }
            auto& s = it->second;
            if (s.phase.state() == ShapeStreamMachine::State::Joined) {
                discard_policy(s.policy_attempt);
                streams.erase(it);
                return complete<CancelResult>(done, CancelSignalled{});
            }
            if (s.phase.state() == ShapeStreamMachine::State::Prepared ||
                s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                s.prepared.reset();
                discard_policy(s.policy_attempt);
                if (!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                    shape_stream_invariant();
                return complete<CancelResult>(done, CancelSignalled{});
            }
            if (!io->cancel(s.lower))
                return complete<CancelResult>(done,
                                              failure(FailureKind::transport, Extent::unknown));
            if (!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                shape_stream_invariant();
            s.terminal_candidate.reset();
            s.pending.clear();
            s.pending_index = 0;
            return complete<CancelResult>(done, CancelSignalled{});
        }
        template <class Done> portal::async_submission execute(DeactivateTransport, Done done) {
            return complete<CloseResult>(done, Joined{});
        }
        template <class Done> portal::async_submission execute(RetireCacheTurn cmd, Done done) {
            if (cmd.turn.empty())
                return complete<CacheRetireResult>(
                    done, invalid_shape_request("empty cache turn retirement"));
            if constexpr (requires {
                              Converter::retire_cache_turn(generation_policy_owner, cmd.turn);
                          })
                return complete<CacheRetireResult>(
                    done, CacheTurnRetired{
                              Converter::retire_cache_turn(generation_policy_owner, cmd.turn)});
            return complete<CacheRetireResult>(done, CacheTurnRetired{});
        }
        template <class Done> portal::async_submission execute(Close cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end()) {
                if (cmd.disposition == GenerationDisposition::accept)
                    return complete<CloseResult>(
                        done, failure(FailureKind::closed, Extent::unknown,
                                      "generation acceptance receipt unavailable"));
                if (cmd.id.value && cmd.id.value < next_id)
                    return complete<CloseResult>(done, Joined{});
                return complete<CloseResult>(done, failure(FailureKind::closed));
            }
            auto& s = it->second;
            if (s.phase.state() == ShapeStreamMachine::State::Joined) {
                Joined receipt;
                if (cmd.disposition == GenerationDisposition::accept) {
                    auto accepted = accept_policy(s.policy_attempt, cmd.keepalive_authorized);
                    if (auto* error = std::get_if<Failure>(&accepted)) {
                        error->extent = Extent::submitted;
                        return complete<CloseResult>(done, std::move(*error));
                    }
                    receipt = std::move(std::get<0>(accepted));
                } else
                    discard_policy(s.policy_attempt);
                streams.erase(it);
                return complete<CloseResult>(done, std::move(receipt));
            }
            if (cmd.disposition == GenerationDisposition::accept)
                return complete<CloseResult>(
                    done, failure(FailureKind::invalid_request, Extent::unknown,
                                  "generation acceptance requires physical join"));
            if (s.phase.state() == ShapeStreamMachine::State::Prepared ||
                s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                s.prepared.reset();
                discard_policy(s.policy_attempt);
                if (!s.phase.template dispatch<ShapeStreamMachine::Event::Join>())
                    shape_stream_invariant();
                streams.erase(it);
                return complete<CloseResult>(done, Joined{});
            }
            // The outstanding pull must join before a second borrow is issued.
            if (s.pulling)
                return complete<CloseResult>(done,
                                             failure(FailureKind::unavailable, Extent::unknown));
            auto receiver = http::owned_receiver(
                [this, id = cmd.id.value, done](http::Observation&& value) mutable noexcept {
                    auto it = streams.find(id);
                    if (it == streams.end())
                        std::terminate();
                    if (!it->second.pulling)
                        shape_stream_invariant();
                    it->second.pulling = false;
                    if (std::holds_alternative<http::End>(value) ||
                        std::holds_alternative<http::Cancelled>(value) ||
                        std::holds_alternative<http::Failure>(value)) {
                        if (!it->second.phase.template dispatch<ShapeStreamMachine::Event::Join>())
                            shape_stream_invariant();
                        discard_policy(it->second.policy_attempt);
                        streams.erase(it);
                        (void)complete<CloseResult>(done, Joined{});
                    } else
                        (void)complete<CloseResult>(
                            done, failure(FailureKind::transport, Extent::unknown));
                });
            if (!receiver)
                return complete<CloseResult>(done,
                                             failure(FailureKind::unavailable, Extent::unknown));
            if (!io->cancel(s.lower))
                return complete<CloseResult>(done,
                                             failure(FailureKind::transport, Extent::unknown));
            if (!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                shape_stream_invariant();
            s.terminal_candidate.reset();
            s.pending.clear();
            s.pending_index = 0;
            s.pulling = true;
            if (io->next(s.lower, std::move(receiver)) != http::NextAdmission::queued) {
                s.pulling = false;
                return complete<CloseResult>(done,
                                             failure(FailureKind::unavailable, Extent::unknown));
            }
            return portal::async_submission::accept();
        }
        void resume_exchange(std::uint64_t id, http::Observation value) noexcept {
            auto where = auxiliaries.find(id);
            if (where == auxiliaries.end() || !where->second)
                json_exchange_invariant();
            // Settlement may erase the owner slot while it completes the Portal
            // callback. Keep the sole operation value on this synchronous stack.
            auto exchange = std::move(where->second);
            exchange->resume(std::move(value));
            // A settled callback may release its generation pin. Do not touch
            // the context afterwards. An unresolved join retains the empty
            // owner slot as the quarantine fence.
            if (exchange->settled())
                return;
            auto current = auxiliaries.find(id);
            if (current == auxiliaries.end() || current->second)
                json_exchange_invariant();
            current->second = std::move(exchange);
        }
        template <class Result, auto Decode, class Done, class JoinedEffect>
        portal::async_submission start_exchange(http::Request request, Done done,
                                                JoinedEffect joined_effect) {
            auto id = next_aux;
            if (!id || streams.size() + auxiliaries.size() >= 8)
                return complete<Result>(done, failure(FailureKind::unavailable));
            auto settlement = [this, id, done, joined_effect = std::move(joined_effect)](
                                  Result value, JoinState joined) mutable noexcept {
                if (joined == JoinState::joined) {
                    auxiliaries.erase(id);
                    joined_effect(value);
                }
                (void)complete<Result>(done, std::move(value));
            };
            auto receiver = [this, id]() noexcept {
                return http::owned_receiver([this, id](http::Observation&& value) noexcept {
                    resume_exchange(id, std::move(value));
                });
            };
            using Exchange = JsonExchange<Result, Decode, decltype(settlement), decltype(receiver)>;
            auto exchange = std::unique_ptr<Exchange>(
                new (std::nothrow) Exchange(io, std::move(settlement), std::move(receiver)));
            if (!exchange)
                return complete<Result>(done, failure(FailureKind::unavailable));
            auto [where, inserted] = auxiliaries.emplace(id, nullptr);
            if (!inserted)
                return complete<Result>(done, failure(FailureKind::unavailable));
            auto admitted = io->submit(std::move(request));
            if (auto* error = std::get_if<http::Failure>(&admitted)) {
                auxiliaries.erase(where);
                return complete<Result>(done, lower_failure(*error));
            }
            ++next_aux;
            exchange->start(std::get<http::RequestId>(admitted));
            if (!exchange->settled()) {
                auto current = auxiliaries.find(id);
                if (current == auxiliaries.end() || current->second)
                    json_exchange_invariant();
                current->second = std::move(exchange);
            }
            return portal::async_submission::accept();
        }
        struct PreparedCompact {
            http::Request request;
            std::optional<std::uint64_t> marker_count;
        };
        ShapeResult<PreparedCompact> prepare_compact(Compact cmd) {
            if constexpr (!supports_compact)
                return failure(FailureKind::unsupported);
            else {
                if (!policy.compact)
                    return failure(FailureKind::unsupported);
                if (!cmd.timeout_ms || !cmd.target_input_tokens)
                    return invalid_shape_request("invalid compact admission");
                if (auto error = validate_basic(config, cmd.request, features))
                    return std::move(*error);
                if (cmd.request->has_prefix() && !cmd.full_projection)
                    return unsupported_request("compact requires exact full projection");
                ShapeResult<http::Request> prepared;
                std::uint64_t marker_count = 0;
                if (cmd.request->has_prefix() && wire_storage) {
                    if constexpr (requires { Converter::compact_projection_purpose(config); }) {
                        prepared = compact_projection.encode_with(
                            config, *cmd.request, *wire_storage,
                            [&](ir::MessageRange segment) {
                                return validate_messages(config, segment, features);
                            },
                            [&](EndpointConfig const& c,
                                typename Converter::ProjectionState& current, ir::Json& root) {
                                return Converter::prepare_compact_http(c, *cmd.request, current,
                                                                       root, marker_count);
                            },
                            true, Converter::compact_projection_purpose(config));
                    } else
                        prepared = compact_projection.encode_with(
                            config, *cmd.request, *wire_storage,
                            [&](ir::MessageRange segment) {
                                return validate_messages(config, segment, features);
                            },
                            Converter::prepare_compact_http, true);
                } else if constexpr (requires {
                                         Converter::encode_compact(config, *cmd.request,
                                                                   marker_count);
                                     })
                    prepared = Converter::encode_compact(config, *cmd.request, marker_count);
                else
                    prepared = Converter::encode_compact(config, *cmd.request);
                if (auto* error = std::get_if<Failure>(&prepared))
                    return std::move(*error);
                auto request = std::move(std::get<0>(prepared));
                request.timeout_ms = cmd.timeout_ms;
                request.timeout_mode = http::TimeoutMode::network_inactivity;
                if constexpr (requires {
                                  Converter::encode_compact(config, *cmd.request, marker_count);
                              })
                    return PreparedCompact{std::move(request), marker_count};
                else
                    return PreparedCompact{std::move(request), {}};
            }
        }
        struct PreparedCount {
            http::Request request;
            CountDigest key;
        };
        using CountPreparation = std::variant<PreparedCount, Counted, Failure>;
        CountPreparation prepare_count(Count cmd) {
            if constexpr (!supports_count)
                return failure(FailureKind::unsupported);
            else {
                if (!policy.count)
                    return failure(FailureKind::unsupported);
                if (!cmd.timeout_ms)
                    return invalid_shape_request("invalid count timeout");
                if (auto error = validate_basic(config, cmd.request, features))
                    return std::move(*error);
                if (cmd.request->has_prefix() && !cmd.full_projection)
                    return unsupported_request("count requires exact full projection");
                ShapeResult<http::Request> prepared;
                if constexpr (requires(EndpointConfig const& c, ir::Json& root) {
                                  Converter::prepare_count_http(c, root, cmd.mode);
                              }) {
                    if (cmd.request->has_prefix() && wire_storage) {
                        auto purpose = ProjectionPurpose::ordinary;
                        if constexpr (requires { Converter::count_projection_purpose(config); })
                            purpose = Converter::count_projection_purpose(config);
                        auto omit = cmd.mode == CountMode::compact_source;
                        auto use = ProjectionUse::encode;
                        auto* cache = omit ? &compact_projection : &projection;
                        if (!omit && purpose == ProjectionPurpose::raw_marker_auxiliary) {
                            if (projection.can_inspect_prefix(*cmd.request, false, purpose))
                                use = ProjectionUse::inspect;
                            else {
                                if (!raw_count_projection)
                                    raw_count_projection.reset(new (std::nothrow)
                                                                   ProjectionCache<Converter>());
                                if (!raw_count_projection)
                                    return failure(FailureKind::unavailable);
                                cache = raw_count_projection.get();
                            }
                        }
                        prepared = cache->encode_with(
                            config, *cmd.request, *wire_storage,
                            [&](ir::MessageRange segment) {
                                return validate_messages(config, segment, features);
                            },
                            [mode = cmd.mode](EndpointConfig const& c, ir::Json& root) {
                                return Converter::prepare_count_http(c, root, mode);
                            },
                            omit, purpose, use);
                        if (use == ProjectionUse::inspect &&
                            std::holds_alternative<http::Request>(prepared))
                            raw_count_projection.reset();
                    } else
                        prepared = Converter::encode_count(config, *cmd.request, cmd.mode);
                } else
                    prepared = Converter::encode_count(config, *cmd.request, cmd.mode);
                if (auto* error = std::get_if<Failure>(&prepared))
                    return std::move(*error);
                auto request = std::move(std::get<0>(prepared));
                auto digest = count_digest(request);
                if (auto* error = std::get_if<Failure>(&digest))
                    return std::move(*error);
                auto key = std::get<0>(digest);
                if (auto counted = count_cache.get(key))
                    return *counted;
                request.timeout_ms = cmd.timeout_ms;
                request.timeout_mode = http::TimeoutMode::network_inactivity;
                request.max_response_bytes = 1024 * 1024;
                return PreparedCount{std::move(request), key};
            }
        }
        template <class Done> portal::async_submission execute(Compact cmd, Done done) {
            if constexpr (!supports_compact)
                return complete<CompactResult>(done, failure(FailureKind::unsupported));
            else {
                auto prepared = prepare_compact(std::move(cmd));
                if (auto* error = std::get_if<Failure>(&prepared))
                    return complete<CompactResult>(done, std::move(*error));
                return start_exchange<CompactResult, Converter::decode_compact>(
                    std::move(std::get<0>(prepared).request), std::move(done),
                    [](CompactResult const&) noexcept {});
            }
        }
        template <class Done> portal::async_submission execute(Count cmd, Done done) {
            if constexpr (!supports_count)
                return complete<CountResult>(done, failure(FailureKind::unsupported));
            else {
                auto prepared = prepare_count(std::move(cmd));
                if (auto* error = std::get_if<Failure>(&prepared))
                    return complete<CountResult>(done, std::move(*error));
                if (auto* cached = std::get_if<Counted>(&prepared))
                    return complete<CountResult>(done, *cached);
                auto value = std::move(std::get<PreparedCount>(prepared));
                return start_exchange<CountResult, Converter::decode_count>(
                    std::move(value.request), std::move(done),
                    [this, key = value.key](CountResult const& result) noexcept {
                        if (auto* counted = std::get_if<Counted>(&result))
                            count_cache.remember(key, *counted);
                    });
            }
        }
        template <class Done> portal::async_submission execute(PrepareAux cmd, Done done) {
            http::Request request;
            Operation operation;
            std::optional<std::uint64_t> compact_marker_count;
            if (cmd.kind == AuxKind::describe_compact) {
                if constexpr (requires { Converter::describe_compact(config, *cmd.request); }) {
                    if (!policy.compact)
                        return complete<AuxPrepareResult>(done, failure(FailureKind::unsupported));
                    if (auto error = validate_basic(config, cmd.request, features))
                        return complete<AuxPrepareResult>(done, std::move(*error));
                    if (cmd.request->has_prefix() && !cmd.full_projection)
                        return complete<AuxPrepareResult>(
                            done,
                            unsupported_request("compact evidence requires exact projection"));
                    auto evidence = [&]() -> DescribeCompactResult {
                        if constexpr (requires(typename Converter::ProjectionState const& s) {
                                          Converter::describe_projection(*cmd.request, s);
                                      }) {
                            if (cmd.request->has_prefix() && wire_storage) {
                                auto purpose = ProjectionPurpose::ordinary;
                                if constexpr (requires {
                                                  Converter::count_projection_purpose(config);
                                              })
                                    purpose = Converter::count_projection_purpose(config);
                                return compact_projection.template project<CompactionEvidence>(
                                    config, *cmd.request, *wire_storage,
                                    [&](ir::MessageRange segment) {
                                        return validate_messages(config, segment, features);
                                    },
                                    true, ProjectionUse::inspect,
                                    [&](typename Converter::ProjectionState const& state,
                                        ir::Json const&) {
                                        return Converter::describe_projection(*cmd.request, state);
                                    },
                                    purpose);
                            }
                        }
                        return Converter::describe_compact(config, *cmd.request);
                    }();
                    if (auto* error = std::get_if<Failure>(&evidence))
                        return complete<AuxPrepareResult>(done, std::move(*error));
                    return complete<AuxPrepareResult>(
                        done, std::move(std::get<CompactionEvidence>(evidence)));
                } else
                    return complete<AuxPrepareResult>(done, failure(FailureKind::unsupported));
            }
            if (cmd.kind == AuxKind::count) {
                auto prepared = prepare_count(
                    {std::move(cmd.request), cmd.timeout_ms, cmd.mode, cmd.full_projection});
                if (auto* error = std::get_if<Failure>(&prepared))
                    return complete<AuxPrepareResult>(done, std::move(*error));
                if (auto* cached = std::get_if<Counted>(&prepared))
                    return complete<AuxPrepareResult>(done, *cached);
                auto value = std::move(std::get<PreparedCount>(prepared));
                request = std::move(value.request);
                operation = CountOp{value.key};
            } else if (cmd.kind == AuxKind::compact) {
                auto prepared = prepare_compact({std::move(cmd.request), cmd.target_input_tokens,
                                                 cmd.timeout_ms, cmd.full_projection});
                if (auto* error = std::get_if<Failure>(&prepared))
                    return complete<AuxPrepareResult>(done, std::move(*error));
                auto value = std::move(std::get<0>(prepared));
                request = std::move(value.request);
                compact_marker_count = value.marker_count;
                operation = CompactOp{};
            } else
                return complete<AuxPrepareResult>(
                    done, invalid_shape_request("invalid auxiliary operation"));
            if (!next_id || streams.size() + auxiliaries.size() >= 8)
                return complete<AuxPrepareResult>(done, failure(FailureKind::unavailable));
            auto measured = wire_size(request);
            if (auto* error = std::get_if<Failure>(&measured))
                return complete<AuxPrepareResult>(done, std::move(*error));
            auto id = next_id;
            auto [where, inserted] =
                streams.try_emplace(id, std::move(request), std::move(operation));
            (void)where;
            if (!inserted)
                return complete<AuxPrepareResult>(done, failure(FailureKind::unavailable));
            ++next_id;
            return complete<AuxPrepareResult>(
                done, StreamOpened{{id}, std::get<0>(measured), {}, compact_marker_count});
        }
    };
    template <class C, class D> struct object_t {};
    template <class Signature> struct ResultOf;
    template <class R, class A> struct ResultOf<portal::free_callable<R(A)>> {
        using type = R;
    };
    template <class Symbol, class Contract, class Receiver, class Tuple>
    static auto prepare_async(std::shared_ptr<Receiver> receiver, Tuple args) {
        using Result = typename ResultOf<Contract>::type;
        return portal::make_invocation<Result>(
            std::move(receiver),
            [args = std::move(args)](Receiver& receiver, auto done) mutable noexcept {
                return receiver.context().execute(std::move(std::get<0>(args)), std::move(done));
            });
    }
};
template <class Converter>
Service* create_service(EndpointConfig const& config, IoPorts io) noexcept {
    using Backend = BasicHttpBackend<Converter>;
    if (!io.http || config.shape.value != Converter::shape || config.endpoint_id.empty() ||
        config.model_id.empty() || config.base_url.empty())
        return nullptr;
    auto policy = Backend::context::bind_policy(config);
    if (!policy)
        return nullptr;
    auto ctx = std::make_shared<typename Backend::context>(config, std::move(io.http),
                                                           std::move(io.wire_storage), *policy);
    using Delegate = portal::pal_model_service<typename Backend::context>;
    return new (std::nothrow)
        ServiceAdapter<Backend>(std::move(ctx), typename Delegate::object_t{});
}
inline void destroy_service(Service* s) noexcept {
    delete s;
}
}
