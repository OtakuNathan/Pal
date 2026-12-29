#pragma once
#include "closed_wire_encoder.hpp"
#include "../../../src/history/archive_projection.hpp"
#include "../../../src/bootstrap/compact_text_candidate.hpp"
#include <pal_native/archive_reference.hpp>
#include <chrono>

// Isolated fixture. Only ordinary Responses items, one authored turn per run.
// The offset receipt is authoritative. Never search the wire for matching text.
namespace satellite {
using Clock = std::chrono::steady_clock;
inline long elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}
struct Run {
    std::string_view bytes;
    Json const* ends;
    Json item(std::size_t index) const {
        if (index >= ends->size())
            return nullptr;
        auto start = index ? ends->at(index - 1).get<std::size_t>() : 0;
        auto stop = ends->at(index).get<std::size_t>();
        if (start >= stop || stop > bytes.size())
            return nullptr;
        if (bytes[start] == ',')
            ++start;
        return Json::parse(bytes.substr(start, stop - start), nullptr, false);
    }
};
inline Json text_of(Json const* item) {
    auto parts = item->find(item->contains("output") ? "output" : "content");
    if (parts == item->end() || !parts->is_array() || parts->size() != 1 ||
        !parts->front().contains("text"))
        return nullptr;
    return parts->front().at("text");
}
inline ir::MessageBatch decode(Json messages) {
    auto result = ir::decode_messages(transfer::move(messages));
    CHECK(std::holds_alternative<ir::MessageBatch>(result));
    return std::get<ir::MessageBatch>(transfer::move(result));
}
inline bool project(history::ArchiveProjection* projection, std::string turn, Json fields,
                    ir::MessageBatch batch) {
    history::TurnConversationRecord ledger;
    return ledger.import(&fields) &&
           bool(projection->append(&turn, &ledger,
                                   {history::MessageSeries(batch), 0, batch->size(), {}}));
}
inline Json fact(ir::ToolResult const* result) {
    auto refs = Json::array();
    for (auto ref = result->snapshot_refs.begin(); ref != result->snapshot_refs.end(); ++ref)
        refs.push_back({{"snapshot_id", ref->snapshot_id},
                        {"path", ref->path},
                        {"digest", ref->digest},
                        {"size_bytes", ref->size_bytes},
                        {"origin_call_id", ref->origin_call_id},
                        {"coverage", ref->coverage}});
    Json row = {{"call", result->call_id},
                {"ok", result->ok},
                {"status", result->status},
                {"refs", transfer::move(refs)},
                {"replay", result->replay_result_ref}};
    constexpr std::array effects{"none", "not_started", "not_applied", "applied", "unknown"};
    if (result->effect)
        wire_json::put(&row, "effect", effects[static_cast<unsigned>(*result->effect)]);
    return row;
}
// A caller with detached bytes must check their entire correspondence.
// A live encoder receipt already pins the emitting batch and item spans.
struct CheckedRun {
    Run run;
    ir::MessageBatch source;

    std::size_t count() const {
        return run.ends->size();
    }
    bool text(std::size_t pos, std::string_view role, std::string_view value) const {
        auto item = run.item(pos);
        return item.contains("role") && item.at("role") == role && text_of(&item) == value;
    }
    bool invocation(std::size_t pos, ir::ToolCall const* call) const {
        auto item = run.item(pos);
        if (!item.contains("call_id") || !item.contains("type") ||
            item.at("type") != "function_call" || item.at("call_id") != call->call_id ||
            !item.contains("name") || item.at("name") != call->name)
            return false;
        auto args = item.find("arguments");
        return args != item.end() && args->is_string() &&
               Json::parse(args->get_ref<std::string const&>(), nullptr, false) == call->arguments;
    }
    bool result(std::size_t pos, ir::ToolResult const* result) const {
        auto item = run.item(pos);
        return item.contains("call_id") && item.contains("type") &&
               item.at("type") == "function_call_output" && item.at("call_id") == result->call_id &&
               text_of(&item) == result->content;
    }
};
template <class Source>
    requires(std::same_as<Source, CheckedRun> || std::same_as<Source, receipt_probe::Encoded>)
inline Json derive(Json const* block, Source const* source) {
    ir::MessageBatch batch = source->source;
    if (!block->contains("turn_id") || !block->at("turn_id").is_string() ||
        !block->contains("fields") || !block->at("fields").is_object())
        return nullptr;
    auto turn = block->at("turn_id").get<std::string>();
    if (turn.empty())
        return nullptr;
    auto fields = block->at("fields");
    history::ArchiveProjection projection;
    if (!project(&projection, turn, fields, batch))
        return nullptr;
    auto messages = Json::array(), tools = Json::array();
    // Resolve delivered replies through their actual source. A partial or
    // rewritten delivery owns its text even when another item happens to match.
    std::map<std::string, std::string> sources;
    if (fields.contains("conversation_replies")) {
        auto* replies = &fields.at("conversation_replies");
        for (auto it = replies->begin(); it != replies->end(); ++it) {
            if (!it->contains("message_id") || !it->contains("source_message_id") ||
                !it->at("message_id").is_string() || !it->at("source_message_id").is_string())
                return nullptr;
            if (!sources
                     .emplace(it->at("message_id").get<std::string>(),
                              it->at("source_message_id").get<std::string>())
                     .second)
                return nullptr;
        }
    }
    std::multimap<std::string, std::size_t, std::less<>> locations;
    for (std::size_t i = 0; i < projection.rows.size(); ++i) {
        auto id = projection.rows.at(i).at("message_id").get<std::string>();
        auto delivery = sources.find(id);
        locations.emplace(delivery == sources.end() ? id : delivery->second, i);
    }
    auto link = [mapping = &locations, rows = &projection.rows](
                    std::string_view id, std::size_t index, std::string_view verified,
                    std::optional<std::size_t> nested) {
        auto [first, last] = mapping->equal_range(id);
        for (auto it = first; it != last; ++it) {
            auto* row = &rows->at(it->second);
            if (row->at("text").get_ref<std::string const&>() != verified)
                continue;
            row->erase("text");
            wire_json::put(row, "item", index);
            if (nested)
                wire_json::put(row, "block", *nested);
        }
        mapping->erase(first, last);
    };
    std::set<std::string> ids;
    struct Call {
        std::string id, name, alias;
    };
    std::vector<Call> calls;
    std::set<std::string> call_ids;
    auto layout = receipt_probe::contract().layout;
    std::size_t pos = 0;
    for (auto m = batch->begin(); m != batch->end(); ++m) {
        auto start = pos;
        // History closes a tool batch in call order, even after parallel execution.
        if (m->role != ir::Role::tool && tools.size() != calls.size())
            return nullptr;
        if (m->replay || m->message_id.empty() || !ids.insert(m->message_id).second ||
            (m->role != ir::Role::user && m->role != ir::Role::assistant &&
             m->role != ir::Role::tool))
            return nullptr;
        auto role = m->role == ir::Role::user        ? "user"
                    : m->role == ir::Role::assistant ? "assistant"
                                                     : "tool";
        auto text = history::archive_detail::visible_text(&*m);
        if (!text.empty()) {
            if constexpr (std::is_same_v<Source, CheckedRun>)
                if (!source->text(pos, role, text))
                    return nullptr;
            // Messages places an assistant's text before its tool_use blocks.
            auto nested_text =
                layout == receipt_probe::Layout::messages && m->role == ir::Role::assistant;
            link(m->message_id, pos++, text,
                 nested_text ? std::optional<std::size_t>(0) : std::nullopt);
        }
        bool grouped = layout == receipt_probe::Layout::messages ||
                       (layout == receipt_probe::Layout::chat && m->role == ir::Role::assistant);
        std::size_t nested = 0;
        for (auto part = m->parts.begin(); part != m->parts.end(); ++part) {
            if (std::holds_alternative<ir::Text>(*part))
                continue;
            if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                if constexpr (std::is_same_v<Source, CheckedRun>)
                    if (!source->invocation(pos, call))
                        return nullptr;
                auto alias = call->name;
                if (alias == "call_tool") {
                    auto field = call->arguments.find("name");
                    auto target =
                        field == call->arguments.end() ? call->arguments.find("alias") : field;
                    if (target == call->arguments.end() || !target->is_string())
                        return nullptr;
                    alias.assign(target->get<std::string>());
                }
                if (alias.find_first_of(" \r\t\n") != std::string::npos)
                    return nullptr;
                if (alias.empty() || !call_ids.insert(call->call_id).second)
                    return nullptr;
                calls.push_back({call->call_id, call->name, transfer::move(alias)});
            } else if (auto* result = std::get_if<ir::ToolResult>(&*part)) {
                if (tools.size() >= calls.size())
                    return nullptr;
                auto* expected = &calls[tools.size()];
                if (expected->id != result->call_id || expected->name != result->name)
                    return nullptr;
                if constexpr (std::is_same_v<Source, CheckedRun>)
                    if (!source->result(pos, result))
                        return nullptr;
                auto row = fact(result);
                wire_json::put(&row, "alias", expected->alias);
                wire_json::put(&row, "item", grouped ? start : pos);
                if (grouped)
                    wire_json::put(&row, "block", nested);
                tools.push_back(transfer::move(row));
                link(m->message_id + ":" + result->call_id, grouped ? start : pos, result->content,
                     grouped ? std::optional<std::size_t>(nested) : std::nullopt);
            } else
                return nullptr;
            if (grouped) {
                ++nested;
                pos = start + 1;
            } else
                ++pos;
        }
        if (start == pos)
            return nullptr;
        if constexpr (std::is_same_v<Source, receipt_probe::Encoded>) {
            if (messages.size() >= source->message_ends.size() ||
                source->message_ends[messages.size()] != pos)
                return nullptr;
        }
        auto* annotations = &m->owner.conversation;
        messages.push_back(
            {{"id", m->message_id},
             {"role", role},
             {"begin", start},
             {"end", pos},
             {"timestamp", history::archive_detail::annotation(&*m, &annotations->timestamp,
                                                               "conversation_timestamp", nullptr)},
             {"origin", history::archive_detail::annotation(&*m, &annotations->origin,
                                                            "conversation_origin", nullptr)}});
    }
    if (tools.size() != calls.size())
        return nullptr;
    if constexpr (std::is_same_v<Source, CheckedRun>) {
        if (pos != source->count())
            return nullptr;
    } else if (pos != source->ends.size() || messages.size() != source->message_ends.size())
        return nullptr;
    return {{"version", 1},
            {"turn", turn},
            {"messages", transfer::move(messages)},
            {"tools", transfer::move(tools)},
            {"archive", std::exchange(projection.rows, {})}};
}
inline void checked(Json* output, Json const* block, Run run, bool first, ir::MessageBatch batch) {
    if (!wire::valid_run(run.bytes, run.ends, first))
        return;
    CheckedRun view{run, batch};
    wire_json::replace(output, derive(block, &view));
}
inline Json archive_text(Json const* item, Json const* row) {
    if (row->contains("block")) {
        if (!row->at("block").is_number_unsigned() || !item->contains("content"))
            return nullptr;
        auto index = row->at("block").get<std::size_t>();
        auto* parts = &item->at("content");
        if (!parts->is_array() || index >= parts->size())
            return nullptr;
        auto* part = &parts->at(index);
        if (!row->contains("role") || !part->contains("type"))
            return nullptr;
        if (row->at("role") == "assistant") {
            if (part->at("type") != "text" || !part->contains("text"))
                return nullptr;
            return part->at("text");
        }
        if (row->at("role") != "tool" || part->at("type") != "tool_result" ||
            !row->contains("call_id") || !part->contains("tool_use_id") ||
            part->at("tool_use_id") != row->at("call_id") || !part->contains("content"))
            return nullptr;
        return part->at("content");
    }
    if (item->contains("content") && item->at("content").is_string())
        return item->at("content");
    if (item->contains("result")) {
        auto* value = &item->at("result");
        if (!value->is_array() || value->size() != 1 || !value->front().contains("text"))
            return nullptr;
        return value->front().at("text");
    }
    return text_of(item);
}
inline bool expand(history::ArchiveProjection* projection, Json const* block,
                   std::string_view bytes) {
    auto* sat = &block->at("satellite");
    if (sat->value("version", 0) != 1 || !sat->contains("archive"))
        return false;
    Run run{bytes, &block->at("ends")};
    auto* rows = &sat->at("archive");
    for (auto it = rows->begin(); it != rows->end(); ++it) {
        auto row = *it;
        if (row.contains("item") == row.contains("text"))
            return false;
        if (row.contains("item")) {
            if (!row.at("item").is_number_unsigned())
                return false;
            auto item = run.item(row.at("item").get<std::size_t>());
            auto text = archive_text(&item, &row);
            if (!text.is_string())
                return false;
            row.erase("item");
            row.erase("block");
            wire_json::put(&row, "text", transfer::move(text));
        }
        if (projection->seen.insert(row.at("message_id").get<std::string>()).second)
            projection->rows.push_back(transfer::move(row));
    }
    return true;
}
namespace out = p::archive_outbox;
inline void stage(std::string root, history::ArchiveProjection* projection, bool reset) {
    CHECK(bool(projection->finalize()));
    out::Owner owner(root, std::vector<unsigned char>(32, 0x38));
    if (reset) {
        auto prepared = p::archive_reference::prepare_reset({"reset", "inc", "Asia/Shanghai"},
                                                            projection->rows);
        CHECK(prepared.batch.has_value());
        CHECK(owner.stage_current({*transfer::move(prepared).batch, true}).extent ==
              out::Extent::committed);
        CHECK(owner.set_reset_target({"reset", "next", 124}).extent == out::Extent::committed);
    } else {
        auto prepared =
            p::archive_reference::prepare({"compact", "inc", "2026-12-29T10:00:00+00:00",
                                           "Asia/Shanghai", root + "/data/conversation-history"},
                                          projection->rows);
        CHECK(prepared.batch.has_value());
        CHECK(owner.stage_current({*transfer::move(prepared).batch, true}).extent ==
              out::Extent::committed);
    }
    std::cout << projection->rows.dump();
}
}
namespace satellite {
inline void summary(Json input, Json const* index) {
    std::set<std::string> available;
    for (auto b = index->begin(); b != index->end(); ++b) {
        auto* tools = &b->at("satellite").at("tools");
        for (auto tool = tools->begin(); tool != tools->end(); ++tool) {
            auto* refs = &tool->at("refs");
            for (auto ref = refs->begin(); ref != refs->end(); ++ref)
                available.insert(ref->at("snapshot_id").get<std::string>());
        }
    }
    auto candidate =
        bootstrap::prepare_compact_text(input.dump(), false, transfer::move(available));
    if (auto* error = std::get_if<bootstrap::CompactCandidateFailure>(&candidate))
        std::cout << Json{{"refusal", error->diagnostic}}.dump();
    else
        std::cout << Json{{"summary",
                           std::get<bootstrap::CompactTextCandidate>(candidate).rendered}}
                         .dump();
}
inline void measure(long read_ns, Clock::time_point start) {
    auto ns = elapsed(start);
    std::cout << Json{{"read_ns", read_ns}, {"restore_ns", ns}}.dump();
}
}
