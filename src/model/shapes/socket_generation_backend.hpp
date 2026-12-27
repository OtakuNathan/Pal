#pragma once
#include "../../include/pal_native/drain.hpp"
#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "output_recovery.hpp"
#include "basic_http_backend.hpp"
#include "wire_lineage.hpp"
#include "../socket_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <chrono>
#define SM_DEF "model_socket_stream_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
struct PreparedParentWire {
    std::string provider_id;
    ws::Send request;
    std::uint64_t bytes;
};
struct SocketParentAttempt {
    std::optional<CacheDigest> input;
    std::size_t items = 0;
    std::string scope, root;
    bool remember = true;
    std::optional<PreparedParentWire> suffix;
};
struct PreparedSocketGeneration {
    ws::Connect connection;
    ws::Send request;
    std::uint64_t wire_bytes;
    GenerationEvidence evidence{};
    std::optional<SocketParentAttempt> parent{};
    std::string access_binding;
};
struct ModelSocketStreamMachine final
    : jacquard::ModelSocketStreamPhase::Machine<ModelSocketStreamMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(ModelSocketStreamMachine::validate_rulebook());

// The socket backend owns operation credits, the lower capability and
// the shape's semantic decoder. Provider wire projection stays in the
// same Converter used by HTTP; no provider schema enters the IO owner.
template <class Converter>
struct SocketGenerationBackend : portal::backend_base<SocketGenerationBackend<Converter>> {
    using Machine = ModelSocketStreamMachine;
    using State = Machine::State;
    using Event = Machine::Event;
    using Clock = std::chrono::steady_clock;
    struct Carrier {
        std::unique_ptr<SocketIo> socket;
        Clock::time_point created;
        std::uint64_t epoch;
        std::string last_provider_id;
    };
    struct Stream {
        Machine phase;
        std::optional<ws::Connect> connection;
        std::optional<ws::Send> request;
        std::uint64_t wire_bytes, active_wire_bytes = 0;
        std::optional<SocketParentAttempt> parent;
        std::string sent_parent_id;
        bool seen_frame = false, parent_verified = false, first_frame_seen = false;
        std::unique_ptr<SocketIo> socket;
        std::optional<Clock::time_point> socket_created;
        std::uint64_t socket_epoch = 0;
        std::string access_binding;
        std::string last_provider_id;
        typename Converter::StreamDecoder decoder;
        std::uint32_t timeout_ms;
        std::vector<Observation> pending;
        std::size_t pending_index = 0;
        std::optional<Observation> terminal;
        bool accept_ready = false;
        std::optional<State> cancelled_operation;
        std::optional<BoundedDiagnosticFrames> diagnostic;
        Stream(PreparedSocketGeneration value, std::string message_id)
            : connection(std::exchange(value.connection, {})),
              request(std::exchange(value.request, {})), wire_bytes(value.wire_bytes),
              parent(std::exchange(value.parent, {})),
              access_binding(std::exchange(value.access_binding, {})),
              decoder(transfer::move(message_id)), timeout_ms(request->timeout_ms) {}
        Stream(Stream const&) = delete;
        Stream& operator=(Stream const&) = delete;
        template <Event E> void advance() noexcept {
            if (!phase.template dispatch<E>())
                shape_stream_invariant();
        }
        bool pending_action() const noexcept {
            auto state = phase.state();
            return state == State::Opening || state == State::Probing || state == State::Sending ||
                   state == State::Receiving || state == State::CancelPending;
        }
        void detach_socket() noexcept {
            if (socket)
                socket->shutdown();
            socket.reset();
            last_provider_id.clear();
            socket_created.reset();
        }
        void detach() noexcept {
            detach_socket();
            connection.reset();
            request.reset();
            parent.reset();
            sent_parent_id.clear();
        }
        void clear_semantic() noexcept {
            pending.clear();
            pending_index = 0;
            terminal.reset();
            diagnostic.reset();
        }
        void retain(std::string bytes) {
            if (!diagnostic)
                diagnostic.emplace();
            diagnostic->observe(transfer::move(bytes));
        }
        void finish_diagnostic(Observation* result) {
            if (auto* failed = std::get_if<Failure>(result)) {
                if (!diagnostic)
                    diagnostic.emplace();
                auto frames = (*std::exchange(diagnostic, std::nullopt)).detach();
                failed->diagnostic_frames.swap(frames);
            }
            diagnostic.reset();
        }
    };
    struct context {
        using backend_t = SocketGenerationBackend;
        EndpointConfig config;
        IoPort<WebSocketIo> io;
        IoPort<WireStorage> storage;
        ProjectionCache<Converter> projection;
        std::map<std::uint64_t, Stream> streams;
        std::uint64_t next_id = 1;
        std::optional<Carrier> idle;
        std::optional<std::uint32_t> active_timeout;
        std::string active_access_binding;
        std::uint64_t socket_epoch = 0;
        std::optional<SocketReusePolicy> reuse;
        std::unique_ptr<ContinuationPolicy> parents;
        bool current_socket(Clock::time_point created, std::uint64_t epoch) const noexcept {
            return reuse && active_timeout && epoch == socket_epoch &&
                   Clock::now() - created < std::chrono::milliseconds(reuse->max_age_ms);
        }
        bool acquire_epoch(Stream* stream) noexcept {
            if (!reuse)
                return true;
            if (stream->socket_epoch)
                return true;
            if (!active_timeout || *active_timeout != stream->timeout_ms ||
                active_access_binding != stream->access_binding) {
                if (socket_epoch == std::numeric_limits<std::uint64_t>::max())
                    return false;
                ++socket_epoch;
                active_timeout.emplace(stream->timeout_ms);
                active_access_binding.assign(stream->access_binding);
                idle.reset();
            }
            stream->socket_epoch = socket_epoch;
            return true;
        }
        bool acquire_idle(Stream* stream) noexcept {
            if (!idle)
                return false;
            if (!current_socket(idle->created, idle->epoch)) {
                idle.reset();
                return false;
            }
            if (stream->socket_epoch != idle->epoch)
                return false;
            stream->socket.reset(idle->socket.release());
            stream->socket_created.emplace(idle->created);
            stream->last_provider_id.assign(std::exchange(idle->last_provider_id, {}));
            idle.reset();
            return true;
        }
        context(EndpointConfig c, IoPort<WebSocketIo> p, IoPort<WireStorage> s,
                std::unique_ptr<ContinuationPolicy> continuation)
            : config(transfer::move(c)), io(transfer::move(p)), storage(transfer::move(s)),
              reuse((*config.wire_policy)->socket_reuse()), parents(transfer::move(continuation)) {}
        bool quiescent() const noexcept {
            return streams.empty();
        }

        inline static const auto socket_flow =
            flux_foundry::make_blueprint<SocketCommand, ws::WaitFailure>() |
            ff_static::await_inline<SocketAwaitable>() | flux_foundry::end();

        template <class Done> struct Pull {
            using value_type = flux_foundry::result_t<ws::Result, ws::WaitFailure>;
            context* owner;
            std::uint64_t id;
            flux_foundry::inplace_t<Done> done;
            void emplace(value_type value) noexcept {
                owner->receive(id, transfer::move(value), done.steal());
            }
        };
        template <class Done>
        portal::async_submission issue(std::uint64_t id, SocketCommand command, Done done) {
            auto runner = flux_foundry::make_fast_runner_view(
                socket_flow,
                Pull<Done>{this, id, flux_foundry::inplace_t<Done>(transfer::move(done))});
            runner(transfer::move(command));
            return portal::async_submission::accept();
        }
        static Failure connection_failure(ws::Result value, State phase) {
            if (auto* refusal = std::get_if<ws::Rejected>(&value)) {
                auto failed = failure(FailureKind::provider, Extent::not_submitted,
                                      "WebSocket upgrade rejected");
                failed.http_status.emplace(refusal->status);
                if (refusal->body_complete) {
                    auto parsed = ir::parse_json(refusal->body);
                    if (auto* body = std::get_if<ir::Json>(&parsed); body && body->is_object())
                        wire_json::replace(&failed.provider_detail,
                                           std::get<ir::Json>(transfer::move(parsed)));
                }
                return failed;
            }
            auto extent = phase == State::Receiving ? Extent::submitted
                          : phase == State::Sending ? Extent::unknown
                                                    : Extent::not_submitted;
            if (auto* error = std::get_if<ws::Failure>(&value);
                error && phase == State::Sending && error->extent != ws::Extent::send_uncertain)
                extent = Extent::not_submitted;
            return failure(FailureKind::transport, extent, "native WebSocket operation failed");
        }
        template <class Done>
        portal::async_submission terminal_failure(Stream* s, Observation result, Done done) {
            s->detach();
            s->template advance<Event::Fail>();
            s->finish_diagnostic(&result);
            return complete<Observation>(transfer::move(done), transfer::move(result));
        }
        template <class Done> portal::async_submission joined_terminal(Stream* s, Done done) {
            if (!s->terminal || s->pending_index < s->pending.size())
                shape_stream_invariant();
            auto result = *std::exchange(s->terminal, std::nullopt);
            if (auto* completed = std::get_if<Completed>(&result);
                completed && completed->response && completed->replay == ReplayProof::exact) {
                s->accept_ready = completed->response->finish_reason == ir::Finish::stop ||
                                  completed->response->finish_reason == ir::Finish::tool_calls;
                auto provider = completed->response->provider_generation_id;
                if (s->accept_ready && s->parent && s->parent_verified && parents) {
                    if (auto error = Converter::remember_socket_parent(
                            lease::access::make_rw(*parents),
                            *std::exchange(s->parent, std::nullopt), completed)) {
                        error->extent = Extent::submitted;
                        result.template emplace<Failure>(*transfer::move(error));
                        s->accept_ready = false;
                    }
                }
                if (s->accept_ready && s->socket && s->socket_created &&
                    current_socket(*s->socket_created, s->socket_epoch))
                    idle.emplace(Carrier{std::exchange(s->socket, {}), *s->socket_created,
                                         s->socket_epoch, transfer::move(provider)});
            }
            s->detach();
            s->template advance<Event::Join>();
            s->finish_diagnostic(&result);
            return complete<Observation>(transfer::move(done), transfer::move(result));
        }
        template <class Done> portal::async_submission next_semantic(Stream* s, Done done) {
            if (s->pending_index < s->pending.size()) {
                auto result = std::exchange(s->pending[s->pending_index++], Activity{});
                if (s->pending_index == s->pending.size()) {
                    s->pending.clear();
                    s->pending_index = 0;
                }
                return complete<Observation>(transfer::move(done), transfer::move(result));
            }
            if (s->phase.state() == State::TerminalStaged)
                return joined_terminal(s, transfer::move(done));
            return complete<Observation>(transfer::move(done),
                                         failure(FailureKind::protocol, Extent::submitted,
                                                 "missing socket semantic receipt"));
        }
        template <class Done>
        void receive(std::uint64_t id, flux_foundry::result_t<ws::Result, ws::WaitFailure> outcome,
                     Done done) noexcept {
            auto found = streams.find(id);
            if (found == streams.end())
                shape_stream_invariant();
            auto* s = &found->second;
            auto phase = s->phase.state();
            if (phase == State::CancelPending) {
                if (!s->cancelled_operation)
                    shape_stream_invariant();
                Observation result = Cancelled{};
                auto origin = *s->cancelled_operation;
                if (outcome.has_value()) {
                    auto value = transfer::move(outcome).value();
                    if (std::holds_alternative<ws::Failure>(value))
                        result.emplace<Failure>(connection_failure(transfer::move(value), origin));
                } else if (outcome.error().kind != ws::WaitFailure::Kind::cancelled) {
                    auto extent = origin == State::Receiving ? Extent::submitted
                                  : origin == State::Sending ? Extent::unknown
                                                             : Extent::not_submitted;
                    result.emplace<Failure>(failure(FailureKind::unavailable, extent,
                                                    "native socket cancellation receipt failed"));
                }
                s->detach();
                s->template advance<Event::Join>();
                s->finish_diagnostic(&result);
                s->clear_semantic();
                (void)complete<Observation>(transfer::move(done), transfer::move(result));
                return;
            }
            if (!outcome.has_value()) {
                auto extent = phase == State::Receiving ? Extent::submitted : Extent::not_submitted;
                (void)terminal_failure(
                    s,
                    failure(FailureKind::unavailable, extent, "native WebSocket awaitable refused"),
                    transfer::move(done));
                return;
            }
            auto value = transfer::move(outcome).value();
            if (phase == State::Probing) {
                if (auto* available = std::get_if<ws::Available>(&value)) {
                    if (available->open)
                        s->template advance<Event::ProbeJoined>();
                    else {
                        s->detach_socket();
                        s->template advance<Event::ProbeMiss>();
                    }
                    (void)complete<Observation>(transfer::move(done), Activity{});
                    return;
                }
            }
            if (phase == State::Opening && std::holds_alternative<ws::Opened>(value)) {
                s->template advance<Event::OpenJoined>();
                (void)complete<Observation>(transfer::move(done), Activity{});
                return;
            }
            if (phase == State::Sending && std::holds_alternative<ws::Sent>(value)) {
                s->template advance<Event::SendJoined>();
                (void)complete<Observation>(
                    transfer::move(done),
                    Activity{{},
                             {},
                             {},
                             WireSendReceipt{s->active_wire_bytes, !s->sent_parent_id.empty()}});
                return;
            }
            if (phase == State::Receiving) {
                if (auto* message = std::get_if<ws::Message>(&value)) {
                    bool first_frame = !std::exchange(s->first_frame_seen, true);
                    if (message->kind != ws::MessageKind::text) {
                        (void)terminal_failure(s,
                                               failure(FailureKind::protocol, Extent::submitted,
                                                       "nontext provider WebSocket message"),
                                               transfer::move(done));
                        return;
                    }
                    if (!s->sent_parent_id.empty() && !s->seen_frame && s->request && parents) {
                        auto rejection =
                            Converter::socket_parent_rejection(message->bytes, s->sent_parent_id);
                        bool stale = rejection && lease::access::make_ro(std::as_const(*parents))
                                                      ->stale(*transfer::move(rejection));
                        if (stale) {
                            lease::access::make_rw(*parents)->retire(
                                std::exchange(s->sent_parent_id, {}));
                            s->template advance<Event::Retry>();
                            (void)complete<Observation>(transfer::move(done),
                                                        Activity{{}, {}, {}, {}, first_frame});
                            return;
                        }
                    }
                    s->seen_frame = true;
                    s->request
                        .reset(); // A first semantic frame irrevocably consumes retry authority.
                    http::SseEvent frame{{}, {}, std::exchange(message->bytes, {}), {}};
                    auto batch = s->decoder.feed(&config, &frame);
                    if (s->parent && s->parent->remember) {
                        auto const* last = batch.tail.empty() ? &batch.first : &batch.tail.back();
                        if (auto* completed = std::get_if<Completed>(last))
                            s->parent_verified = Converter::socket_parent_terminal(
                                s->decoder.terminal_output_proven(), completed);
                    }
                    s->pending.clear();
                    s->pending_index = 0;
                    if (first_frame)
                        s->pending.emplace_back(Activity{{}, {}, {}, {}, true});
                    auto append = [s](Observation observation) {
                        if (s->terminal)
                            shape_stream_invariant();
                        if (semantic_terminal(&observation))
                            s->terminal.emplace(transfer::move(observation));
                        else
                            s->pending.push_back(transfer::move(observation));
                    };
                    append(std::exchange(batch.first, Activity{}));
                    for (auto item : transfer::Drain{transfer::move(batch).tail})
                        append(transfer::move(item));
                    s->retain(transfer::move(frame).data);
                    if (s->terminal)
                        s->template advance<Event::Stage>();
                    else
                        s->template advance<Event::MessageJoined>();
                    (void)next_semantic(s, transfer::move(done));
                    return;
                }
            }
            (void)terminal_failure(s, connection_failure(transfer::move(value), phase),
                                   transfer::move(done));
        }

        template <class Done>
        portal::async_submission execute(RecoveryTransform command, Done done) {
            return complete<RecoveryResult>(transfer::move(done),
                                            recovery::transform<Converter>(transfer::move(command),
                                                                           config.endpoint_id,
                                                                           config.model_id));
        }
        template <class Done> portal::async_submission execute(Generate cmd, Done done) {
            if (cmd.response_message_id.empty() || !cmd.timeout_ms || !cmd.streaming ||
                cmd.cache_scope || cmd.expected_wire)
                return complete<GenerateResult>(
                    transfer::move(done),
                    invalid_shape_request("invalid socket generation admission"));
            if (auto failed = validate_basic(&config, cmd.request, Converter::features))
                return complete<GenerateResult>(transfer::move(done), *transfer::move(failed));
            if (!next_id || streams.size() >= 8)
                return complete<GenerateResult>(transfer::move(done),
                                                failure(FailureKind::unavailable));
            std::optional<lease::access::shared_access<ContinuationPolicy const>> policy;
            if (parents)
                policy.emplace(lease::access::make_ro(std::as_const(*parents)));
            auto prepared = Converter::prepare_socket(
                &config, cmd.request.get(), cmd.timeout_ms, &projection, storage.get(),
                transfer::move(policy), std::exchange(cmd.context, {}));
            if (std::holds_alternative<Failure>(prepared))
                return complete<GenerateResult>(transfer::move(done),
                                                std::get<Failure>(transfer::move(prepared)));
            auto value = std::get<0>(transfer::move(prepared));
            if (cmd.authorization) {
                if (cmd.authorization->binding.empty() || cmd.authorization->headers.empty())
                    return complete<GenerateResult>(
                        transfer::move(done),
                        invalid_shape_request("invalid erased model authorization"));
                for (auto header = cmd.authorization->headers.begin();
                     header != cmd.authorization->headers.end(); ++header) {
                    if (std::ranges::find(value.connection.headers, header->name,
                                          &http::Header::name) != value.connection.headers.end())
                        return complete<GenerateResult>(
                            transfer::move(done),
                            invalid_shape_request("conflicting erased model authorization"));
                    value.connection.headers.push_back(std::exchange(*header, {}));
                }
                value.access_binding.assign(std::exchange(cmd.authorization->binding, {}));
            }
            auto bytes = value.wire_bytes;
            auto evidence = std::exchange(value.evidence, {});
            auto id = next_id;
            if (!streams
                     .try_emplace(id, transfer::move(value),
                                  transfer::move(cmd).response_message_id)
                     .second)
                return complete<GenerateResult>(transfer::move(done),
                                                failure(FailureKind::unavailable));
            ++next_id;
            return complete<GenerateResult>(transfer::move(done),
                                            StreamOpened{{id}, bytes, transfer::move(evidence)});
        }
        template <class Done> portal::async_submission execute(Next cmd, Done done) {
            auto found = streams.find(cmd.id.value);
            if (found == streams.end())
                return complete<Observation>(transfer::move(done), failure(FailureKind::closed));
            auto* s = &found->second;
            auto state = s->phase.state();
            if (state == State::Joined)
                return complete<Observation>(transfer::move(done), failure(FailureKind::closed));
            if (s->pending_action())
                return complete<Observation>(transfer::move(done),
                                             failure(FailureKind::unavailable, Extent::unknown));
            if (state == State::CancelReady) {
                s->template advance<Event::Join>();
                return complete<Observation>(transfer::move(done), Cancelled{});
            }
            if (s->pending_index < s->pending.size() || state == State::TerminalStaged)
                return next_semantic(s, transfer::move(done));
            if (state == State::Prepared) {
                if (!s->connection)
                    shape_stream_invariant();
                if (!acquire_epoch(s))
                    return terminal_failure(s,
                                            failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "socket epoch exhausted"),
                                            transfer::move(done));
                if (acquire_idle(s)) {
                    s->template advance<Event::BeginProbe>();
                    return issue(cmd.id.value,
                                 SocketCommand{lease::access::make_rw(*s->socket), ws::Probe{}},
                                 transfer::move(done));
                }
                auto created = io->stage(*std::exchange(s->connection, std::nullopt));
                if (auto* error = std::get_if<ws::InitFailure>(&created)) {
                    auto kind = error->code == ws::InitCode::closed ? FailureKind::closed
                                                                    : FailureKind::unavailable;
                    return terminal_failure(
                        s, failure(kind, Extent::not_submitted, "native WebSocket stage refused"),
                        transfer::move(done));
                }
                s->socket.reset(std::get<0>(transfer::move(created)).release());
                s->socket_created.emplace(Clock::now());
                s->template advance<Event::BeginOpen>();
                return issue(cmd.id.value,
                             SocketCommand{lease::access::make_rw(*s->socket), ws::Open{}},
                             transfer::move(done));
            }
            if (state == State::ReadyToSend) {
                if (!s->request)
                    shape_stream_invariant();
                auto action = [s]() -> ws::Send {
                    if (s->parent && s->parent->suffix && !s->last_provider_id.empty() &&
                        s->last_provider_id == s->parent->suffix->provider_id) {
                        auto selected = *std::exchange(s->parent->suffix, std::nullopt);
                        s->sent_parent_id.assign(std::exchange(selected.provider_id, {}));
                        s->active_wire_bytes = selected.bytes;
                        return transfer::move(selected).request;
                    }
                    s->sent_parent_id.clear();
                    s->active_wire_bytes = s->wire_bytes;
                    if (s->parent)
                        s->parent->suffix.reset();
                    return *std::exchange(s->request, std::nullopt);
                }();
                s->template advance<Event::BeginSend>();
                return issue(
                    cmd.id.value,
                    SocketCommand{lease::access::make_rw(*s->socket), transfer::move(action)},
                    transfer::move(done));
            }
            if (state == State::ReadyToReceive) {
                s->template advance<Event::BeginReceive>();
                return issue(
                    cmd.id.value,
                    SocketCommand{lease::access::make_rw(*s->socket), ws::Receive{s->timeout_ms}},
                    transfer::move(done));
            }
            shape_stream_invariant();
        }
        template <class Done> portal::async_submission execute(Cancel cmd, Done done) {
            auto found = streams.find(cmd.id.value);
            if (found == streams.end()) {
                if (cmd.id.value && cmd.id.value < next_id)
                    return complete<CancelResult>(transfer::move(done), CancelSignalled{});
                return complete<CancelResult>(transfer::move(done), failure(FailureKind::closed));
            }
            auto* s = &found->second;
            if (s->phase.state() == State::Joined) {
                streams.erase(found);
                return complete<CancelResult>(transfer::move(done), CancelSignalled{});
            }
            if (s->pending_action() && s->phase.state() != State::CancelPending)
                s->cancelled_operation.emplace(s->phase.state());
            s->template advance<Event::Cancel>();
            s->detach();
            s->pending.clear();
            s->pending_index = 0;
            s->terminal.reset();
            return complete<CancelResult>(transfer::move(done), CancelSignalled{});
        }
        template <class Done> portal::async_submission execute(Close cmd, Done done) {
            auto found = streams.find(cmd.id.value);
            if (found == streams.end()) {
                if (cmd.disposition == GenerationDisposition::discard && cmd.id.value &&
                    cmd.id.value < next_id)
                    return complete<CloseResult>(transfer::move(done), Joined{});
                return complete<CloseResult>(transfer::move(done), failure(FailureKind::closed));
            }
            auto* s = &found->second;
            if (s->pending_action())
                return complete<CloseResult>(transfer::move(done),
                                             failure(FailureKind::unavailable, Extent::unknown));
            if (cmd.disposition == GenerationDisposition::accept && !s->accept_ready)
                return complete<CloseResult>(
                    transfer::move(done),
                    invalid_shape_request("socket acceptance requires completed receipt"));
            if (s->phase.state() != State::Joined) {
                if (cmd.disposition == GenerationDisposition::accept)
                    return complete<CloseResult>(
                        transfer::move(done),
                        invalid_shape_request("socket acceptance before join"));
                s->detach();
                s->template advance<Event::Join>();
            }
            streams.erase(found);
            return complete<CloseResult>(transfer::move(done), Joined{});
        }
        template <class Done> portal::async_submission execute(PrepareAux, Done done) {
            return complete<AuxPrepareResult>(transfer::move(done),
                                              unsupported_request("socket auxiliary operation"));
        }
        template <class Done> portal::async_submission execute(Count, Done done) {
            return complete<CountResult>(transfer::move(done),
                                         unsupported_request("socket count operation"));
        }
        template <class Done> portal::async_submission execute(Compact, Done done) {
            return complete<CompactResult>(transfer::move(done),
                                           unsupported_request("socket compact operation"));
        }
        template <class Done> portal::async_submission execute(PrepareKeepalive, Done done) {
            return complete<GenerateResult>(transfer::move(done),
                                            unsupported_request("socket keepalive operation"));
        }
        template <class Done> portal::async_submission execute(DropKeepalive, Done done) {
            return complete<CloseResult>(transfer::move(done), Joined{});
        }
        template <class Done> portal::async_submission execute(DeactivateTransport, Done done) {
            // A cleared binding cannot return an old active carrier to idle.
            // Its next acquisition advances the epoch before publishing a new carrier.
            active_timeout.reset();
            active_access_binding.clear();
            idle.reset();
            return complete<CloseResult>(transfer::move(done), Joined{});
        }
        template <class Done> portal::async_submission execute(RetireCacheTurn, Done done) {
            return complete<CacheRetireResult>(transfer::move(done), CacheTurnRetired{});
        }
    };
};
template <class Converter>
Service* create_socket_service(EndpointConfig config, IoPorts io) noexcept {
    using Backend = SocketGenerationBackend<Converter>;
    if (!io.websocket || !io.wire_storage || !config.wire_policy || config.response_hooks ||
        config.shape.value != Converter::shape || config.endpoint_id.empty() ||
        config.model_id.empty() || config.base_url.empty())
        return nullptr;
    if (auto reuse = (*config.wire_policy)->socket_reuse();
        reuse &&
        (!reuse->max_age_ms ||
         reuse->max_age_ms > std::uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::duration::max())
                                               .count())))
        return nullptr;
    auto allowed = BasicHttpBackend<Converter>::context::bind_policy(&config);
    if (!allowed || allowed->count || allowed->compact)
        return nullptr;
    auto parents = config.continuation ? (*config.continuation)->create() : nullptr;
    if (config.continuation && !parents)
        return nullptr;
    auto owner = flux_foundry::make_lite_ptr<typename Backend::context>(
        transfer::move(config), std::exchange(io.websocket, {}), std::exchange(io.wire_storage, {}),
        transfer::move(parents));
    if (!owner)
        return nullptr;
    return storage::try_owner<ServiceAdapter<Backend>>(transfer::move(owner)).release();
}
}
