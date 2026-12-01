#include "basic_http_backend.hpp"
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
    static constexpr char const* shape="anthropic_messages";
    static ir::Json payload(EndpointConfig const& config,ir::Request const& r) {
        ir::Json messages=ir::Json::array(),system=ir::Json::array();
        for(auto const& m:*r.messages) {
            ir::Json blocks=ir::Json::array(); std::string text;
            for(auto const& p:m.parts) { auto const& t=std::get<ir::Text>(p).text; text+=t; if(!t.empty()) blocks.push_back({{"type","text"},{"text",t}}); }
            if(messages.empty()&&(m.role==ir::Role::system||(m.role==ir::Role::developer&&m.prompt_region!=ir::Region::active_dynamic))) {
                if(!text.empty()) system.push_back({{"type","text"},{"text",std::move(text)}});
                continue;
            }
            std::string role=m.role==ir::Role::assistant?"assistant":"user";
            if(m.replay) {
                auto const& payload=m.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("content")||!payload.at("content").is_array())
                    throw Unsupported("messages replay envelope");
                blocks=payload.at("content"); std::string replay_text;
                for(auto const& block:blocks) {
                    require_basic_fields(block,{"type","text"});
                    if(block.at("type")!="text") throw Unsupported("messages replay block");
                    replay_text+=block.at("text").get<std::string>();
                }
                if(replay_text!=text) throw Unsupported("messages replay content");
            } else if(role=="assistant") { blocks=ir::Json::array(); if(!text.empty()) blocks.push_back({{"type","text"},{"text",std::move(text)}}); }
            if(blocks.empty()) continue;
            if(!messages.empty()&&messages.back()["role"]==role) for(auto& b:blocks) messages.back()["content"].push_back(std::move(b));
            else messages.push_back({{"role",role},{"content",std::move(blocks)}});
        }
        if(messages.empty()) messages.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"messages",std::move(messages)},{"max_tokens",r.policy.max_output_tokens}};
        if(!system.empty()) body["system"]=std::move(system);
        if(r.policy.temperature) body["temperature"]=*r.policy.temperature;
        if(r.policy.thinking_level==ir::Thinking::off) body["thinking"]={{"type","disabled"}};
        return body;
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& r,bool streaming) {
        auto body=payload(config,r);
        auto url=trim_slash(config.base_url); if(!url.ends_with("/v1")) url+="/v1"; url+="/messages";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"}); headers.push_back({"anthropic-version","2023-06-01"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),body.dump(),streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static ir::Finish finish_reason(std::string const& value) {
        if(value=="end_turn"||value=="stop_sequence") return ir::Finish::stop;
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
        TextDraft draft;
        StreamUsage usage{true};
        ir::Json blocks=ir::Json::array();
        std::optional<std::size_t> open_block;
        bool started=false,stopped=false;
        explicit StreamDecoder(std::string id):draft(std::move(id)) {}
        void counters(ir::Json const& v) {
            if(v.is_null()) return;
            require_basic_fields(v,{"input_tokens","output_tokens","cache_read_input_tokens","cache_creation_input_tokens"});
            usage.input(v,"input_tokens"); usage.output(v,"output_tokens");
            usage.cached(v,"cache_read_input_tokens"); usage.write(v,"cache_creation_input_tokens");
        }
        Observation feed(EndpointConfig const& config,http::SseEvent const& event) {
            auto v=ir::parse_json(event.data);
            auto type=v.at("type").get<std::string>();
            if(event.event!="message"&&!event.event.empty()&&event.event!=type) throw ir::SchemaError("SSE event identity mismatch");
            if(type=="error") { auto f=failure(FailureKind::provider,Extent::submitted); f.provider_detail=std::move(v); return f; }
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
                auto const& block=v.at("content_block");
                require_basic_fields(block,{"type","text"});
                if(block.at("type")!="text"||!block.at("text").is_string()||!block.at("text").get_ref<std::string const&>().empty())
                    throw ir::SchemaError("unsupported block start");
                open_block=blocks.size(); blocks.push_back(block); return Activity{};
            }
            if(type=="content_block_delta"||type=="content_block_stop") {
                if(!open_block||counter(v,"index")!=static_cast<std::int64_t>(*open_block)) throw ir::SchemaError("invalid block index");
                if(type=="content_block_delta") {
                    auto const& delta=v.at("delta"); require_basic_fields(delta,{"type","text"});
                    if(delta.at("type")!="text_delta") throw ir::SchemaError("unsupported block delta");
                    auto text=delta.at("text").get<std::string>();
                    blocks[*open_block]["text"].get_ref<std::string&>()+=text;
                    return draft.append(std::move(text));
                }
                auto item_id=draft.response.message.message_id+":"+std::to_string(*open_block);
                open_block.reset();
                auto& items=draft.response.message.metadata["committed_items"];
                if(items.is_null()) items=ir::Json::array();
                items.push_back({{"item_id",item_id},{"item_kind","message"}});
                return ItemCommitted{std::move(item_id),ItemKind::message};
            }
            if(type=="message_delta") {
                if(open_block) throw ir::SchemaError("message delta before block stop");
                auto const& delta=v.at("delta"); require_basic_fields(delta,{"stop_reason","stop_sequence"});
                if(auto it=delta.find("stop_reason");it!=delta.end()&&!it->is_null()) draft.mark(finish_reason(it->get<std::string>()));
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
            return std::move(draft).seal(config,{{"content",std::move(blocks)}},usage.finish());
        }
    };
    static ir::ResponseRef decode(EndpointConfig const& config,ir::Json value,std::string message_id) {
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
        result.message.replay=ir::Replay{config.shape,config.endpoint_id,config.model_id,{{"content",content}},{}};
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
