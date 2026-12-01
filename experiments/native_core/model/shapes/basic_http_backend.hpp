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

namespace pal::native_v1::model::shapes {
struct Unsupported : std::invalid_argument { using std::invalid_argument::invalid_argument; };

template<class Result,class Done,class Value>
portal::async_submission complete(Done& done,Value&& value) noexcept {
    done.finish(portal::async_result<Result>(Result(std::forward<Value>(value))));
    return portal::async_submission::accept();
}

// Shape features select the supported semantic request contract before I/O.
// Unknown policies and parts fail closed rather than becoming weaker requests.
struct SemanticFeatures { bool tools=false,reasoning=false; };
inline void validate_messages(EndpointConfig const& config,ir::MessageBatch const& messages,SemanticFeatures features) {
    if(!messages) throw ir::SchemaError("missing message batch");
    for(auto const& m:*messages) {
        if((m.role==ir::Role::tool&&!features.tools) || m.state!=ir::State::complete || m.instruction_scope!=ir::Scope::persistent)
            throw Unsupported("native converter message feature not yet implemented");
        // Committed item evidence is local metadata, not wire authority.
        if(!m.metadata.empty() && (m.role!=ir::Role::assistant || m.metadata.size()!=1 ||
            !m.metadata.contains("committed_items") || !m.metadata.at("committed_items").is_array()))
            throw Unsupported("native converter metadata feature not yet implemented");
        if(m.replay && (m.role!=ir::Role::assistant || !replay_identity(*m.replay,config)))
            throw Unsupported("native converter replay lineage not supported");
        std::set<std::string_view> calls;
        for(auto const& part:m.parts) {
            if(std::holds_alternative<ir::Text>(part)&&m.role!=ir::Role::tool) continue;
            if(features.tools&&m.role==ir::Role::assistant) if(auto* call=std::get_if<ir::ToolCall>(&part)) {
                if(blank(call->call_id)||blank(call->name)||!call->arguments.is_object()||!calls.insert(call->call_id).second)
                    throw ir::SchemaError("invalid tool history");
                continue;
            }
            if(features.tools&&m.role==ir::Role::tool) if(auto* result=std::get_if<ir::ToolResult>(&part)) {
                if(blank(result->call_id)||blank(result->name)||!calls.insert(result->call_id).second)
                    throw ir::SchemaError("invalid result history");
                continue;
            }
            if(features.reasoning&&m.role==ir::Role::assistant&&m.replay&&std::holds_alternative<ir::Reasoning>(part)) continue;
            throw Unsupported("native converter part feature not yet implemented");
        }
    }
}
inline void validate_basic(EndpointConfig const& config,ir::RequestRef const& request,SemanticFeatures features={}) {
    if(!request) throw ir::SchemaError("missing model request");
    auto const& r=*request; auto const& p=r.policy;
    if(!r.messages || !p.max_output_tokens) throw ir::SchemaError("invalid prompt");
    if((!features.tools&&!r.tools.empty()) || !r.request_instructions.empty() || !r.metadata.empty() ||
       (!features.reasoning&&p.thinking_level&&*p.thinking_level!=ir::Thinking::off) ||
       (!features.reasoning&&p.thinking_budget_tokens) || p.reasoning_context ||
       p.thinking_selection!=ir::ThinkingSelection::configured ||
       (p.tool_choice!="auto"&&p.tool_choice!="omit"&&(!features.tools||(p.tool_choice!="required"&&p.tool_choice!="none"))))
        throw Unsupported("native converter feature not yet implemented");
    if(r.tools.empty()&&p.tool_choice=="required") throw Unsupported("required tool choice without definitions");
    std::set<std::string_view> names;
    for(auto const& tool:r.tools) if(blank(tool.name)||!tool.input_schema.is_object()||!names.insert(tool.name).second)
        throw ir::SchemaError("invalid tool definition");
    validate_messages(config,r.messages,features);
}
inline std::string trim_slash(std::string value) { while(!value.empty()&&value.back()=='/') value.pop_back(); return value; }
inline std::int64_t counter(ir::Json const& j,char const* key) {
    auto const& v=j.at(key);
    if(v.is_number_unsigned()) { auto n=v.get<std::uint64_t>(); if(n>std::uint64_t(std::numeric_limits<std::int64_t>::max())) throw ir::SchemaError("provider counter overflow"); return static_cast<std::int64_t>(n); }
    if(!v.is_number_integer() || v.get<std::int64_t>()<0) throw ir::SchemaError("invalid provider counter");
    return v.get<std::int64_t>();
}
inline CountResult decode_count_value(ir::Json value,char const* field) {
    if(value.contains("error")&&!value.at("error").is_null()) throw ProviderRejected{provider_failure(std::move(value))};
    return Counted{static_cast<std::uint64_t>(counter(value,field))};
}
inline void require_basic_fields(ir::Json const& v,std::initializer_list<std::string_view> supported) {
    if(!v.is_object()) throw ir::SchemaError("expected provider object");
    for(auto it=v.begin();it!=v.end();++it) {
        if(std::find(supported.begin(),supported.end(),it.key())!=supported.end()) continue;
        if(it->is_null() || ((it->is_string()||it->is_array()||it->is_object()) && it->empty())) continue;
        throw ir::SchemaError("unsupported provider response feature");
    }
}
template<class Converter>
struct BasicHttpBackend : portal::backend_base<BasicHttpBackend<Converter>> {
    struct Pull final : http::Receiver, std::enable_shared_from_this<Pull> {
        std::function<void(http::Observation&&)> callback;
        explicit Pull(std::function<void(http::Observation&&)> c):callback(std::move(c)) {}
        void resume(http::Observation&& value) noexcept override { auto keep=this->shared_from_this(); callback(std::move(value)); }
    };
    struct Stream {
        http::RequestId lower{0};
        std::string response_message_id;
        std::optional<unsigned> status;
        http::ReceivedFraming framing=http::ReceivedFraming::bytes;
        std::string body;
        std::optional<typename Converter::StreamDecoder> decoder;
        std::optional<Observation> terminal_candidate;
        bool cancelled=false;
        std::vector<Observation> pending;
        std::size_t pending_index=0;
        std::shared_ptr<Pull> pull;
    };
    struct context {
        using backend_t=BasicHttpBackend;
        EndpointConfig config;
        HttpIo& io;
        WireStorage* wire_storage;
        ProjectionCache<Converter> projection;
        std::map<std::uint64_t,Stream> streams;
        std::map<std::uint64_t,std::shared_ptr<http::Receiver>> counts;
        std::uint64_t next_id=1,next_count=1;
        static constexpr bool supports_count=requires(EndpointConfig const& c,ir::Request const& r,ir::Json value) {
            { Converter::encode_count(c,r) } -> std::same_as<http::Request>;
            { Converter::decode_count(std::move(value)) } -> std::same_as<CountResult>;
        };
        enum class CountPolicy { disabled, enabled };
        static CountPolicy bind_count_policy(EndpointConfig const& config) {
            auto const& options=config.model_options;
            if(!options.is_object()) throw Unsupported("invalid native endpoint options");
            if(options.empty()) return CountPolicy::disabled;
            if constexpr(supports_count) {
                if(options.size()==1&&options.contains("count_input")&&options.at("count_input").is_boolean())
                    return options.at("count_input").get<bool>()?CountPolicy::enabled:CountPolicy::disabled;
            }
            throw Unsupported("native endpoint option not implemented");
        }
        CountPolicy const count_policy;
        context(EndpointConfig c,HttpIo& p,WireStorage* storage):config(std::move(c)),io(p),wire_storage(storage),count_policy(bind_count_policy(config)) {}
        static constexpr SemanticFeatures features=[] {
            if constexpr(requires { Converter::features; }) return Converter::features;
            else return SemanticFeatures{};
        }();
        bool quiescent() const noexcept { return streams.empty()&&counts.empty(); }
        template<class Done> portal::async_submission execute(Generate cmd,Done done) {
            try {
                if(cmd.response_message_id.empty()||!cmd.timeout_ms) throw ir::SchemaError("invalid generation admission");
                validate_basic(config,cmd.request,features);
                if(!next_id || streams.size()+counts.size()>=8) return complete<GenerateResult>(done,failure(FailureKind::unavailable));
                http::Request request;
                if(cmd.request->left) {
                    if(!wire_storage) return complete<GenerateResult>(done,failure(FailureKind::unsupported,Extent::not_submitted,"frozen projection requires resident wire storage"));
                    request=projection.encode(config,*cmd.request,cmd.streaming,*wire_storage,
                        [&](ir::MessageBatch const& segment){ validate_messages(config,segment,features); });
                } else request=Converter::encode(config,*cmd.request,cmd.streaming);
                request.timeout_ms=cmd.timeout_ms;
                // Prepare the entire stream slot before issuing external I/O.
                auto id=next_id; Stream s; s.response_message_id=std::move(cmd.response_message_id);
                if(cmd.streaming) s.decoder.emplace(s.response_message_id);
                auto [where,inserted]=streams.emplace(id,std::move(s));
                if(!inserted) return complete<GenerateResult>(done,failure(FailureKind::unavailable));
                auto admitted=io.submit(std::move(request));
                if(auto* f=std::get_if<http::Failure>(&admitted)) {
                    streams.erase(where); return complete<GenerateResult>(done,lower_failure(*f));
                }
                where->second.lower=std::get<http::RequestId>(admitted); ++next_id;
                return complete<GenerateResult>(done,StreamOpened{{id}});
            } catch(WireStorageRejected const& e) { return complete<GenerateResult>(done,failure(FailureKind::unavailable,Extent::not_submitted,e.what())); }
              catch(Unsupported const&) { return complete<GenerateResult>(done,failure(FailureKind::unsupported)); }
              catch(ir::SchemaError const&) { return complete<GenerateResult>(done,failure(FailureKind::invalid_request)); }
              catch(ir::Json::exception const&) { return complete<GenerateResult>(done,failure(FailureKind::invalid_request)); }
        }
        template<class Done> portal::async_submission execute(Next cmd,Done done) {
            auto it=streams.find(cmd.id.value);
            if(it==streams.end()) return complete<Observation>(done,failure(FailureKind::closed));
            auto& s=it->second;
            if(s.pull) return complete<Observation>(done,failure(FailureKind::unavailable));
            if(!s.cancelled&&s.pending_index<s.pending.size()) {
                auto value=std::move(s.pending[s.pending_index++]);
                if(s.pending_index==s.pending.size()) { s.pending.clear(); s.pending_index=0; }
                return complete<Observation>(done,std::move(value));
            }
            auto receiver=std::make_shared<Pull>([this,id=cmd.id.value,done](http::Observation&& value) mutable noexcept {
                auto it=streams.find(id); if(it==streams.end()) std::terminate();
                auto& s=it->second; s.pull.reset();
                bool terminal=std::holds_alternative<http::End>(value)||std::holds_alternative<http::Failure>(value)||std::holds_alternative<http::Cancelled>(value);
                Observation result=Activity{};
                // A semantic terminal marker is not the lower request's
                // joined receipt. Stage it, cancel unread tail, then consume
                // the actual physical terminal on a later pull.
                auto stage=[&](Observation value) {
                    s.terminal_candidate.emplace(std::move(value));
                    if(!io.cancel(s.lower)) s.terminal_candidate.emplace(failure(FailureKind::transport,Extent::unknown));
                };
                try {
                    if(auto* f=std::get_if<http::Failure>(&value)) result=lower_failure(*f);
                    else if(terminal && s.cancelled) result=Cancelled{};
                    else if(terminal && s.terminal_candidate) result=std::move(*s.terminal_candidate);
                    else if(std::holds_alternative<http::Cancelled>(value)) result=Cancelled{};
                    else if(s.cancelled||s.terminal_candidate) result=Activity{};
                    else if(auto* h=std::get_if<http::Head>(&value)) { s.status=h->status; s.framing=h->framing; }
                    else if(auto* c=std::get_if<http::Chunk>(&value)) s.body.append(c->bytes);
                    else if(std::holds_alternative<http::End>(value)) {
                        if(!s.status) result=failure(FailureKind::protocol,Extent::unknown);
                        else if(*s.status<200||*s.status>=300) {
                            auto f=failure(FailureKind::provider,Extent::submitted); f.http_status=s.status;
                            try { f.provider_detail=ir::parse_json(s.body); } catch(...) {}
                            result=std::move(f);
                        } else if(s.framing==http::ReceivedFraming::sse) {
                            if(!s.decoder) result=failure(FailureKind::protocol,Extent::submitted);
                            else result=Completed{std::move(*s.decoder).finish(config)};
                        } else result=Completed{Converter::decode(config,ir::parse_json(s.body),std::move(s.response_message_id))};
                    } else if(auto* event=std::get_if<http::SseEvent>(&value)) {
                        if(!s.status || !s.decoder) stage(failure(FailureKind::protocol,Extent::submitted));
                        else if(*s.status<200||*s.status>=300) {
                            auto f=failure(FailureKind::provider,Extent::submitted); f.http_status=s.status;
                            try { f.provider_detail=ir::parse_json(event->data); } catch(...) {}
                            stage(std::move(f));
                        } else {
                            ObservationBatch decoded=s.decoder->feed(config,*event);
                            if(semantic_terminal(decoded.first)) {
                                if(!decoded.tail.empty()) throw ir::SchemaError("observations after terminal");
                                stage(std::move(decoded.first));
                            } else {
                                if(!decoded.tail.empty()&&semantic_terminal(decoded.tail.back())) {
                                    stage(std::move(decoded.tail.back())); decoded.tail.pop_back();
                                }
                                if(std::any_of(decoded.tail.begin(),decoded.tail.end(),semantic_terminal))
                                    throw ir::SchemaError("terminal inside observation batch");
                                result=std::move(decoded.first);
                                s.pending=std::move(decoded.tail); s.pending_index=0;
                            }
                        }
                    }
                } catch(ProviderRejected& rejected) {
                    if(terminal) result=std::move(rejected.outcome);
                    else stage(std::move(rejected.outcome));
                } catch(...) {
                    auto failed=failure(FailureKind::protocol,s.status?Extent::submitted:Extent::unknown);
                    if(terminal) result=std::move(failed);
                    else stage(std::move(failed));
                }
                if(terminal) streams.erase(it);
                (void)complete<Observation>(done,std::move(result));
            });
            s.pull=receiver;
            if(io.next(s.lower,*receiver)!=http::NextAdmission::queued) { s.pull.reset(); return complete<Observation>(done,failure(FailureKind::unavailable,Extent::unknown)); }
            return portal::async_submission::accept();
        }
        template<class Done> portal::async_submission execute(Cancel cmd,Done done) {
            auto it=streams.find(cmd.id.value);
            if(it==streams.end()) {
                if(cmd.id.value && cmd.id.value<next_id) return complete<CancelResult>(done,CancelSignalled{});
                return complete<CancelResult>(done,failure(FailureKind::closed));
            }
            if(!io.cancel(it->second.lower)) return complete<CancelResult>(done,failure(FailureKind::transport,Extent::unknown));
            it->second.cancelled=true; it->second.terminal_candidate.reset();
            it->second.pending.clear(); it->second.pending_index=0;
            return complete<CancelResult>(done,CancelSignalled{});
        }
        template<class Done> portal::async_submission execute(Close cmd,Done done) {
            auto it=streams.find(cmd.id.value);
            if(it==streams.end()) {
                if(cmd.id.value && cmd.id.value<next_id) return complete<CloseResult>(done,Joined{});
                return complete<CloseResult>(done,failure(FailureKind::closed));
            }
            auto& s=it->second;
            // The outstanding pull must join before a second borrow is issued.
            if(s.pull) return complete<CloseResult>(done,failure(FailureKind::unavailable,Extent::unknown));
            auto receiver=std::make_shared<Pull>([this,id=cmd.id.value,done](http::Observation&& value) mutable noexcept {
                auto it=streams.find(id); if(it==streams.end()) std::terminate(); it->second.pull.reset();
                if(std::holds_alternative<http::End>(value)||std::holds_alternative<http::Cancelled>(value)||std::holds_alternative<http::Failure>(value)) {
                    streams.erase(it); (void)complete<CloseResult>(done,Joined{});
                } else (void)complete<CloseResult>(done,failure(FailureKind::transport,Extent::unknown));
            });
            if(!io.cancel(s.lower)) return complete<CloseResult>(done,failure(FailureKind::transport,Extent::unknown));
            s.pull=receiver;
            if(io.next(s.lower,*receiver)!=http::NextAdmission::queued) { s.pull.reset(); return complete<CloseResult>(done,failure(FailureKind::unavailable,Extent::unknown)); }
            return portal::async_submission::accept();
        }
        template<class Done> portal::async_submission execute(Compact,Done done) { return complete<CompactResult>(done,failure(FailureKind::unsupported)); }
        template<class Done> portal::async_submission execute(Count cmd,Done done) {
            if constexpr(!supports_count) return complete<CountResult>(done,failure(FailureKind::unsupported));
            else {
                try {
                    if(count_policy!=CountPolicy::enabled) return complete<CountResult>(done,failure(FailureKind::unsupported));
                    if(!cmd.timeout_ms) throw ir::SchemaError("invalid count timeout");
                    validate_basic(config,cmd.request,features);
                    // No incomplete R-only counter: the full projected count
                    // contract is a separate shape-specific operation.
                    if(cmd.request->left) return complete<CountResult>(done,failure(FailureKind::unsupported,Extent::not_submitted,"frozen projection count is not implemented"));
                    if(!next_count||streams.size()+counts.size()>=8)
                        return complete<CountResult>(done,failure(FailureKind::unavailable));
                    auto request=Converter::encode_count(config,*cmd.request);
                    request.timeout_ms=cmd.timeout_ms; request.max_response_bytes=1024*1024;
                    auto id=next_count;
                    auto settlement=[this,id,done](CountResult value,JoinState joined) mutable noexcept {
                        if(joined==JoinState::joined) counts.erase(id);
                        (void)complete<CountResult>(done,std::move(value));
                    };
                    using Exchange=JsonExchange<CountResult,Converter::decode_count,decltype(settlement)>;
                    auto exchange=std::make_shared<Exchange>(io,std::move(settlement));
                    auto [where,inserted]=counts.emplace(id,exchange);
                    if(!inserted) return complete<CountResult>(done,failure(FailureKind::unavailable));
                    auto admitted=io.submit(std::move(request));
                    if(auto* f=std::get_if<http::Failure>(&admitted)) {
                        counts.erase(where); return complete<CountResult>(done,lower_failure(*f));
                    }
                    ++next_count; exchange->start(std::get<http::RequestId>(admitted));
                    return portal::async_submission::accept();
                } catch(Unsupported const&) { return complete<CountResult>(done,failure(FailureKind::unsupported)); }
                  catch(ir::SchemaError const&) { return complete<CountResult>(done,failure(FailureKind::invalid_request)); }
                  catch(ir::Json::exception const&) { return complete<CountResult>(done,failure(FailureKind::invalid_request)); }
            }
        }
    };
    template<class C,class D> struct object_t {};
    template<class Signature> struct ResultOf;
    template<class R,class A> struct ResultOf<portal::free_callable<R(A)>> { using type=R; };
    template<class Symbol,class Contract,class Receiver,class Tuple>
    static auto prepare_async(std::shared_ptr<Receiver> receiver,Tuple args) {
        using Result=typename ResultOf<Contract>::type;
        return portal::make_invocation<Result>(std::move(receiver),[args=std::move(args)](Receiver& receiver,auto done) mutable {
            return receiver.context().execute(std::move(std::get<0>(args)),std::move(done));
        });
    }
};
template<class Converter> Service* create_service(EndpointConfig const& config,IoPorts io) noexcept {
    using Backend=BasicHttpBackend<Converter>;
    try {
        if(!io.http || config.shape.value!=Converter::shape || config.endpoint_id.empty() || config.model_id.empty() || config.base_url.empty()) return nullptr;
        auto ctx=std::make_shared<typename Backend::context>(config,*io.http,io.wire_storage);
        using Delegate=portal::pal_model_service<typename Backend::context>;
        return new ServiceAdapter<Backend>(std::move(ctx),typename Delegate::object_t{});
    } catch(...) { return nullptr; }
}
inline void destroy_service(Service* s) noexcept { delete s; }
}
