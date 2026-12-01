#include "basic_http_backend.hpp"
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
    static constexpr char const* shape="anthropic_messages";
    static http::Request encode(EndpointConfig const& config,ir::Request const& r) {
        ir::Json messages=ir::Json::array(),system=ir::Json::array();
        for(auto const& m:*r.messages) {
            ir::Json blocks=ir::Json::array(); std::string text;
            for(auto const& p:m.parts) { auto const& t=std::get<ir::Text>(p).text; text+=t; if(!t.empty()) blocks.push_back({{"type","text"},{"text",t}}); }
            if(messages.empty()&&(m.role==ir::Role::system||(m.role==ir::Role::developer&&m.prompt_region!=ir::Region::active_dynamic))) {
                if(!text.empty()) system.push_back({{"type","text"},{"text",std::move(text)}});
                continue;
            }
            std::string role=m.role==ir::Role::assistant?"assistant":"user";
            if(role=="assistant") { blocks=ir::Json::array(); if(!text.empty()) blocks.push_back({{"type","text"},{"text",std::move(text)}}); }
            if(blocks.empty()) continue;
            if(!messages.empty()&&messages.back()["role"]==role) for(auto& b:blocks) messages.back()["content"].push_back(std::move(b));
            else messages.push_back({{"role",role},{"content",std::move(blocks)}});
        }
        if(messages.empty()) messages.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"messages",std::move(messages)},{"max_tokens",r.policy.max_output_tokens}};
        if(!system.empty()) body["system"]=std::move(system);
        if(r.policy.temperature) body["temperature"]=*r.policy.temperature;
        if(r.policy.thinking_level==ir::Thinking::off) body["thinking"]={{"type","disabled"}};
        auto url=trim_slash(config.base_url); if(!url.ends_with("/v1")) url+="/v1"; url+="/messages";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"anthropic-version","2023-06-01"});
        return {"POST",std::move(url),std::move(headers),body.dump()};
    }
    static ir::ResponseRef decode(EndpointConfig const&,ir::Json value,std::string message_id) {
        if(value.at("role")!="assistant") throw ir::SchemaError("non-assistant response");
        ir::Response result; result.message.role=ir::Role::assistant; result.message.message_id=std::move(message_id);
        auto const& content=value.at("content"); if(!content.is_array()) throw ir::SchemaError("invalid message content");
        for(auto const& block:content) {
            require_basic_fields(block,{"type","text"});
            if(block.at("type")!="text") throw ir::SchemaError("unsupported message response block");
            result.message.parts.emplace_back(ir::Text{block.at("text").get<std::string>()});
        }
        auto finish=value.at("stop_reason").get<std::string>();
        if(finish=="end_turn"||finish=="stop_sequence") result.finish_reason=ir::Finish::stop;
        else if(finish=="max_tokens") { result.finish_reason=ir::Finish::length; result.message.state=ir::State::incomplete; }
        else throw ir::SchemaError("unsupported message finish");
        result.provider_generation_id=value.value("id",std::string{}); result.returned_model=value.value("model",std::string{});
        if(auto it=value.find("usage");it!=value.end()&&!it->is_null()) {
            require_basic_fields(*it,{"input_tokens","output_tokens"});
            usage(result.usage,*it,"input_tokens","output_tokens"); result.usage.input_accounting="exclusive_cache";
        }
        return ir::NativeValues::seal_response(std::move(result));
    }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
    using namespace pal::native_v1::model;
    using namespace pal::native_v1::model::shapes;
    static const ModuleV1 descriptor{module_abi,sizeof(ModuleV1),AnthropicConverter::shape,create_service<AnthropicConverter>,destroy_service};
    return &descriptor;
}
