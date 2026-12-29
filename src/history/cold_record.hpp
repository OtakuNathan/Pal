#pragma once

#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/text_trim.hpp"
#include "replay_repair_loader.hpp"
#include "table_outcome.hpp"
#include <map>
#include <set>

namespace pal::native_v1::history::cold_record {

// Recovery of detached history is a pure record conversion. In particular,
// no continuation cursor, operation dispatch, or new tool receipt is accepted.
struct Record {
    std::string id, state;
    std::uint64_t revision = 0;
    ir::Json metadata;
    ir::MessageBatch messages;
};
using Result = std::variant<Record, TableOutcome>;

inline TableOutcome invalid(std::string_view diagnostic) {
    return {TableCode::schema, diagnostic};
}
inline TableOutcome invalid_ir(ir::Error value) {
    return {value.kind == ir::ErrorKind::syntax  ? TableCode::syntax
            : value.kind == ir::ErrorKind::limit ? TableCode::limit
                                                 : TableCode::schema,
            value.diagnostic};
}

// Explicit cold schema defaults. Missing historical optional fields are
// distinct from corrupted, present fields. Do not coerce arbitrary containers.
inline bool insert_defaults(ir::Json* row, ir::Json defaults) {
    if (!row->is_object())
        return false;
    for (auto it = defaults.begin(); it != defaults.end(); ++it)
        if (!row->contains(it.key()))
            row->emplace(it.key(), std::exchange(it.value(), {}));
    return true;
}

inline bool legacy_message_defaults(ir::Json* row) {
    if (!insert_defaults(row, {{"role", "user"},
                               {"parts", ir::Json::array()},
                               {"state", "complete"},
                               {"semantic_kind", ""},
                               {"prompt_region", "unspecified"},
                               {"replay", nullptr},
                               {"metadata", ir::Json::object()}}))
        return false;
    if (!(*row)["parts"].is_array())
        return false;
    for (auto part_it = ((*row)["parts"]).begin(); part_it != ((*row)["parts"]).end(); ++part_it) {
        auto* part = &*part_it;
        if (!part->is_object() || !part->contains("kind") || !(*part)["kind"].is_string())
            return false;
        auto const* kind = &(*part)["kind"];
        if (*kind == "text")
            insert_defaults(part, {{"text", ""}});
        else if (*kind == "reasoning")
            insert_defaults(part, {{"text", ""}, {"redacted", false}});
        else if (*kind == "image")
            insert_defaults(part, {{"media_type", nullptr}});
        else if (*kind == "artifact_ref")
            insert_defaults(part, {{"artifact_kind", ""},
                                   {"file_name", ""},
                                   {"summary", ""},
                                   {"status", ""},
                                   {"available_actions", ir::Json::array()}});
        else if (*kind == "tool_call")
            insert_defaults(part, {{"arguments", ir::Json::object()}});
        else if (*kind == "tool_result")
            insert_defaults(part, {{"content", ""},
                                   {"ok", true},
                                   {"status", "ok"},
                                   {"structured", nullptr},
                                   {"context_delivery", nullptr},
                                   {"replay_result_ref", ""},
                                   {"snapshot_refs", ir::Json::array()}});
    }
    if (!(*row)["replay"].is_null() &&
        !insert_defaults(&(*row)["replay"],
                         {{"source_payload", nullptr}, {"payload", ir::Json::object()}}))
        return false;
    return true;
}

// One historical on-disk compatibility exception, not a live shape policy:
// old interruption marked unsigned Anthropic reasoning drafts COMPLETE.
// Only the explicit empty commit ledger plus the narrowly identified legacy
// payload can qualify. Preserve all other malformed accepted evidence.
inline bool legacy_unsigned_draft(ir::Message const* msg) {
    auto* ledger = std::get_if<ir::ProviderItemReceipts>(&msg->owner.committed_items);
    if (!msg->replay || msg->replay->shape.value != "anthropic_messages" || !ledger ||
        !ledger->empty() || msg->parts.empty())
        return false;
    for (auto part = msg->parts.begin(); part != msg->parts.end(); ++part)
        if (!std::holds_alternative<ir::Reasoning>(*part))
            return false;
    auto content = msg->replay->payload.find("content");
    if (content == msg->replay->payload.end() || !content->is_array())
        return false;
    bool unsigned_thinking = false;
    for (auto block = (*content).cbegin(); block != (*content).cend(); ++block) {
        if (!block->is_object())
            return false;
        auto type = block->find("type");
        if (type == block->end() || !type->is_string())
            return false;
        if (*type == "thinking") {
            auto sig = block->find("signature");
            if (sig == block->end() || sig->is_null() ||
                (sig->is_string() && text::strip(sig->get<std::string>()).empty()))
                unsigned_thinking = true;
            else if (!sig->is_string())
                return false;
        } else if (*type != "redacted_thinking" && *type != "text")
            return false;
    }
    return unsigned_thinking;
}

inline Result decode_value(ir::Json row, std::string repair_root) {
    if (!insert_defaults(
            &row, {{"state", "active"}, {"revision", 0u}, {"metadata", ir::Json::object()}}) ||
        row.size() != 5 || !row.contains("turn_id") || !row["turn_id"].is_string() ||
        !row["state"].is_string() || !row["revision"].is_number_integer() ||
        !row["metadata"].is_object() || !row.contains("messages") || !row["messages"].is_array())
        return invalid("invalid cold history record fields");
    auto identity = std::exchange(row["turn_id"].get_ref<std::string&>(), {});
    if (text::strip(identity).empty() || identity.find('\0') != identity.npos)
        return invalid("invalid cold history record identity");
    auto state = std::exchange(row["state"].get_ref<std::string&>(), {});
    if (state != "active" && state != "settled" && state != "interrupted" && state != "aborted")
        return invalid("invalid cold history record state");
    if (!row["revision"].is_number_unsigned() && row["revision"].get<std::int64_t>() < 0)
        return invalid("invalid cold history record revision");
    auto revision = row["revision"].get<std::uint64_t>();
    auto metadata = std::exchange(row["metadata"], {});
    std::vector<ir::Message> messages;
    messages.reserve(row["messages"].size());
    std::set<std::string, std::less<>> draft_ids, draft_calls, seen;
    for (auto raw_it = (row["messages"]).begin(); raw_it != (row["messages"]).end(); ++raw_it) {
        auto raw = std::exchange(*raw_it, {});
        if (!legacy_message_defaults(&raw))
            return invalid("invalid cold history message");
        auto decoded = ir::decode_message(transfer::move(raw));
        if (std::holds_alternative<ir::Error>(decoded))
            return invalid_ir(std::get<ir::Error>(transfer::move(decoded)));
        auto message = std::get<ir::Message>(transfer::move(decoded));
        if (!seen.insert(message.message_id).second)
            return invalid("duplicate cold history message identity");
        if (message.role == ir::Role::assistant &&
            (message.state == ir::State::in_progress ||
             ((state == "interrupted" || state == "aborted") && legacy_unsigned_draft(&message)))) {
            draft_ids.insert(message.message_id);
            for (auto part = message.parts.begin(); part != message.parts.end(); ++part)
                if (auto* call = std::get_if<ir::ToolCall>(&*part))
                    draft_calls.insert(call->call_id);
        }
        messages.emplace_back(transfer::move(message));
    }

    // Historical tool records are evidence, not executable requests. Remove
    // unmatched evidence without inventing a result; a consumed draft is
    // contradictory and must refuse rather than be normalized into success.
    std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> inventory;
    for (auto message = messages.cbegin(); message != messages.cend(); ++message) {
        bool draft = draft_ids.contains(message->message_id);
        for (auto part = message->parts.begin(); part != message->parts.end(); ++part) {
            if (auto* result = std::get_if<ir::ToolResult>(&*part)) {
                if (draft_calls.contains(result->call_id))
                    return invalid("unaccepted runtime response has consumed tool calls");
                if (!draft)
                    ++inventory[result->call_id].second;
            } else if (auto* call = std::get_if<ir::ToolCall>(&*part); call && !draft)
                ++inventory[call->call_id].first;
        }
    }
    bool repaired = !draft_ids.empty();
    std::set<std::string, std::less<>> matched;
    for (auto entry = inventory.begin(); entry != inventory.end(); ++entry)
        if (entry->second.first == 1 && entry->second.second == 1)
            matched.insert(entry->first);
        else
            repaired = true;

    std::vector<ir::Message> normalized;
    normalized.reserve(messages.size() - draft_ids.size());
    for (auto message : transfer::Drain{transfer::move(messages)}) {
        if (draft_ids.contains(message.message_id)) {
            auto encoded =
                ir::encode_message(ir::MessageView(lease::access::make_ro(std::as_const(message))));
            if (std::holds_alternative<ir::Error>(encoded))
                return invalid_ir(std::get<ir::Error>(transfer::move(encoded)));
            if (!metadata.contains("discarded_assistant_drafts"))
                wire_json::put(&metadata, "discarded_assistant_drafts", ir::Json::array());
            if (!metadata["discarded_assistant_drafts"].is_array())
                return invalid("invalid discarded assistant draft ledger");
            metadata["discarded_assistant_drafts"].push_back(
                std::get<ir::Json>(transfer::move(encoded)));
            continue;
        }
        auto discard = [matched = &matched,
                        draft = message.state == ir::State::in_progress](ir::Part const* part) {
            if (auto* call = std::get_if<ir::ToolCall>(part))
                return !matched->contains(call->call_id);
            if (auto* result = std::get_if<ir::ToolResult>(part))
                return !matched->contains(result->call_id);
            return draft && std::holds_alternative<ir::Reasoning>(*part);
        };
        // Compact only when a gap is found. Keep the unaffected prefix in place.
        std::size_t kept = 0;
        for (std::size_t i = 0; i < message.parts.size(); ++i) {
            if (discard(&message.parts[i]))
                continue;
            if (i != kept)
                transfer::install(&message.parts[kept], std::exchange(message.parts[i], {}));
            ++kept;
        }
        bool removed = kept != message.parts.size();
        if (removed)
            message.parts.resize(kept);
        bool changed = removed || message.state == ir::State::in_progress;
        repaired = repaired || changed;
        bool window = message.replay && message.replay->payload.contains("_pal_compaction");
        if (message.parts.empty() && !window &&
            (message.role == ir::Role::assistant || message.role == ir::Role::tool))
            continue;
        if (changed) {
            message.state = ir::State::complete;
            if (message.replay) {
                std::vector<std::string> surviving;
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part))
                        surviving.push_back(call->call_id);
                auto result =
                    replay_repair::repair(repair_root, *std::exchange(message.replay, std::nullopt),
                                          transfer::move(surviving));
                if (std::holds_alternative<replay_repair::Failure>(result)) {
                    auto failure = std::get<replay_repair::Failure>(transfer::move(result));
                    return TableOutcome{failure.code == replay_repair::Code::invalid
                                            ? TableCode::schema
                                            : TableCode::unsupported,
                                        failure.diagnostic};
                }
                message.replay.emplace(std::get<ir::Replay>(transfer::move(result)));
            }
        }
        normalized.emplace_back(transfer::move(message));
    }
    if (repaired) {
        state.assign("interrupted");
        wire_json::put(&metadata, "interrupt_reason", "runtime snapshot protocol normalization");
    }
    if (state != "active")
        for (auto message = normalized.begin(); message != normalized.end(); ++message)
            message->state = ir::State::complete;
    auto sealed = ir::NativeValues::seal_messages(transfer::move(normalized));
    if (std::holds_alternative<ir::Error>(sealed))
        return invalid_ir(std::get<ir::Error>(transfer::move(sealed)));
    return Record{transfer::move(identity), transfer::move(state), revision,
                  transfer::move(metadata), std::get<ir::MessageBatch>(transfer::move(sealed))};
}
// Inspect the original persisted messages before any draft normalization.
// These are explicit retention facts, not file-read or continuation grants.
struct ReferenceInventory {
    std::size_t count{};
    std::vector<std::variant<ir::SnapshotRef, ir::Json>> rows{};
    std::set<std::string, std::less<>> replay_shapes{};
    // Retain the originals until every row has been decoded. A single
    // noncanonical row requires a portable export of the entire inventory.
    ir::Result<ir::SnapshotRef> snapshot(std::size_t index) const {
        auto const* row = &rows[index];
        if (auto* typed = std::get_if<ir::SnapshotRef>(row))
            return *typed;
        return ir::decode_snapshot_reference(std::get<ir::Json>(*row));
    }
};
inline std::variant<ReferenceInventory, TableOutcome>
inspect_reference_inventory(ir::Json records) {
    if (!records.is_array())
        return invalid("invalid cold recovery record inventory");
    ReferenceInventory inventory{records.size()};
    for (auto row = records.begin(); row != records.end(); ++row) {
        if (!row->is_object() || !row->contains("messages") || !(*row)["messages"].is_array())
            return invalid("invalid cold recovery message inventory");
        for (auto raw_it = ((*row)["messages"]).begin(); raw_it != ((*row)["messages"]).end();
             ++raw_it) {
            auto raw = std::exchange(*raw_it, {});
            if (!legacy_message_defaults(&raw))
                return invalid("invalid cold recovery message");
            auto decoded = ir::decode_message(transfer::move(raw));
            if (std::holds_alternative<ir::Error>(decoded))
                return invalid_ir(std::get<ir::Error>(transfer::move(decoded)));
            auto message = std::get<ir::Message>(transfer::move(decoded));
            if (message.replay)
                inventory.replay_shapes.emplace(message.replay->shape.value);
            for (auto part : transfer::Drain{std::exchange(message.parts, {})})
                if (std::holds_alternative<ir::ToolResult>(part))
                    for (auto ref : transfer::Drain{
                             std::get<ir::ToolResult>(transfer::move(part)).snapshot_refs})
                        inventory.rows.emplace_back(transfer::move(ref));
            auto explicit_refs = message.metadata.find("result_snapshots");
            if (explicit_refs == message.metadata.end())
                continue;
            if (!explicit_refs->is_array())
                return invalid("invalid cold recovery reference metadata");
            for (auto ref = (*explicit_refs).begin(); ref != (*explicit_refs).end(); ++ref)
                inventory.rows.emplace_back(std::exchange(*ref, {}));
        }
    }
    return inventory;
}
inline ir::Json raw_reference_rows(ReferenceInventory inventory) {
    auto refs = ir::Json::array();
    for (auto row = inventory.rows.begin(); row != inventory.rows.end(); ++row) {
        if (auto* original = std::get_if<ir::Json>(&*row))
            refs.push_back(std::exchange(*original, {}));
        else {
            auto ref = std::exchange(std::get<ir::SnapshotRef>(*row), {});
            refs.push_back({{"snapshot_id", std::exchange(ref.snapshot_id, {})},
                            {"path", std::exchange(ref.path, {})},
                            {"digest", std::exchange(ref.digest, {})},
                            {"size_bytes", ref.size_bytes},
                            {"origin_call_id", std::exchange(ref.origin_call_id, {})},
                            {"coverage", transfer::move(ref).coverage}});
        }
    }
    return refs;
}
// Explicit record export used by the standalone legacy comparison.
inline std::variant<ir::Json, TableOutcome> recovery_reference_facts(ir::Json records) {
    auto scanned = inspect_reference_inventory(transfer::move(records));
    if (std::holds_alternative<TableOutcome>(scanned))
        return std::get<TableOutcome>(transfer::move(scanned));
    auto inventory = std::get<ReferenceInventory>(transfer::move(scanned));
    auto count = inventory.count;
    auto shapes = std::exchange(inventory.replay_shapes, {});
    return ir::Json{{"count", count},
                    {"references", raw_reference_rows(transfer::move(inventory))},
                    {"replay_shapes", transfer::move(shapes)}};
}
struct RecoveryReferences {
    TableOutcome outcome;
    std::size_t count{};
    std::vector<std::string> replay_shapes{};
    std::vector<ir::SnapshotRef> references{};
    // Noncanonical historical metadata keeps its original explicit values.
    // The established legacy converter still decides their coercion/refusal.
    std::optional<std::string> legacy{};
    [[nodiscard]] TableOutcome collect(ReferenceInventory inventory, bool exact_physical) {
        count = inventory.count;
        replay_shapes.reserve(inventory.replay_shapes.size());
        for (auto shape = inventory.replay_shapes.begin(); shape != inventory.replay_shapes.end();
             ++shape)
            replay_shapes.emplace_back(*shape);
        std::map<std::string, std::size_t, std::less<>> positions;
        for (std::size_t i = 0; i < inventory.rows.size(); ++i) {
            auto reference = inventory.snapshot(i);
            if (std::holds_alternative<ir::Error>(reference)) {
                references.clear();
                legacy.emplace(raw_reference_rows(transfer::move(inventory)).dump());
                return {};
            }
            auto value = std::get<ir::SnapshotRef>(transfer::move(reference));
            auto [position, inserted] = positions.try_emplace(value.snapshot_id, references.size());
            if (inserted)
                references.push_back(transfer::move(value));
            else {
                auto* previous = &references[position->second];
                if (exact_physical &&
                    (previous->path != value.path || previous->digest != value.digest ||
                     previous->size_bytes != value.size_bytes))
                    return {TableCode::schema, "conflicting physical snapshot identity"};
                previous->path.assign(std::exchange(value.path, {}));
                previous->digest.assign(std::exchange(value.digest, {}));
                previous->size_bytes = value.size_bytes;
                previous->origin_call_id.assign(std::exchange(value.origin_call_id, {}));
                previous->coverage.assign(std::exchange(value.coverage, {}));
            }
        }
        return {};
    }
};
inline RecoveryReferences recovery_reference_receipt(ir::Json records, bool exact_physical) {
    auto scanned = inspect_reference_inventory(transfer::move(records));
    if (std::holds_alternative<TableOutcome>(scanned))
        return {std::get<TableOutcome>(transfer::move(scanned))};
    auto inventory = std::get<ReferenceInventory>(transfer::move(scanned));
    RecoveryReferences receipt;
    if (auto failure = receipt.collect(transfer::move(inventory), exact_physical); !failure)
        return {failure};
    return receipt;
}
inline RecoveryReferences recovery_reference_receipt(ir::Json records) {
    return recovery_reference_receipt(transfer::move(records), false);
}

inline Result decode(std::string_view payload, std::string repair_root) {
    auto parsed = ir::parse_json(payload);
    if (std::holds_alternative<ir::Error>(parsed))
        return invalid_ir(std::get<ir::Error>(transfer::move(parsed)));
    return decode_value(std::get<ir::Json>(transfer::move(parsed)), transfer::move(repair_root));
}

}
