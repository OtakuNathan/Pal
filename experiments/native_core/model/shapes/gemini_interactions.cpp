#include "item_wire.hpp"
#include "tool_wire.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
    static constexpr char const* shape="gemini_interactions";
    static constexpr SemanticFeatures features{true,true};
    static void validate_signature(ir::Json const& step) {
        if(nonnull(step,"signature")&&!step.at("signature").is_string()) throw ir::SchemaError("invalid interaction signature");
    }
    static void validate_id(ir::Json const& step) {
        if(nonnull(step,"id")&&!step.at("id").is_string()) throw ir::SchemaError("invalid step id");
    }
    static ir::ToolCall call_from_step(ir::Json const& step) {
        require_basic_fields(step,{"type","id","name","arguments","signature"});
        validate_signature(step);
        if(step.at("type")!="function_call") throw ir::SchemaError("invalid interaction call");
        return typed_call(step.at("id").get<std::string>(),step.at("name").get<std::string>(),
                          nonnull(step,"arguments")?step.at("arguments"):ir::Json::object());
    }
    static std::string block_text(ir::Json const& part) {
        require_basic_fields(part,{"type","text"});
        if(part.at("type")!="text") throw ir::SchemaError("unsupported interaction content");
        return part.at("text").get<std::string>();
    }
    static ir::Json const* step_blocks(ir::Json const& step,bool thought) {
        if(thought) require_basic_fields(step,{"type","id","summary","signature"});
        else require_basic_fields(step,{"type","id","content","signature"});
        validate_id(step); validate_signature(step);
        if(step.at("type")!=(thought?"thought":"model_output")) throw ir::SchemaError("unexpected interaction step type");
        auto it=step.find(thought?"summary":"content");
        if(it==step.end()||it->is_null()) return nullptr;
        if(!it->is_array()) throw ir::SchemaError("invalid interaction block list");
        return &*it;
    }
    static ObservationBatch read_step(SemanticDraft& draft,ir::Json const& step,std::size_t index,bool commit=true,bool open=false) {
        auto kind=step.at("type").get<std::string>();
        ObservationBatch observations;
        ItemKind item_kind;
        std::optional<std::string> call_id;
        if(kind=="function_call") {
            auto call=call_from_step(step); call_id=call.call_id; item_kind=ItemKind::tool_call;
            if(!open) observations.add(draft.call(std::move(call)));
        } else if(kind=="model_output"||kind=="thought") {
            bool thought=kind=="thought";
            item_kind=thought?ItemKind::reasoning:ItemKind::message;
            if(auto* parts=step_blocks(step,thought))
                for(auto const& part:*parts) {
                    auto text=block_text(part);
                    observations.add(thought?draft.reason(std::move(text)):draft.append(std::move(text)));
                }
        } else throw ir::SchemaError("unsupported interaction step");
        if(commit) observations.add(draft.commit(provider_item_id(draft,step,index),item_kind,call_id));
        return observations;
    }
    static bool same_content(ir::Json const& left,ir::Json const& right) {
        auto kind=left.at("type").get<std::string>();
        if(right.at("type")!=kind) return false;
        if(nonnull(left,"signature")&&!left.at("signature").get_ref<std::string const&>().empty()&&
           (!nonnull(right,"signature")||left.at("signature")!=right.at("signature"))) return false;
        if(kind=="function_call") {
            auto a=call_from_step(left),b=call_from_step(right);
            return a.call_id==b.call_id&&a.name==b.name&&equivalent_json(a.arguments,b.arguments);
        }
        auto* a=step_blocks(left,kind=="thought"); auto* b=step_blocks(right,kind=="thought");
        auto n=a?a->size():0,m=b?b->size():0;
        if(n!=m) return false;
        for(std::size_t i=0;i<n;++i) if(block_text((*a)[i])!=block_text((*b)[i])) return false;
        return true;
    }
    struct ProjectionState { WireArray steps; WireString system; };
    static void append_projection(EndpointConfig const&,ProjectionState& state,std::vector<ir::Message> const& batch) {
        auto& steps=state.steps.tail;
        for(auto const& message:batch) {
            bool head=message.role==ir::Role::system||(message.role==ir::Role::developer&&message.prompt_region!=ir::Region::active_dynamic);
            if(head&&state.steps.empty()) {
                state.system.append(message_text(message));
            } else if(message.replay) {
                auto const& replay=message.replay->payload;
                if(!replay.is_object()||replay.size()!=1||!replay.contains("steps")||!replay.at("steps").is_array())
                    throw Unsupported("interaction replay envelope");
                SemanticDraft semantic(message.message_id);
                for(auto const& step:replay.at("steps")) { read_step(semantic,step,steps.size(),false); steps.push_back(step); }
                if(!equal_parts(semantic.response.message.parts,message.parts)) throw Unsupported("interaction replay semantics");
            } else if(message.role==ir::Role::assistant) {
                for(auto const& part:message.parts) {
                    if(auto* text=std::get_if<ir::Text>(&part)) steps.push_back({{"type","model_output"},{"content",ir::Json::array({{{"type","text"},{"text",text->text}}})}});
                    else if(auto* call=std::get_if<ir::ToolCall>(&part)) steps.push_back({{"type","function_call"},{"id",call->call_id},{"name",call->name},{"arguments",call->arguments}});
                    else throw Unsupported("interaction part without native replay");
                }
            } else if(message.role==ir::Role::tool) {
                for(auto const& part:message.parts) {
                    auto const& result=std::get<ir::ToolResult>(part);
                    steps.push_back({{"type","function_result"},{"call_id",result.call_id},{"name",result.name},
                        {"result",ir::Json::array({{{"type","text"},{"text",result.content}}})},{"is_error",!result.ok}});
                }
            } else {
                ir::Json content=ir::Json::array();
                for(auto const& part:message.parts) content.push_back({{"type","text"},{"text",std::get<ir::Text>(part).text}});
                steps.push_back({{"type","user_input"},{"content",std::move(content)}});
            }
        }
    }
    static void freeze_projection(ProjectionState& state,WireStorage& storage) {
        state.steps.freeze(storage); state.system.freeze(storage);
    }
    static auto projection_splices(ProjectionState const& state) {
        return std::array{state.steps.splice("input"),state.system.splice("system_instruction")};
    }
    static ir::Json projection_payload(EndpointConfig const& config,ir::Request const& request,ProjectionState& state) {
        ir::Json generation={{"max_output_tokens",request.policy.max_output_tokens}};
        if(request.policy.thinking_budget_tokens) throw Unsupported("interaction thinking budget");
        bool thinking=request.policy.thinking_level&&*request.policy.thinking_level!=ir::Thinking::off;
        if(thinking) generation["thinking_level"]=thinking_wire(*request.policy.thinking_level);
        if(request.policy.temperature&&!thinking) generation["temperature"]=*request.policy.temperature;
        if(!request.tools.empty()&&request.policy.tool_choice!="omit")
            generation["tool_choice"]=request.policy.tool_choice=="required"?"any":request.policy.tool_choice;
        // Preserve the existing codec's default store policy; this bounded
        // converter does full replay and does not claim parent-prefix authority.
        ir::Json body={{"model",config.model_id},{"input",std::move(state.steps.tail)},{"generation_config",std::move(generation)},{"store",true}};
        if(!state.system.empty()) body["system_instruction"]=std::move(state.system.tail);
        if(!request.tools.empty()) {
            body["tools"]=ir::Json::array();
            for(auto const& tool:request.tools) body["tools"].push_back({{"type","function"},{"name",tool.name},{"description",tool.description},{"parameters",tool.input_schema}});
        }
        return body;
    }
    static ir::Json payload(EndpointConfig const& config,ir::Request const& request) {
        ProjectionState state; append_projection(config,state,*request.messages);
        return projection_payload(config,request,state);
    }
    static http::Request prepare_http(EndpointConfig const& config,ir::Json& body,bool streaming) {
        auto url=trim_slash(config.base_url); if(!url.ends_with("/interactions")) url+="/interactions";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"api-revision","2026-05-20"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),std::nullopt,streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& request,bool streaming) {
        auto body=payload(config,request);
        auto lower=prepare_http(config,body,streaming); lower.body=body.dump(); return lower;
    }
    static http::Request encode_count(EndpointConfig const& config,ir::Request const& request) {
        auto wire=payload(config,request); ir::Json contents=ir::Json::array();
        for(auto const& step:wire.at("input")) {
            auto kind=step.at("type").get<std::string>();
            ir::Json parts=ir::Json::array(); std::string role;
            auto exact_fields=[&](std::initializer_list<std::string_view> fields) {
                for(auto it=step.begin();it!=step.end();++it)
                    if(it.key()!="type"&&it.key()!="signature"&&std::find(fields.begin(),fields.end(),it.key())==fields.end())
                        throw Unsupported("interaction count cannot project step field");
            };
            if(kind=="model_output"||kind=="user_input") {
                exact_fields({"content"}); role=kind=="model_output"?"model":"user";
                for(auto const& part:step.at("content")) {
                    if(part.size()!=2||part.at("type")!="text") throw Unsupported("interaction count content");
                    parts.push_back({{"text",part.at("text")}});
                }
            } else if(kind=="function_call") {
                exact_fields({"id","name","arguments"}); role="model";
                auto call=call_from_step(step);
                parts.push_back({{"functionCall",{{"id",call.call_id},{"name",call.name},{"args",call.arguments}}}});
            } else if(kind=="function_result") {
                exact_fields({"call_id","name","result","is_error"}); role="user";
                auto const& values=step.at("result");
                if(!values.is_array()||values.size()!=1||values[0].size()!=2||values[0].at("type")!="text")
                    throw Unsupported("interaction count result");
                auto key=step.at("is_error").get<bool>()?"error":"output";
                parts.push_back({{"functionResponse",{{"id",step.at("call_id")},{"name",step.at("name")},
                    {"response",{{key,values[0].at("text")}}}}}});
            } else throw Unsupported("interaction count step");
            if(step.contains("signature")) {
                if(parts.empty()) throw Unsupported("interaction count signature without part");
                parts[0]["thoughtSignature"]=step.at("signature");
            }
            contents.push_back({{"role",std::move(role)},{"parts",std::move(parts)}});
        }
        if(config.model_id.empty()||config.model_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=std::string::npos)
            throw Unsupported("interaction count model path");
        auto model="models/"+config.model_id;
        ir::Json generate={{"model",model},{"contents",std::move(contents)}};
        if(wire.contains("system_instruction")&&!wire.at("system_instruction").get_ref<std::string const&>().empty())
            generate["systemInstruction"]={{"parts",ir::Json::array({{{"text",std::move(wire.at("system_instruction"))}}})}};
        if(wire.contains("tools")) {
            ir::Json declarations=ir::Json::array();
            for(auto const& tool:wire.at("tools")) declarations.push_back({{"name",tool.at("name")},{"description",tool.at("description")},{"parametersJsonSchema",tool.at("parameters")}});
            generate["tools"]=ir::Json::array({{{"functionDeclarations",std::move(declarations)}}});
        }
        if(wire.at("generation_config").contains("tool_choice")) {
            auto mode=wire.at("generation_config").at("tool_choice").get<std::string>();
            if(mode=="any") mode="ANY"; else if(mode=="auto") mode="AUTO"; else if(mode=="none") mode="NONE"; else throw Unsupported("interaction count tool choice");
            generate["toolConfig"]={{"functionCallingConfig",{{"mode",std::move(mode)}}}};
        }
        auto url=trim_slash(config.base_url);
        if(url.ends_with("/interactions")) url.erase(url.size()-std::string_view("/interactions").size());
        url+="/"+model+":countTokens";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"api-revision","2026-05-20"});
        return {"POST",std::move(url),std::move(headers),ir::Json({{"generateContentRequest",std::move(generate)}}).dump()};
    }
    static CountResult decode_count(ir::Json value) { return decode_count_value(std::move(value),"totalTokens"); }
    struct StreamDecoder {
        SemanticDraft draft;
        StreamUsage usage{false};
        ir::Json steps=ir::Json::array();
        std::optional<ir::Json> active;
        std::string raw_arguments;
        bool started=false;
        explicit StreamDecoder(std::string id):draft(std::move(id)) {}
        void observe(ir::Json const& interaction) {
            draft.identity(interaction);
            if(has_evidence(interaction,"previous_interaction_id")) throw ir::SchemaError("unexpected interaction parent");
            if(!nonnull(interaction,"usage")) return;
            auto const& v=interaction.at("usage");
            require_basic_fields(v,{"total_input_tokens","total_output_tokens","total_cached_tokens","total_thought_tokens","total_tokens"});
            usage.input(v,"total_input_tokens"); usage.output(v,"total_output_tokens");
            usage.cached(v,"total_cached_tokens"); usage.reasoning(v,"total_thought_tokens");
        }
        void index_check(ir::Json const& value) const {
            if(!active||counter(value,"index")!=static_cast<std::int64_t>(steps.size()))
                throw ir::SchemaError("interaction event outside active step");
        }
        ir::ResponseRef settle(EndpointConfig const& config,ir::Json const& interaction) {
            observe(interaction);
            if(active) throw ir::SchemaError("interaction terminal with unclosed step");
            auto status=interaction.at("status").get<std::string>();
            if(status=="failed"||nonnull(interaction,"error")||has_evidence(interaction,"errors"))
                throw ProviderRejected{provider_failure(interaction)};
            if(status!="completed"&&status!="incomplete"&&status!="requires_action") throw ir::SchemaError("unsupported interaction terminal status");
            if(nonnull(interaction,"steps")) {
                auto const& final=interaction.at("steps");
                if(!final.is_array()) throw ir::SchemaError("invalid interaction steps");
                if(steps.empty()) {
                    for(auto const& step:final) {
                        read_step(draft,step,steps.size());
                        steps.push_back(step);
                    }
                } else {
                    if(steps.size()!=final.size()) throw ir::SchemaError("interaction final step count mismatch");
                    for(std::size_t i=0;i<steps.size();++i) {
                        validate_item_identity(draft,steps[i],final[i],i);
                        if(!same_content(steps[i],final[i])) throw ir::SchemaError("interaction final step content mismatch");
                    }
                    steps=final;
                }
            }
            if(status=="requires_action"&&!draft.has_tools()) throw ir::SchemaError("interaction requires action without tool");
            draft.mark(status=="incomplete"?ir::Finish::length:draft.has_tools()?ir::Finish::tool_calls:ir::Finish::stop);
            // Gemini may hit its output cap before producing any text.
            // Preserve a length receipt, never manufacture assistant text.
            if(status=="incomplete"&&draft.response.message.parts.empty()) {
                auto& response=draft.response;
                response.finish_reason=ir::Finish::length;
                response.message.state=ir::State::complete;
                if(!steps.empty()) response.message.replay=ir::Replay{config.shape,config.endpoint_id,config.model_id,{{"steps",std::move(steps)}},{}};
                response.usage=usage.finish();
                return ir::NativeValues::seal_response(std::move(response));
            }
            return std::move(draft).seal(config,{{"steps",std::move(steps)}},usage.finish());
        }
        ObservationBatch feed(EndpointConfig const& config,http::SseEvent const& frame) {
            if(frame.data=="[DONE]") throw ir::SchemaError("interaction stream lacks semantic terminal");
            auto value=ir::parse_json(frame.data);
            if(!nonnull(value,"event_type")) {
                if(nonnull(value,"error")||has_evidence(value,"errors")) return provider_failure(std::move(value));
                return Completed{settle(config,value)};
            }
            auto type=value.at("event_type").get<std::string>(); event_identity(frame,type);
            if(type=="error") return provider_failure(std::move(value));
            if(type=="interaction.created"||type=="interaction.status_update") {
                auto const& interaction=value.at("interaction"); observe(interaction);
                if(has_evidence(interaction,"steps")) throw ir::SchemaError("unexpected interaction start steps");
                if(type=="interaction.created"&&started) throw ir::SchemaError("duplicate interaction start");
                started=true; return Activity{};
            }
            if(type=="interaction.completed") return Completed{settle(config,value.at("interaction"))};
            if(!started) throw ir::SchemaError("interaction step event before interaction start");
            if(type=="step.start") {
                if(active||counter(value,"index")!=static_cast<std::int64_t>(steps.size()))
                    throw ir::SchemaError("invalid interaction step start");
                auto const& step=value.at("step");
                auto observations=read_step(draft,step,steps.size(),false,true);
                active=step; raw_arguments.clear(); return observations;
            }
            if(type=="step.delta") {
                index_check(value);
                auto const& delta=value.at("delta"); auto kind=delta.at("type").get<std::string>(); auto step_kind=active->at("type").get<std::string>();
                if(kind=="text"&&step_kind=="model_output") {
                    require_basic_fields(delta,{"type","text"}); auto text=delta.at("text").get<std::string>();
                    auto& parts=(*active)["content"]; if(parts.is_null()) parts=ir::Json::array();
                    if(parts.empty()) parts.push_back({{"type","text"},{"text",""}});
                    parts.back().at("text").get_ref<std::string&>()+=text;
                    return draft.append(std::move(text));
                }
                if(kind=="thought_summary"&&step_kind=="thought") {
                    require_basic_fields(delta,{"type","content"}); auto const& block=delta.at("content");
                    auto text=block_text(block); auto& summary=(*active)["summary"]; if(summary.is_null()) summary=ir::Json::array();
                    summary.push_back(block); return draft.reason(std::move(text));
                }
                if(kind=="thought_signature"&&step_kind=="thought") {
                    require_basic_fields(delta,{"type","signature"}); auto signature=delta.at("signature").get<std::string>();
                    if(blank(signature)||(nonnull(*active,"signature")&&!active->at("signature").get_ref<std::string const&>().empty()&&active->at("signature")!=signature))
                        throw ir::SchemaError("interaction signature changed");
                    (*active)["signature"]=std::move(signature); return Activity{};
                }
                if(kind=="arguments_delta"&&step_kind=="function_call") {
                    require_basic_fields(delta,{"type","arguments"});
                    if(nonnull(*active,"arguments")&&!active->at("arguments").empty()) throw ir::SchemaError("mixed interaction argument representations");
                    raw_arguments+=delta.at("arguments").get_ref<std::string const&>(); return Activity{};
                }
                throw ir::SchemaError("unsupported interaction delta");
            }
            if(type=="step.stop") {
                index_check(value);
                ObservationBatch observations; auto kind=active->at("type").get<std::string>();
                auto item_id=provider_item_id(draft,*active,steps.size());
                if(kind=="function_call") {
                    if(!raw_arguments.empty()) (*active)["arguments"]=parse_arguments(raw_arguments);
                    else if(!nonnull(*active,"arguments")) (*active)["arguments"]=ir::Json::object();
                    auto call=call_from_step(*active); auto id=call.call_id;
                    observations.add(draft.call(std::move(call)));
                    observations.add(draft.commit(std::move(item_id),ItemKind::tool_call,std::move(id)));
                } else observations.add(draft.commit(std::move(item_id),kind=="thought"?ItemKind::reasoning:ItemKind::message));
                steps.push_back(std::move(*active)); active.reset(); return observations;
            }
            throw ir::SchemaError("unsupported interaction event");
        }
        ir::ResponseRef finish(EndpointConfig const&) && { throw ir::SchemaError("interaction stream missing semantic terminal"); }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string id) {
        if(nonnull(value,"error")||has_evidence(value,"errors")||value.value("status",std::string{})=="failed")
            throw ProviderRejected{provider_failure(std::move(value))};
        StreamDecoder decoder(std::move(id)); return decoder.settle(config,value);
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),GeminiConverter::shape,create_service<GeminiConverter>,destroy_service};
    return &descriptor;
}
