#include "basic_http_backend.hpp"
namespace pal::native_v1::model::shapes {
struct CompletionConverter {
    static constexpr char const* shape="openai_completion";
    static http::Request encode(EndpointConfig const& config,ir::Request const& r) {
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
        return {"POST",std::move(url),std::move(headers),body.dump()};
    }
    static ir::ResponseRef decode(EndpointConfig const&,ir::Json value,std::string message_id) {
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
