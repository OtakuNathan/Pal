#pragma once
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "output_recovery.hpp"
#if defined(PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native shape must compile with exceptions disabled"
#endif
#include "pal_native/model_service.hpp"
#include "codec_values.hpp"
#include "pal_native/storage/owner.hpp"
#include "pal_native/drain.hpp"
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
portal::async_submission complete(Done done, Value value) noexcept {
    done.finish(portal::async_result<Result>(Result(transfer::move(value))));
    return portal::async_submission::accept();
}

inline std::string trim_slash(std::string value) {
    while (!value.empty() && value.back() == '/')
        value.pop_back();
    return value;
}
// JSON object key order is not provider semantics. Array order and
// string-valued wire fields (including raw tool arguments) remain exact.
inline bool wire_equal(ir::Json const* left, ir::Json const* right) {
    if (left->is_object() && right->is_object()) {
        if (left->size() != right->size())
            return false;
        for (auto it = left->begin(); it != left->end(); ++it) {
            auto found = right->find(it.key());
            if (found == right->end() || !wire_equal(&it.value(), &found.value()))
                return false;
        }
        return true;
    }
    if (left->is_array() && right->is_array()) {
        if (left->size() != right->size())
            return false;
        for (std::size_t i = 0; i < left->size(); ++i)
            if (!wire_equal(&(*left)[i], &(*right)[i]))
                return false;
        return true;
    }
    return *left == *right;
}
struct ShapeStreamMachine final : jacquard::ShapeStreamPhase::Machine<ShapeStreamMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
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
    // Model options are part of every wire converter's binding contract.
    static_assert(
        requires(std::string_view key, ir::Json const* value) {
            { Converter::validate_model_option(key, value) } -> std::same_as<bool>;
        }, "wire converter must validate endpoint options");
    using PolicyOwner = GenerationPolicyOwner<Converter>;
    using PolicyAttempt = typename PolicyOwner::Attempt;
    struct GenerateOp {};
    struct CountOp {
        CountDigest digest;
    };
    struct CompactOp {};
    struct KeepaliveOp {
        KeepaliveTicket ticket;
        auto prepare(typename PolicyOwner::State const* state) const {
            return Converter::prepare_keepalive(state, &ticket);
        }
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
        std::optional<std::string> body{std::in_place};
        std::optional<BoundedDiagnosticFrames> diagnostic_frames;
        std::optional<typename Converter::StreamDecoder> decoder;
        std::unique_ptr<ResponseHook> response_hook;
        std::optional<Observation> terminal_candidate;
        std::optional<std::vector<Observation>> pending;
        std::size_t pending_index = 0;
        bool pulling = false;
        std::uint32_t timeout_ms = 0;
        bool streaming = false;
        std::optional<WireSendReceipt> wire_send;
        [[no_unique_address]] PolicyAttempt policy_attempt;
        Stream(http::Request request, std::string message_id, bool streaming,
               std::optional<PolicyAttempt>* attempt, std::unique_ptr<ResponseHook> hook)
            : prepared(transfer::move(request)), response_message_id(transfer::move(message_id)),
              response_hook(transfer::move(hook)),
              policy_attempt(*std::exchange(*attempt, std::nullopt)) {
            timeout_ms = prepared->timeout_ms;
            this->streaming = streaming;
            reset_decoder();
        }
        void reset_decoder() {
            decoder.reset();
            if (streaming) {
                if constexpr (requires { Converter::decoder_parent(&policy_attempt); })
                    decoder.emplace(response_message_id,
                                    Converter::decoder_parent(&policy_attempt));
                else
                    decoder.emplace(response_message_id);
            }
        }
        Stream(http::Request request, Operation op)
            : operation(transfer::move(op)), prepared(transfer::move(request)) {}
        Stream(Stream const&) = delete;
        Stream& operator=(Stream const&) = delete;
    };
    struct context {
        using backend_t = BasicHttpBackend;
        EndpointConfig config;
        IoPort<HttpIo> io;
        IoPort<WireStorage> wire_storage;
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
            requires(EndpointConfig const* c, ir::Request const* r, ir::Json value) {
                {
                    Converter::encode_count(c, r, CountMode::generation)
                } -> std::same_as<ShapeResult<http::Request>>;
                { Converter::decode_count(transfer::move(value)) } -> std::same_as<CountResult>;
            };
        static constexpr bool supports_compact =
            requires(EndpointConfig const* c, ir::Request const* r, ir::Json value) {
                { Converter::encode_compact(c, r) } -> std::same_as<ShapeResult<http::Request>>;
                { Converter::decode_compact(transfer::move(value)) } -> std::same_as<CompactResult>;
            };
        struct ModelPolicy {
            bool count = false, compact = false;
        };
        static std::optional<ModelPolicy> bind_policy(EndpointConfig const* config) {
            auto const* options = &config->model_options;
            if (!options->is_object())
                return {};
            if ((options->contains("cache_marker_policy") ||
                 options->contains("compact_cache_marker_policy")) &&
                !config->strategy)
                return {};
            ModelPolicy policy;
            for (auto it = options->begin(); it != options->end(); ++it) {
                if (it.key() == "count_input" && supports_count && it->is_boolean())
                    policy.count = it->get<bool>();
                else if (it.key() == "compact" && supports_compact && it->is_boolean())
                    policy.compact = it->get<bool>();
                else if (it.key() == "replay_bindings" || it.key() == "replay_aliases") {
                    if (!replay_binding_option(config, it.key(), &*it))
                        return {};
                } else if (!Converter::validate_model_option(it.key(), &*it))
                    return {};
            }
            return policy;
        }
        ModelPolicy const policy;
        context(EndpointConfig c, IoPort<HttpIo> p, IoPort<WireStorage> storage, ModelPolicy value)
            : config(transfer::move(c)), io(transfer::move(p)),
              wire_storage(transfer::move(storage)), policy(value) {}
        static constexpr SemanticFeatures features = [] {
            if constexpr (requires { Converter::features; })
                return Converter::features;
            else
                return SemanticFeatures{};
        }();
        bool quiescent() const noexcept {
            return streams.empty() && auxiliaries.empty();
        }
        static ShapeResult<std::uint64_t> wire_size(http::Request const* request) {
            if (bool(request->body) == bool(request->chunk_body))
                return invalid_shape_request("invalid model wire body");
            std::uint64_t bytes = request->body ? request->body->size() : 0;
            if (request->chunk_body) {
                for (auto chunk = request->chunk_body->chunks.cbegin();
                     chunk != request->chunk_body->chunks.cend(); ++chunk) {
                    if (!*chunk ||
                        chunk->bytes().size() > std::numeric_limits<std::uint64_t>::max() - bytes)
                        return invalid_shape_request("invalid wire extent");
                    bytes += chunk->bytes().size();
                }
            }
            return bytes;
        }
        // Measurements belong to the request, before its sole owner hands it
        // to a stream or a one-shot exchange.
        struct Outbound {
            http::Request request;
            auto size() const {
                return wire_size(&request);
            }
            auto digest() const {
                return count_digest(&request);
            }
        };
        static bool failed_generation(Stream const* stream, Observation const* result) noexcept {
            if (!std::holds_alternative<GenerateOp>(stream->operation))
                return false;
            if (std::holds_alternative<Failure>(*result))
                return true;
            auto* completed = std::get_if<Completed>(result);
            return completed && completed->response &&
                   completed->response->finish_reason == ir::Finish::error;
        }
        static void retain_diagnostic_frame(Stream* stream, std::string data) {
            if (!std::holds_alternative<GenerateOp>(stream->operation))
                return;
            if (!stream->diagnostic_frames)
                stream->diagnostic_frames.emplace();
            stream->diagnostic_frames->observe(transfer::move(data));
        }
        static void finish_diagnostic(Stream* stream, Observation* result) {
            if (failed_generation(stream, result)) {
                if (!stream->diagnostic_frames)
                    stream->diagnostic_frames.emplace();
                auto pin = (*std::exchange(stream->diagnostic_frames, std::nullopt)).detach();
                if (auto* failure = std::get_if<Failure>(result))
                    failure->diagnostic_frames.swap(pin);
                else
                    std::get<Completed>(*result).diagnostic_frames.swap(pin);
            }
            stream->diagnostic_frames.reset();
        }
        Observation decode_body(Stream* stream, ir::Json value) {
            if (std::holds_alternative<KeepaliveOp>(stream->operation)) {
                if constexpr (requires {
                                  Converter::decode_keepalive(&config, transfer::move(value));
                              })
                    return Converter::decode_keepalive(&config, transfer::move(value));
                else if constexpr (requires { Converter::decode_keepalive(transfer::move(value)); })
                    return Converter::decode_keepalive(transfer::move(value));
                else
                    return failure(FailureKind::unsupported, Extent::submitted,
                                   "shape keepalive decoder unavailable");
            }
            if (std::holds_alternative<CountOp>(stream->operation)) {
                if constexpr (supports_count) {
                    auto counted = Converter::decode_count(transfer::move(value));
                    if (auto* result = std::get_if<Counted>(&counted))
                        return *result;
                    return std::get<Failure>(transfer::move(counted));
                } else
                    shape_stream_invariant();
            }
            if (std::holds_alternative<CompactOp>(stream->operation)) {
                if constexpr (supports_compact) {
                    auto compact = Converter::decode_compact(transfer::move(value));
                    if (std::holds_alternative<CompactionProposal>(compact))
                        return std::get<CompactionProposal>(transfer::move(compact));
                    return std::get<Failure>(transfer::move(compact));
                } else
                    shape_stream_invariant();
            }
            if constexpr (requires { Converter::decoder_parent(&stream->policy_attempt); })
                return Converter::decode(&config, transfer::move(value),
                                         std::exchange(stream->response_message_id, {}),
                                         Converter::decoder_parent(&stream->policy_attempt));
            else
                return Converter::decode(&config, transfer::move(value),
                                         std::exchange(stream->response_message_id, {}));
        }
        static ObservationBatchCore adapt_batch(Stream* stream, ObservationBatchCore batch) {
            if (!stream->response_hook)
                return batch;
            struct Adapted {
                ObservationBatchCore out;
                bool first = true, invalid = false;
                bool stopped() const {
                    return !first &&
                           semantic_terminal(out.tail.empty() ? &out.first : &out.tail.back());
                }
                void append(Observation value) {
                    if (stopped()) {
                        invalid = true;
                        return;
                    }
                    if (first) {
                        transfer::install(&out.first, transfer::move(value));
                        first = false;
                    } else
                        out.tail.push_back(transfer::move(value));
                }
                void adapt(ResponseHook* hook, Observation value) {
                    if (stopped()) {
                        // A hook refusal may terminate early. A successful terminal
                        // must never silently discard further source receipts.
                        if (!std::holds_alternative<Failure>(out.tail.empty() ? out.first
                                                                              : out.tail.back()))
                            invalid = true;
                        return;
                    }
                    auto changed = hook->observe(transfer::move(value));
                    append(std::exchange(changed.first, Activity{}));
                    for (auto part : transfer::Drain{transfer::move(changed).tail})
                        append(transfer::move(part));
                }
            } adapted;
            adapted.adapt(stream->response_hook.get(), std::exchange(batch.first, Activity{}));
            for (auto part : transfer::Drain{transfer::move(batch).tail})
                adapted.adapt(stream->response_hook.get(), transfer::move(part));
            if (adapted.invalid)
                return ObservationBatchCore(
                    invalid_shape_response("model hook observations after terminal"));
            return transfer::move(adapted).out;
        }
        static Observation adapt_end(Stream* stream, Observation value) {
            if (!stream->response_hook)
                return value;
            auto result = stream->response_hook->observe(transfer::move(value));
            auto terminal = result.tail.empty() ? transfer::move(result).first
                                                : std::exchange(result.tail.back(), Activity{});
            if (!semantic_terminal(&terminal))
                return invalid_shape_response("model hook did not complete terminal");
            return terminal;
        }
        void discard_policy(PolicyAttempt* attempt) noexcept {
            if constexpr (requires {
                              Converter::discard_attempt(&generation_policy_owner, attempt);
                          })
                Converter::discard_attempt(&generation_policy_owner, attempt);
        }
        ShapeStatus admit_policy(PolicyAttempt* attempt) {
            if constexpr (requires { Converter::admit_attempt(&generation_policy_owner, attempt); })
                return Converter::admit_attempt(&generation_policy_owner, attempt);
            else
                return {};
        }
        ShapeResult<bool> join_policy(PolicyAttempt* attempt, Observation const* result) {
            if constexpr (requires {
                              Converter::finish_generation(&generation_policy_owner, attempt,
                                                           std::declval<Completed const*>());
                          }) {
                if (auto* completed = std::get_if<Completed>(result))
                    if (auto error = Converter::finish_generation(&generation_policy_owner, attempt,
                                                                  completed))
                        return *transfer::move(error);
                discard_policy(attempt);
            }
            if constexpr (requires {
                              Converter::join_attempt(&generation_policy_owner, attempt);
                          }) {
                if constexpr (requires {
                                  Converter::observe_generation(&config, &generation_policy_owner,
                                                                attempt, result);
                              })
                    Converter::observe_generation(&config, &generation_policy_owner, attempt,
                                                  result);
                auto* completed = std::get_if<Completed>(result);
                if (Converter::stateful_generation(&config) && completed && completed->response &&
                    completed->response->finish_reason != ir::Finish::error) {
                    if (auto error = Converter::join_attempt(&generation_policy_owner, attempt))
                        return *transfer::move(error);
                    return true;
                }
                discard_policy(attempt);
            }
            return false;
        }
        ShapeResult<Joined> accept_policy(PolicyAttempt* attempt, bool keepalive_authorized) {
            Joined receipt;
            if constexpr (requires {
                              Converter::accept_attempt(&generation_policy_owner, attempt,
                                                        keepalive_authorized);
                          }) {
                auto accepted = Converter::accept_attempt(&generation_policy_owner, attempt,
                                                          keepalive_authorized);
                if (std::holds_alternative<Failure>(accepted))
                    return std::get<Failure>(transfer::move(accepted));
                if (auto settlement = std::get<0>(transfer::move(accepted)))
                    receipt.anthropic.emplace(*transfer::move(settlement));
                if (receipt.anthropic && receipt.anthropic->keepalive_available)
                    receipt.carrier.emplace(receipt.anthropic->ticket);
            }
            if constexpr (requires {
                              Converter::accept_carrier(&generation_policy_owner, attempt,
                                                        keepalive_authorized);
                          }) {
                if (auto carrier = Converter::accept_carrier(&generation_policy_owner, attempt,
                                                             keepalive_authorized))
                    receipt.carrier.emplace(*transfer::move(carrier));
                else
                    receipt.carrier.reset();
                receipt.carrier_requires_current_left = bool(receipt.carrier);
            }
            return receipt;
        }
        template <class Done>
        portal::async_submission execute(RecoveryTransform command, Done done) {
            return complete<RecoveryResult>(transfer::move(done),
                                            recovery::transform<Converter>(transfer::move(command),
                                                                           config.endpoint_id,
                                                                           config.model_id));
        }
        template <class Done> portal::async_submission execute(Generate cmd, Done done) {
            if (cmd.authorization)
                return complete<GenerateResult>(
                    transfer::move(done),
                    unsupported_request(
                        "dynamic authorization is not bound for this HTTP backend"));
            if (cmd.response_message_id.empty() || !cmd.timeout_ms)
                return complete<GenerateResult>(
                    transfer::move(done), invalid_shape_request("invalid generation admission"));
            if (config.wire_policy && (*config.wire_policy)->requires_completed_event() &&
                !cmd.streaming)
                return complete<GenerateResult>(
                    transfer::move(done),
                    unsupported_request("model requires a completed streaming event"));
            if (auto failed = validate_basic(&config, cmd.request, features))
                return complete<GenerateResult>(transfer::move(done), *transfer::move(failed));
            if (!next_id || streams.size() + auxiliaries.size() >= 8)
                return complete<GenerateResult>(transfer::move(done),
                                                failure(FailureKind::unavailable));
            ShapeResult<http::Request> prepared;
            struct Unpublished {
                context* owner;
                std::optional<PolicyAttempt> attempt{std::in_place};
                EvidenceDraft evidence{};
                ~Unpublished() {
                    if (attempt)
                        owner->discard_policy(&*attempt);
                }
                ShapeStatus prepare_evidence(ir::Request const* request) {
                    if constexpr (requires {
                                      Converter::prepare_evidence(&owner->generation_evidence_cache,
                                                                  &owner->config, request,
                                                                  owner->wire_storage, &evidence);
                                  })
                        return Converter::prepare_evidence(&owner->generation_evidence_cache,
                                                           &owner->config, request,
                                                           owner->wire_storage, &evidence);
                    return {};
                }
            } unpublished{this};
            // Keep the history/admission/recovery request intact. Only the
            // supported wire encoder sees completed rounds on its left side.
            bool contiguous = false;
            std::optional<ir::Request> sealed_round_layout;
            if constexpr (requires { Converter::supports_contiguous_http(&config); }) {
                contiguous = cmd.context.purpose == GenerationPurpose::conversation &&
                             Converter::supports_contiguous_http(&config);
                if (contiguous && cmd.request->logical_scope_id == "pal:resident" &&
                    !(cmd.cache_scope && cmd.cache_scope->compact_claim))
                    if (auto sealed = sealed_round_wire_layout(cmd.request.get(),
                                                               cmd.context.sealed_round_through))
                        sealed_round_layout.emplace(*transfer::move(sealed));
            }
            auto const* wire_input =
                &(sealed_round_layout ? *sealed_round_layout : *cmd.request.get());
            bool stateful = false;
            if constexpr (requires {
                              Converter::stateful_generation(&config);
                              Converter::prepare_stateful(
                                  &config, cmd.request.get(), &cmd.cache_scope,
                                  std::exchange(cmd.context, {}), cmd.streaming, &projection,
                                  wire_storage, &generation_policy_owner, &*unpublished.attempt,
                                  &unpublished.evidence);
                          }) {
                stateful = Converter::stateful_generation(&config);
                if (stateful) {
                    if constexpr (requires {
                                      Converter::configure_generation(&*unpublished.attempt,
                                                                      !cmd.expected_wire);
                                  })
                        Converter::configure_generation(&*unpublished.attempt, !cmd.expected_wire);
                    transfer::install(&prepared,
                                      Converter::prepare_stateful(
                                          &config, wire_input, &cmd.cache_scope,
                                          std::exchange(cmd.context, {}), cmd.streaming,
                                          &projection, wire_storage, &generation_policy_owner,
                                          &*unpublished.attempt, &unpublished.evidence));
                }
            }
            if (!stateful && cmd.cache_scope)
                return complete<GenerateResult>(
                    transfer::move(done),
                    invalid_shape_request("cache scope requires a stateful native shape"));
            if (!stateful) {
                if (cmd.request->has_prefix()) {
                    if (!wire_storage)
                        return complete<GenerateResult>(
                            transfer::move(done),
                            failure(FailureKind::unsupported, Extent::not_submitted,
                                    "frozen projection requires resident wire storage"));
                    transfer::install(&prepared,
                                      projection.encode(
                                          &config, wire_input, cmd.streaming, wire_storage.get(),
                                          [this](ir::MessageRange segment) {
                                              return validate_messages(&config, segment, features);
                                          },
                                          &unpublished.evidence, contiguous));
                } else if constexpr (requires {
                                         Converter::encode(&config, cmd.request.get(),
                                                           cmd.streaming, &unpublished.evidence);
                                     })
                    transfer::install(&prepared,
                                      Converter::encode(&config, cmd.request.get(), cmd.streaming,
                                                        &unpublished.evidence));
                else
                    transfer::install(&prepared,
                                      Converter::encode(&config, cmd.request.get(), cmd.streaming));
            }
            if (std::holds_alternative<Failure>(prepared))
                return complete<GenerateResult>(transfer::move(done),
                                                std::get<Failure>(transfer::move(prepared)));
            Outbound wire{std::get<http::Request>(transfer::move(prepared))};
            wire.request.timeout_ms = cmd.timeout_ms;
            wire.request.timeout_mode = http::TimeoutMode::network_inactivity;
            auto measured = wire.size();
            if (std::holds_alternative<Failure>(measured))
                return complete<GenerateResult>(transfer::move(done),
                                                std::get<Failure>(transfer::move(measured)));
            auto wire_bytes = std::get<0>(measured);
            if (cmd.expected_wire) {
                // The transitional compatibility proof is explicitly optional;
                // it may materialize the chunk manifest for exact semantic parity.
                // Native-owned projections omit the proof and never copy L bytes.
                std::string proof_body;
                if (wire.request.chunk_body) {
                    if (wire_bytes > std::numeric_limits<std::size_t>::max())
                        return complete<GenerateResult>(transfer::move(done),
                                                        failure(FailureKind::invalid_request));
                    proof_body.reserve(static_cast<std::size_t>(wire_bytes));
                    for (auto chunk = wire.request.chunk_body->chunks.cbegin();
                         chunk != wire.request.chunk_body->chunks.cend(); ++chunk)
                        proof_body.append(chunk->bytes());
                } else if (!wire.request.body)
                    return complete<GenerateResult>(transfer::move(done),
                                                    failure(FailureKind::invalid_request));
                auto actual =
                    ir::parse_json(wire.request.chunk_body ? std::string_view(proof_body)
                                                           : std::string_view(*wire.request.body));
                if (!std::holds_alternative<ir::Json>(actual) ||
                    !wire_equal(&(std::get<ir::Json>(actual)), &*cmd.expected_wire))
                    return complete<GenerateResult>(
                        transfer::move(done),
                        failure(FailureKind::unsupported, Extent::not_submitted,
                                "native wire projection differs from the compatibility proof"));
            }
            if (auto error = unpublished.prepare_evidence(cmd.request.get()))
                return complete<GenerateResult>(transfer::move(done), *transfer::move(error));
            std::unique_ptr<ResponseHook> hook;
            if (config.response_hooks) {
                auto started = (*config.response_hooks)->start(cmd.request);
                if (std::holds_alternative<Failure>(started))
                    return complete<GenerateResult>(transfer::move(done),
                                                    std::get<Failure>(transfer::move(started)));
                hook.reset(std::get<0>(transfer::move(started)).release());
                if (!hook)
                    return complete<GenerateResult>(
                        transfer::move(done),
                        invalid_shape_request("model response hook did not bind"));
            }
            // Prepare the entire stream slot before issuing external I/O.
            auto id = next_id;
            // Construct the immovable semantic writer in its stable owner slot.
            auto [where, inserted] = streams.try_emplace(
                id, transfer::move(wire).request, std::exchange(cmd.response_message_id, {}),
                cmd.streaming, &unpublished.attempt, transfer::move(hook));
            if (!inserted)
                return complete<GenerateResult>(transfer::move(done),
                                                failure(FailureKind::unavailable));
            if constexpr (requires { Converter::decoder_parent(&where->second.policy_attempt); })
                if (stateful)
                    where->second.wire_send.emplace(WireSendReceipt{
                        wire_bytes,
                        bool(Converter::decoder_parent(&where->second.policy_attempt))});

            ++next_id;
            return complete<GenerateResult>(
                transfer::move(done),
                StreamOpened{{id}, wire_bytes, unpublished.evidence.finish()});
        }
        template <class Done> portal::async_submission execute(PrepareKeepalive cmd, Done done) {
            if constexpr (requires {
                              Converter::prepare_keepalive(&generation_policy_owner, &cmd.ticket);
                          }) {
                if (!cmd.timeout_ms)
                    return complete<GenerateResult>(
                        transfer::move(done), invalid_shape_request("invalid keepalive timeout"));
                if (!next_id || streams.size() + auxiliaries.size() >= 8)
                    return complete<GenerateResult>(transfer::move(done),
                                                    failure(FailureKind::unavailable));
                KeepaliveOp heartbeat{std::exchange(cmd.ticket, {})};
                auto prepared = heartbeat.prepare(&generation_policy_owner);
                if (std::holds_alternative<Failure>(prepared))
                    return complete<GenerateResult>(transfer::move(done),
                                                    std::get<Failure>(transfer::move(prepared)));
                Outbound wire{std::get<0>(transfer::move(prepared))};
                wire.request.timeout_ms = cmd.timeout_ms;
                wire.request.timeout_mode = http::TimeoutMode::total;
                auto size = wire.size();
                if (std::holds_alternative<Failure>(size))
                    return complete<GenerateResult>(transfer::move(done),
                                                    std::get<Failure>(transfer::move(size)));
                auto id = next_id;
                if (!streams
                         .try_emplace(id, transfer::move(wire).request,
                                      Operation(transfer::move(heartbeat)))
                         .second)
                    return complete<GenerateResult>(transfer::move(done),
                                                    failure(FailureKind::unavailable));
                ++next_id;
                return complete<GenerateResult>(transfer::move(done),
                                                StreamOpened{{id}, std::get<0>(size)});
            } else
                return complete<GenerateResult>(transfer::move(done),
                                                unsupported_request("shape keepalive unavailable"));
        }
        template <class Done> portal::async_submission execute(DropKeepalive cmd, Done done) {
            if constexpr (requires {
                              Converter::drop_keepalive(&generation_policy_owner, &cmd.ticket);
                          })
                Converter::drop_keepalive(&generation_policy_owner, &cmd.ticket);
            return complete<CloseResult>(transfer::move(done), Joined{});
        }
        template <class Done> portal::async_submission execute(Next cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end())
                return complete<Observation>(transfer::move(done), failure(FailureKind::closed));
            auto* s = &it->second;
            if (s->phase.state() == ShapeStreamMachine::State::Joined)
                return complete<Observation>(transfer::move(done), failure(FailureKind::closed));
            if (s->pulling)
                return complete<Observation>(transfer::move(done),
                                             failure(FailureKind::unavailable));
            if (s->phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                discard_policy(&s->policy_attempt);
                if (!s->phase.template dispatch<ShapeStreamMachine::Event::Join>())
                    shape_stream_invariant();
                streams.erase(it);
                return complete<Observation>(transfer::move(done), Cancelled{});
            }
            if (s->phase.state() == ShapeStreamMachine::State::Prepared) {
                if (!s->prepared)
                    shape_stream_invariant();
                if (auto* heartbeat = std::get_if<KeepaliveOp>(&s->operation)) {
                    bool current = false;
                    if constexpr (requires {
                                      Converter::keepalive_current(&generation_policy_owner,
                                                                   &heartbeat->ticket);
                                  })
                        current = Converter::keepalive_current(&generation_policy_owner,
                                                               &heartbeat->ticket);
                    if (!current) {
                        if (!s->phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                            shape_stream_invariant();
                        streams.erase(it);
                        return complete<Observation>(transfer::move(done),
                                                     failure(FailureKind::closed,
                                                             Extent::not_submitted,
                                                             "retired keepalive carrier"));
                    }
                }
                if (auto error = admit_policy(&s->policy_attempt)) {
                    discard_policy(&s->policy_attempt);
                    if (!s->phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                        shape_stream_invariant();
                    streams.erase(it);
                    return complete<Observation>(transfer::move(done), *transfer::move(error));
                }
                auto admitted = io->submit(*std::exchange(s->prepared, std::nullopt));
                if (auto* failed = std::get_if<http::Failure>(&admitted)) {
                    discard_policy(&s->policy_attempt);
                    if (!s->phase.template dispatch<ShapeStreamMachine::Event::Refuse>())
                        shape_stream_invariant();
                    streams.erase(it);
                    return complete<Observation>(transfer::move(done), lower_failure(*failed));
                }
                s->lower.value = std::get<http::RequestId>(admitted).value;
                if (!s->phase.template dispatch<ShapeStreamMachine::Event::Submit>())
                    shape_stream_invariant();
            }
            if ((s->phase.state() == ShapeStreamMachine::State::Submitted ||
                 s->phase.state() == ShapeStreamMachine::State::TerminalStaged) &&
                s->pending) {
                auto value = std::exchange((*s->pending)[s->pending_index++], Activity{});
                if (s->pending_index == s->pending->size()) {
                    s->pending.reset();
                    s->pending_index = 0;
                }
                return complete<Observation>(transfer::move(done), transfer::move(value));
            }
            auto receiver = http::owned_receiver([this, id = cmd.id.value,
                                                  done](http::Observation value) mutable noexcept {
                auto it = streams.find(id);
                if (it == streams.end())
                    std::terminate();
                auto* s = &it->second;
                if (!s->pulling)
                    shape_stream_invariant();
                s->pulling = false;
                bool terminal = std::holds_alternative<http::End>(value) ||
                                std::holds_alternative<http::Failure>(value) ||
                                std::holds_alternative<http::Cancelled>(value);
                Observation result = Activity{};
                // A semantic terminal marker is not the lower request's
                // joined receipt. Stage it, cancel unread tail, then consume
                // the actual physical terminal on a later pull.
                auto stage = [this, s](Observation value) {
                    if (!s->phase.template dispatch<ShapeStreamMachine::Event::Stage>())
                        shape_stream_invariant();
                    s->terminal_candidate.emplace(transfer::move(value));
                    if (!io->cancel(s->lower))
                        s->terminal_candidate.emplace(
                            failure(FailureKind::transport, Extent::unknown));
                };
                if (auto* f = std::get_if<http::Failure>(&value))
                    result.emplace<Failure>(lower_failure(*f));
                else if (terminal && s->phase.state() == ShapeStreamMachine::State::Cancelling)
                    result.emplace<Cancelled>(Cancelled{});
                else if (terminal &&
                         s->phase.state() == ShapeStreamMachine::State::TerminalStaged) {
                    if (!s->terminal_candidate)
                        shape_stream_invariant();
                    transfer::install(&result, *std::exchange(s->terminal_candidate, std::nullopt));
                } else if (std::holds_alternative<http::Cancelled>(value))
                    result.emplace<Cancelled>(Cancelled{});
                else if (s->phase.state() == ShapeStreamMachine::State::Cancelling ||
                         s->phase.state() == ShapeStreamMachine::State::TerminalStaged)
                    result.emplace<Activity>(Activity{});
                else if (auto* h = std::get_if<http::Head>(&value)) {
                    s->status.emplace(h->status);
                    s->framing = h->framing;
                    if constexpr (requires {
                                      Converter::observe_headers(
                                          &s->policy_attempt,
                                          std::span<const http::Header>(h->headers));
                                  })
                        Converter::observe_headers(&s->policy_attempt,
                                                   std::span<const http::Header>(h->headers));
                    result.emplace<Activity>(
                        Activity{h->status, std::exchange(h->headers, {}), {}, s->wire_send});
                } else if (auto* c = std::get_if<http::Chunk>(&value))
                    s->body->append(c->bytes);
                else if (std::holds_alternative<http::End>(value)) {
                    if (!s->status)
                        result.emplace<Failure>(failure(FailureKind::protocol, Extent::unknown));
                    else if (*s->status < 200 || *s->status >= 300) {
                        auto f = failure(FailureKind::provider, Extent::submitted);
                        f.http_status.emplace(*s->status);
                        attach_provider_detail(&f, ir::parse_json(*s->body));
                        result.emplace<Failure>(transfer::move(f));
                    } else if (s->framing == http::ReceivedFraming::sse) {
                        if (!s->decoder)
                            result.emplace<Failure>(
                                failure(FailureKind::protocol, Extent::submitted));
                        else
                            transfer::install(&result, adapt_end(s, s->decoder->finish(&config)));
                    } else {
                        auto parsed = ir::parse_json(*s->body);
                        if (auto* error = std::get_if<ir::Error>(&parsed))
                            result.emplace<Failure>(ir_protocol_failure(*error));
                        else
                            transfer::install(
                                &result,
                                adapt_end(s, decode_body(s, std::get<0>(transfer::move(parsed)))));
                    }
                } else if (auto* event = std::get_if<http::SseEvent>(&value)) {
                    if (!s->status || !s->decoder)
                        stage(failure(FailureKind::protocol, Extent::submitted));
                    else if (*s->status < 200 || *s->status >= 300) {
                        auto f = failure(FailureKind::provider, Extent::submitted);
                        f.http_status.emplace(*s->status);
                        attach_provider_detail(&f, ir::parse_json(event->data));
                        stage(transfer::move(f));
                    } else {
                        auto decoded = adapt_batch(s, s->decoder->feed(&config, event));
                        if (semantic_terminal(&decoded.first)) {
                            if (!decoded.tail.empty())
                                stage(invalid_shape_response("observations after terminal"));
                            else
                                stage(transfer::move(decoded).first);
                        } else {
                            auto end = decoded.tail.end();
                            bool last_terminal =
                                !decoded.tail.empty() && semantic_terminal(&decoded.tail.back());
                            if (last_terminal)
                                --end;
                            bool early_terminal = false;
                            for (auto item = decoded.tail.begin(); item != end; ++item)
                                if (semantic_terminal(&*item)) {
                                    early_terminal = true;
                                    break;
                                }
                            if (early_terminal)
                                stage(invalid_shape_response("terminal inside observation batch"));
                            else {
                                if (last_terminal) {
                                    stage(std::exchange(decoded.tail.back(), Activity{}));
                                    decoded.tail.pop_back();
                                }
                                transfer::install(&result,
                                                  std::exchange(decoded.first, Activity{}));
                                if (!decoded.tail.empty())
                                    s->pending.emplace(transfer::move(decoded).tail);
                                s->pending_index = 0;
                            }
                        }
                    }
                    if (s->status && *s->status >= 200 && *s->status < 300 &&
                        event->data != "[DONE]")
                        retain_diagnostic_frame(s, std::exchange(event->data, {}));
                }
                if (terminal) {
                    // Retry only a specifically classified stale provider parent,
                    // after the original lower request physically joined. The model
                    // removes that parent and transfers its exact full-wire fallback
                    // once. No new engine, credentials or endpoint are consulted.
                    if constexpr (requires {
                                      Converter::retry_generation(&generation_policy_owner,
                                                                  &s->policy_attempt,
                                                                  std::declval<Failure const*>());
                                  }) {
                        if (auto* rejected = std::get_if<Failure>(&result);
                            rejected && s->status && *s->status == 404 &&
                            s->phase.state() != ShapeStreamMachine::State::Cancelling &&
                            !s->pending) {
                            if (auto retry = Converter::retry_generation(
                                    &generation_policy_owner, &s->policy_attempt, rejected)) {
                                retry->timeout_ms = s->timeout_ms;
                                retry->timeout_mode = http::TimeoutMode::network_inactivity;
                                auto measured = wire_size(&*retry);
                                if (auto* error = std::get_if<Failure>(&measured)) {
                                    error->extent = Extent::submitted;
                                    result.emplace<Failure>(
                                        std::get<Failure>(transfer::move(measured)));
                                } else {
                                    if (!s->phase
                                             .template dispatch<ShapeStreamMachine::Event::Retry>())
                                        shape_stream_invariant();
                                    s->prepared.emplace(*transfer::move(retry));
                                    s->lower.value = 0;
                                    s->status.reset();
                                    s->body->clear();
                                    s->terminal_candidate.reset();
                                    s->diagnostic_frames.reset();
                                    s->pending_index = 0;
                                    s->wire_send.emplace(
                                        WireSendReceipt{std::get<0>(measured), false});
                                    s->reset_decoder();
                                    (void)complete<Observation>(done, Activity{});
                                    return;
                                }
                            }
                        }
                    }
                    if (!s->phase.template dispatch<ShapeStreamMachine::Event::Join>())
                        shape_stream_invariant();
                    if (auto* counted = std::get_if<Counted>(&result)) {
                        auto* operation = std::get_if<CountOp>(&s->operation);
                        if (!operation)
                            shape_stream_invariant();
                        count_cache.remember(operation->digest, *counted);
                    }
                    auto policy_join = join_policy(&s->policy_attempt, &result);
                    bool retain_policy =
                        std::holds_alternative<bool>(policy_join) && std::get<bool>(policy_join);
                    if (auto* error = std::get_if<Failure>(&policy_join)) {
                        error->extent = Extent::submitted;
                        result.emplace<Failure>(std::get<Failure>(transfer::move(policy_join)));
                    }
                    if (failed_generation(s, &result) && std::holds_alternative<http::End>(value) &&
                        s->status && *s->status >= 200 && *s->status < 300 &&
                        s->framing != http::ReceivedFraming::sse)
                        retain_diagnostic_frame(s, std::exchange(*s->body, {}));
                    if constexpr (requires(Failure const* error) {
                                      Converter::report_compact_failure(
                                          error, s->status, s->framing, s->body->size());
                                  }) {
                        if (auto* error = std::get_if<Failure>(&result);
                            error && std::holds_alternative<CompactOp>(s->operation))
                            Converter::report_compact_failure(error, s->status, s->framing,
                                                              s->body->size());
                    }
                    finish_diagnostic(s, &result);
                    if (!retain_policy)
                        streams.erase(it);
                    else {
                        // Only the bounded acceptance receipt survives physical join.
                        // Provider buffers, parser and staged semantic values are done.
                        s->lower.value = 0;
                        s->decoder.reset();
                        s->response_hook.reset();
                        s->terminal_candidate.reset();
                        s->body.reset();
                        s->pending.reset();
                        s->pending_index = 0;
                    }
                }
                (void)complete<Observation>(done, transfer::move(result));
            });
            if (!receiver)
                return complete<Observation>(transfer::move(done),
                                             failure(FailureKind::unavailable, Extent::unknown));
            s->pulling = true;
            if (io->next(s->lower, transfer::move(receiver)) != http::NextAdmission::queued) {
                s->pulling = false;
                Observation failed = failure(FailureKind::unavailable, Extent::unknown);
                finish_diagnostic(s, &failed);
                return complete<Observation>(transfer::move(done), transfer::move(failed));
            }
            return portal::async_submission::accept();
        }
        template <class Done> portal::async_submission execute(Cancel cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end()) {
                if (cmd.id.value && cmd.id.value < next_id)
                    return complete<CancelResult>(transfer::move(done), CancelSignalled{});
                return complete<CancelResult>(transfer::move(done), failure(FailureKind::closed));
            }
            auto* s = &it->second;
            if (s->phase.state() == ShapeStreamMachine::State::Joined) {
                discard_policy(&s->policy_attempt);
                streams.erase(it);
                return complete<CancelResult>(transfer::move(done), CancelSignalled{});
            }
            if (s->phase.state() == ShapeStreamMachine::State::Prepared ||
                s->phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                s->prepared.reset();
                discard_policy(&s->policy_attempt);
                if (!s->phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                    shape_stream_invariant();
                return complete<CancelResult>(transfer::move(done), CancelSignalled{});
            }
            if (!io->cancel(s->lower))
                return complete<CancelResult>(transfer::move(done),
                                              failure(FailureKind::transport, Extent::unknown));
            if (!s->phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                shape_stream_invariant();
            s->terminal_candidate.reset();
            s->pending.reset();
            s->pending_index = 0;
            return complete<CancelResult>(transfer::move(done), CancelSignalled{});
        }
        template <class Done> portal::async_submission execute(DeactivateTransport, Done done) {
            return complete<CloseResult>(transfer::move(done), Joined{});
        }
        template <class Done> portal::async_submission execute(RetireCacheTurn cmd, Done done) {
            if (cmd.turn.empty())
                return complete<CacheRetireResult>(
                    transfer::move(done), invalid_shape_request("empty cache turn retirement"));
            if constexpr (requires {
                              Converter::retire_cache_turn(&generation_policy_owner, cmd.turn);
                          })
                return complete<CacheRetireResult>(transfer::move(done),
                                                   CacheTurnRetired{Converter::retire_cache_turn(
                                                       &generation_policy_owner, cmd.turn)});
            return complete<CacheRetireResult>(transfer::move(done), CacheTurnRetired{});
        }
        template <class Done> portal::async_submission execute(Close cmd, Done done) {
            auto it = streams.find(cmd.id.value);
            if (it == streams.end()) {
                if (cmd.disposition == GenerationDisposition::accept)
                    return complete<CloseResult>(
                        transfer::move(done), failure(FailureKind::closed, Extent::unknown,
                                                      "generation acceptance receipt unavailable"));
                if (cmd.id.value && cmd.id.value < next_id)
                    return complete<CloseResult>(transfer::move(done), Joined{});
                return complete<CloseResult>(transfer::move(done), failure(FailureKind::closed));
            }
            auto* s = &it->second;
            if (s->phase.state() == ShapeStreamMachine::State::Joined) {
                if (cmd.disposition == GenerationDisposition::accept) {
                    auto accepted = accept_policy(&s->policy_attempt, cmd.keepalive_authorized);
                    if (auto* error = std::get_if<Failure>(&accepted)) {
                        error->extent = Extent::submitted;
                        return complete<CloseResult>(transfer::move(done),
                                                     std::get<Failure>(transfer::move(accepted)));
                    }
                    streams.erase(it);
                    return complete<CloseResult>(transfer::move(done),
                                                 std::get<0>(transfer::move(accepted)));
                } else
                    discard_policy(&s->policy_attempt);
                streams.erase(it);
                return complete<CloseResult>(transfer::move(done), Joined{});
            }
            if (cmd.disposition == GenerationDisposition::accept)
                return complete<CloseResult>(
                    transfer::move(done), failure(FailureKind::invalid_request, Extent::unknown,
                                                  "generation acceptance requires physical join"));
            if (s->phase.state() == ShapeStreamMachine::State::Prepared ||
                s->phase.state() == ShapeStreamMachine::State::CancelPrepared) {
                s->prepared.reset();
                discard_policy(&s->policy_attempt);
                if (!s->phase.template dispatch<ShapeStreamMachine::Event::Join>())
                    shape_stream_invariant();
                streams.erase(it);
                return complete<CloseResult>(transfer::move(done), Joined{});
            }
            // The outstanding pull must join before a second borrow is issued.
            if (s->pulling)
                return complete<CloseResult>(transfer::move(done),
                                             failure(FailureKind::unavailable, Extent::unknown));
            auto receiver = http::owned_receiver([this, id = cmd.id.value,
                                                  done](http::Observation value) mutable noexcept {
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
                    discard_policy(&it->second.policy_attempt);
                    streams.erase(it);
                    (void)complete<CloseResult>(done, Joined{});
                } else
                    (void)complete<CloseResult>(done,
                                                failure(FailureKind::transport, Extent::unknown));
            });
            if (!receiver)
                return complete<CloseResult>(transfer::move(done),
                                             failure(FailureKind::unavailable, Extent::unknown));
            if (!io->cancel(s->lower))
                return complete<CloseResult>(transfer::move(done),
                                             failure(FailureKind::transport, Extent::unknown));
            if (!s->phase.template dispatch<ShapeStreamMachine::Event::Cancel>())
                shape_stream_invariant();
            s->terminal_candidate.reset();
            s->pending.reset();
            s->pending_index = 0;
            s->pulling = true;
            if (io->next(s->lower, transfer::move(receiver)) != http::NextAdmission::queued) {
                s->pulling = false;
                return complete<CloseResult>(transfer::move(done),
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
            auto exchange = std::exchange(where->second, {});
            exchange->resume(transfer::move(value));
            // A settled callback may release its generation pin. Do not touch
            // the context afterwards. An unresolved join retains the empty
            // owner slot as the quarantine fence.
            if (exchange->settled())
                return;
            auto current = auxiliaries.find(id);
            if (current == auxiliaries.end() || current->second)
                json_exchange_invariant();
            current->second.reset(exchange.release());
        }
        template <class Result, auto Decode, class Done, class JoinedEffect>
        portal::async_submission start_exchange(http::Request request, Done done,
                                                JoinedEffect joined_effect) {
            auto id = next_aux;
            if (!id || streams.size() + auxiliaries.size() >= 8)
                return complete<Result>(transfer::move(done), failure(FailureKind::unavailable));
            auto settlement = [this, id, done, joined_effect = transfer::move(joined_effect)](
                                  Result value, JoinState joined) mutable noexcept {
                if (joined == JoinState::joined) {
                    auxiliaries.erase(id);
                    joined_effect(&value);
                }
                (void)complete<Result>(done, transfer::move(value));
            };
            auto receiver = [this, id]() noexcept {
                return http::owned_receiver([this, id](http::Observation value) noexcept {
                    resume_exchange(id, transfer::move(value));
                });
            };
            using Exchange = JsonExchange<Result, Decode, decltype(settlement), decltype(receiver)>;
            auto exchange = storage::try_owner<Exchange>(io, transfer::move(settlement),
                                                         transfer::move(receiver));
            if (!exchange)
                return complete<Result>(transfer::move(done), failure(FailureKind::unavailable));
            auto [where, inserted] = auxiliaries.emplace(id, nullptr);
            if (!inserted)
                return complete<Result>(transfer::move(done), failure(FailureKind::unavailable));
            auto admitted = io->submit(transfer::move(request));
            if (auto* error = std::get_if<http::Failure>(&admitted)) {
                auxiliaries.erase(where);
                return complete<Result>(transfer::move(done), lower_failure(*error));
            }
            ++next_aux;
            exchange->start(std::get<http::RequestId>(admitted));
            if (!exchange->settled()) {
                auto current = auxiliaries.find(id);
                if (current == auxiliaries.end() || current->second)
                    json_exchange_invariant();
                current->second.reset(exchange.release());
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
                if (auto error = validate_basic(&config, cmd.request, features))
                    return *transfer::move(error);
                if (cmd.request->has_prefix() && !cmd.full_projection)
                    return unsupported_request("compact requires exact full projection");
                ShapeResult<http::Request> prepared;
                std::uint64_t marker_count = 0;
                if (cmd.request->has_prefix() && wire_storage) {
                    if constexpr (requires { Converter::compact_projection_purpose(&config); }) {
                        transfer::install(
                            &prepared,
                            compact_projection.encode_with(
                                &config, cmd.request.get(), wire_storage.get(),
                                [this](ir::MessageRange segment) {
                                    return validate_messages(&config, segment, features);
                                },
                                [request = cmd.request.get(), markers = &marker_count](
                                    EndpointConfig const* c,
                                    typename Converter::ProjectionState* current, ir::Json* root) {
                                    return Converter::prepare_compact_http(c, request, current,
                                                                           root, markers);
                                },
                                true, Converter::compact_projection_purpose(&config)));
                    } else
                        transfer::install(
                            &prepared, compact_projection.encode_with(
                                           &config, cmd.request.get(), wire_storage.get(),
                                           [this](ir::MessageRange segment) {
                                               return validate_messages(&config, segment, features);
                                           },
                                           [](EndpointConfig const* c, ir::Json* root) {
                                               return Converter::prepare_compact_http(c, root);
                                           },
                                           true));
                } else if constexpr (requires {
                                         Converter::encode_compact(&config, cmd.request.get(),
                                                                   &marker_count);
                                     })
                    transfer::install(&prepared, Converter::encode_compact(
                                                     &config, cmd.request.get(), &marker_count));
                else
                    transfer::install(&prepared,
                                      Converter::encode_compact(&config, cmd.request.get()));
                if (std::holds_alternative<Failure>(prepared))
                    return std::get<Failure>(transfer::move(prepared));
                auto request = std::get<0>(transfer::move(prepared));
                request.timeout_ms = cmd.timeout_ms;
                request.timeout_mode = http::TimeoutMode::network_inactivity;
                if constexpr (requires {
                                  Converter::encode_compact(&config, cmd.request.get(),
                                                            &marker_count);
                              })
                    return PreparedCompact{transfer::move(request), marker_count};
                else
                    return PreparedCompact{transfer::move(request), {}};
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
                if (auto error = validate_basic(&config, cmd.request, features))
                    return *transfer::move(error);
                if (cmd.request->has_prefix() && !cmd.full_projection)
                    return unsupported_request("count requires exact full projection");
                ShapeResult<http::Request> prepared;
                if constexpr (requires(EndpointConfig const* c, ir::Json* root) {
                                  Converter::prepare_count_http(c, root, cmd.mode);
                              }) {
                    if (cmd.request->has_prefix() && wire_storage) {
                        auto purpose = ProjectionPurpose::ordinary;
                        if constexpr (requires { Converter::count_projection_purpose(&config); })
                            purpose = Converter::count_projection_purpose(&config);
                        auto omit = cmd.mode == CountMode::compact_source;
                        auto use = ProjectionUse::encode;
                        auto* cache = omit ? &compact_projection : &projection;
                        if (!omit && purpose == ProjectionPurpose::raw_marker_auxiliary) {
                            if (projection.can_inspect_prefix(cmd.request.get(), false, purpose))
                                use = ProjectionUse::inspect;
                            else {
                                if (!raw_count_projection)
                                    raw_count_projection.reset(
                                        storage::try_owner<ProjectionCache<Converter>>().release());
                                if (!raw_count_projection)
                                    return failure(FailureKind::unavailable);
                                cache = raw_count_projection.get();
                            }
                        }
                        transfer::install(
                            &prepared,
                            cache->encode_with(
                                &config, cmd.request.get(), wire_storage.get(),
                                [this](ir::MessageRange segment) {
                                    return validate_messages(&config, segment, features);
                                },
                                [mode = cmd.mode](EndpointConfig const* c, ir::Json* root) {
                                    return Converter::prepare_count_http(c, root, mode);
                                },
                                omit, purpose, use));
                        if (use == ProjectionUse::inspect &&
                            std::holds_alternative<http::Request>(prepared))
                            raw_count_projection.reset();
                    } else
                        transfer::install(&prepared, Converter::encode_count(
                                                         &config, cmd.request.get(), cmd.mode));
                } else
                    transfer::install(
                        &prepared, Converter::encode_count(&config, cmd.request.get(), cmd.mode));
                if (std::holds_alternative<Failure>(prepared))
                    return std::get<Failure>(transfer::move(prepared));
                Outbound wire{std::get<0>(transfer::move(prepared))};
                auto digest = wire.digest();
                if (std::holds_alternative<Failure>(digest))
                    return std::get<Failure>(transfer::move(digest));
                auto key = std::get<0>(digest);
                if (auto counted = count_cache.get(&key))
                    return *counted;
                wire.request.timeout_ms = cmd.timeout_ms;
                wire.request.timeout_mode = http::TimeoutMode::network_inactivity;
                wire.request.max_response_bytes = 1024 * 1024;
                return PreparedCount{transfer::move(wire).request, key};
            }
        }
        template <class Done> portal::async_submission execute(Compact cmd, Done done) {
            if constexpr (!supports_compact)
                return complete<CompactResult>(transfer::move(done),
                                               failure(FailureKind::unsupported));
            else {
                auto prepared = prepare_compact(transfer::move(cmd));
                if (std::holds_alternative<Failure>(prepared))
                    return complete<CompactResult>(transfer::move(done),
                                                   std::get<Failure>(transfer::move(prepared)));
                return start_exchange<CompactResult, Converter::decode_compact>(
                    std::get<0>(transfer::move(prepared)).request, transfer::move(done),
                    [](CompactResult const*) noexcept {});
            }
        }
        template <class Done> portal::async_submission execute(Count cmd, Done done) {
            if constexpr (!supports_count)
                return complete<CountResult>(transfer::move(done),
                                             failure(FailureKind::unsupported));
            else {
                auto prepared = prepare_count(transfer::move(cmd));
                if (std::holds_alternative<Failure>(prepared))
                    return complete<CountResult>(transfer::move(done),
                                                 std::get<Failure>(transfer::move(prepared)));
                if (auto* cached = std::get_if<Counted>(&prepared))
                    return complete<CountResult>(transfer::move(done), *cached);
                auto value = std::get<PreparedCount>(transfer::move(prepared));
                auto key = value.key;
                return start_exchange<CountResult, Converter::decode_count>(
                    transfer::move(value).request, transfer::move(done),
                    [this, key](CountResult const* result) noexcept {
                        if (auto* counted = std::get_if<Counted>(result))
                            count_cache.remember(key, *counted);
                    });
            }
        }
        template <class Done> portal::async_submission execute(PrepareAux cmd, Done done) {
            if (cmd.kind == AuxKind::describe_compact) {
                if constexpr (requires {
                                  Converter::describe_compact(&config, cmd.request.get());
                              }) {
                    if (!policy.compact)
                        return complete<AuxPrepareResult>(transfer::move(done),
                                                          failure(FailureKind::unsupported));
                    if (auto error = validate_basic(&config, cmd.request, features))
                        return complete<AuxPrepareResult>(transfer::move(done),
                                                          *transfer::move(error));
                    if (cmd.request->has_prefix() && !cmd.full_projection)
                        return complete<AuxPrepareResult>(
                            transfer::move(done),
                            unsupported_request("compact evidence requires exact projection"));
                    auto evidence = [this, request = cmd.request.get()]() -> DescribeCompactResult {
                        if constexpr (requires(typename Converter::ProjectionState const* s) {
                                          Converter::describe_projection(request, s);
                                      }) {
                            if (request->has_prefix() && wire_storage) {
                                auto purpose = ProjectionPurpose::ordinary;
                                if constexpr (requires {
                                                  Converter::count_projection_purpose(&config);
                                              })
                                    purpose = Converter::count_projection_purpose(&config);
                                return compact_projection.template project<CompactionEvidence>(
                                    &config, request, wire_storage.get(),
                                    [this](ir::MessageRange segment) {
                                        return validate_messages(&config, segment, features);
                                    },
                                    true, ProjectionUse::inspect,
                                    [request](ProjectionDraft<Converter> draft) {
                                        return draft.describe(request);
                                    },
                                    purpose);
                            }
                        }
                        return Converter::describe_compact(&config, request);
                    }();
                    if (std::holds_alternative<Failure>(evidence))
                        return complete<AuxPrepareResult>(
                            transfer::move(done), std::get<Failure>(transfer::move(evidence)));
                    return complete<AuxPrepareResult>(
                        transfer::move(done),
                        std::get<CompactionEvidence>(transfer::move(evidence)));
                } else
                    return complete<AuxPrepareResult>(transfer::move(done),
                                                      failure(FailureKind::unsupported));
            }
            if (cmd.kind == AuxKind::count) {
                auto prepared = prepare_count({std::exchange(cmd.request, {}), cmd.timeout_ms,
                                               cmd.mode, cmd.full_projection});
                if (std::holds_alternative<Failure>(prepared))
                    return complete<AuxPrepareResult>(transfer::move(done),
                                                      std::get<Failure>(transfer::move(prepared)));
                if (auto* cached = std::get_if<Counted>(&prepared))
                    return complete<AuxPrepareResult>(transfer::move(done), *cached);
                auto value = std::get<PreparedCount>(transfer::move(prepared));
                auto op = CountOp{value.key};
                return admit_auxiliary(transfer::move(done),
                                       Outbound{transfer::move(value).request}, op);
            } else if (cmd.kind == AuxKind::compact) {
                auto prepared =
                    prepare_compact({std::exchange(cmd.request, {}), cmd.target_input_tokens,
                                     cmd.timeout_ms, cmd.full_projection});
                if (std::holds_alternative<Failure>(prepared))
                    return complete<AuxPrepareResult>(transfer::move(done),
                                                      std::get<Failure>(transfer::move(prepared)));
                auto value = std::get<0>(transfer::move(prepared));
                auto count = value.marker_count;
                return admit_auxiliary(transfer::move(done),
                                       Outbound{transfer::move(value).request}, CompactOp{}, count);
            }
            return complete<AuxPrepareResult>(transfer::move(done),
                                              invalid_shape_request("invalid auxiliary operation"));
        }
        template <class Done>
        portal::async_submission
        admit_auxiliary(Done done, Outbound wire, Operation operation,
                        std::optional<std::uint64_t> compact_marker_count = {}) {
            if (!next_id || streams.size() + auxiliaries.size() >= 8)
                return complete<AuxPrepareResult>(transfer::move(done),
                                                  failure(FailureKind::unavailable));
            auto measured = wire.size();
            if (std::holds_alternative<Failure>(measured))
                return complete<AuxPrepareResult>(transfer::move(done),
                                                  std::get<Failure>(transfer::move(measured)));
            auto id = next_id;
            auto [where, inserted] =
                streams.try_emplace(id, transfer::move(wire).request, transfer::move(operation));
            (void)where;
            if (!inserted)
                return complete<AuxPrepareResult>(transfer::move(done),
                                                  failure(FailureKind::unavailable));
            ++next_id;
            return complete<AuxPrepareResult>(
                transfer::move(done),
                StreamOpened{{id}, std::get<0>(measured), {}, compact_marker_count});
        }
    };
};
template <class Converter> Service* create_service(EndpointConfig config, IoPorts io) noexcept {
    using Backend = BasicHttpBackend<Converter>;
    if (!io.http || config.shape.value != Converter::shape || config.endpoint_id.empty() ||
        config.model_id.empty() || config.base_url.empty())
        return nullptr;
    auto policy = Backend::context::bind_policy(&config);
    if (!policy)
        return nullptr;
    auto binding = *policy;
    auto ctx = flux_foundry::make_lite_ptr<typename Backend::context>(
        transfer::move(config), std::exchange(io.http, {}), std::exchange(io.wire_storage, {}),
        binding);
    if (!ctx)
        return nullptr;
    return storage::try_owner<ServiceAdapter<Backend>>(transfer::move(ctx)).release();
}
inline void destroy_service(Service* s) noexcept {
    std::unique_ptr<Service> retired(s);
}
}
