#include "tool_wire.hpp"
#include "item_wire.hpp"
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
    static constexpr char const* shape="anthropic_messages";
    static constexpr SemanticFeatures features{true,true};

    static ir::ToolCall call_from_block(ir::Json const& block) {
        require_basic_fields(block,{"type","id","name","input"});
        if(block.at("type")!="tool_use") throw ir::SchemaError("invalid tool block");
        return typed_call(block.at("id").get<std::string>(),block.at("name").get<std::string>(),block.at("input"));
    }
    static void validate_thinking(ir::Json const& block,bool open=false) {
        require_basic_fields(block,{"type","thinking","signature"});
        if(!block.at("thinking").is_string()) throw ir::SchemaError("invalid thinking text");
        if(!open&&(!present(block,"signature")||blank(block.at("signature").get_ref<std::string const&>())))
            throw ir::SchemaError("thinking block has no provider signature");
        if(present(block,"signature")&&!block.at("signature").is_string()) throw ir::SchemaError("invalid thinking signature");
    }
    static void validate_redacted(ir::Json const& block) {
        require_basic_fields(block,{"type","data"});
        if(blank(block.at("data").get_ref<std::string const&>())) throw ir::SchemaError("empty redacted thinking");
    }
    static ObservationBatch read_block(SemanticDraft& draft,ir::Json const& block,std::size_t index,bool commit=true) {
        auto type=block.at("type").get<std::string>();
        ObservationBatch observations;
        ItemKind kind;
        std::optional<std::string> call_id;
        if(type=="text") {
            require_basic_fields(block,{"type","text"});
            observations.add(draft.append(block.at("text").get<std::string>())); kind=ItemKind::message;
        } else if(type=="thinking") {
            validate_thinking(block);
            observations.add(draft.reason(block.at("thinking").get<std::string>())); kind=ItemKind::reasoning;
        } else if(type=="redacted_thinking") {
            validate_redacted(block); observations.add(draft.reason("",true)); kind=ItemKind::reasoning;
        } else if(type=="tool_use") {
            auto call=call_from_block(block); call_id=call.call_id;
            observations.add(draft.call(std::move(call))); kind=ItemKind::tool_call;
        } else throw ir::SchemaError("unsupported messages response block");
        if(commit) observations.add(draft.commit(call_id?*call_id:provider_item_id(draft,block,index),kind,call_id));
        return observations;
    }
    struct ProjectionState { WireArray messages,system; };
    static void append_projection(EndpointConfig const&,ProjectionState& state,std::vector<ir::Message> const& batch) {
        auto& messages=state.messages.tail; auto& system=state.system.tail;
        for(auto const& m:batch) {
            ir::Json blocks=ir::Json::array(); auto text=message_text(m);
            if(state.messages.empty()&&(m.role==ir::Role::system||(m.role==ir::Role::developer&&m.prompt_region!=ir::Region::active_dynamic))) {
                if(!text.empty()) system.push_back({{"type","text"},{"text",std::move(text)}});
                continue;
            }
            std::string role=m.role==ir::Role::assistant?"assistant":"user";
            if(m.replay) {
                auto const& payload=m.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("content")||!payload.at("content").is_array())
                    throw Unsupported("messages replay envelope");
                blocks=payload.at("content");
                SemanticDraft replay(m.message_id);
                for(std::size_t i=0;i<blocks.size();++i) read_block(replay,blocks[i],i,false);
                if(!equal_parts(replay.response.message.parts,m.parts)) throw Unsupported("messages replay semantics");
            } else if(role=="assistant") {
                if(!text.empty()) blocks.push_back({{"type","text"},{"text",std::move(text)}});
                for(auto const& part:m.parts) if(auto* call=std::get_if<ir::ToolCall>(&part))
                    blocks.push_back({{"type","tool_use"},{"id",call->call_id},{"name",call->name},{"input",call->arguments}});
            } else if(m.role==ir::Role::tool) {
                for(auto const& part:m.parts) {
                    auto const& result=std::get<ir::ToolResult>(part);
                    blocks.push_back({{"type","tool_result"},{"tool_use_id",result.call_id},{"content",result.content},{"is_error",!result.ok}});
                }
            } else {
                for(auto const& part:m.parts) {
                    auto const& t=std::get<ir::Text>(part).text;
                    if(!t.empty()) blocks.push_back({{"type","text"},{"text",t}});
                }
            }
            if(blocks.empty()) continue;
            if(!messages.empty()&&messages.back()["role"]==role) for(auto& b:blocks) messages.back()["content"].push_back(std::move(b));
            else messages.push_back({{"role",role},{"content",std::move(blocks)}});
        }
    }
    static void freeze_projection(ProjectionState& state,WireStorage& storage) {
        state.messages.freeze(storage,true); state.system.freeze(storage);
    }
    static auto projection_splices(ProjectionState const& state) {
        return std::array{state.messages.splice("messages"),state.system.splice("system")};
    }
    static ir::Json projection_payload(EndpointConfig const& config,ir::Request const& r,ProjectionState& state) {
        auto& messages=state.messages.tail;
        if(state.messages.empty()) messages.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"messages",std::move(state.messages.tail)},{"max_tokens",r.policy.max_output_tokens}};
        if(!state.system.empty()) body["system"]=std::move(state.system.tail);
        auto const& policy=r.policy;
        bool thinking=policy.thinking_level&&*policy.thinking_level!=ir::Thinking::off;
        if(policy.temperature&&!thinking) body["temperature"]=*policy.temperature;
        if(policy.thinking_level==ir::Thinking::minimal) throw Unsupported("messages minimal thinking");
        if(policy.thinking_budget_tokens&&(!thinking||*policy.thinking_budget_tokens<1024||*policy.thinking_budget_tokens>=policy.max_output_tokens))
            throw Unsupported("messages manual thinking budget");
        if(policy.thinking_level==ir::Thinking::off) body["thinking"]={{"type","disabled"}};
        else if(thinking) {
            body["output_config"]={{"effort",thinking_wire(*policy.thinking_level)}};
            if(policy.thinking_budget_tokens) body["thinking"]={{"type","enabled"},{"budget_tokens",*policy.thinking_budget_tokens}};
            else body["thinking"]={{"type","adaptive"}};
        }
        if(!r.tools.empty()) {
            body["tools"]=ir::Json::array();
            for(auto const& tool:r.tools) body["tools"].push_back({{"name",tool.name},{"description",tool.description},{"input_schema",tool.input_schema}});
            if(policy.tool_choice!="auto"&&policy.tool_choice!="omit") {
                if(thinking&&policy.tool_choice=="required") throw Unsupported("required tool choice with thinking");
                body["tool_choice"]={{"type",policy.tool_choice=="required"?"any":policy.tool_choice}};
            }
        }
        return body;
    }
    static ir::Json payload(EndpointConfig const& config,ir::Request const& r) {
        ProjectionState state; append_projection(config,state,*r.messages);
        return projection_payload(config,r,state);
    }
    static http::Request prepare_http(EndpointConfig const& config,ir::Json& body,bool streaming) {
        auto url=trim_slash(config.base_url); if(!url.ends_with("/v1")) url+="/v1"; url+="/messages";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"anthropic-version","2023-06-01"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),std::nullopt,streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& r,bool streaming) {
        auto body=payload(config,r);
        auto request=prepare_http(config,body,streaming); request.body=body.dump(); return request;
    }
    static ir::Finish finish_reason(std::string const& value,bool has_tools) {
        if(value=="end_turn"||value=="stop_sequence"||value=="tool_use")
            return value=="tool_use"||has_tools?ir::Finish::tool_calls:ir::Finish::stop;
        if(value=="max_tokens") return ir::Finish::length;
        throw ir::SchemaError("unsupported message finish");
    }
    static http::Request encode_count(EndpointConfig const& config,ir::Request const& request) {
        auto body=payload(config,request);
        body.erase("max_tokens"); body.erase("temperature");
        auto url=trim_slash(config.base_url); if(!url.ends_with("/v1")) url+="/v1";
        url+="/messages/count_tokens";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"anthropic-version","2023-06-01"});
        return {"POST",std::move(url),std::move(headers),body.dump()};
    }
    static CountResult decode_count(ir::Json value) { return decode_count_value(std::move(value),"input_tokens"); }
    struct StreamDecoder {
        SemanticDraft draft;
        StreamUsage usage{true};
        ir::Json blocks=ir::Json::array();
        std::optional<std::size_t> open_block;
        std::string tool_input;
        bool started=false,stopped=false;
        explicit StreamDecoder(std::string id):draft(std::move(id)) {}
        void counters(ir::Json const& v) {
            if(v.is_null()) return;
            require_basic_fields(v,{"input_tokens","output_tokens","cache_read_input_tokens","cache_creation_input_tokens"});
            usage.input(v,"input_tokens"); usage.output(v,"output_tokens");
            usage.cached(v,"cache_read_input_tokens"); usage.write(v,"cache_creation_input_tokens");
        }
        ObservationBatch feed(EndpointConfig const& config,http::SseEvent const& event) {
            auto v=ir::parse_json(event.data);
            auto type=v.at("type").get<std::string>();
            event_identity(event,type);
            if(type=="error") return provider_failure(std::move(v));
            if(type=="ping") return Activity{};
            if(type=="message_start") {
                if(started) throw ir::SchemaError("duplicate message start");
                auto const& msg=v.at("message");
                if(msg.at("role")!="assistant"||!msg.at("content").is_array()||!msg.at("content").empty()) throw ir::SchemaError("unsupported message start");
                draft.identity(msg);
                if(auto it=msg.find("usage");it!=msg.end()) counters(*it);
                started=true; return Activity{};
            }
            if(!started||stopped) throw ir::SchemaError("message event outside active stream");
            if(type=="content_block_start") {
                if(open_block||draft.finish||counter(v,"index")!=static_cast<std::int64_t>(blocks.size())) throw ir::SchemaError("invalid block start");
                auto const& block=v.at("content_block"); auto kind=block.at("type").get<std::string>();
                ObservationBatch observations;
                if(kind=="text") {
                    require_basic_fields(block,{"type","text"});
                    if(!block.at("text").is_string()||!block.at("text").get_ref<std::string const&>().empty()) throw ir::SchemaError("unsupported text start");
                } else if(kind=="thinking") {
                    validate_thinking(block,true);
                    if(!block.at("thinking").get_ref<std::string const&>().empty()) throw ir::SchemaError("unsupported thinking start");
                } else if(kind=="redacted_thinking") {
                    validate_redacted(block); observations.add(draft.reason("",true));
                } else if(kind=="tool_use") {
                    (void)call_from_block(block); tool_input.clear();
                } else throw ir::SchemaError("unsupported block start");
                open_block=blocks.size(); blocks.push_back(block); return observations;
            }
            if(type=="content_block_delta"||type=="content_block_stop") {
                if(!open_block||counter(v,"index")!=static_cast<std::int64_t>(*open_block)) throw ir::SchemaError("invalid block index");
                auto& block=blocks[*open_block]; auto kind=block.at("type").get<std::string>();
                if(type=="content_block_delta") {
                    auto const& delta=v.at("delta"); auto delta_type=delta.at("type").get<std::string>();
                    if(kind=="text"&&delta_type=="text_delta") {
                        require_basic_fields(delta,{"type","text"});
                        auto text=delta.at("text").get<std::string>();
                        block.at("text").get_ref<std::string&>()+=text; return draft.append(std::move(text));
                    }
                    if(kind=="thinking"&&delta_type=="thinking_delta") {
                        require_basic_fields(delta,{"type","thinking"});
                        auto text=delta.at("thinking").get<std::string>();
                        block.at("thinking").get_ref<std::string&>()+=text; return draft.reason(std::move(text));
                    }
                    if(kind=="thinking"&&delta_type=="signature_delta") {
                        require_basic_fields(delta,{"type","signature"});
                        auto& signature=block["signature"]; if(signature.is_null()) signature="";
                        signature.get_ref<std::string&>()+=delta.at("signature").get_ref<std::string const&>();
                        return Activity{};
                    }
                    if(kind=="tool_use"&&delta_type=="input_json_delta") {
                        require_basic_fields(delta,{"type","partial_json"});
                        if(!block.at("input").empty()) throw ir::SchemaError("mixed messages tool input representations");
                        tool_input+=delta.at("partial_json").get_ref<std::string const&>();
                        return Activity{};
                    }
                    throw ir::SchemaError("delta does not match message block");
                }
                ObservationBatch observations;
                auto id=provider_item_id(draft,block,*open_block);
                if(kind=="tool_use") {
                    if(!tool_input.empty()) block["input"]=parse_arguments(tool_input);
                    auto call=call_from_block(block); auto call_id=call.call_id;
                    observations.add(draft.call(std::move(call)));
                    observations.add(draft.commit(std::move(id),ItemKind::tool_call,std::move(call_id)));
                    tool_input.clear();
                } else if(kind=="thinking"||kind=="redacted_thinking") {
                    if(kind=="thinking") validate_thinking(block);
                    observations.add(draft.commit(std::move(id),ItemKind::reasoning));
                } else observations.add(draft.commit(std::move(id),ItemKind::message));
                open_block.reset(); return observations;
            }
            if(type=="message_delta") {
                if(open_block) throw ir::SchemaError("message delta before block stop");
                auto const& delta=v.at("delta"); require_basic_fields(delta,{"stop_reason","stop_sequence"});
                if(present(delta,"stop_reason")) draft.mark(finish_reason(delta.at("stop_reason").get<std::string>(),draft.has_tools()));
                if(auto it=v.find("usage");it!=v.end()) counters(*it);
                return Activity{};
            }
            if(type=="message_stop") {
                if(open_block) throw ir::SchemaError("message stop before block stop");
                stopped=true; return Completed{std::move(*this).finish(config)};
            }
            throw ir::SchemaError("unsupported message event");
        }
        ir::ResponseRef finish(EndpointConfig const& config) && {
            if(!stopped) throw ir::SchemaError("missing message stop");
            SemanticDraft replay(draft.response.message.message_id);
            for(std::size_t i=0;i<blocks.size();++i) read_block(replay,blocks[i],i,false);
            if(!equal_parts(replay.response.message.parts,draft.response.message.parts)) throw ir::SchemaError("messages replay semantics changed");
            return std::move(draft).seal(config,{{"content",std::move(blocks)}},usage.finish());
        }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string message_id) {
        if(present(value,"error")||value.value("type",std::string{})=="error") throw ProviderRejected{provider_failure(std::move(value))};
        if(value.at("role")!="assistant") throw ir::SchemaError("non-assistant response");
        StreamDecoder decoder(std::move(message_id)); decoder.draft.identity(value);
        auto const& content=value.at("content"); if(!content.is_array()) throw ir::SchemaError("invalid message content");
        for(std::size_t i=0;i<content.size();++i) read_block(decoder.draft,content[i],i);
        decoder.draft.mark(finish_reason(value.at("stop_reason").get<std::string>(),decoder.draft.has_tools()));
        if(auto it=value.find("usage");it!=value.end()) decoder.counters(*it);
        return std::move(decoder.draft).seal(config,{{"content",content}},decoder.usage.finish());
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),AnthropicConverter::shape,create_service<AnthropicConverter>,destroy_service};
    return &descriptor;
}
