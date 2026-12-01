#include "basic_http_backend.hpp"
namespace pal::native_v1::model::shapes {
struct CompletionConverter {
    static constexpr char const* shape="openai_completion";
    static http::Request encode(EndpointConfig const& config,ir::Request const& r,bool streaming) {
        ir::Json messages=ir::Json::array(); bool leading=true;
        for(auto const& m:*r.messages) {
            std::string role;
            switch(m.role) {
                case ir::Role::system: role="system"; break;
                case ir::Role::developer: role=m.prompt_region==ir::Region::stable_system || (leading && m.prompt_region!=ir::Region::active_dynamic)?"system":"user"; break;
                case ir::Role::user: role="user"; break;
                case ir::Role::assistant: role="assistant"; break;
                default: throw Unsupported("tool result not implemented");
            }
            if(role!="system") leading=false;
            if(m.replay) {
                auto const& payload=m.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("message")) throw Unsupported("completion replay envelope");
                auto const& message=payload.at("message");
                require_basic_fields(message,{"role","content"});
                if(message.at("role")!="assistant"||!message.at("content").is_string()||
                   message.at("content")!=message_text(m)) throw Unsupported("completion replay content");
                messages.push_back(message); continue;
            }
            ir::Json blocks=ir::Json::array();
            for(auto const& p:m.parts) { auto const& text=std::get<ir::Text>(p).text; if(!text.empty()) blocks.push_back({{"type","text"},{"text",text}}); }
            ir::Json content=blocks;
            if(role!="user") {
                if(blocks.empty()) content="";
                else if(blocks.size()==1) content=blocks[0]["text"];
            }
            if(!messages.empty() && messages.back()["role"]==role && role=="user" && content.is_array() && messages.back()["content"].is_array()) {
                for(auto& b:content) messages.back()["content"].push_back(std::move(b));
            } else if(!messages.empty() && messages.back()["role"]==role && role=="system" && content.is_string() && messages.back()["content"].is_string()) {
                auto left=messages.back()["content"].get<std::string>(), right=content.get<std::string>();
                if(!blank(left)&&!blank(right)) { left.erase(left.find_last_not_of(" \t\r\n\v\f")+1); right.erase(0,right.find_first_not_of(" \t\r\n\v\f")); messages.back()["content"]=left+"\n\n"+right; }
                else messages.back()["content"]=left.empty()?right:left;
            } else messages.push_back({{"role",role},{"content",std::move(content)}});
        }
        if(messages.empty()) messages.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"messages",std::move(messages)},{"max_tokens",r.policy.max_output_tokens}};
        if(r.policy.temperature) body["temperature"]=*r.policy.temperature;
        auto url=trim_slash(config.base_url); if(!url.ends_with("/chat/completions")) url+="/chat/completions";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        if(streaming) {
            body["stream"]=true; body["stream_options"]={{"include_usage",true}};
            headers.push_back({"Accept","text/event-stream"});
        }
        return {"POST",std::move(url),std::move(headers),body.dump(),streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static ir::Finish finish_reason(std::string const& value) {
        if(value=="stop") return ir::Finish::stop;
        if(value=="length") return ir::Finish::length;
        if(value=="content_filter") return ir::Finish::content_filter;
        throw ir::SchemaError("unsupported completion finish");
    }
    struct StreamDecoder {
        TextDraft draft;
        StreamUsage usage{false};
        ir::Json message=ir::Json::object();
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
        Observation feed(EndpointConfig const& config,http::SseEvent const& event) {
            if(event.data=="[DONE]") return Completed{std::move(*this).finish(config)};
            auto v=ir::parse_json(event.data);
            if(auto it=v.find("error");it!=v.end()&&!it->is_null()) {
                auto f=failure(FailureKind::provider,Extent::submitted); f.provider_detail=std::move(v); return f;
            }
            draft.identity(v);
            if(auto it=v.find("usage");it!=v.end()) counters(*it);
            auto const& choices=v.at("choices");
            if(!choices.is_array()||choices.size()>1) throw ir::SchemaError("one completion choice required");
            if(choices.empty()) return Activity{};
            auto const& choice=choices[0];
            if(choice.contains("index")&&counter(choice,"index")!=0) throw ir::SchemaError("invalid completion choice index");
            Observation observation=Activity{};
            if(auto it=choice.find("delta");it!=choice.end()&&!it->is_null()) {
                require_basic_fields(*it,{"role","content"});
                for(auto field=it->begin();field!=it->end();++field) {
                    if(field.key()=="role") {
                        if(!field->is_null()&&*field!="assistant") throw ir::SchemaError("invalid completion role");
                        if(!field->is_null()) message["role"]="assistant";
                    } else if(field.key()=="content") {
                        if(!field->is_null()) observation=draft.append(field->get<std::string>());
                    } else {
                        // The bounded text codec permits empty optional wire
                        // fields, retaining them without creating semantics.
                        message[field.key()]=*field;
                    }
                }
            } else if(choice.contains("message")) throw ir::SchemaError("unexpected complete message in delta stream");
            if(auto it=choice.find("finish_reason");it!=choice.end()&&!it->is_null())
                draft.mark(finish_reason(it->get<std::string>()));
            return observation;
        }
        ir::ResponseRef finish(EndpointConfig const& config) && {
            message["role"]="assistant"; message["content"]=draft.text;
            return std::move(draft).seal(config,{{"message",std::move(message)}},usage.finish());
        }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string message_id) {
        auto const& choices=value.at("choices"); if(!choices.is_array()||choices.size()!=1) throw ir::SchemaError("one completion choice required");
        auto const& choice=choices[0]; auto const& message=choice.at("message");
        require_basic_fields(message,{"role","content"});
        if(message.at("role")!="assistant") throw ir::SchemaError("unsupported completion response");
        ir::Response result; result.message.role=ir::Role::assistant; result.message.message_id=std::move(message_id);
        auto const& content=message.at("content"); if(!content.is_string()) throw ir::SchemaError("non-text completion response");
        result.message.parts.emplace_back(ir::Text{content.get<std::string>()});
        auto finish=choice.at("finish_reason").get<std::string>();
        if(finish=="stop") result.finish_reason=ir::Finish::stop;
        else if(finish=="length") { result.finish_reason=ir::Finish::length; result.message.state=ir::State::incomplete; }
        else if(finish=="content_filter") { result.finish_reason=ir::Finish::content_filter; result.message.state=ir::State::incomplete; }
        else throw ir::SchemaError("unsupported completion finish");
        result.provider_generation_id=value.value("id",std::string{}); result.returned_model=value.value("model",std::string{});
        if(auto it=value.find("usage");it!=value.end()&&!it->is_null()) {
            require_basic_fields(*it,{"prompt_tokens","completion_tokens","total_tokens"});
            usage(result.usage,*it,"prompt_tokens","completion_tokens"); result.usage.input_accounting="inclusive_cache";
        }
        result.message.replay=ir::Replay{config.shape,config.endpoint_id,config.model_id,{{"message",message}},{}};
        return ir::NativeValues::seal_response(std::move(result));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),CompletionConverter::shape,create_service<CompletionConverter>,destroy_service};
    return &descriptor;
}
