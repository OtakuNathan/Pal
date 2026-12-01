#include "text_items.hpp"

namespace pal::native_v1::model::shapes {
struct ResponsesConverter {
    static constexpr char const* shape="openai_response";
    static std::string block_text(ir::Json const& block) {
        require_basic_fields(block,{"type","text"});
        if(block.at("type")!="output_text") throw ir::SchemaError("unsupported responses block");
        return block.at("text").get<std::string>();
    }
    static std::string item_text(ir::Json const& item,bool active=false) {
        require_basic_fields(item,{"type","id","role","status","content"});
        if(item.at("type")!="message"||(nonnull(item,"role")&&item.at("role")!="assistant"))
            throw ir::SchemaError("unsupported responses output item");
        if(nonnull(item,"id")&&!item.at("id").is_string()) throw ir::SchemaError("invalid output item id");
        if(nonnull(item,"status")) {
            auto const& status=item.at("status");
            if(status!="completed"&&status!="incomplete"&&!(active&&status=="in_progress"))
                throw ir::SchemaError("unsupported output item status");
        }
        auto const& content=item.at("content");
        if(!content.is_array()) throw ir::SchemaError("invalid responses content");
        std::string text;
        for(auto const& block:content) text+=block_text(block);
        return text;
    }
    static bool same_content(ir::Json const& left,ir::Json const& right,bool active=false) {
        if(item_text(left,active)!=item_text(right)) return false;
        auto const& a=left.at("content"); auto const& b=right.at("content");
        if(a.size()!=b.size()) return false;
        for(std::size_t i=0;i<a.size();++i) if(block_text(a[i])!=block_text(b[i])) return false;
        return true;
    }
    static ir::Json payload(EndpointConfig const& config,ir::Request const& request) {
        ir::Json input=ir::Json::array();
        for(auto const& message:*request.messages) {
            auto text=message_text(message);
            if(message.replay) {
                auto const& payload=message.replay->payload;
                if(!payload.is_object()||payload.size()!=1||!payload.contains("output")||!payload.at("output").is_array())
                    throw Unsupported("responses replay envelope");
                std::string replay;
                for(auto const& item:payload.at("output")) { replay+=item_text(item); input.push_back(item); }
                if(replay!=text) throw Unsupported("responses replay content");
                continue;
            }
            if(message.role==ir::Role::assistant) {
                if(!text.empty()) input.push_back({{"type","message"},{"role","assistant"},{"content",ir::Json::array({{{"type","output_text"},{"text",std::move(text)}}})}});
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
        if(input.empty()) input.push_back({{"role","user"},{"content","Continue."}});
        ir::Json body={{"model",config.model_id},{"input",std::move(input)},{"max_output_tokens",request.policy.max_output_tokens},
            {"store",false},{"include",ir::Json::array({"reasoning.encrypted_content"})}};
        if(request.policy.temperature) body["temperature"]=*request.policy.temperature;
        return body;
    }
    static http::Request encode(EndpointConfig const& config,ir::Request const& request,bool streaming) {
        auto body=payload(config,request);
        auto url=trim_slash(config.base_url); if(!url.ends_with("/responses")) url+="/responses";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        if(streaming) { body["stream"]=true; headers.push_back({"Accept","text/event-stream"}); }
        return {"POST",std::move(url),std::move(headers),body.dump(),streaming?http::Framing::auto_sse:http::Framing::bytes};
    }
    static http::Request encode_count(EndpointConfig const& config,ir::Request const& request) {
        auto wire=payload(config,request);
        ir::Json body={{"model",wire.at("model")},{"input",std::move(wire.at("input"))}};
        auto url=trim_slash(config.base_url); if(!url.ends_with("/responses")) url+="/responses";
        url+="/input_tokens";
        auto headers=config.headers; headers.push_back({"Content-Type","application/json"});
        return {"POST",std::move(url),std::move(headers),body.dump()};
    }
    static CountResult decode_count(ir::Json value) { return decode_count_value(std::move(value),"input_tokens"); }
    struct StreamDecoder {
        TextDraft draft;
        StreamUsage usage{false};
        ir::Json items=ir::Json::array();
        std::optional<ir::Json> active;
        std::optional<std::size_t> open_block;
        bool started=false,text_done=false;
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
        ir::Json& block(ir::Json const& event) {
            index_check(event);
            if(!open_block||counter(event,"content_index")!=static_cast<std::int64_t>(*open_block))
                throw ir::SchemaError("responses event outside active block");
            return (*active)["content"][*open_block];
        }
        ir::ResponseRef settle(EndpointConfig const& config,ir::Json const& response,ir::Finish finish) {
            observe(response);
            if(active||open_block) throw ir::SchemaError("responses terminal with unclosed item");
            if(nonnull(response,"output")) {
                auto const& final=response.at("output");
                if(!final.is_array()) throw ir::SchemaError("invalid responses output");
                if(items.empty()) {
                    for(auto const& item:final) {
                        draft.append(item_text(item));
                        commit_text_item(draft,text_item_id(draft,item,items.size()));
                        items.push_back(item);
                    }
                } else {
                    if(final.size()!=items.size()) throw ir::SchemaError("responses terminal output count mismatch");
                    for(std::size_t i=0;i<items.size();++i) {
                        validate_item_identity(draft,items[i],final[i],i);
                        if(!same_content(items[i],final[i])) throw ir::SchemaError("responses final item content mismatch");
                    }
                    items=final;
                }
            }
            if(finish==ir::Finish::stop) {
                for(auto const& item:items) if(nonnull(item,"status")&&item.at("status")!="completed")
                    throw ir::SchemaError("incomplete response item in successful terminal");
            }
            draft.mark(finish);
            return std::move(draft).seal(config,{{"output",std::move(items)}},usage.finish());
        }
        Observation feed(EndpointConfig const& config,http::SseEvent const& frame) {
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
                auto const& item=value.at("item"); auto text=item_text(item,true);
                active=item; return draft.append(std::move(text));
            }
            if(type=="response.content_part.added") {
                index_check(value);
                auto& content=active->at("content");
                if(open_block||counter(value,"content_index")!=static_cast<std::int64_t>(content.size()))
                    throw ir::SchemaError("invalid responses block start");
                auto const& part=value.at("part"); auto text=block_text(part);
                open_block=content.size(); text_done=false; content.push_back(part);
                return draft.append(std::move(text));
            }
            if(type=="response.output_text.delta") {
                auto& part=block(value);
                if(text_done) throw ir::SchemaError("responses text after block finish");
                auto delta=value.at("delta").get<std::string>();
                part.at("text").get_ref<std::string&>()+=delta;
                return draft.append(std::move(delta));
            }
            if(type=="response.output_text.done") {
                if(text_done||block_text(block(value))!=value.at("text").get<std::string>())
                    throw ir::SchemaError("responses final block text mismatch");
                text_done=true; return Activity{};
            }
            if(type=="response.content_part.done") {
                auto& part=block(value); auto const& final=value.at("part");
                if(block_text(part)!=block_text(final)) throw ir::SchemaError("responses block content mismatch");
                part=final; open_block.reset(); text_done=false; return Activity{};
            }
            if(type=="response.output_item.done") {
                index_check(value);
                if(open_block) throw ir::SchemaError("responses item closed before block");
                auto const& final=value.at("item");
                validate_item_identity(draft,*active,final,items.size());
                if(!same_content(*active,final,true)) throw ir::SchemaError("responses item content mismatch");
                auto receipt=commit_text_item(draft,text_item_id(draft,final,items.size()));
                items.push_back(final); active.reset(); return receipt;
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
