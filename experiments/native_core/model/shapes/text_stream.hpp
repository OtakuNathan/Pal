#pragma once
#include "pal_native/model_types.hpp"
#include <algorithm>
#include <limits>
#include <map>

namespace pal::native_v1::model::shapes {
// Common typed value assembly, not provider wire parsing. Each shape owns
// its event state machine and replay representation.
struct TextDraft {
    ir::Response response;
    std::string text;
    std::optional<ir::Finish> finish;
    explicit TextDraft(std::string message_id) {
        response.message.role=ir::Role::assistant;
        response.message.message_id=std::move(message_id);
        response.message.metadata["committed_items"]=ir::Json::array();
    }
    Observation append(std::string delta) {
        if(delta.empty()) return Activity{};
        if(finish) throw ir::SchemaError("text after provider finish");
        text.append(delta);
        return TextDelta{std::move(delta)};
    }
    void identity(ir::Json const& v) {
        auto assign=[&](char const* key,std::string& target) {
            auto it=v.find(key); if(it==v.end()||it->is_null()) return;
            if(!it->is_string()) throw ir::SchemaError("invalid provider identity");
            auto const& value=it->get_ref<std::string const&>();
            if(value.empty()) return;
            if(!target.empty()&&target!=value) throw ir::SchemaError("provider identity changed inside stream");
            target=value;
        };
        assign("id",response.provider_generation_id); assign("model",response.returned_model);
        assign("service_tier",response.service_tier);
        assign("provider",response.actual_provider);
    }
    void mark(ir::Finish value) {
        if(finish && *finish!=value) throw ir::SchemaError("provider finish changed");
        finish=value;
    }
    ir::ResponseRef seal(EndpointConfig const& config,ir::Json replay,ir::Usage usage) && {
        if(!finish || text.empty()) throw ir::SchemaError("stream has no completed assistant text");
        response.finish_reason=*finish;
        // A provider terminal makes the observation complete; length/filter
        // still have distinct finish receipts and are not successful stops.
        response.message.state=ir::State::complete;
        response.message.parts.emplace_back(ir::Text{std::move(text)});
        response.message.replay=ir::Replay{config.shape,config.endpoint_id,config.model_id,std::move(replay),{}};
        response.usage=std::move(usage);
        return ir::NativeValues::seal_response(std::move(response));
    }
};

// Partial usage snapshots must merge by field rather than treating a missing
// counter as zero. The shape assigns the accounting convention and exact wire
// names; there is no provider switch in this accumulator.
class StreamUsage {
    struct Field { std::optional<std::int64_t> value; std::string wire; };
    Field input_,output_,cached_,write_,reasoning_;
    bool exclusive_;
    static std::int64_t number(ir::Json const& v) {
        if(v.is_number_unsigned()) {
            auto n=v.get<std::uint64_t>();
            if(n>std::uint64_t(std::numeric_limits<std::int64_t>::max())) throw ir::SchemaError("provider counter overflow");
            return static_cast<std::int64_t>(n);
        }
        if(!v.is_number_integer()||v.get<std::int64_t>()<0) throw ir::SchemaError("invalid usage counter");
        return v.get<std::int64_t>();
    }
    static void read(Field& f,ir::Json const& object,char const* key,std::string path={}) {
        auto it=object.find(key); if(it==object.end()||it->is_null()) return;
        f.value=number(*it); f.wire=path.empty()?key:std::move(path);
    }
public:
    explicit StreamUsage(bool exclusive):exclusive_(exclusive) {}
    void input(ir::Json const& v,char const* key) { read(input_,v,key); }
    void output(ir::Json const& v,char const* key) { read(output_,v,key); }
    void cached(ir::Json const& v,char const* key,std::string path={}) { read(cached_,v,key,std::move(path)); }
    void write(ir::Json const& v,char const* key,std::string path={}) { read(write_,v,key,std::move(path)); }
    void reasoning(ir::Json const& v,char const* key,std::string path={}) { read(reasoning_,v,key,std::move(path)); }
    ir::Usage finish() const {
        ir::Usage u;
        auto apply=[&](Field const& f,std::int64_t& value,char const* name) {
            if(!f.value) return;
            value=*f.value; u.reported_fields.emplace_back(name); u.raw_counters.push_back({f.wire,*f.value});
        };
        apply(input_,u.input_tokens,"input_tokens"); apply(output_,u.output_tokens,"output_tokens");
        apply(cached_,u.cached_input_tokens,"cached_input_tokens"); apply(write_,u.cache_write_input_tokens,"cache_write_input_tokens");
        apply(reasoning_,u.reasoning_tokens,"reasoning_tokens");
        u.reasoning_tokens_reported=reasoning_.value.has_value(); u.raw_input_tokens=input_.value;
        u.reported=!u.reported_fields.empty(); u.final=u.reported;
        if(!u.reported) return u;
        u.input_accounting=exclusive_?"exclusive_cache":"inclusive_cache";
        auto limit=std::numeric_limits<std::int64_t>::max();
        if(u.cache_write_input_tokens>limit-u.cached_input_tokens) throw ir::SchemaError("usage cache overflow");
        auto cached=u.cached_input_tokens+u.cache_write_input_tokens;
        if(input_.value) {
            if(exclusive_) {
                if(u.input_tokens>limit-cached) throw ir::SchemaError("usage input overflow");
                u.uncached_input_tokens=u.input_tokens; u.input_tokens+=cached;
            } else {
                if(cached>u.input_tokens) throw ir::SchemaError("cache counters exceed total input");
                u.uncached_input_tokens=u.input_tokens-cached;
            }
        }
        return u;
    }
};
inline bool semantic_terminal(Observation const& o) noexcept {
    return std::holds_alternative<Completed>(o)||std::holds_alternative<Failure>(o)||std::holds_alternative<Cancelled>(o);
}
inline std::string message_text(ir::Message const& m) {
    std::string out; for(auto const& part:m.parts) out+=std::get<ir::Text>(part).text; return out;
}
inline bool replay_identity(ir::Replay const& replay,EndpointConfig const& config) {
    return replay.shape.value==config.shape.value && replay.endpoint_id==config.endpoint_id && replay.model_id==config.model_id && !replay.source_payload;
}
}
