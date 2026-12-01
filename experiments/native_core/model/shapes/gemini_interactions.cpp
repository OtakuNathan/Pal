#include "text_items.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
    static constexpr char const* shape="gemini_interactions";
    static std::string step_text(ir::Json const& step) {
        require_basic_fields(step,{"type","id","content"});
        if(step.at("type")!="model_output") throw ir::SchemaError("unsupported interaction step");
        if(nonnull(step,"id")&&!step.at("id").is_string()) throw ir::SchemaError("invalid step id");
        std::string text;
        if(nonnull(step,"content")) {
            auto const& parts=step.at("content");
            if(!parts.is_array()) throw ir::SchemaError("invalid interaction content");
            for(auto const& part:parts) {
                require_basic_fields(part,{"type","text"});
                if(part.at("type")!="text") throw ir::SchemaError("unsupported interaction content");
                text+=part.at("text").get<std::string>();
            }
        }
        return text;
    }
    static bool same_content(ir::Json const& left,ir::Json const& right) {
        if(step_text(left)!=step_text(right)) return false;
        auto a=left.find("content"),b=right.find("content");
        auto n=a==left.end()||a->is_null()?0:a->size();
        auto m=b==right.end()||b->is_null()?0:b->size();
        if(n!=m) return false;
        for(std::size_t i=0;i<n;++i) if((*a)[i].at("text")!=(*b)[i].at("text")) return false;
        return true;
    }
    static ir::Json payload(EndpointConfig const& config,ir::Request const& request) {
        ir::Json steps=ir::Json::array(); std::string system; bool has_system=false;
        for(auto const& message:*request.messages) {
            bool head=message.role==ir::Role::system||(message.role==ir::Role::developer&&message.prompt_region!=ir::Region::active_dynamic);
            if(head&&steps.empty()) {
                if(has_system) system+="\n\n";
                system+=message_text(message); has_system=true;
            } else if(message.replay) {
                auto const& replay=message.replay->payload;
                if(!replay.is_object()||replay.size()!=1||!replay.contains("steps")||!replay.at("steps").is_array())
                    throw Unsupported("interaction replay envelope");
                std::string text;
                for(auto const& step:replay.at("steps")) { text+=step_text(step); steps.push_back(step); }
                if(text!=message_text(message)) throw Unsupported("interaction replay content");
            } else if(message.role==ir::Role::assistant) {
                for(auto const& part:message.parts)
                    steps.push_back({{"type","model_output"},{"content",ir::Json::array({{{"type","text"},{"text",std::get<ir::Text>(part).text}}})}});
            } else {
                ir::Json content=ir::Json::array();
                for(auto const& part:message.parts) content.push_back({{"type","text"},{"text",std::get<ir::Text>(part).text}});
                steps.push_back({{"type","user_input"},{"content",std::move(content)}});
            }
        }
        ir::Json generation={{"max_output_tokens",request.policy.max_output_tokens}};
        if(request.policy.temperature) generation["temperature"]=*request.policy.temperature;
        // Preserve the existing codec's default store policy; this bounded
        // converter does full replay and does not claim parent-prefix authority.
        ir::Json body={{"model",config.model_id},{"input",std::move(steps)},{"generation_config",std::move(generation)},{"store",true}};
        if(has_system) body["system_instruction"]=std::move(system);
        return body;
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& request,bool streaming) {
        auto body=payload(config,request);
        auto url=trim_slash(config.base_url); if(!url.ends_with("/interactions")) url+="/interactions";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"api-revision","2026-05-20"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),body.dump(),streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode_count(EndpointConfig const& config,ir::Request const& request) {
        auto wire=payload(config,request); ir::Json contents=ir::Json::array();
        for(auto const& step:wire.at("input")) {
            // Match the existing counter projection: do not silently omit
            // an interaction-only field or step from a "complete" count.
            if(step.size()!=2||!step.contains("type")||!step.contains("content"))
                throw Unsupported("interaction count cannot project step");
            auto kind=step.at("type");
            if(kind!="model_output"&&kind!="user_input") throw Unsupported("interaction count step");
            ir::Json parts=ir::Json::array();
            for(auto const& part:step.at("content")) {
                if(part.size()!=2||part.at("type")!="text") throw Unsupported("interaction count content");
                parts.push_back({{"text",part.at("text")}});
            }
            contents.push_back({{"role",kind=="model_output"?"model":"user"},{"parts",std::move(parts)}});
        }
        if(config.model_id.empty()||config.model_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=std::string::npos)
            throw Unsupported("interaction count model path");
        auto model="models/"+config.model_id;
        ir::Json generate={{"model",model},{"contents",std::move(contents)}};
        if(wire.contains("system_instruction")&&!wire.at("system_instruction").get_ref<std::string const&>().empty())
            generate["systemInstruction"]={{"parts",ir::Json::array({{{"text",std::move(wire.at("system_instruction"))}}})}};
        auto url=trim_slash(config.base_url);
        if(url.ends_with("/interactions")) url.erase(url.size()-std::string_view("/interactions").size());
        url+="/"+model+":countTokens";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"api-revision","2026-05-20"});
        return {"POST",std::move(url),std::move(headers),ir::Json({{"generateContentRequest",std::move(generate)}}).dump()};
    }
    static CountResult decode_count(ir::Json value) { return decode_count_value(std::move(value),"totalTokens"); }
    struct StreamDecoder {
        TextDraft draft;
        StreamUsage usage{false};
        ir::Json steps=ir::Json::array();
        std::optional<ir::Json> active;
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
            if(status!="completed"&&status!="incomplete") throw ir::SchemaError("unsupported interaction terminal status");
            if(nonnull(interaction,"steps")) {
                auto const& final=interaction.at("steps");
                if(!final.is_array()) throw ir::SchemaError("invalid interaction steps");
                if(steps.empty()) {
                    for(auto const& step:final) {
                        draft.append(step_text(step));
                        commit_text_item(draft,text_item_id(draft,step,steps.size()));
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
            draft.mark(status=="completed"?ir::Finish::stop:ir::Finish::length);
            // Gemini may hit its output cap before producing any text.
            // Preserve a length receipt, never manufacture assistant text.
            if(status=="incomplete"&&draft.text.empty()) {
                auto& response=draft.response;
                response.finish_reason=ir::Finish::length;
                response.message.state=ir::State::complete;
                if(!steps.empty()) response.message.replay=ir::Replay{config.shape,config.endpoint_id,config.model_id,{{"steps",std::move(steps)}},{}};
                response.usage=usage.finish();
                return ir::NativeValues::seal_response(std::move(response));
            }
            return std::move(draft).seal(config,{{"steps",std::move(steps)}},usage.finish());
        }
        Observation feed(EndpointConfig const& config,http::SseEvent const& frame) {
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
                auto const& step=value.at("step"); auto text=step_text(step);
                active=step; return draft.append(std::move(text));
            }
            if(type=="step.delta") {
                index_check(value);
                auto const& delta=value.at("delta"); require_basic_fields(delta,{"type","text"});
                if(delta.at("type")!="text") throw ir::SchemaError("unsupported interaction delta");
                auto text=delta.at("text").get<std::string>();
                auto& parts=(*active)["content"]; if(parts.is_null()) parts=ir::Json::array();
                if(parts.empty()) parts.push_back({{"type","text"},{"text",""}});
                parts.back().at("text").get_ref<std::string&>()+=text;
                return draft.append(std::move(text));
            }
            if(type=="step.stop") {
                index_check(value);
                auto receipt=commit_text_item(draft,text_item_id(draft,*active,steps.size()));
                steps.push_back(std::move(*active)); active.reset(); return receipt;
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
