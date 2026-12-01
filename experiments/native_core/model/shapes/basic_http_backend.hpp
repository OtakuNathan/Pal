#pragma once
#include "pal_native/model_service.hpp"
#include "semantic_stream.hpp"
#include "frozen_projection.hpp"
#include "json_exchange.hpp"
#include <concepts>
#include <limits>
#include <algorithm>
#include <map>
#include <set>
#include <functional>
#define SM_DEF "shape_stream_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
struct Unsupported : std::invalid_argument {
  using std::invalid_argument::invalid_argument;
};

template <class Result, class Done, class Value> portal::async_submission complete(Done& done, Value&& value) noexcept {
  done.finish(portal::async_result<Result>(Result(std::forward<Value>(value))));
  return portal::async_submission::accept();
}

// Shape features select the supported semantic request contract before I/O.
// Unknown policies and parts fail closed rather than becoming weaker requests.
struct SemanticFeatures {
  bool tools = false, reasoning = false;
};
inline void validate_messages(EndpointConfig const& config, ir::MessageBatch const& messages, SemanticFeatures features) {
  if(!messages) throw ir::SchemaError("missing message batch");
  for(auto const& m : *messages) {
    if((m.role == ir::Role::tool && !features.tools) || m.state != ir::State::complete || m.instruction_scope != ir::Scope::persistent)
      throw Unsupported("native converter message feature not yet implemented");
    // Committed item evidence is local metadata, not wire authority.
    if(!m.metadata.empty() &&
       (m.role != ir::Role::assistant || m.metadata.size() != 1 || !m.metadata.contains("committed_items") || !m.metadata.at("committed_items").is_array()))
      throw Unsupported("native converter metadata feature not yet implemented");
    if(m.replay && (m.role != ir::Role::assistant || !replay_identity(*m.replay, config))) throw Unsupported("native converter replay lineage not supported");
    std::set<std::string_view> calls;
    for(auto const& part : m.parts) {
      if(std::holds_alternative<ir::Text>(part) && m.role != ir::Role::tool) continue;
      if(features.tools && m.role == ir::Role::assistant)
        if(auto* call = std::get_if<ir::ToolCall>(&part)) {
          if(blank(call->call_id) || blank(call->name) || !call->arguments.is_object() || !calls.insert(call->call_id).second)
            throw ir::SchemaError("invalid tool history");
          continue;
        }
      if(features.tools && m.role == ir::Role::tool)
        if(auto* result = std::get_if<ir::ToolResult>(&part)) {
          if(blank(result->call_id) || blank(result->name) || !calls.insert(result->call_id).second) throw ir::SchemaError("invalid result history");
          continue;
        }
      if(features.reasoning && m.role == ir::Role::assistant && m.replay && std::holds_alternative<ir::Reasoning>(part)) continue;
      throw Unsupported("native converter part feature not yet implemented");
    }
  }
}
inline void validate_basic(EndpointConfig const& config, ir::RequestRef const& request, SemanticFeatures features = {}) {
  if(!request) throw ir::SchemaError("missing model request");
  auto const& r = *request;
  auto const& p = r.policy;
  if(!r.messages || !p.max_output_tokens) throw ir::SchemaError("invalid prompt");
  if((!features.tools && !r.tools.empty()) || !r.request_instructions.empty() || !r.metadata.empty() ||
     (!features.reasoning && p.thinking_level && *p.thinking_level != ir::Thinking::off) || (!features.reasoning && p.thinking_budget_tokens) ||
     p.reasoning_context || p.thinking_selection != ir::ThinkingSelection::configured ||
     (p.tool_choice != "auto" && p.tool_choice != "omit" && (!features.tools || (p.tool_choice != "required" && p.tool_choice != "none"))))
    throw Unsupported("native converter feature not yet implemented");
  if(r.tools.empty() && p.tool_choice == "required") throw Unsupported("required tool choice without definitions");
  std::set<std::string_view> names;
  for(auto const& tool : r.tools)
    if(blank(tool.name) || !tool.input_schema.is_object() || !names.insert(tool.name).second) throw ir::SchemaError("invalid tool definition");
  validate_messages(config, r.messages, features);
}
inline std::string trim_slash(std::string value) {
  while(!value.empty() && value.back() == '/') value.pop_back();
  return value;
}
inline std::int64_t counter(ir::Json const& j, char const* key) {
  auto const& v = j.at(key);
  if(v.is_number_unsigned()) {
    auto n = v.get<std::uint64_t>();
    if(n > std::uint64_t(std::numeric_limits<std::int64_t>::max())) throw ir::SchemaError("provider counter overflow");
    return static_cast<std::int64_t>(n);
  }
  if(!v.is_number_integer() || v.get<std::int64_t>() < 0) throw ir::SchemaError("invalid provider counter");
  return v.get<std::int64_t>();
}
inline CountResult decode_count_value(ir::Json value, char const* field) {
  if(value.contains("error") && !value.at("error").is_null()) throw ProviderRejected{provider_failure(std::move(value))};
  return Counted{static_cast<std::uint64_t>(counter(value, field))};
}
inline void require_basic_fields(ir::Json const& v, std::initializer_list<std::string_view> supported) {
  if(!v.is_object()) throw ir::SchemaError("expected provider object");
  for(auto it = v.begin(); it != v.end(); ++it) {
    if(std::find(supported.begin(), supported.end(), it.key()) != supported.end()) continue;
    if(it->is_null() || ((it->is_string() || it->is_array() || it->is_object()) && it->empty())) continue;
    throw ir::SchemaError("unsupported provider response feature");
  }
}
// JSON object key order is not provider semantics. Array order and
// string-valued wire fields (including raw tool arguments) remain exact.
inline bool wire_equal(ir::Json const& left, ir::Json const& right) {
  if(left.is_object() && right.is_object()) {
    if(left.size() != right.size()) return false;
    for(auto it = left.begin(); it != left.end(); ++it) {
      auto found = right.find(it.key());
      if(found == right.end() || !wire_equal(it.value(), found.value())) return false;
    }
    return true;
  }
  if(left.is_array() && right.is_array()) { return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), wire_equal); }
  return left == right;
}
struct ShapeStreamMachine final : jacquard::ShapeStreamPhase::Machine<ShapeStreamMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, ShapeStreamMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(ShapeStreamMachine::validate_rulebook());
[[noreturn]] inline void shape_stream_invariant() noexcept {
  std::fputs("native shape stream phase invariant violated\n", stderr);
  std::terminate();
}
template <class Converter> struct BasicHttpBackend : portal::backend_base<BasicHttpBackend<Converter>> {
  struct Pull final : http::Receiver {
    std::function<void(http::Observation&&)> callback;
    explicit Pull(std::function<void(http::Observation&&)> c) : callback(std::move(c)) {}
    void resume(http::Observation&& value) noexcept override { callback(std::move(value)); }
  };
  struct Stream {
    ShapeStreamMachine phase;
    std::optional<http::Request> prepared;
    http::RequestId lower{0};
    std::string response_message_id;
    std::optional<unsigned> status;
    http::ReceivedFraming framing = http::ReceivedFraming::bytes;
    std::string body;
    std::optional<typename Converter::StreamDecoder> decoder;
    std::optional<Observation> terminal_candidate;
    std::vector<Observation> pending;
    std::size_t pending_index = 0;
    std::shared_ptr<Pull> pull;
  };
  struct context {
    using backend_t = BasicHttpBackend;
    EndpointConfig config;
    std::shared_ptr<HttpIo> io;
    std::shared_ptr<WireStorage> wire_storage;
    ProjectionCache<Converter> projection;
    std::map<std::uint64_t, Stream> streams;
    std::map<std::uint64_t, std::shared_ptr<http::Receiver>> counts;
    std::uint64_t next_id = 1, next_count = 1;
    static constexpr bool supports_count = requires(EndpointConfig const& c, ir::Request const& r, ir::Json value) {
      { Converter::encode_count(c, r) } -> std::same_as<http::Request>;
      { Converter::decode_count(std::move(value)) } -> std::same_as<CountResult>;
    };
    enum class CountPolicy { disabled, enabled };
    static CountPolicy bind_count_policy(EndpointConfig const& config) {
      auto const& options = config.model_options;
      if(!options.is_object()) throw Unsupported("invalid native endpoint options");
      if(options.empty()) return CountPolicy::disabled;
      if constexpr(supports_count) {
        if(options.size() == 1 && options.contains("count_input") && options.at("count_input").is_boolean())
          return options.at("count_input").get<bool>() ? CountPolicy::enabled : CountPolicy::disabled;
      }
      throw Unsupported("native endpoint option not implemented");
    }
    CountPolicy const count_policy;
    context(EndpointConfig c, std::shared_ptr<HttpIo> p, std::shared_ptr<WireStorage> storage)
        : config(std::move(c)), io(std::move(p)), wire_storage(std::move(storage)), count_policy(bind_count_policy(config)) {}
    static constexpr SemanticFeatures features = [] {
      if constexpr(requires { Converter::features; }) return Converter::features;
      else return SemanticFeatures{};
    }();
    bool quiescent() const noexcept { return streams.empty() && counts.empty(); }
    template <class Done> portal::async_submission execute(Generate cmd, Done done) {
      try {
        if(cmd.response_message_id.empty() || !cmd.timeout_ms) throw ir::SchemaError("invalid generation admission");
        validate_basic(config, cmd.request, features);
        if(!next_id || streams.size() + counts.size() >= 8) return complete<GenerateResult>(done, failure(FailureKind::unavailable));
        http::Request request;
        if(cmd.request->left) {
          if(!wire_storage)
            return complete<GenerateResult>(done, failure(FailureKind::unsupported, Extent::not_submitted, "frozen projection requires resident wire storage"));
          request = projection.encode(config, *cmd.request, cmd.streaming, *wire_storage,
                                      [&](ir::MessageBatch const& segment) { validate_messages(config, segment, features); });
        } else request = Converter::encode(config, *cmd.request, cmd.streaming);
        request.timeout_ms = cmd.timeout_ms;
        std::uint64_t wire_bytes = request.body ? request.body->size() : 0;
        if(request.chunk_body) {
          for(auto const& chunk : request.chunk_body->chunks) {
            if(!chunk || chunk.bytes().size() > std::numeric_limits<std::uint64_t>::max() - wire_bytes)
              return complete<GenerateResult>(done, failure(FailureKind::invalid_request));
            wire_bytes += chunk.bytes().size();
          }
        }
        if(cmd.expected_wire) {
          // The transitional compatibility proof is explicitly optional;
          // it may materialize the chunk manifest for exact semantic parity.
          // Native-owned projections omit the proof and never copy L bytes.
          std::string proof_body;
          std::string_view proof_view;
          if(request.chunk_body) {
            if(wire_bytes > std::numeric_limits<std::size_t>::max()) return complete<GenerateResult>(done, failure(FailureKind::invalid_request));
            proof_body.reserve(static_cast<std::size_t>(wire_bytes));
            for(auto const& chunk : request.chunk_body->chunks) proof_body.append(chunk.bytes());
            proof_view = proof_body;
          } else if(request.body) proof_view = *request.body;
          else return complete<GenerateResult>(done, failure(FailureKind::invalid_request));
          auto actual = ir::parse_json(proof_view);
          if(!std::holds_alternative<ir::Json>(actual) || !wire_equal(std::get<ir::Json>(actual), *cmd.expected_wire))
            return complete<GenerateResult>(
                done, failure(FailureKind::unsupported, Extent::not_submitted, "native wire projection differs from the compatibility proof"));
        }
        // Prepare the entire stream slot before issuing external I/O.
        auto id = next_id;
        Stream s;
        s.response_message_id = std::move(cmd.response_message_id);
        if(cmd.streaming) s.decoder.emplace(s.response_message_id);
        s.prepared.emplace(std::move(request));
        auto [where, inserted] = streams.emplace(id, std::move(s));
        (void)where;
        if(!inserted) return complete<GenerateResult>(done, failure(FailureKind::unavailable));
        ++next_id;
        return complete<GenerateResult>(done, StreamOpened{{id}, wire_bytes});
      } catch(WireStorageRejected const& e) {
        return complete<GenerateResult>(done, failure(FailureKind::unavailable, Extent::not_submitted, e.what()));
      } catch(Unsupported const& e) {
        return complete<GenerateResult>(done, failure(FailureKind::unsupported, Extent::not_submitted, e.what()));
      } catch(ir::SchemaError const& e) {
        auto failed = failure(FailureKind::invalid_request, Extent::not_submitted, e.what());
        failed.ir_error = e.ir_kind;
        return complete<GenerateResult>(done, std::move(failed));
      } catch(ir::Json::exception const&) {
        return complete<GenerateResult>(done, failure(FailureKind::invalid_request, Extent::not_submitted, "invalid JSON request field or type"));
      }
    }
    template <class Done> portal::async_submission execute(Next cmd, Done done) {
      auto it = streams.find(cmd.id.value);
      if(it == streams.end()) return complete<Observation>(done, failure(FailureKind::closed));
      auto& s = it->second;
      if(s.pull) return complete<Observation>(done, failure(FailureKind::unavailable));
      if(s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
        if(!s.phase.template dispatch<ShapeStreamMachine::Event::Join>()) shape_stream_invariant();
        streams.erase(it);
        return complete<Observation>(done, Cancelled{});
      }
      if(s.phase.state() == ShapeStreamMachine::State::Prepared) {
        if(!s.prepared) shape_stream_invariant();
        auto admitted = io->submit(std::move(*s.prepared));
        s.prepared.reset();
        if(auto* failed = std::get_if<http::Failure>(&admitted)) {
          if(!s.phase.template dispatch<ShapeStreamMachine::Event::Refuse>()) shape_stream_invariant();
          streams.erase(it);
          return complete<Observation>(done, lower_failure(*failed));
        }
        s.lower = std::get<http::RequestId>(admitted);
        if(!s.phase.template dispatch<ShapeStreamMachine::Event::Submit>()) shape_stream_invariant();
      }
      if(s.phase.state() == ShapeStreamMachine::State::Submitted && s.pending_index < s.pending.size()) {
        auto value = std::move(s.pending[s.pending_index++]);
        if(s.pending_index == s.pending.size()) {
          s.pending.clear();
          s.pending_index = 0;
        }
        return complete<Observation>(done, std::move(value));
      }
      auto receiver = std::make_shared<Pull>([this, id = cmd.id.value, done](http::Observation&& value) mutable noexcept {
        auto it = streams.find(id);
        if(it == streams.end()) std::terminate();
        auto& s = it->second;
        s.pull.reset();
        bool terminal =
            std::holds_alternative<http::End>(value) || std::holds_alternative<http::Failure>(value) || std::holds_alternative<http::Cancelled>(value);
        Observation result = Activity{};
        // A semantic terminal marker is not the lower request's
        // joined receipt. Stage it, cancel unread tail, then consume
        // the actual physical terminal on a later pull.
        auto stage = [&](Observation value) {
          if(!s.phase.template dispatch<ShapeStreamMachine::Event::Stage>()) shape_stream_invariant();
          s.terminal_candidate.emplace(std::move(value));
          if(!io->cancel(s.lower)) s.terminal_candidate.emplace(failure(FailureKind::transport, Extent::unknown));
        };
        try {
          if(auto* f = std::get_if<http::Failure>(&value)) result = lower_failure(*f);
          else if(terminal && s.phase.state() == ShapeStreamMachine::State::Cancelling) result = Cancelled{};
          else if(terminal && s.phase.state() == ShapeStreamMachine::State::TerminalStaged) {
            if(!s.terminal_candidate) shape_stream_invariant();
            result = std::move(*s.terminal_candidate);
          } else if(std::holds_alternative<http::Cancelled>(value)) result = Cancelled{};
          else if(s.phase.state() == ShapeStreamMachine::State::Cancelling || s.phase.state() == ShapeStreamMachine::State::TerminalStaged) result = Activity{};
          else if(auto* h = std::get_if<http::Head>(&value)) {
            s.status = h->status;
            s.framing = h->framing;
            result = Activity{h->status, std::move(h->headers)};
          } else if(auto* c = std::get_if<http::Chunk>(&value)) s.body.append(c->bytes);
          else if(std::holds_alternative<http::End>(value)) {
            if(!s.status) result = failure(FailureKind::protocol, Extent::unknown);
            else if(*s.status < 200 || *s.status >= 300) {
              auto f = failure(FailureKind::provider, Extent::submitted);
              f.http_status = s.status;
              attach_provider_detail(f, ir::parse_json(s.body));
              result = std::move(f);
            } else if(s.framing == http::ReceivedFraming::sse) {
              if(!s.decoder) result = failure(FailureKind::protocol, Extent::submitted);
              else result = Completed{std::move(*s.decoder).finish(config)};
            } else {
              auto parsed = ir::parse_json(s.body);
              if(auto* error = std::get_if<ir::Error>(&parsed)) result = ir_protocol_failure(*error);
              else result = Completed{Converter::decode(config, std::get<0>(std::move(parsed)), std::move(s.response_message_id))};
            }
          } else if(auto* event = std::get_if<http::SseEvent>(&value)) {
            if(!s.status || !s.decoder) stage(failure(FailureKind::protocol, Extent::submitted));
            else if(*s.status < 200 || *s.status >= 300) {
              auto f = failure(FailureKind::provider, Extent::submitted);
              f.http_status = s.status;
              attach_provider_detail(f, ir::parse_json(event->data));
              stage(std::move(f));
            } else {
              ObservationBatch decoded = s.decoder->feed(config, *event);
              if(semantic_terminal(decoded.first)) {
                if(!decoded.tail.empty()) throw ir::SchemaError("observations after terminal");
                stage(std::move(decoded.first));
              } else {
                if(!decoded.tail.empty() && semantic_terminal(decoded.tail.back())) {
                  stage(std::move(decoded.tail.back()));
                  decoded.tail.pop_back();
                }
                if(std::any_of(decoded.tail.begin(), decoded.tail.end(), semantic_terminal)) throw ir::SchemaError("terminal inside observation batch");
                result = std::move(decoded.first);
                s.pending = std::move(decoded.tail);
                s.pending_index = 0;
              }
            }
          }
        } catch(ProviderRejected& rejected) {
          if(terminal) result = std::move(rejected.outcome);
          else stage(std::move(rejected.outcome));
        } catch(ir::SchemaError const& e) {
          auto failed = failure(FailureKind::protocol, s.status ? Extent::submitted : Extent::unknown, e.what());
          failed.ir_error = e.ir_kind;
          if(terminal) result = std::move(failed);
          else stage(std::move(failed));
        } catch(...) {
          auto failed = failure(FailureKind::protocol, s.status ? Extent::submitted : Extent::unknown, "legacy decoder failed without typed IR evidence");
          if(terminal) result = std::move(failed);
          else stage(std::move(failed));
        }
        if(terminal) {
          if(!s.phase.template dispatch<ShapeStreamMachine::Event::Join>()) shape_stream_invariant();
          streams.erase(it);
        }
        (void)complete<Observation>(done, std::move(result));
      });
      s.pull = receiver;
      if(io->next(s.lower, http::ReceiverPin(receiver)) != http::NextAdmission::queued) {
        s.pull.reset();
        return complete<Observation>(done, failure(FailureKind::unavailable, Extent::unknown));
      }
      return portal::async_submission::accept();
    }
    template <class Done> portal::async_submission execute(Cancel cmd, Done done) {
      auto it = streams.find(cmd.id.value);
      if(it == streams.end()) {
        if(cmd.id.value && cmd.id.value < next_id) return complete<CancelResult>(done, CancelSignalled{});
        return complete<CancelResult>(done, failure(FailureKind::closed));
      }
      auto& s = it->second;
      if(s.phase.state() == ShapeStreamMachine::State::Prepared || s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
        s.prepared.reset();
        if(!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>()) shape_stream_invariant();
        return complete<CancelResult>(done, CancelSignalled{});
      }
      if(!io->cancel(s.lower)) return complete<CancelResult>(done, failure(FailureKind::transport, Extent::unknown));
      if(!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>()) shape_stream_invariant();
      s.terminal_candidate.reset();
      s.pending.clear();
      s.pending_index = 0;
      return complete<CancelResult>(done, CancelSignalled{});
    }
    template <class Done> portal::async_submission execute(Close cmd, Done done) {
      auto it = streams.find(cmd.id.value);
      if(it == streams.end()) {
        if(cmd.id.value && cmd.id.value < next_id) return complete<CloseResult>(done, Joined{});
        return complete<CloseResult>(done, failure(FailureKind::closed));
      }
      auto& s = it->second;
      if(s.phase.state() == ShapeStreamMachine::State::Prepared || s.phase.state() == ShapeStreamMachine::State::CancelPrepared) {
        s.prepared.reset();
        if(!s.phase.template dispatch<ShapeStreamMachine::Event::Join>()) shape_stream_invariant();
        streams.erase(it);
        return complete<CloseResult>(done, Joined{});
      }
      // The outstanding pull must join before a second borrow is issued.
      if(s.pull) return complete<CloseResult>(done, failure(FailureKind::unavailable, Extent::unknown));
      auto receiver = std::make_shared<Pull>([this, id = cmd.id.value, done](http::Observation&& value) mutable noexcept {
        auto it = streams.find(id);
        if(it == streams.end()) std::terminate();
        it->second.pull.reset();
        if(std::holds_alternative<http::End>(value) || std::holds_alternative<http::Cancelled>(value) || std::holds_alternative<http::Failure>(value)) {
          if(!it->second.phase.template dispatch<ShapeStreamMachine::Event::Join>()) shape_stream_invariant();
          streams.erase(it);
          (void)complete<CloseResult>(done, Joined{});
        } else (void)complete<CloseResult>(done, failure(FailureKind::transport, Extent::unknown));
      });
      if(!io->cancel(s.lower)) return complete<CloseResult>(done, failure(FailureKind::transport, Extent::unknown));
      if(!s.phase.template dispatch<ShapeStreamMachine::Event::Cancel>()) shape_stream_invariant();
      s.terminal_candidate.reset();
      s.pending.clear();
      s.pending_index = 0;
      s.pull = receiver;
      if(io->next(s.lower, http::ReceiverPin(receiver)) != http::NextAdmission::queued) {
        s.pull.reset();
        return complete<CloseResult>(done, failure(FailureKind::unavailable, Extent::unknown));
      }
      return portal::async_submission::accept();
    }
    template <class Done> portal::async_submission execute(Compact, Done done) { return complete<CompactResult>(done, failure(FailureKind::unsupported)); }
    template <class Done> portal::async_submission execute(Count cmd, Done done) {
      if constexpr(!supports_count) return complete<CountResult>(done, failure(FailureKind::unsupported));
      else {
        try {
          if(count_policy != CountPolicy::enabled) return complete<CountResult>(done, failure(FailureKind::unsupported));
          if(!cmd.timeout_ms) throw ir::SchemaError("invalid count timeout");
          validate_basic(config, cmd.request, features);
          // No incomplete R-only counter: the full projected count
          // contract is a separate shape-specific operation.
          if(cmd.request->left)
            return complete<CountResult>(done, failure(FailureKind::unsupported, Extent::not_submitted, "frozen projection count is not implemented"));
          if(!next_count || streams.size() + counts.size() >= 8) return complete<CountResult>(done, failure(FailureKind::unavailable));
          auto request = Converter::encode_count(config, *cmd.request);
          request.timeout_ms = cmd.timeout_ms;
          request.max_response_bytes = 1024 * 1024;
          auto id = next_count;
          auto settlement = [this, id, done](CountResult value, JoinState joined) mutable noexcept {
            if(joined == JoinState::joined) counts.erase(id);
            (void)complete<CountResult>(done, std::move(value));
          };
          using Exchange = JsonExchange<CountResult, Converter::decode_count, decltype(settlement)>;
          auto exchange = std::make_shared<Exchange>(io, std::move(settlement));
          auto [where, inserted] = counts.emplace(id, exchange);
          if(!inserted) return complete<CountResult>(done, failure(FailureKind::unavailable));
          auto admitted = io->submit(std::move(request));
          if(auto* f = std::get_if<http::Failure>(&admitted)) {
            counts.erase(where);
            return complete<CountResult>(done, lower_failure(*f));
          }
          ++next_count;
          exchange->start(std::get<http::RequestId>(admitted));
          return portal::async_submission::accept();
        } catch(Unsupported const& e) {
          return complete<CountResult>(done, failure(FailureKind::unsupported, Extent::not_submitted, e.what()));
        } catch(ir::SchemaError const& e) {
          auto failed = failure(FailureKind::invalid_request, Extent::not_submitted, e.what());
          failed.ir_error = e.ir_kind;
          return complete<CountResult>(done, std::move(failed));
        } catch(ir::Json::exception const&) {
          return complete<CountResult>(done, failure(FailureKind::invalid_request, Extent::not_submitted, "invalid JSON request field or type"));
        }
      }
    }
  };
  template <class C, class D> struct object_t {};
  template <class Signature> struct ResultOf;
  template <class R, class A> struct ResultOf<portal::free_callable<R(A)>> {
    using type = R;
  };
  template <class Symbol, class Contract, class Receiver, class Tuple> static auto prepare_async(std::shared_ptr<Receiver> receiver, Tuple args) {
    using Result = typename ResultOf<Contract>::type;
    return portal::make_invocation<Result>(std::move(receiver), [args = std::move(args)](Receiver& receiver, auto done) mutable {
      return receiver.context().execute(std::move(std::get<0>(args)), std::move(done));
    });
  }
};
template <class Converter> Service* create_service(EndpointConfig const& config, IoPorts io) noexcept {
  using Backend = BasicHttpBackend<Converter>;
  try {
    if(!io.http || config.shape.value != Converter::shape || config.endpoint_id.empty() || config.model_id.empty() || config.base_url.empty()) return nullptr;
    auto ctx = std::make_shared<typename Backend::context>(config, std::move(io.http), std::move(io.wire_storage));
    using Delegate = portal::pal_model_service<typename Backend::context>;
    return new ServiceAdapter<Backend>(std::move(ctx), typename Delegate::object_t{});
  } catch(...) { return nullptr; }
}
inline void destroy_service(Service* s) noexcept { delete s; }
}
