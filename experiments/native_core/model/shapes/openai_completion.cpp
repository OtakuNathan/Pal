#include "tool_wire.hpp"
namespace pal::native_v1::model::shapes {
struct CompletionConverter {
    static constexpr char const* shape="openai_completion";
    static constexpr SemanticFeatures features{true,true};

    static ir::ToolCall call_from_wire(ir::Json const& value) {
        require_basic_fields(value,{"id","type","function"});
        if(present(value,"type")&&value.at("type")!="function") throw ir::SchemaError("unsupported completion tool type");
        auto const& fn=value.at("function"); require_basic_fields(fn,{"name","arguments"});
        return typed_call(value.at("id").get<std::string>(),fn.at("name").get<std::string>(),
                          present(fn,"arguments")?decode_arguments(fn.at("arguments")):ir::Json::object());
    }
    static void read_message(SemanticDraft& draft,ir::Json const& message) {
        require_basic_fields(message,{"role","content","reasoning_content","tool_calls"});
        if(message.at("role")!="assistant") throw ir::SchemaError("non-assistant completion response");
        if(present(message,"reasoning_content")) draft.reason(message.at("reasoning_content").get<std::string>());
        if(present(message,"content")) {
            auto const& content=message.at("content");
            if(content.is_string()) draft.append(content.get<std::string>());
            else if(content.is_array()) {
                for(auto const& block:content) {
                    require_basic_fields(block,{"type","text"});
                    if(block.at("type")!="text"&&block.at("type")!="output_text") throw ir::SchemaError("unsupported completion block");
                    draft.append(block.at("text").get<std::string>());
                }
            } else throw ir::SchemaError("invalid completion content");
        }
        if(present(message,"tool_calls")) {
            auto const& calls=message.at("tool_calls");
            if(!calls.is_array()) throw ir::SchemaError("invalid completion tool list");
            for(auto const& call:calls) draft.call(call_from_wire(call));
        }
    }
    static ir::Json call_wire(ir::ToolCall const& call) {
        return {{"id",call.call_id},{"type","function"},{"function",{{"name",call.name},{"arguments",argument_string(call.arguments)}}}};
    }
    struct ProjectionState { WireArray messages; bool leading=true; };
    static void append_projection(EndpointConfig const&,ProjectionState& state,std::vector<ir::Message> const& batch) {
        auto& messages=state.messages.tail; auto& leading=state.leading;
        for(auto const& m:batch) {
            if(m.role==ir::Role::tool) {
                leading=false;
                for(auto const& part:m.parts) {
                    auto const& result=std::get<ir::ToolResult>(part);
                    messages.push_back({{"role","tool"},{"tool_call_id",result.call_id},{"content",ir::Json::array({{{"type","text"},{"text",result.content}}})}});
                }
                continue;
            }
            std::string role;
            switch(m.role) {
                case ir::Role::system: role="system"; break;
                case ir::Role::developer: role=m.prompt_region==ir::Region::stable_system || (leading && m.prompt_region!=ir::Region::active_dynamic)?"system":"user"; break;
                case ir::Role::user: role="user"; break;
                case ir::Role::assistant: role="assistant"; break;
                default: throw Unsupported("invalid completion role");
            }
            if(role!="system") leading=false;
            if(m.replay) {
                auto const& payload=m.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("message")) throw Unsupported("completion replay envelope");
                auto const& message=payload.at("message");
                SemanticDraft replay(m.message_id); read_message(replay,message);
                if(!equal_parts(replay.response.message.parts,m.parts)) throw Unsupported("completion replay semantics");
                messages.push_back(message); continue;
            }
            ir::Json blocks=ir::Json::array(),calls=ir::Json::array();
            for(auto const& p:m.parts) {
                if(auto* text=std::get_if<ir::Text>(&p)) { if(!text->text.empty()) blocks.push_back({{"type","text"},{"text",text->text}}); }
                else if(auto* call=std::get_if<ir::ToolCall>(&p)) calls.push_back(call_wire(*call));
                else throw Unsupported("completion part without native replay");
            }
            ir::Json content=blocks;
            if(role!="user") {
                if(blocks.empty()) content="";
                else if(blocks.size()==1) content=blocks[0]["text"];
            }
            if(!messages.empty() && messages.back()["role"]==role && role=="user" && content.is_array() && messages.back()["content"].is_array()) {
                for(auto& b:content) messages.back()["content"].push_back(std::move(b));
            } else if(!messages.empty() && messages.back()["role"]==role && role=="system" && content.is_string() && messages.back()["content"].is_string()) {
                auto& left=messages.back()["content"].get_ref<std::string&>(); auto right=content.get<std::string>();
                auto& lane=state.messages;
                bool frozen_seam=messages.size()==1&&lane.seam&&lane.seam->kind==SpliceKind::string;
                bool is_blank=blank(left)&&(!frozen_seam||!lane.seam->nonblank);
                bool is_empty=left.empty()&&(!frozen_seam||(lane.seam->frozen.empty()&&!lane.seam->trailing));
                if(!is_blank&&!blank(right)) {
                    if(frozen_seam) lane.seam->trailing.reset();
                    left.erase(left.find_last_not_of(" \t\r\n\v\f")+1);
                    right.erase(0,right.find_first_not_of(" \t\r\n\v\f")); left+="\n\n"; left+=right;
                } else if(is_empty) left=std::move(right);
            } else {
                ir::Json message={{"role",role},{"content",std::move(content)}};
                if(!calls.empty()) message["tool_calls"]=std::move(calls);
                messages.push_back(std::move(message));
            }
        }
    }
    static void freeze_projection(ProjectionState& state,WireStorage& storage) {
        auto const& tail=state.messages.tail;
        bool seam=!tail.empty()&&(tail.back().at("role")=="user"||tail.back().at("role")=="system");
        state.messages.freeze(storage,seam,true);
    }
    static auto projection_splices(ProjectionState const& state) {
        return std::array{state.messages.splice("messages")};
    }
    static ir::Json projection_payload(EndpointConfig const& config,ir::Request const& r,ProjectionState& state) {
        if(r.policy.thinking_budget_tokens) throw Unsupported("completion thinking budget");
        auto& messages=state.messages.tail;
        if(state.messages.empty()) messages.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"messages",std::move(state.messages.tail)},{"max_tokens",r.policy.max_output_tokens}};
        if(r.policy.temperature) body["temperature"]=*r.policy.temperature;
        if(r.policy.thinking_level&&*r.policy.thinking_level!=ir::Thinking::off)
            body["reasoning_effort"]=thinking_wire(*r.policy.thinking_level);
        if(!r.tools.empty()) {
            body["tools"]=ir::Json::array();
            for(auto const& tool:r.tools) body["tools"].push_back({{"type","function"},{"function",{{"name",tool.name},{"description",tool.description},{"parameters",tool.input_schema}}}});
            if(r.policy.tool_choice!="omit") body["tool_choice"]=r.policy.tool_choice;
        }
        return body;
    }
    static http::Request prepare_http(EndpointConfig const& config,ir::Json& body,bool streaming) {
        auto url=trim_slash(config.base_url); if(!url.ends_with("/chat/completions")) url+="/chat/completions";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        if(streaming) {
            body["stream"]=true; body["stream_options"]={{"include_usage",true}};
            headers.push_back({"Accept","text/event-stream"});
        }
        return {"POST",std::move(url),std::move(headers),std::nullopt,streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& r,bool streaming) {
        ProjectionState state; append_projection(config,state,*r.messages);
        auto body=projection_payload(config,r,state);
        auto request=prepare_http(config,body,streaming); request.body=body.dump(); return request;
    }
    static ir::Finish finish_reason(std::string const& value,bool has_tools) {
        if(value=="length") return ir::Finish::length;
        if(value=="content_filter") return ir::Finish::content_filter;
        if(value=="tool_calls"||value=="stop") return value=="tool_calls"||has_tools?ir::Finish::tool_calls:ir::Finish::stop;
        throw ir::SchemaError("unsupported completion finish");
    }
    struct StreamDecoder {
        SemanticDraft draft;
        StreamUsage usage{false};
        ir::Json message=ir::Json::object();
        std::map<std::int64_t,ir::Json> tools;
        std::map<std::string,std::int64_t> indices;
        explicit StreamDecoder(std::string id):draft(std::move(id)) {}
        void counters(ir::Json const& v) {
            if(v.is_null()) return;
            require_basic_fields(v,{"prompt_tokens","completion_tokens","total_tokens","prompt_tokens_details","completion_tokens_details"});
            usage.input(v,"prompt_tokens"); usage.output(v,"completion_tokens");
            if(auto it=v.find("prompt_tokens_details");it!=v.end()&&!it->is_null()) {
                require_basic_fields(*it,{"cached_tokens"});
                usage.cached(*it,"cached_tokens","prompt_tokens_details.cached_tokens");
            }
            if(auto it=v.find("completion_tokens_details");it!=v.end()&&!it->is_null()) {
                require_basic_fields(*it,{"reasoning_tokens"});
                usage.reasoning(*it,"reasoning_tokens","completion_tokens_details.reasoning_tokens");
            }
        }
        void tool_deltas(ir::Json const& value) {
            if(!value.is_array()) throw ir::SchemaError("invalid completion tool deltas");
            if(!value.empty()&&draft.finish) throw ir::SchemaError("tool delta after finish");
            for(auto const& item:value) {
                require_basic_fields(item,{"index","id","type","function"});
                auto id=present(item,"id")?item.at("id").get<std::string>():std::string{};
                std::int64_t index;
                if(present(item,"index")) index=counter(item,"index");
                else if(!id.empty()) {
                    if(auto it=indices.find(id);it!=indices.end()) index=it->second;
                    else {
                        if(!tools.empty()&&tools.rbegin()->first==std::numeric_limits<std::int64_t>::max()) throw ir::SchemaError("tool index overflow");
                        index=tools.empty()?0:tools.rbegin()->first+1;
                    }
                } else throw ir::SchemaError("missing tool delta identity");
                if(!tools.contains(index)&&tools.size()>=128) throw ir::SchemaError("tool call limit");
                auto& target=tools.try_emplace(index,ir::Json::object()).first->second;
                if(!id.empty()) {
                    if(blank(id)||(present(target,"id")&&target.at("id")!=id)) throw ir::SchemaError("tool call id changed");
                    auto [it,inserted]=indices.emplace(id,index);
                    if(!inserted&&it->second!=index) throw ir::SchemaError("tool call id changed index");
                    target["id"]=id;
                }
                if(present(item,"type")) {
                    if(item.at("type")!="function") throw ir::SchemaError("unsupported completion tool delta");
                    target["type"]="function";
                }
                for(auto it=item.begin();it!=item.end();++it) {
                    if(it.key()=="index"||it.key()=="id"||it.key()=="function"||it.key()=="type") continue;
                    if(!it->is_null()||!target.contains(it.key())) target[it.key()]=*it;
                }
                if(present(item,"function")) {
                    auto const& fn=item.at("function"); require_basic_fields(fn,{"name","arguments"});
                    auto& dest=target["function"]; if(dest.is_null()) dest=ir::Json::object();
                    if(present(fn,"name")) dest["name"]=merge_name(dest.value("name",std::string{}),fn.at("name").get_ref<std::string const&>());
                    if(present(fn,"arguments")) {
                        auto const& args=fn.at("arguments");
                        if(args.is_string()) {
                            auto& raw=dest["arguments"]; if(raw.is_null()) raw="";
                            if(!raw.is_string()) throw ir::SchemaError("mixed tool argument representations");
                            raw.get_ref<std::string&>()+=args.get_ref<std::string const&>();
                        } else if(args.is_object()&&!dest.contains("arguments")) dest["arguments"]=args;
                        else throw ir::SchemaError("invalid tool argument delta representation");
                    }
                    for(auto it=fn.begin();it!=fn.end();++it)
                        if(it.key()!="name"&&it.key()!="arguments"&&(!it->is_null()||!dest.contains(it.key()))) dest[it.key()]=*it;
                }
            }
        }
        ObservationBatch feed(EndpointConfig const& config,http::SseEvent const& event) {
            if(event.data=="[DONE]") return Completed{std::move(*this).finish(config)};
            auto v=ir::parse_json(event.data);
            if(present(v,"error")) return provider_failure(std::move(v));
            draft.identity(v);
            if(auto it=v.find("usage");it!=v.end()) counters(*it);
            auto const& choices=v.at("choices");
            if(!choices.is_array()||choices.size()>1) throw ir::SchemaError("one completion choice required");
            if(choices.empty()) return Activity{};
            auto const& choice=choices[0];
            if(choice.contains("index")&&counter(choice,"index")!=0) throw ir::SchemaError("invalid completion choice index");
            ObservationBatch observations;
            if(present(choice,"delta")) {
                auto const& delta=choice.at("delta");
                require_basic_fields(delta,{"role","content","reasoning_content","tool_calls"});
                if(present(delta,"role")) {
                    if(delta.at("role")!="assistant") throw ir::SchemaError("invalid completion role");
                    message["role"]="assistant";
                }
                auto append=[&](char const* key,bool reasoning) {
                    if(!delta.contains(key)) return;
                    auto const& value=delta.at(key);
                    if(value.is_null()) { if(!message.contains(key)) message[key]=nullptr; return; }
                    auto text=value.get<std::string>();
                    auto& cumulative=message[key]; if(cumulative.is_null()) cumulative="";
                    cumulative.get_ref<std::string&>()+=text;
                    observations.add(reasoning?draft.reason(std::move(text)):draft.append(std::move(text)));
                };
                append("reasoning_content",true); append("content",false);
                if(delta.contains("tool_calls")) {
                    if(present(delta,"tool_calls")) tool_deltas(delta.at("tool_calls"));
                    if(tools.empty()&&!message.contains("tool_calls")) message["tool_calls"]=ir::Json::array();
                }
                for(auto it=delta.begin();it!=delta.end();++it)
                    if(it.key()!="role"&&it.key()!="content"&&it.key()!="reasoning_content"&&it.key()!="tool_calls"&&(!it->is_null()||!message.contains(it.key())))
                        message[it.key()]=*it;
            } else if(choice.contains("message")) throw ir::SchemaError("unexpected complete message in delta stream");
            if(present(choice,"finish_reason")) {
                auto reason=finish_reason(choice.at("finish_reason").get<std::string>(),!tools.empty());
                if(!draft.finish&&reason==ir::Finish::tool_calls) {
                    for(auto const& [index,tool]:tools) { (void)index; observations.add(draft.call(call_from_wire(tool))); }
                }
                draft.mark(reason);
            }
            return observations;
        }
        ir::ResponseRef finish(EndpointConfig const& config) && {
            message["role"]="assistant";
            if(!tools.empty()) {
                message["tool_calls"]=ir::Json::array();
                for(auto& [index,tool]:tools) { (void)index; message["tool_calls"].push_back(std::move(tool)); }
            }
            std::optional<ir::Json> source;
            if(draft.finish&&(*draft.finish==ir::Finish::length||*draft.finish==ir::Finish::content_filter)&&!tools.empty()) {
                source=ir::Json{{"message",message}};
                message.erase("tool_calls");
            }
            SemanticDraft replay(draft.response.message.message_id); read_message(replay,message);
            if(!equal_parts(replay.response.message.parts,draft.response.message.parts)) throw ir::SchemaError("completion replay semantics changed");
            return std::move(draft).seal(config,{{"message",std::move(message)}},usage.finish(),std::move(source));
        }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string message_id) {
        if(present(value,"error")) throw ProviderRejected{provider_failure(std::move(value))};
        auto const& choices=value.at("choices"); if(!choices.is_array()||choices.size()!=1) throw ir::SchemaError("one completion choice required");
        auto const& choice=choices[0]; auto message=choice.at("message");
        if(present(message,"tool_calls")&&!message.at("tool_calls").is_array()) throw ir::SchemaError("invalid completion tool list");
        auto reason=finish_reason(choice.at("finish_reason").get<std::string>(),present(message,"tool_calls")&&!message.at("tool_calls").empty());
        std::optional<ir::Json> source;
        if((reason==ir::Finish::length||reason==ir::Finish::content_filter)&&present(message,"tool_calls")&&!message.at("tool_calls").empty()) {
            source=ir::Json{{"message",message}}; message.erase("tool_calls");
        }
        StreamDecoder decoder(std::move(message_id)); decoder.draft.identity(value);
        if(auto it=value.find("usage");it!=value.end()) decoder.counters(*it);
        read_message(decoder.draft,message); decoder.draft.mark(reason);
        return std::move(decoder.draft).seal(config,{{"message",std::move(message)}},decoder.usage.finish(),std::move(source));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),CompletionConverter::shape,create_service<CompletionConverter>,destroy_service};
    return &descriptor;
}
