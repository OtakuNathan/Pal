#include "item_wire.hpp"
#include "tool_wire.hpp"

namespace pal::native_v1::model::shapes {
struct ResponsesConverter {
    static constexpr char const* shape="openai_response";
    static constexpr SemanticFeatures features{true,true};
    static std::string block_text(ir::Json const& block,bool reasoning=false) {
        require_basic_fields(block,{"type","text"});
        if(block.at("type")!=(reasoning?"summary_text":"output_text")) throw ir::SchemaError("unsupported responses block");
        return block.at("text").get<std::string>();
    }
    static void validate_header(ir::Json const& item,bool active=false) {
        if(nonnull(item,"id")&&!item.at("id").is_string()) throw ir::SchemaError("invalid output item id");
        if(nonnull(item,"status")) {
            auto const& status=item.at("status");
            if(status!="completed"&&status!="incomplete"&&!(active&&status=="in_progress"))
                throw ir::SchemaError("unsupported output item status");
        }
    }
    static ir::Json const* item_blocks(ir::Json const& item,bool reasoning,bool active=false) {
        validate_header(item,active);
        if(reasoning) {
            require_basic_fields(item,{"type","id","status","summary","encrypted_content"});
            if(item.at("type")!="reasoning") throw ir::SchemaError("invalid reasoning item");
            if(nonnull(item,"encrypted_content")&&!item.at("encrypted_content").is_string()) throw ir::SchemaError("invalid encrypted reasoning");
            if(!nonnull(item,"summary")) return nullptr;
        } else {
            require_basic_fields(item,{"type","id","role","status","content"});
            if(item.at("type")!="message"||(nonnull(item,"role")&&item.at("role")!="assistant"))
                throw ir::SchemaError("unsupported responses message");
        }
        auto const& content=item.at(reasoning?"summary":"content");
        if(!content.is_array()) throw ir::SchemaError("invalid responses content");
        return &content;
    }
    static void validate_call_header(ir::Json const& item,bool active=false) {
        validate_header(item,active);
        require_basic_fields(item,{"type","id","status","call_id","name","arguments"});
        if(item.at("type")!="function_call"||blank(item.at("call_id").get_ref<std::string const&>())||
           blank(item.at("name").get_ref<std::string const&>())) throw ir::SchemaError("invalid responses call");
        if(nonnull(item,"arguments")&&!item.at("arguments").is_string()&&!item.at("arguments").is_object())
            throw ir::SchemaError("invalid responses argument representation");
    }
    static ir::ToolCall call_from_item(ir::Json const& item) {
        validate_call_header(item);
        return typed_call(item.at("call_id").get<std::string>(),item.at("name").get<std::string>(),
                          nonnull(item,"arguments")?decode_arguments(item.at("arguments")):ir::Json::object());
    }
    static std::string item_id(SemanticDraft const& draft,ir::Json const& item,std::size_t index) {
        if(item.at("type")=="function_call"&&(!nonnull(item,"id")||item.at("id").get_ref<std::string const&>().empty()))
            return item.at("call_id").get<std::string>();
        return provider_item_id(draft,item,index);
    }
    static ObservationBatch read_item(SemanticDraft& draft,ir::Json const& item,std::size_t index,bool commit=true,bool open=false) {
        auto type=item.at("type").get<std::string>();
        ObservationBatch observations; ItemKind kind;
        std::optional<std::string> call_id;
        if(type=="function_call") {
            validate_call_header(item,open); kind=ItemKind::tool_call;
            if(!open) { auto call=call_from_item(item); call_id=call.call_id; observations.add(draft.call(std::move(call))); }
        } else if(type=="message"||type=="reasoning") {
            bool reasoning=type=="reasoning"; kind=reasoning?ItemKind::reasoning:ItemKind::message;
            if(auto* blocks=item_blocks(item,reasoning,open))
                for(auto const& block:*blocks) {
                    auto text=block_text(block,reasoning);
                    observations.add(reasoning?draft.reason(std::move(text)):draft.append(std::move(text)));
                }
        } else throw ir::SchemaError("unsupported responses output item");
        if(commit) observations.add(draft.commit(item_id(draft,item,index),kind,call_id));
        return observations;
    }
    static bool same_content(ir::Json const& left,ir::Json const& right,bool active=false) {
        auto kind=left.at("type").get<std::string>();
        if(right.at("type")!=kind) return false;
        if(kind=="function_call") {
            validate_call_header(left,active); auto call=call_from_item(right);
            if(left.at("call_id")!=call.call_id||left.at("name")!=call.name) return false;
            if(active&&(!nonnull(left,"arguments")||left.at("arguments").empty())) return true;
            if(!nonnull(left,"arguments")) return call.arguments.empty();
            if(left.at("arguments").is_string()&&nonnull(right,"arguments")&&right.at("arguments").is_string())
                return left.at("arguments")==right.at("arguments");
            return equivalent_json(decode_arguments(left.at("arguments")),call.arguments);
        }
        bool reasoning=kind=="reasoning";
        auto* a=item_blocks(left,reasoning,active); auto* b=item_blocks(right,reasoning);
        auto n=a?a->size():0,m=b?b->size():0;
        if(n!=m) return false;
        for(std::size_t i=0;i<n;++i) if(block_text((*a)[i],reasoning)!=block_text((*b)[i],reasoning)) return false;
        if(reasoning&&has_evidence(left,"encrypted_content")&&(!nonnull(right,"encrypted_content")||left.at("encrypted_content")!=right.at("encrypted_content"))) return false;
        return true;
    }
    static bool conditional_schema(ir::Json const& schema) {
        if(!schema.is_object()) return false;
        if(schema.contains("if")||schema.contains("then")||schema.contains("else")) return true;
        for(auto it=schema.begin();it!=schema.end();++it) {
            auto const& key=it.key(); auto const& value=*it;
            if(key=="properties"||key=="patternProperties"||key=="$defs"||key=="definitions"||key=="dependentSchemas"||key=="dependencies") {
                if(value.is_object()) for(auto const& child:value) if(conditional_schema(child)) return true;
            } else if(key=="items"||key=="additionalItems"||key=="additionalProperties"||key=="unevaluatedProperties"||
                      key=="unevaluatedItems"||key=="contains"||key=="propertyNames"||key=="not"||key=="contentSchema"||
                      key=="allOf"||key=="anyOf"||key=="oneOf"||key=="prefixItems") {
                if(value.is_array()) { for(auto const& child:value) if(conditional_schema(child)) return true; }
                else if(conditional_schema(value)) return true;
            }
        }
        return false;
    }
    struct ProjectionState { WireArray input; };
    static void append_projection(EndpointConfig const&,ProjectionState& state,std::vector<ir::Message> const& batch) {
        auto& input=state.input.tail;
        for(auto const& message:batch) {
            auto text=message_text(message);
            if(message.replay) {
                auto const& payload=message.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("output")||!payload.at("output").is_array())
                    throw Unsupported("responses replay envelope");
                SemanticDraft replay(message.message_id);
                for(auto const& item:payload.at("output")) { read_item(replay,item,input.size(),false); input.push_back(item); }
                if(!equal_parts(replay.response.message.parts,message.parts)) throw Unsupported("responses replay semantics");
                continue;
            }
            if(message.role==ir::Role::assistant) {
                if(!text.empty()) input.push_back({{"type","message"},{"role","assistant"},{"content",ir::Json::array({{{"type","output_text"},{"text",std::move(text)}}})}});
                for(auto const& part:message.parts) if(auto* call=std::get_if<ir::ToolCall>(&part))
                    input.push_back({{"type","function_call"},{"call_id",call->call_id},{"name",call->name},{"arguments",argument_string(call->arguments)}});
            } else if(message.role==ir::Role::tool) {
                for(auto const& part:message.parts) {
                    auto const& result=std::get<ir::ToolResult>(part);
                    input.push_back({{"type","function_call_output"},{"call_id",result.call_id},{"output",ir::Json::array({{{"type","input_text"},{"text",result.content}}})}});
                }
            } else if(message.role==ir::Role::system||message.role==ir::Role::developer) {
                if(!text.empty()) input.push_back({{"role",message.role==ir::Role::system?"system":"developer"},
                    {"content",ir::Json::array({{{"type","input_text"},{"text",std::move(text)}}})}});
            } else {
                ir::Json content=ir::Json::array();
                for(auto const& part:message.parts) {
                    auto const& text=std::get<ir::Text>(part).text;
                    if(!text.empty()) content.push_back({{"type","input_text"},{"text",text}});
                }
                if(!content.empty()) input.push_back({{"role","user"},{"content",std::move(content)}});
            }
        }
    }
    static void freeze_projection(ProjectionState& state,WireStorage& storage) {
        state.input.freeze(storage);
    }
    static auto projection_splices(ProjectionState const& state) {
        return std::array{state.input.splice("input")};
    }
    static ir::Json projection_payload(EndpointConfig const& config,ir::Request const& request,ProjectionState& state) {
        auto& input=state.input.tail;
        if(state.input.empty()) input.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"input",std::move(state.input.tail)},{"max_output_tokens",request.policy.max_output_tokens},
            {"store",false},{"include",ir::Json::array({"reasoning.encrypted_content"})}};
        if(request.policy.thinking_budget_tokens) throw Unsupported("responses thinking budget");
        if(request.policy.temperature) body["temperature"]=*request.policy.temperature;
        if(request.policy.thinking_level&&*request.policy.thinking_level!=ir::Thinking::off)
            body["reasoning"]={{"effort",thinking_wire(*request.policy.thinking_level)}};
        if(!request.tools.empty()) {
            body["tools"]=ir::Json::array();
            for(auto const& tool:request.tools) {
                ir::Json definition={{"type","function"},{"name",tool.name},{"description",tool.description},{"parameters",tool.input_schema}};
                if(conditional_schema(tool.input_schema)) definition["strict"]=false;
                body["tools"].push_back(std::move(definition));
            }
            if(request.policy.tool_choice!="omit") body["tool_choice"]=request.policy.tool_choice;
        }
        return body;
    }
    static ir::Json payload(EndpointConfig const& config,ir::Request const& request) {
        ProjectionState state; append_projection(config,state,*request.messages);
        return projection_payload(config,request,state);
    }
    static http::Request prepare_http(EndpointConfig const& config,ir::Json& body,bool streaming) {
        auto url=trim_slash(config.base_url); if(!url.ends_with("/responses")) url+="/responses";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),std::nullopt,streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& request,bool streaming) {
        auto body=payload(config,request);
        auto lower=prepare_http(config,body,streaming); lower.body=body.dump(); return lower;
    }
    static http::Request encode_count(EndpointConfig const& config,ir::Request const& request) {
        auto wire=payload(config,request);
        ir::Json body={{"model",wire.at("model")},{"input",std::move(wire.at("input"))}};
        for(auto key:{"tools","tool_choice","reasoning"}) if(wire.contains(key)) body[key]=std::move(wire.at(key));
        auto url=trim_slash(config.base_url); if(!url.ends_with("/responses")) url+="/responses";
        url+="/input_tokens";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        return {"POST",std::move(url),std::move(headers),body.dump()};
    }
    static CountResult decode_count(ir::Json value) { return decode_count_value(std::move(value),"input_tokens"); }
    struct StreamDecoder {
        SemanticDraft draft;
        StreamUsage usage{false};
        ir::Json items=ir::Json::array();
        std::optional<ir::Json> active;
        std::optional<std::size_t> open_block;
        bool started=false,text_done=false,arguments_done=false;
        std::optional<std::int64_t> sequence;
        explicit StreamDecoder(std::string id):draft(std::move(id)) {}
        void observe(ir::Json const& value) {
            draft.identity(value);
            if(has_evidence(value,"input_transformations") ||
               (nonnull(value,"reasoning")&&has_evidence(value.at("reasoning"),"context")))
                throw ir::SchemaError("responses context evidence not supported");
            auto it=value.find("usage");
            if(it==value.end()||it->is_null()) return;
            auto const& v=*it;
            require_basic_fields(v,{"input_tokens","output_tokens","total_tokens","input_tokens_details","output_tokens_details"});
            usage.input(v,"input_tokens"); usage.output(v,"output_tokens");
            if(nonnull(v,"input_tokens_details")) {
                auto const& details=v.at("input_tokens_details");
                require_basic_fields(details,{"cached_tokens"});
                usage.cached(details,"cached_tokens","input_tokens_details.cached_tokens");
            }
            if(nonnull(v,"output_tokens_details")) {
                auto const& details=v.at("output_tokens_details");
                require_basic_fields(details,{"reasoning_tokens"});
                usage.reasoning(details,"reasoning_tokens","output_tokens_details.reasoning_tokens");
            }
        }
        void index_check(ir::Json const& event) const {
            if(!active||counter(event,"output_index")!=static_cast<std::int64_t>(items.size()))
                throw ir::SchemaError("responses event outside active item");
            if(nonnull(event,"item_id") && (!nonnull(*active,"id")||event.at("item_id")!=active->at("id")))
                throw ir::SchemaError("responses event item identity mismatch");
        }
        ir::Json& block(ir::Json const& event,bool reasoning) {
            index_check(event);
            if(active->at("type")!=(reasoning?"reasoning":"message")||!open_block||
               counter(event,reasoning?"summary_index":"content_index")!=static_cast<std::int64_t>(*open_block))
                throw ir::SchemaError("responses event outside active block");
            return (*active)[reasoning?"summary":"content"][*open_block];
        }
        ir::ResponseRef settle(EndpointConfig const& config,ir::Json const& response,ir::Finish finish) {
            observe(response);
            if(active||open_block) throw ir::SchemaError("responses terminal with unclosed item");
            if(nonnull(response,"output")) {
                auto const& final=response.at("output");
                if(!final.is_array()) throw ir::SchemaError("invalid responses output");
                if(items.empty()) {
                    for(auto const& item:final) {
                        read_item(draft,item,items.size());
                        items.push_back(item);
                    }
                } else {
                    if(final.size()!=items.size()) throw ir::SchemaError("responses terminal output count mismatch");
                    for(std::size_t i=0;i<items.size();++i) {
                        if(item_id(draft,items[i],i)!=item_id(draft,final[i],i)) throw ir::SchemaError("responses item identity changed");
                        if(!same_content(items[i],final[i])) throw ir::SchemaError("responses final item content mismatch");
                    }
                    items=final;
                }
            }
            if(finish==ir::Finish::stop) {
                for(auto const& item:items) if(nonnull(item,"status")&&item.at("status")!="completed")
                    throw ir::SchemaError("incomplete response item in successful terminal");
            }
            if(finish==ir::Finish::stop&&draft.has_tools()) finish=ir::Finish::tool_calls;
            draft.mark(finish);
            return std::move(draft).seal(config,{{"output",std::move(items)}},usage.finish());
        }
        ObservationBatch feed(EndpointConfig const& config,http::SseEvent const& frame) {
            if(frame.data=="[DONE]") throw ir::SchemaError("responses stream lacks semantic terminal");
            auto value=ir::parse_json(frame.data);
            if(nonnull(value,"sequence_number")) {
                auto next=counter(value,"sequence_number");
                if(sequence&&next<=*sequence) throw ir::SchemaError("repeated responses event sequence");
                sequence=next;
            }
            if(!nonnull(value,"type")) {
                if(nonnull(value,"error")||value.value("status",std::string{})=="failed") return provider_failure(std::move(value));
                auto status=value.at("status").get<std::string>();
                if(status!="completed"&&status!="incomplete") throw ir::SchemaError("unsupported responses terminal status");
                if(status=="completed"&&has_evidence(value,"incomplete_details")) throw ir::SchemaError("contradictory response status");
                return Completed{settle(config,value,status=="completed"?ir::Finish::stop:ir::Finish::length)};
            }
            auto type=value.at("type").get<std::string>(); event_identity(frame,type);
            if(type=="error"||type=="response.failed") return provider_failure(std::move(value));
            if(type=="response.created"||type=="response.in_progress") {
                auto const& response=value.at("response"); observe(response);
                if(has_evidence(response,"output") || (nonnull(response,"status")&&response.at("status")!="in_progress"))
                    throw ir::SchemaError("unsupported response start");
                if(type=="response.created"&&started) throw ir::SchemaError("duplicate response start");
                started=true; return Activity{};
            }
            if(type=="response.completed"||type=="response.incomplete") {
                auto const& response=value.at("response");
                auto status=type=="response.completed"?"completed":"incomplete";
                if(nonnull(response,"error")) return provider_failure(std::move(value));
                if(nonnull(response,"status")&&response.at("status")!=status) throw ir::SchemaError("responses terminal status mismatch");
                if(type=="response.completed"&&has_evidence(response,"incomplete_details")) throw ir::SchemaError("contradictory response status");
                return Completed{settle(config,response,type=="response.completed"?ir::Finish::stop:ir::Finish::length)};
            }
            if(!started) throw ir::SchemaError("responses item event before response start");
            if(type=="response.output_item.added") {
                if(active||counter(value,"output_index")!=static_cast<std::int64_t>(items.size()))
                    throw ir::SchemaError("invalid responses item start");
                auto const& item=value.at("item");
                auto observations=read_item(draft,item,items.size(),false,true);
                active=item; arguments_done=false; return observations;
            }
            if(type=="response.content_part.added"||type=="response.reasoning_summary_part.added") {
                index_check(value); bool reasoning=type=="response.reasoning_summary_part.added";
                if(active->at("type")!=(reasoning?"reasoning":"message")) throw ir::SchemaError("responses block type mismatch");
                auto& content=(*active)[reasoning?"summary":"content"]; if(content.is_null()) content=ir::Json::array();
                if(open_block||counter(value,reasoning?"summary_index":"content_index")!=static_cast<std::int64_t>(content.size()))
                    throw ir::SchemaError("invalid responses block start");
                auto const& part=value.at("part"); auto text=block_text(part,reasoning);
                open_block=content.size(); text_done=false; content.push_back(part);
                return reasoning?draft.reason(std::move(text)):draft.append(std::move(text));
            }
            if(type=="response.output_text.delta"||type=="response.reasoning_summary_text.delta") {
                bool reasoning=type=="response.reasoning_summary_text.delta";
                auto& part=block(value,reasoning);
                if(text_done) throw ir::SchemaError("responses text after block finish");
                auto delta=value.at("delta").get<std::string>();
                part.at("text").get_ref<std::string&>()+=delta;
                return reasoning?draft.reason(std::move(delta)):draft.append(std::move(delta));
            }
            if(type=="response.output_text.done"||type=="response.reasoning_summary_text.done") {
                bool reasoning=type=="response.reasoning_summary_text.done";
                if(text_done||block_text(block(value,reasoning),reasoning)!=value.at("text").get<std::string>())
                    throw ir::SchemaError("responses final block text mismatch");
                text_done=true; return Activity{};
            }
            if(type=="response.content_part.done"||type=="response.reasoning_summary_part.done") {
                bool reasoning=type=="response.reasoning_summary_part.done";
                auto& part=block(value,reasoning); auto const& final=value.at("part");
                if(block_text(part,reasoning)!=block_text(final,reasoning)) throw ir::SchemaError("responses block content mismatch");
                part=final; open_block.reset(); text_done=false; return Activity{};
            }
            if(type=="response.function_call_arguments.delta"||type=="response.function_call_arguments.done") {
                index_check(value);
                if(active->at("type")!="function_call"||arguments_done) throw ir::SchemaError("responses tool arguments outside active call");
                auto& raw=(*active)["arguments"]; if(raw.is_null()) raw="";
                if(!raw.is_string()) throw ir::SchemaError("mixed responses argument representations");
                auto& text=raw.get_ref<std::string&>();
                if(type=="response.function_call_arguments.delta") text+=value.at("delta").get_ref<std::string const&>();
                else {
                    auto const& final=value.at("arguments").get_ref<std::string const&>();
                    if(!text.empty()&&text!=final) throw ir::SchemaError("responses argument final mismatch");
                    text=final; arguments_done=true;
                }
                return Activity{};
            }
            if(type=="response.output_item.done") {
                index_check(value);
                if(open_block) throw ir::SchemaError("responses item closed before block");
                auto const& final=value.at("item");
                if(item_id(draft,*active,items.size())!=item_id(draft,final,items.size())) throw ir::SchemaError("responses item identity changed");
                if(arguments_done&&(!nonnull(final,"arguments")||active->at("arguments")!=final.at("arguments")))
                    throw ir::SchemaError("responses completed arguments changed");
                if(!same_content(*active,final,true)) throw ir::SchemaError("responses item content mismatch");
                ObservationBatch observations; auto kind=final.at("type").get<std::string>();
                auto id=item_id(draft,final,items.size());
                if(kind=="function_call") {
                    auto call=call_from_item(final); auto call_id=call.call_id;
                    observations.add(draft.call(std::move(call)));
                    observations.add(draft.commit(std::move(id),ItemKind::tool_call,std::move(call_id)));
                } else observations.add(draft.commit(std::move(id),kind=="reasoning"?ItemKind::reasoning:ItemKind::message));
                items.push_back(final); active.reset(); return observations;
            }
            throw ir::SchemaError("unsupported responses event");
        }
        ir::ResponseRef finish(EndpointConfig const&) && { throw ir::SchemaError("responses stream missing semantic terminal"); }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string id) {
        if(nonnull(value,"error")||value.value("status",std::string{})=="failed")
            throw ProviderRejected{provider_failure(std::move(value))};
        auto status=value.at("status").get<std::string>();
        if(status!="completed"&&status!="incomplete") throw ir::SchemaError("unsupported responses terminal status");
        if(status=="completed"&&has_evidence(value,"incomplete_details")) throw ir::SchemaError("contradictory response status");
        StreamDecoder decoder(std::move(id));
        return decoder.settle(config,value,status=="completed"?ir::Finish::stop:ir::Finish::length);
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),ResponsesConverter::shape,create_service<ResponsesConverter>,destroy_service};
    return &descriptor;
}
