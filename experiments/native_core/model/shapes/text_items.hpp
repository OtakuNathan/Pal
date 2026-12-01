#pragma once
#include "basic_http_backend.hpp"

namespace pal::native_v1::model::shapes {

// Semantic item evidence. Shape-specific item parsing and replay stay in
// their converter; this helper only records stable typed message commits.
inline ItemCommitted commit_text_item(TextDraft& draft,std::string id) {
    if(blank(id)) throw ir::SchemaError("empty item identity");
    auto& items=draft.response.message.metadata.at("committed_items");
    for(auto const& item:items)
        if(item.at("item_id")==id) throw ir::SchemaError("duplicate item identity");
    items.push_back({{"item_id",id},{"item_kind","message"}});
    return {std::move(id),ItemKind::message};
}
inline std::string text_item_id(TextDraft const& draft,ir::Json const& item,std::size_t index) {
    if(auto it=item.find("id");it!=item.end()&&!it->is_null()) {
        auto id=it->get<std::string>(); if(!id.empty()) return id;
    }
    return draft.response.message.message_id+":"+std::to_string(index);
}
inline void validate_item_identity(TextDraft const& draft,ir::Json const& before,ir::Json const& after,std::size_t index) {
    if(text_item_id(draft,before,index)!=text_item_id(draft,after,index))
        throw ir::SchemaError("provider item identity changed");
}
inline bool nonnull(ir::Json const& value,char const* name) {
    auto it=value.find(name); return it!=value.end()&&!it->is_null();
}
inline bool has_evidence(ir::Json const& value,char const* name) {
    auto it=value.find(name);
    return it!=value.end()&&!it->is_null()&&!it->empty();
}
inline void event_identity(http::SseEvent const& frame,std::string const& type) {
    if(!frame.event.empty()&&frame.event!="message"&&frame.event!=type)
        throw ir::SchemaError("SSE event identity mismatch");
}
}
