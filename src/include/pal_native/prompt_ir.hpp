#pragma once
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "IR no-exceptions target compiled with exceptions enabled"
#endif
#include "transfer.hpp"
#include "pal_native/ir_ref.hpp"
#include "pal_native/tool_effect.hpp"
#include <nlohmann/json.hpp>
#include <lease/lease.hpp>
#include "storage/owner.hpp"
#include "variant_access.hpp"
#if defined(PAL_NATIVE_REQUIRE_LEASE_CHECKS) && !LSE_ACCESS_CHECKING
#error "Lease checking requested but the pinned header disabled it"
#endif
#include <type_traits>
#include <utility>
#include <cstdint>
#include <memory>
#include <cstring>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <span>
#include <set>
#include <array>
#include <algorithm>
#include <ranges>
#include <variant>
#include <vector>

namespace pal::native_v1::ir {
// Extension fields retain JSON order; the semantic IR itself is not a JSON
// tree. New provider shapes are open identities, not resident enum changes.
using Json = nlohmann::ordered_json;
enum class ErrorKind { syntax, limit, schema };
struct Error {
    ErrorKind kind;
    // Static, payload-free diagnostic; safe to report across a boundary.
    std::string_view diagnostic;
};
template <class T> using Result = std::variant<T, Error>;
using Status = std::optional<Error>; // empty only means a successful validation

struct ShapeId {
    std::string value;
};
enum class Role { system, developer, user, assistant, tool };
enum class State { in_progress, complete, incomplete };
enum class Scope { persistent, next_user_message };
enum class Region {
    unspecified,
    stable_system,
    settled_history,
    active_input,
    active_history,
    active_dynamic
};
enum class Thinking { off, minimal, low, medium, high, xhigh, max };
enum class ThinkingSelection { configured, lowest_supported };
enum class ReasoningContext { automatic, current_turn, all_turns };
struct Text {
    std::string text;
};
struct Image {
    std::string source;
    std::optional<std::string> media_type;
};
struct ArtifactRef {
    std::string artifact_id, kind, file_name, summary, status;
    std::vector<std::string> available_actions;
};
struct Reasoning {
    std::string text;
    bool redacted = false;
};
struct ToolCall {
    std::string call_id, name;
    Json arguments = Json::object();
    Status check_arguments() const;
};
struct SnapshotRef {
    std::string snapshot_id, path, digest;
    std::uint64_t size_bytes;
    std::string origin_call_id, coverage;
};
struct ToolResult {
    std::string call_id, name, content;
    bool ok = true;
    std::string status = "ok";
    std::optional<Json> structured, context_delivery;
    std::string replay_result_ref;
    std::vector<SnapshotRef> snapshot_refs;
    std::optional<Effect> effect;
};
// Authored extension boundary: fixed IR fields move as native values;
// only the two open object fields still require canonical JSON decoding.
struct AuthoredToolResult {
    ToolResult value;
    std::optional<std::string> structured_json, context_delivery_json;
};
using Part = std::variant<Text, Image, ArtifactRef, Reasoning, ToolCall, ToolResult>;
struct Replay {
    ShapeId shape;
    std::string endpoint_id, model_id;
    Json payload = Json::object();
    std::optional<Json> source_payload;
};
// An ordered model-strategy event is not a general metadata field.
// The binding and level are validated by the bound strategy.
struct EffortUpdate {
    std::string endpoint_id, model_id, wire_shape, effort, route_origin;
    friend bool operator==(EffortUpdate, EffortUpdate) = default;
};
struct EffortBindingIdentity {
    std::string endpoint_id, model_id, wire_shape, route_origin;
    friend bool operator==(EffortBindingIdentity, EffortBindingIdentity) = default;
};
struct MalformedEffortUpdate {
    // Old records sometimes contain a binding/pin without a level. It is
    // historical evidence, but cannot authorize a model configuration update.
    std::optional<EffortBindingIdentity> historical_binding;
    friend bool operator==(MalformedEffortUpdate, MalformedEffortUpdate) = default;
};
using EffortEvent = std::variant<std::monostate, EffortUpdate, MalformedEffortUpdate>;
inline Json effort_record(EffortUpdate const* update) {
    Json value = {{"endpoint_id", update->endpoint_id},
                  {"model_id", update->model_id},
                  {"wire_shape", update->wire_shape}};
    if (!update->route_origin.empty())
        Json(update->route_origin).swap(value["route_origin"]);
    Json(update->effort).swap(value["effort"]);
    return value;
}
enum class CacheBoundary { none, continuity_start };
enum class RecoveryReplay { none, preserve, malformed };
inline bool legacy_continuity_starts(Json const* value) noexcept {
    return (value->is_number() && *value == 0) || (value->is_boolean() && !value->get<bool>());
}
struct MessageModelControls {
    EffortEvent effort;
    CacheBoundary cache_boundary = CacheBoundary::none;
    RecoveryReplay recovery_replay = RecoveryReplay::none;
    [[nodiscard]] bool has_effort() const noexcept {
        return !std::holds_alternative<std::monostate>(effort);
    }
    friend bool operator==(MessageModelControls, MessageModelControls) = default;
};
// A normal conversation annotation has a typed string value. Old records
// containing non-string values keep their original representation for
// durable roundtrip, including the distinction between null and absent.
using ConversationAnnotation = std::variant<std::monostate, std::string, Json>;
struct InterjectionProvenance {
    std::string message_id;
    Json source_metadata;
    std::optional<std::string> conversation_text;
};
using InterjectionSources = std::variant<std::monostate, std::vector<InterjectionProvenance>, Json>;
// The archive reference is a local owner fact. Preserve unknown legacy
// fields verbatim, but give the only queried operation identity a type.
struct SummaryArchiveRecord {
    Json fields;
    ConversationAnnotation compact_op_id;
};
using SummaryArchiveReference = std::variant<std::monostate, SummaryArchiveRecord, Json>;
// The summary's model input is already in parts. These legacy document
// fields belong to the durable owner and are not provider grammar. Only
// the recognized summary kind has native authority; optional document
// values remain opaque to preserve old checkpoint spelling and precision.
enum class TextSummaryKind { pal, bunshin };
struct TextSummaryRecord {
    TextSummaryKind kind;
    Json document;
};
inline constexpr std::string_view text_summary_schema = "pal.compaction.continuity.v1";
inline bool text_summary_document_field(std::string_view key) noexcept {
    return key == "summary" || key == "continuity" || key == "memory_candidates" ||
           key == "compaction_diagnostics";
}
inline bool text_summary_field(std::string_view key) noexcept {
    return key == "schema" || key == "kind" || text_summary_document_field(key);
}
// Historical display provenance, never a source of instruction or tool
// authority. Non-string legacy spellings remain lossless archival values.
enum class PromptProvenanceField { skill_id, skill_title, provider, section, title };
struct PromptProvenanceAnnotation {
    PromptProvenanceField field;
    ConversationAnnotation value;
};
inline constexpr char const* prompt_provenance_key(PromptProvenanceField field) noexcept {
    switch (field) {
    case PromptProvenanceField::skill_id:
        return "skill_id";
    case PromptProvenanceField::skill_title:
        return "title";
    case PromptProvenanceField::provider:
        return "source_provider";
    case PromptProvenanceField::section:
        return "source_section";
    case PromptProvenanceField::title:
        return "source_title";
    }
    return nullptr;
}
struct PromptProvenanceRecord {
    // Most messages have no prompt provenance; allocate only when present.
    std::vector<PromptProvenanceAnnotation> fields;
    [[nodiscard]] bool present() const noexcept {
        return !fields.empty();
    }
};
struct ConversationRecord {
    ConversationAnnotation origin, timestamp, continuity_id;
    InterjectionSources sources;
    // Old channel providers could attach these values before ingress
    // normalized the envelope. They remain opaque archival data.
    std::optional<Json> legacy_sender, source_metadata, legacy_control;
    SummaryArchiveReference archive_reference;
    std::optional<TextSummaryRecord> text_summary;
    PromptProvenanceRecord prompt;
    [[nodiscard]] bool present() const noexcept {
        return origin.index() != 0 || timestamp.index() != 0 || continuity_id.index() != 0 ||
               sources.index() != 0 || legacy_sender || source_metadata || legacy_control ||
               archive_reference.index() != 0 || text_summary || prompt.present();
    }
};
inline ConversationAnnotation conversation_annotation(Json value) {
    if (value.is_string())
        return std::exchange(*value.get_ptr<std::string*>(), {});
    return value;
}
inline bool conversation_truthy(ConversationAnnotation const* annotation) noexcept {
    if (auto* value = std::get_if<std::string>(annotation))
        return !value->empty();
    auto* value = std::get_if<Json>(annotation);
    if (!value || value->is_null())
        return false;
    if (value->is_boolean())
        return value->get<bool>();
    if (value->is_number())
        return value->get<double>() != 0;
    return !value->empty();
}
inline void export_conversation_annotation(Json* fields, char const* key,
                                           ConversationAnnotation const* annotation) {
    if (auto* value = std::get_if<std::string>(annotation))
        Json(*value).swap((*fields)[key]);
    else if (auto* legacy = std::get_if<Json>(annotation))
        Json(*legacy).swap((*fields)[key]);
}
inline InterjectionSources import_interjection_sources(Json value) {
    // Noncanonical old values still belong to the record, but do not acquire
    // the typed provenance contract. Keep them byte-order preserving.
    if (!value.is_array())
        return value;
    for (auto item = value.cbegin(); item != value.cend(); ++item) {
        if (!item->is_object() || (item->size() != 2 && item->size() != 3))
            return value;
        auto field = item->begin();
        if (field.key() != "message_id" || !field->is_string())
            return value;
        ++field;
        if (field.key() != "metadata" || !field->is_object())
            return value;
        ++field;
        if (field != item->end() && (field.key() != "conversation_text" || !field->is_string()))
            return value;
    }
    std::vector<InterjectionProvenance> sources;
    sources.reserve(value.size());
    for (auto item = value.begin(); item != value.end(); ++item) {
        std::optional<std::string> text;
        if (auto found = item->find("conversation_text"); found != item->end())
            text.emplace(std::exchange(*found->get_ptr<std::string*>(), {}));
        sources.push_back({std::exchange(*(*item)["message_id"].get_ptr<std::string*>(), {}),
                           std::exchange((*item)["metadata"], {}), transfer::move(text)});
    }
    return sources;
}
inline void export_interjection_sources(Json* fields, InterjectionSources const* record) {
    if (auto* legacy = std::get_if<Json>(record))
        Json(*legacy).swap((*fields)["interjection_sources"]);
    else if (auto* sources = std::get_if<std::vector<InterjectionProvenance>>(record)) {
        auto values = Json::array();
        for (auto source = (*sources).cbegin(); source != (*sources).cend(); ++source) {
            Json item = {{"message_id", source->message_id}, {"metadata", source->source_metadata}};
            if (source->conversation_text)
                Json(*source->conversation_text).swap(item["conversation_text"]);
            values.push_back(transfer::move(item));
        }
        (*fields)["interjection_sources"].swap(values);
    }
}
inline SummaryArchiveReference import_summary_archive_reference(Json value) {
    if (!value.is_object())
        return value;
    ConversationAnnotation identity;
    if (auto found = value.find("compact_op_id"); found != value.end()) {
        transfer::install(&identity, conversation_annotation(std::exchange(*found, {})));
        value.erase(found);
    }
    return SummaryArchiveRecord{transfer::move(value), transfer::move(identity)};
}
inline void export_summary_archive_reference(Json* fields,
                                             SummaryArchiveReference const* reference) {
    if (auto* legacy = std::get_if<Json>(reference))
        Json(*legacy).swap((*fields)["conversation_history"]);
    else if (auto* record = std::get_if<SummaryArchiveRecord>(reference)) {
        auto value = record->fields;
        export_conversation_annotation(&value, "compact_op_id", &record->compact_op_id);
        (*fields)["conversation_history"].swap(value);
    }
}
inline void export_conversation_record(Json* fields, ConversationRecord const* record) {
    export_conversation_annotation(fields, "conversation_origin", &record->origin);
    export_conversation_annotation(fields, "conversation_timestamp", &record->timestamp);
    export_conversation_annotation(fields, "continuity_id", &record->continuity_id);
    export_interjection_sources(fields, &record->sources);
    if (record->legacy_sender)
        Json(*record->legacy_sender).swap((*fields)["from_user_id"]);
    if (record->source_metadata)
        Json(*record->source_metadata).swap((*fields)["source_metadata"]);
    if (record->legacy_control)
        Json(*record->legacy_control).swap((*fields)["control_payload"]);
    export_summary_archive_reference(fields, &record->archive_reference);
    for (auto annotation = record->prompt.fields.cbegin();
         annotation != record->prompt.fields.cend(); ++annotation)
        if (auto key = prompt_provenance_key(annotation->field))
            export_conversation_annotation(fields, key, &annotation->value);
    if (record->text_summary) {
        Json(text_summary_schema).swap((*fields)["schema"]);
        Json(record->text_summary->kind == TextSummaryKind::pal ? "pal" : "bunshin")
            .swap((*fields)["kind"]);
        for (auto it = record->text_summary->document.begin();
             it != record->text_summary->document.end(); ++it)
            Json(*it).swap((*fields)[it.key()]);
    }
}
// Provider commitment is local settlement evidence, not provider input.
enum class AssistantItemKind { message, reasoning, tool_call, unknown };
struct ProviderItemReceipt {
    std::string item_id;
    AssistantItemKind kind;
};
using ProviderItemReceipts = std::vector<ProviderItemReceipt>;
// Empty is distinct from absent (legacy interrupted-response repair uses
// that distinction). Noncanonical old values retain their exact spelling
// without acquiring typed settlement authority.
using ProviderCommitRecord = std::variant<std::monostate, ProviderItemReceipts, Json>;
inline std::string_view receipt_kind(AssistantItemKind kind) noexcept {
    switch (kind) {
    case AssistantItemKind::message:
        return "message";
    case AssistantItemKind::reasoning:
        return "reasoning";
    case AssistantItemKind::tool_call:
        return "tool_call";
    case AssistantItemKind::unknown:
        return "unknown";
    }
    return {};
}
inline Json export_provider_commitments(ProviderCommitRecord const* record) {
    if (auto* raw = std::get_if<Json>(record))
        return *raw;
    auto rows = Json::array();
    if (auto* items = std::get_if<ProviderItemReceipts>(record))
        for (auto item = (*items).cbegin(); item != (*items).cend(); ++item)
            rows.push_back({{"item_id", item->item_id}, {"item_kind", receipt_kind(item->kind)}});
    return rows;
}
// Context provenance is a sparse typed History owner record. Old
// noncanonical spellings are retained as opaque evidence, not authority.
enum class ContextField {
    authored,
    scope_turn,
    key,
    kind,
    history_fact,
    source_call,
    source_name,
    source_revision,
    withdrawn,
    title,
    action,
    event_id,
    replaces_revision,
    checklist_active,
    remaining,
    remaining_count
};
enum class ContextAuthor { absent, yes, no, malformed };
struct ContextProjectionFacts {
    ContextAuthor author;
    bool scope_empty, tool_context, invalid;
};
using ContextValue = std::variant<bool, std::string, std::uint64_t, std::vector<std::string>, Json>;
struct ContextEntry {
    ContextField field;
    ContextValue value;
};
inline constexpr char const* context_field_key(ContextField field) noexcept {
    switch (field) {
    case ContextField::authored:
        return "pal_authored";
    case ContextField::scope_turn:
        return "scope_turn_id";
    case ContextField::key:
        return "context_key";
    case ContextField::kind:
        return "context_kind";
    case ContextField::history_fact:
        return "history_fact";
    case ContextField::source_call:
        return "source_tool_call_id";
    case ContextField::source_name:
        return "source_tool_name";
    case ContextField::source_revision:
        return "source_revision";
    case ContextField::withdrawn:
        return "withdrawn";
    case ContextField::title:
        return "context_title";
    case ContextField::action:
        return "context_action";
    case ContextField::event_id:
        return "event_id";
    case ContextField::replaces_revision:
        return "replaces_revision";
    case ContextField::checklist_active:
        return "checklist_active";
    case ContextField::remaining:
        return "remaining";
    case ContextField::remaining_count:
        return "remaining_count";
    }
    return nullptr;
}
inline constexpr std::array context_fields{ContextField::authored,
                                           ContextField::scope_turn,
                                           ContextField::key,
                                           ContextField::kind,
                                           ContextField::history_fact,
                                           ContextField::source_call,
                                           ContextField::source_name,
                                           ContextField::source_revision,
                                           ContextField::withdrawn,
                                           ContextField::title,
                                           ContextField::action,
                                           ContextField::event_id,
                                           ContextField::replaces_revision,
                                           ContextField::checklist_active,
                                           ContextField::remaining,
                                           ContextField::remaining_count};
inline constexpr bool context_detail(ContextField field) noexcept {
    return field >= ContextField::source_revision;
}
inline constexpr bool context_boolean(ContextField field) noexcept {
    return field == ContextField::authored || field == ContextField::withdrawn ||
           field == ContextField::checklist_active;
}
inline constexpr bool context_number(ContextField field) noexcept {
    return field == ContextField::source_revision || field == ContextField::replaces_revision ||
           field == ContextField::remaining_count;
}
inline constexpr bool context_list(ContextField field) noexcept {
    return field == ContextField::remaining;
}
inline ContextValue import_context_value(ContextField field, Json raw) {
    if (context_boolean(field)) {
        if (raw.is_boolean())
            return raw.get<bool>();
    } else if (context_number(field)) {
        if (raw.is_number_unsigned())
            return raw.get<std::uint64_t>();
        if (raw.is_number_integer() && raw.get<std::int64_t>() >= 0)
            return static_cast<std::uint64_t>(raw.get<std::int64_t>());
    } else if (context_list(field)) {
        if (raw.is_array() && std::ranges::all_of(raw, &Json::is_string)) {
            std::vector<std::string> values;
            values.reserve(raw.size());
            for (auto value = raw.begin(); value != raw.end(); ++value)
                values.push_back(std::exchange(*value->get_ptr<std::string*>(), {}));
            return values;
        }
    } else if (raw.is_string()) {
        return std::exchange(*raw.get_ptr<std::string*>(), {});
    }
    return raw;
}
struct ContextIdentityRecord {
    std::vector<ContextEntry> fields;
    [[nodiscard]] auto find(ContextField field) const noexcept {
        return std::ranges::find(fields, field, &ContextEntry::field);
    }
    [[nodiscard]] bool contains(ContextField field) const noexcept {
        return find(field) != fields.end();
    }
    [[nodiscard]] ContextAuthor author() const noexcept {
        auto entry = find(ContextField::authored);
        if (entry == fields.end())
            return ContextAuthor::absent;
        if (auto* flag = std::get_if<bool>(&entry->value))
            return *flag ? ContextAuthor::yes : ContextAuthor::no;
        return ContextAuthor::malformed;
    }
    // Scoped synchronous use only; MessageView exposes owning facts below.
    [[nodiscard]] std::optional<std::string_view> text(ContextField field) const noexcept {
        auto entry = find(field);
        if (entry != fields.end())
            if (auto* text = std::get_if<std::string>(&entry->value))
                return *text;
        return {};
    }
    [[nodiscard]] std::optional<std::uint64_t> number(ContextField field) const noexcept {
        auto entry = find(field);
        if (entry != fields.end())
            if (auto* number = std::get_if<std::uint64_t>(&entry->value))
                return *number;
        return {};
    }
    [[nodiscard]] std::optional<std::vector<std::string>> strings(ContextField field) const {
        auto entry = find(field);
        if (entry != fields.end())
            if (auto* list = std::get_if<std::vector<std::string>>(&entry->value))
                return *list;
        return {};
    }
    [[nodiscard]] bool truthy(ContextField field) const noexcept {
        auto entry = find(field);
        if (entry == fields.end())
            return false;
        if (auto* flag = std::get_if<bool>(&entry->value))
            return *flag;
        if (auto* text = std::get_if<std::string>(&entry->value))
            return !text->empty();
        if (auto* number = std::get_if<std::uint64_t>(&entry->value))
            return *number != 0;
        if (auto* list = std::get_if<std::vector<std::string>>(&entry->value))
            return !list->empty();
        auto* raw = std::get_if<Json>(&entry->value);
        if (!raw || raw->is_null())
            return false;
        if (raw->is_boolean())
            return raw->get<bool>();
        if (raw->is_number())
            return raw->get<double>() != 0;
        if (raw->is_string())
            return !raw->get_ptr<std::string const*>()->empty();
        return !raw->empty();
    }
};
inline void export_context_identity(Json* out, ContextIdentityRecord const* context) {
    for (auto entry = context->fields.cbegin(); entry != context->fields.cend(); ++entry)
        if (auto key = context_field_key(entry->field))
            transfer::inspect(&entry->value,
                              [out, key](auto const* value) { Json(*value).swap((*out)[key]); });
}
// Diagnostics and noncanonical old record spelling are not wire authority.
struct MessageOwnerRecord {
    std::optional<Json> provider_diagnostics;
    std::optional<Json> legacy_effort_record;
    std::optional<Json> legacy_continuity_record;
    ConversationRecord conversation;
    ContextIdentityRecord context;
    std::optional<ContextProjectionFacts> context_projection;
    ProviderCommitRecord committed_items;
    std::optional<Json> legacy_recovery_replay;
    // Adaptation is evidence of the response hook, not provider wire input.
    std::variant<std::monostate, bool, Json> protocol_adaptation;
    [[nodiscard]] bool protocol_adapted() const noexcept {
        auto* value = std::get_if<bool>(&protocol_adaptation);
        return value && *value;
    }
};
struct Message {
    Role role = Role::user;
    std::vector<Part> parts;
    std::string message_id{};
    State state = State::complete;
    std::string semantic_kind{};
    Region prompt_region = Region::unspecified;
    std::optional<Replay> replay{};
    Json metadata = Json::object();
    Scope instruction_scope = Scope::persistent;
    MessageOwnerRecord owner{};
    MessageModelControls controls{};
    [[nodiscard]] Status import_conversation_record();

  private:
    friend class MetadataView;
    friend class NativeValues;
    friend Result<Message> decode_message(Json);
    Status import_record();
    friend struct MessageView;
    template <class F, class... A> auto query_fields(F fn, A... args) const {
        return fn(&metadata, transfer::move(args)...);
    }
    template <class F> auto query_replay(F fn) const {
        return fn(&replay);
    }
    template <class F, class R> R query_effort(F fn, R fallback) const {
        if (auto* update = std::get_if<EffortUpdate>(&controls.effort))
            return fn(update);
        return fallback;
    }
    template <class Check> bool check_effort(Check check) const {
        return !owner.legacy_effort_record || check(&controls.effort, &*owner.legacy_effort_record);
    }
    bool tool_context() const noexcept;
    [[nodiscard]] bool valid_model_controls() const noexcept;
    [[nodiscard]] ContextAuthor context_author() const noexcept;
    [[nodiscard]] bool context_scope_empty() const noexcept;
    [[nodiscard]] bool valid_owner_context() const noexcept;
    [[nodiscard]] bool has_invalid_context_identity() const noexcept;
    [[nodiscard]] bool valid_owner_replay_controls() const noexcept;
    [[nodiscard]] RecoveryReplay recovery_replay() const noexcept;
    [[nodiscard]] bool continuity_start() const noexcept;
    [[nodiscard]] bool has_effort_update() const noexcept;
    [[nodiscard]] bool malformed_effort_update() const noexcept;
    [[nodiscard]] bool valid_legacy_continuity_spelling() const noexcept;
    [[nodiscard]] bool valid_owner_diagnostics() const noexcept;
    [[nodiscard]] bool valid_owner_prompt_provenance() const noexcept;
    [[nodiscard]] bool valid_owner_summary() const noexcept;
    Json effort_identity() const;
    bool valid_owner_commitments() const;
    Json legacy_fields(Json fields) const;
};
enum class SemanticLocal { none, text_summary, native_window, generated_closure };
inline SemanticLocal semantic_local_kind(Message const* message) noexcept {
    // L1 settlement synthesizes an ordinary assistant text message after a
    // closed tool exchange. The author flag belongs only to that owner.
    if (message->role == Role::assistant && message->semantic_kind == "runtime_generated_closure" &&
        !message->replay && message->parts.size() == 1 &&
        std::holds_alternative<Text>(message->parts.front())) {
        if (message->owner.context.author() == ContextAuthor::yes)
            return SemanticLocal::generated_closure;
    }
    if (message->role != Role::assistant || message->semantic_kind != "runtime_context_summary")
        return SemanticLocal::none;
    if (message->replay)
        return message->replay->payload.contains("_pal_compaction") ? SemanticLocal::native_window
                                                                    : SemanticLocal::none;
    if (message->owner.conversation.text_summary)
        return SemanticLocal::text_summary;
    auto schema = message->metadata.find("schema"), kind = message->metadata.find("kind");
    if (schema == message->metadata.end() || !schema->is_string() ||
        *schema != text_summary_schema || kind == message->metadata.end() || !kind->is_string() ||
        (*kind != "pal" && *kind != "bunshin"))
        return SemanticLocal::none;
    return SemanticLocal::text_summary;
}
inline bool prompt_provenance_kind(std::string_view kind) noexcept {
    return kind == "runtime_context_skill" || kind == "pal_prompt_context" || kind == "reference";
}
inline Status import_context_identity(Message* message) {
    auto* context = &message->owner.context;
    for (auto field : context_fields) {
        // Revision and Checklist detail keys are scoped to actual prompt context.
        // The same generic names on arbitrary plugin/ordinary records stay opaque.
        if (context_detail(field) && message->semantic_kind != "pal_prompt_context")
            continue;
        auto found = message->metadata.find(context_field_key(field));
        if (found == message->metadata.end())
            continue;
        if (context->contains(field))
            return Error{ErrorKind::schema, "duplicate context identity record"};
        auto raw = std::exchange(*found, {});
        message->metadata.erase(found);
        context->fields.push_back({field, import_context_value(field, transfer::move(raw))});
    }
    std::ranges::sort(context->fields, {}, &ContextEntry::field);
    return {};
}
// The legacy metadata map is the input of this converter only.
inline Status Message::import_conversation_record() {
    auto* message = this;
    if (auto error = import_context_identity(message))
        return error;
    auto import = [message](char const* key, ConversationAnnotation* destination) -> Status {
        auto found = message->metadata.find(key);
        if (found == message->metadata.end())
            return {};
        if (destination->index() != 0)
            return Error{ErrorKind::schema, "duplicate conversation record"};
        transfer::install(destination, conversation_annotation(std::exchange(*found, {})));
        message->metadata.erase(found);
        return {};
    };
    if (auto error = import("conversation_origin", &message->owner.conversation.origin))
        return error;
    if (auto error = import("conversation_timestamp", &message->owner.conversation.timestamp))
        return error;
    if (auto error = import("continuity_id", &message->owner.conversation.continuity_id))
        return error;
    auto* prompt = &message->owner.conversation.prompt.fields;
    auto import_prompt = [message, prompt](PromptProvenanceField field) -> Status {
        auto found = message->metadata.find(prompt_provenance_key(field));
        if (found == message->metadata.end())
            return {};
        if (std::ranges::find(*prompt, field, &PromptProvenanceAnnotation::field) != prompt->end())
            return Error{ErrorKind::schema, "duplicate prompt provenance record"};
        prompt->push_back({field, conversation_annotation(std::exchange(*found, {}))});
        message->metadata.erase(found);
        return {};
    };
    if (message->semantic_kind == "runtime_context_skill") {
        if (auto error = import_prompt(PromptProvenanceField::skill_id))
            return error;
        if (auto error = import_prompt(PromptProvenanceField::skill_title))
            return error;
    }
    if (prompt_provenance_kind(message->semantic_kind)) {
        if (auto error = import_prompt(PromptProvenanceField::provider))
            return error;
        if (auto error = import_prompt(PromptProvenanceField::section))
            return error;
        if (auto error = import_prompt(PromptProvenanceField::title))
            return error;
    }
    std::ranges::sort(*prompt, {}, &PromptProvenanceAnnotation::field);
    auto import_legacy = [message](char const* key, std::optional<Json>* destination) -> Status {
        auto found = message->metadata.find(key);
        if (found == message->metadata.end())
            return {};
        if (*destination)
            return Error{ErrorKind::schema, "duplicate legacy channel record"};
        destination->emplace(std::exchange(*found, {}));
        message->metadata.erase(found);
        return {};
    };
    if (auto error = import_legacy("from_user_id", &message->owner.conversation.legacy_sender))
        return error;
    if (auto error = import_legacy("source_metadata", &message->owner.conversation.source_metadata))
        return error;
    if (auto error = import_legacy("control_payload", &message->owner.conversation.legacy_control))
        return error;
    auto kind = semantic_local_kind(message);
    if (message->owner.conversation.text_summary) {
        for (auto it = message->metadata.begin(); it != message->metadata.end(); ++it)
            if (text_summary_field(it.key()))
                return Error{ErrorKind::schema, "duplicate text summary record"};
    } else if (kind == SemanticLocal::text_summary) {
        TextSummaryRecord record{message->metadata.at("kind") == "pal" ? TextSummaryKind::pal
                                                                       : TextSummaryKind::bunshin,
                                 Json::object()};
        for (auto it = message->metadata.begin(); it != message->metadata.end(); ++it)
            if (text_summary_document_field(it.key()))
                record.document[it.key()].swap(*it);
        for (auto it = record.document.cbegin(); it != record.document.cend(); ++it)
            message->metadata.erase(it.key());
        message->metadata.erase("schema");
        message->metadata.erase("kind");
        message->owner.conversation.text_summary.emplace(transfer::move(record));
    }
    if (kind == SemanticLocal::text_summary || kind == SemanticLocal::native_window) {
        if (auto found = message->metadata.find("conversation_history");
            found != message->metadata.end()) {
            if (message->owner.conversation.archive_reference.index() != 0)
                return Error{ErrorKind::schema, "duplicate conversation archive reference"};
            transfer::install(&message->owner.conversation.archive_reference,
                              import_summary_archive_reference(std::exchange(*found, {})));
            message->metadata.erase(found);
        }
    }
    if (auto found = message->metadata.find("interjection_sources");
        found != message->metadata.end()) {
        if (message->owner.conversation.sources.index() != 0)
            return Error{ErrorKind::schema, "duplicate interjection provenance"};
        transfer::install(&message->owner.conversation.sources,
                          import_interjection_sources(std::exchange(*found, {})));
        message->metadata.erase(found);
    }
    return {};
}
enum class MetadataSelection { all, model };
inline bool history_local_field(std::string_view key) noexcept {
    return key == "conversation_origin" || key == "conversation_timestamp" ||
           key == "result_snapshots" || key == "continuity_part_index" || key == "continuity_id" ||
           key == "interjection_sources" || key == "from_user_id" || key == "source_metadata" ||
           key == "control_payload"; // historical channel ingress fields; never provider data
}
// Authored context metadata controls local visibility, never provider grammar.
inline ContextAuthor context_author(Message const* message) noexcept {
    return message->owner.context_projection ? message->owner.context_projection->author
                                             : message->owner.context.author();
}
inline bool context_scope_empty(Message const* message) noexcept {
    if (message->owner.context_projection)
        return message->owner.context_projection->scope_empty;
    auto scope = message->owner.context.text(ContextField::scope_turn);
    return scope && scope->empty();
}
inline bool authored_prompt_context(Message const* message) noexcept {
    return (message->role == Role::user || message->role == Role::developer) &&
           message->semantic_kind == "pal_prompt_context" &&
           context_author(message) == ContextAuthor::yes;
}
// Tool-authored user contexts carry arbitrary plugin satellites. Their
// exact call-derived identity separates them from provider control fields.
// This is historical provenance only, not tool or file-access authority.
inline bool authored_tool_context(Message const* message) noexcept {
    if (message->owner.context_projection)
        return message->owner.context_projection->tool_context;
    if (message->role != Role::user || message->replay)
        return false;
    auto const* context = &message->owner.context;
    if (message->semantic_kind != "reference" &&
        (message->semantic_kind != "runtime_context_skill" ||
         context->author() != ContextAuthor::yes))
        return false;
    auto call = context->text(ContextField::source_call),
         name = context->text(ContextField::source_name);
    if (!call || !name || call->empty() || name->empty())
        return false;
    auto source = *call;
    auto identity = std::string_view(message->message_id);
    constexpr std::string_view prefix = "tool-context:";
    if (!identity.starts_with(prefix))
        return false;
    identity.remove_prefix(prefix.size());
    if (!identity.starts_with(source))
        return false;
    identity.remove_prefix(source.size());
    if (!identity.starts_with(':'))
        return false;
    identity.remove_prefix(1);
    if (identity.empty())
        return false;
    for (auto c : identity)
        if (c < '0' || c > '9')
            return false;
    return true;
}
// Generic owner annotations are never protocol authority. The model
// projection carries only the dedicated typed strategy controls.
inline bool invalid_model_context(Message const* message) noexcept {
    if (message->owner.context_projection)
        return message->owner.context_projection->invalid;
    if ((message->semantic_kind == "reference" ||
         message->semantic_kind == "runtime_context_skill") &&
        (message->owner.context.contains(ContextField::source_call) ||
         message->owner.context.contains(ContextField::source_name)))
        return !authored_tool_context(message);
    if (message->semantic_kind == "runtime_generated_closure") {
        auto author = message->owner.context.author();
        return message->role != Role::assistant || message->replay || message->parts.size() != 1 ||
               !std::holds_alternative<Text>(message->parts[0]) ||
               (author != ContextAuthor::absent && author != ContextAuthor::yes);
    }
    return message->semantic_kind == "runtime_context_artifact" &&
           (message->role != Role::user || message->replay);
}
// A detached model-value copy carries only the derived admission/cache
// facts; it cannot accidentally export the original local context record.
inline MessageOwnerRecord projected_context_owner(Message const* message) {
    MessageOwnerRecord out;
    if (message->owner.context_projection)
        out.context_projection.emplace(*message->owner.context_projection);
    else if (!message->owner.context.fields.empty())
        out.context_projection.emplace(
            ContextProjectionFacts{context_author(message), context_scope_empty(message),
                                   authored_tool_context(message), invalid_model_context(message)});
    return out;
}
inline bool Message::tool_context() const noexcept {
    return authored_tool_context(this);
}
inline bool Message::valid_model_controls() const noexcept {
    return !this->controls.effort.valueless_by_exception() &&
           (this->controls.cache_boundary == CacheBoundary::none ||
            this->controls.cache_boundary == CacheBoundary::continuity_start) &&
           (this->controls.recovery_replay == RecoveryReplay::none ||
            this->controls.recovery_replay == RecoveryReplay::preserve ||
            this->controls.recovery_replay == RecoveryReplay::malformed);
}
inline ContextAuthor Message::context_author() const noexcept {
    return ir::context_author(this);
}
inline bool Message::context_scope_empty() const noexcept {
    return ir::context_scope_empty(this);
}
inline bool Message::valid_owner_context() const noexcept {
    if (this->owner.context_projection &&
        (!this->owner.context.fields.empty() ||
         std::any_of(context_fields.begin(), context_fields.end(), [this](auto field) {
             return (!context_detail(field) || this->semantic_kind == "pal_prompt_context") &&
                    this->metadata.contains(context_field_key(field));
         })))
        return false;
    std::set<ContextField> seen;
    for (auto entry = owner.context.fields.cbegin(); entry != this->owner.context.fields.cend();
         ++entry) {
        auto key = context_field_key(entry->field);
        if (!key || !seen.insert(entry->field).second || this->metadata.contains(key) ||
            entry->value.valueless_by_exception())
            return false;
        if (context_detail(entry->field) && this->semantic_kind != "pal_prompt_context")
            return false;
        if (!std::holds_alternative<Json>(entry->value)) {
            if (context_boolean(entry->field) != std::holds_alternative<bool>(entry->value) ||
                context_number(entry->field) !=
                    std::holds_alternative<std::uint64_t>(entry->value) ||
                context_list(entry->field) !=
                    std::holds_alternative<std::vector<std::string>>(entry->value))
                return false;
        }
    }
    return true;
}
inline bool Message::has_invalid_context_identity() const noexcept {
    return invalid_model_context(this);
}
inline bool Message::valid_owner_replay_controls() const noexcept {
    if (this->owner.legacy_recovery_replay &&
        (this->controls.recovery_replay != RecoveryReplay::malformed ||
         *this->owner.legacy_recovery_replay == true))
        return false;
    if (this->controls.recovery_replay != RecoveryReplay::none &&
        this->metadata.contains("preserve_replay_for_output_recovery"))
        return false;
    if (!std::holds_alternative<std::monostate>(this->owner.protocol_adaptation) &&
        (this->role != Role::assistant ||
         this->metadata.contains("protocol_tool_inventory_adapted")))
        return false;
    return !this->owner.protocol_adaptation.valueless_by_exception();
}
inline RecoveryReplay Message::recovery_replay() const noexcept {
    return this->controls.recovery_replay;
}
inline bool Message::continuity_start() const noexcept {
    return this->controls.cache_boundary == CacheBoundary::continuity_start;
}
inline bool Message::has_effort_update() const noexcept {
    return this->controls.has_effort();
}
inline bool Message::malformed_effort_update() const noexcept {
    return std::holds_alternative<MalformedEffortUpdate>(this->controls.effort);
}
inline bool Message::valid_legacy_continuity_spelling() const noexcept {
    return !this->owner.legacy_continuity_record ||
           (legacy_continuity_starts(&*this->owner.legacy_continuity_record) ==
            (this->controls.cache_boundary == CacheBoundary::continuity_start));
}
inline bool Message::valid_owner_diagnostics() const noexcept {
    return !this->owner.provider_diagnostics ||
           (this->role == Role::assistant && this->owner.provider_diagnostics->is_object() &&
            !this->metadata.contains("provider_response_metadata"));
}
inline bool Message::valid_owner_prompt_provenance() const noexcept {
    std::optional<PromptProvenanceField> prior;
    for (auto entry = this->owner.conversation.prompt.fields.cbegin();
         entry != this->owner.conversation.prompt.fields.cend(); ++entry) {
        auto key = prompt_provenance_key(entry->field);
        if (!key || entry->value.index() == 0 || (prior && entry->field <= *prior) ||
            this->metadata.contains(key))
            return false;
        bool skill = entry->field == PromptProvenanceField::skill_id ||
                     entry->field == PromptProvenanceField::skill_title;
        if (skill ? this->semantic_kind != "runtime_context_skill"
                  : !prompt_provenance_kind(this->semantic_kind))
            return false;
        prior.emplace(entry->field);
    }
    return true;
}
inline bool Message::valid_owner_summary() const noexcept {
    auto const* record = &this->owner.conversation.text_summary;
    if (!*record)
        return true;
    if (this->role != Role::assistant || this->semantic_kind != "runtime_context_summary" ||
        this->replay || !(*record)->document.is_object() ||
        ((*record)->kind != TextSummaryKind::pal && (*record)->kind != TextSummaryKind::bunshin))
        return false;
    for (auto it = (*record)->document.begin(); it != (*record)->document.end(); ++it)
        if (!text_summary_document_field(it.key()))
            return false;
    for (auto it = this->metadata.begin(); it != this->metadata.end(); ++it)
        if (text_summary_field(it.key()))
            return false;
    return true;
}
inline Json Message::effort_identity() const {
    if (auto* update = std::get_if<EffortUpdate>(&this->controls.effort))
        return effort_record(update);
    if (auto* malformed = std::get_if<MalformedEffortUpdate>(&this->controls.effort)) {

        if (malformed->historical_binding) {
            auto const* binding = &*malformed->historical_binding;
            Json invalid = {{"endpoint_id", binding->endpoint_id},
                            {"model_id", binding->model_id},
                            {"wire_shape", binding->wire_shape}};
            if (!binding->route_origin.empty())
                Json(binding->route_origin).swap(invalid["route_origin"]);
            return invalid;
        }
        return Json::object(); // still no valid level
    }
    return nullptr;
}
inline bool Message::valid_owner_commitments() const {
    if (auto* items = std::get_if<ProviderItemReceipts>(&this->owner.committed_items)) {
        if (this->role != Role::assistant || this->metadata.contains("committed_items"))
            return false;
        std::set<std::string_view> ids;
        for (auto item = (*items).cbegin(); item != (*items).cend(); ++item)
            if (item->item_id.empty() || receipt_kind(item->kind).empty() ||
                !ids.insert(item->item_id).second)
                return false;
    }
    return !this->owner.committed_items.valueless_by_exception();
}
inline Json Message::legacy_fields(Json fields) const {
    export_conversation_record(&fields, &this->owner.conversation);
    export_context_identity(&fields, &this->owner.context);
    if (this->owner.legacy_recovery_replay)
        Json(*this->owner.legacy_recovery_replay)
            .swap(fields["preserve_replay_for_output_recovery"]);
    if (auto* adapted = std::get_if<bool>(&this->owner.protocol_adaptation))
        Json(*adapted).swap(fields["protocol_tool_inventory_adapted"]);
    else if (auto* raw = std::get_if<Json>(&this->owner.protocol_adaptation))
        Json(*raw).swap(fields["protocol_tool_inventory_adapted"]);
    if (!std::holds_alternative<std::monostate>(this->owner.committed_items))
        Json(export_provider_commitments(&this->owner.committed_items))
            .swap(fields["committed_items"]);
    if (this->owner.provider_diagnostics)
        Json(*this->owner.provider_diagnostics).swap(fields["provider_response_metadata"]);
    if (this->owner.legacy_effort_record)
        Json(*this->owner.legacy_effort_record).swap(fields["pal_effort_update"]);
    if (this->owner.legacy_continuity_record)
        Json(*this->owner.legacy_continuity_record).swap(fields["continuity_part_index"]);
    return fields;
}
// A sealed batch owns its bytes and exactly one cross-owner read lineage.
// The shared lifetime pin is independent of Lease's access authority.
class MessageBatch {
  public:
    using Values = std::vector<Message>;
    using Read = lease::access::shared_access<Values const, lease::access::shared>;

  private:
    struct Seal {
        Values const values;
        Read const authority;
        explicit Seal(Values input)
            : values(transfer::move(input)),
              authority(lease::access::make_ro<lease::access::shared>(values)) {}
    };
    Ref<Seal> seal_;
    explicit MessageBatch(Values values) : seal_(std::in_place, transfer::move(values)) {}
    friend class NativeValues;
    friend class MessageRange;
    // The caller is a pinned range holding the same authority. This local
    // standard iterator representation cannot outlive that range.
    std::span<Message const> span(std::size_t first, std::size_t count) const noexcept {
        if (!seal_)
            return {};
        return std::span<Message const>(*get()).subspan(first, count);
    }

  public:
    class Identity {
        Ref<Seal>::Identity owner_;
        explicit Identity(Ref<Seal>::Identity owner) noexcept : owner_(transfer::move(owner)) {}
        friend class MessageBatch;

      public:
        [[nodiscard]] bool matches(MessageBatch batch) const noexcept {
            return owner_.matches(transfer::move(batch).seal_);
        }
        [[nodiscard]] bool expired() const noexcept {
            return owner_.expired();
        }
    };
    MessageBatch() noexcept = default;
    [[nodiscard]] Identity identity() const noexcept {
        return Identity(seal_.identity());
    }
    explicit operator bool() const noexcept {
        return bool(seal_);
    }
    // Existing local immutable STL views, retained for migration callers.
    Values const* get() const noexcept {
        return seal_ ? &seal_->values : nullptr;
    }
    Values const* operator->() const noexcept {
        return get();
    }
    template <class F> auto read(F fn) const {
        using R = std::invoke_result_t<F, Values const&>;
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R>);
        return seal_->authority.read(transfer::move(fn));
    }
    bool operator==(MessageBatch other) const noexcept {
        return seal_ == other.seal_;
    }
};
// Immutable field projection. Sealed sources retain the actual owner and
// read through its one established lineage; a local unsealed message
// owns a scoped read Lease. No JSON reference is stored or exported.
class MetadataView {
    using JsonRead = lease::access::shared_access<Json const>;
    using LocalRead = lease::access::shared_access<Message const>;
    struct BatchSource {
        MessageBatch batch;
        std::size_t index;
    };
    using Source = std::variant<JsonRead, LocalRead, BatchSource>;
    Source source_;
    MetadataSelection selection_;
    bool tool_context_ = false;
    friend struct MessageView;
    bool visible(std::string_view) const noexcept {
        return selection_ == MetadataSelection::all;
    }
    template <class F, class... Args> auto read_message(F fn, Args... args) const {
        using R = std::invoke_result_t<F, Message const*, Args...>;
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R>);
        if (auto* local = std::get_if<LocalRead>(&source_))
            return fn(*local, transfer::move(args)...);
        if (auto* sealed = std::get_if<BatchSource>(&source_))
            return fn(&(*sealed->batch.get())[sealed->index], transfer::move(args)...);
        std::terminate(); // a standalone JSON projection has no enclosing message
    }
    template <class F, class... Args> auto read_fields(F fn, Args... args) const {
        using R = std::invoke_result_t<F, Json const*, Args...>;
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R>);
        if (auto* json = std::get_if<JsonRead>(&source_))
            return fn(*json, transfer::move(args)...);
        return read_message(
            [](auto m, F visitor, Args... fields_args) -> R {
                return m->query_fields(transfer::move(visitor), transfer::move(fields_args)...);
            },
            transfer::move(fn), transfer::move(args)...);
    }
    void classify() noexcept {
        read_message([this](auto message) { tool_context_ = message->tool_context(); });
    }

  public:
    MetadataView(JsonRead fields, MetadataSelection selection) noexcept
        : source_(transfer::move(fields)), selection_(selection) {}
    MetadataView(LocalRead message, MetadataSelection selection) noexcept
        : source_(transfer::move(message)), selection_(selection) {
        classify();
    }

  private:
    MetadataView(MessageBatch batch, std::size_t index, MetadataSelection selection) noexcept
        : source_(BatchSource{transfer::move(batch), index}), selection_(selection) {
        classify();
    }

  public:
    bool is_object() const noexcept {
        return read_fields([](auto fields) { return fields->is_object(); });
    }
    bool tool_context() const noexcept {
        return tool_context_;
    }
    std::size_t size() const {
        if (selection_ != MetadataSelection::all)
            return 0;
        return read_fields([](auto fields) { return fields->size(); });
    }
    [[nodiscard]] bool contains(std::string_view key) const {
        return visible(key) && read_fields([key](auto fields) { return fields->contains(key); });
    }
    [[nodiscard]] bool same_visible_field(MetadataView other, std::string_view key) const {
        if (!visible(key) || !other.visible(key))
            return false;
        return read_fields([key, other = transfer::move(other)](auto fields) {
            auto a = fields->find(key);
            if (a == fields->end())
                return false;
            return other.read_fields([key, address = std::addressof(*a)](auto right) {
                auto b = right->find(key);
                return b != right->end() && address == std::addressof(*b);
            });
        });
    }
    template <class R, class F>
    [[nodiscard]] R read_field(std::string_view key, R absent, F fn) const {
        static_assert(!std::is_pointer_v<R> && !std::is_reference_v<R> &&
                      !std::ranges::borrowed_range<R>);
        if (!visible(key))
            return absent;
        return read_fields(
            [key, fn = transfer::move(fn)](auto fields, R fallback) -> R {
                auto it = fields->find(key);
                if (it == fields->end())
                    return fallback;
                return fn(&*it);
            },
            transfer::move(absent));
    }
    [[nodiscard]] bool is_true(std::string_view key) const {
        return read_field(key, false, [](Json const* value) {
            return value->is_boolean() && value->get<bool>();
        });
    }
    Json materialize() const {
        if (selection_ != MetadataSelection::all)
            return Json::object();
        return read_fields([](auto fields) {
            if constexpr (std::is_pointer_v<decltype(fields)>)
                return *fields;
            else
                return fields.clone();
        });
    }
};
struct MessageView {
    Role role;
    std::span<Part const> const parts;
    std::string_view const message_id;
    State state;
    std::string_view const semantic_kind;
    Region prompt_region;
    bool const replay;
    Scope instruction_scope;
    // The metadata projection retains the shared seal or a scoped local
    // message authority. Span/string views above are bounded by this pin.
    MetadataView const metadata;
    explicit MessageView(MetadataView::LocalRead m) noexcept
        : MessageView(transfer::move(m), MetadataSelection::all, {}) {}
    MessageView(MetadataView::LocalRead m, MetadataSelection selection) noexcept
        : MessageView(transfer::move(m), selection, {}) {}
    explicit MessageView(MetadataView::LocalRead m, MetadataSelection selection,
                         std::optional<Region> region) noexcept
        : role(m->role), parts(m->parts), message_id(m->message_id), state(m->state),
          semantic_kind(m->semantic_kind), prompt_region(region.value_or(m->prompt_region)),
          replay(bool(m->replay)), instruction_scope(m->instruction_scope),
          metadata(transfer::move(m), selection) {}
    template <class F> auto read_optional_replay(F fn) const {
        using R = std::invoke_result_t<F, std::optional<Replay> const*>;
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R>);
        return metadata.read_message(
            [](auto m, F visitor) -> R { return m->query_replay(transfer::move(visitor)); },
            transfer::move(fn));
    }
    template <class F> auto read_replay(F fn) const {
        return read_optional_replay([fn = transfer::move(fn)](std::optional<Replay> const* value) {
            if (!*value)
                std::terminate(); // callers must first test replay presence
            return fn(&**value);
        });
    }
    [[nodiscard]] bool valid_model_controls() const noexcept {
        return metadata.read_message([](auto message) { return message->valid_model_controls(); });
    }
    [[nodiscard]] ContextAuthor context_author() const noexcept {
        return metadata.read_message([](auto message) { return message->context_author(); });
    }
    [[nodiscard]] bool context_scope_empty() const noexcept {
        return metadata.read_message([](auto message) { return message->context_scope_empty(); });
    }
    [[nodiscard]] bool valid_owner_context() const noexcept {
        return metadata.read_message([](auto message) { return message->valid_owner_context(); });
    }
    [[nodiscard]] bool has_invalid_context_identity() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->has_invalid_context_identity(); });
    }
    [[nodiscard]] bool valid_owner_replay_controls() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->valid_owner_replay_controls(); });
    }
    [[nodiscard]] RecoveryReplay recovery_replay() const noexcept {
        return metadata.read_message([](auto message) { return message->recovery_replay(); });
    }
    [[nodiscard]] bool continuity_start() const noexcept {
        return metadata.read_message([](auto message) { return message->continuity_start(); });
    }
    [[nodiscard]] bool has_effort_update() const noexcept {
        return metadata.read_message([](auto message) { return message->has_effort_update(); });
    }
    [[nodiscard]] bool malformed_effort_update() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->malformed_effort_update(); });
    }
    template <class R, class F> [[nodiscard]] R read_effort(R absent, F fn) const {
        static_assert(!std::is_pointer_v<R> && !std::is_reference_v<R> &&
                      !std::ranges::borrowed_range<R>);
        return metadata.read_message(
            [](auto message, F visitor, R fallback) -> R {
                return message->query_effort(transfer::move(visitor), transfer::move(fallback));
            },
            transfer::move(fn), transfer::move(absent));
    }
    [[nodiscard]] bool same_model_controls(MessageView other) const noexcept {
        return metadata.read_message([other = &other](auto a) {
            return other->metadata.read_message([a](auto b) { return a->controls == b->controls; });
        });
    }
    [[nodiscard]] Json effort_identity() const {
        return metadata.read_message([](auto m) { return m->effort_identity(); });
    }
    // Legacy envelope export. An all-record view preserves its extension
    // data for the old detached ABI; the model view has no generic metadata.
    [[nodiscard]] Json semantic_fields() const {
        auto fields = metadata.materialize();
        if (has_effort_update())
            Json(effort_identity()).swap(fields["pal_effort_update"]);
        if (continuity_start())
            Json(0).swap(fields["continuity_part_index"]);
        auto recovery = recovery_replay();
        if (recovery != RecoveryReplay::none)
            Json(recovery == RecoveryReplay::preserve)
                .swap(fields["preserve_replay_for_output_recovery"]);
        return fields;
    }
    // Cold compatibility export only. The ordinary metadata projection
    // does not expose the provider diagnostics.
    [[nodiscard]] Json legacy_owner_fields() const {
        auto fields = semantic_fields();
        if (metadata.selection_ == MetadataSelection::all)
            return metadata.read_message(
                [](auto message, Json fields) {
                    return message->legacy_fields(transfer::move(fields));
                },
                transfer::move(fields));
        return fields;
    }
    [[nodiscard]] bool valid_owner_commitments() const {
        return metadata.read_message([](auto m) { return m->valid_owner_commitments(); });
    }
    template <class Check> [[nodiscard]] bool valid_legacy_effort_spelling(Check check) const {
        return metadata.read_message(
            [](auto message, Check visitor) {
                return message->check_effort(transfer::move(visitor));
            },
            transfer::move(check));
    }
    [[nodiscard]] bool valid_legacy_continuity_spelling() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->valid_legacy_continuity_spelling(); });
    }
    [[nodiscard]] bool valid_owner_diagnostics() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->valid_owner_diagnostics(); });
    }
    [[nodiscard]] bool valid_owner_prompt_provenance() const noexcept {
        return metadata.read_message(
            [](auto message) { return message->valid_owner_prompt_provenance(); });
    }
    [[nodiscard]] bool valid_owner_summary() const noexcept {
        return metadata.read_message([](auto message) { return message->valid_owner_summary(); });
    }
    [[nodiscard]] bool same_replay_storage(MessageView other) const noexcept {
        return read_optional_replay([other = &other](std::optional<Replay> const* left) {
            return other->read_optional_replay(
                [left](std::optional<Replay> const* right) { return left == right; });
        });
    }

  private:
    friend struct ReadMessage;
    MessageView(MessageBatch batch, std::size_t index, MetadataSelection selection,
                std::optional<Region> region) noexcept
        : role((*batch.get())[index].role), parts((*batch.get())[index].parts),
          message_id((*batch.get())[index].message_id), state((*batch.get())[index].state),
          semantic_kind((*batch.get())[index].semantic_kind),
          prompt_region(region.value_or((*batch.get())[index].prompt_region)),
          replay(bool((*batch.get())[index].replay)),
          instruction_scope((*batch.get())[index].instruction_scope),
          metadata(transfer::move(batch), index, selection) {}
};
struct ReadMessage {
    MetadataSelection selection;
    std::optional<Region> region;
    MessageBatch batch;
    std::span<Message const> local{};
    MessageView operator()(std::size_t index) const noexcept {
        if (!batch)
            return MessageView(lease::access::make_ro(local[index]), selection, region);
        return MessageView(batch, index, selection, region);
    }
};
using MessageIndices = std::ranges::iota_view<std::size_t, std::size_t>;
class MessageRange : private std::ranges::transform_view<MessageIndices, ReadMessage> {
    using View = std::ranges::transform_view<MessageIndices, ReadMessage>;
    // The transform functor pins the seal and its existing read lineage.
    friend class MessageSlice;
    MessageRange(MessageBatch batch, std::size_t first, std::size_t count,
                 MetadataSelection selection, std::optional<Region> region) noexcept
        : View(MessageIndices(first, first + batch.span(first, count).size()),
               ReadMessage{selection, region, batch}) {}

  public:
    explicit MessageRange(MessageBatch batch) noexcept
        : MessageRange(transfer::move(batch), 0, std::dynamic_extent, MetadataSelection::all, {}) {}
    explicit MessageRange(std::span<Message const> values) noexcept
        : MessageRange(values, MetadataSelection::all, {}) {}
    explicit MessageRange(std::span<Message const> values, MetadataSelection selection,
                          std::optional<Region> region) noexcept
        : View(MessageIndices(std::size_t{}, values.size()),
               ReadMessage{selection, region, {}, values}) {}
    MessageRange(std::vector<Message>) = delete;
    // Transform iterators borrow the range as well as its pinned messages.
    auto begin() const& {
        return View::begin();
    }
    auto end() const& {
        return View::end();
    }
    auto begin() const&& = delete;
    auto end() const&& = delete;
    using View::size;
    using View::operator[];
    using View::front;
    using View::empty;
};
struct ToolDefinition {
    std::string name, description;
    Json input_schema = Json::object();
};
struct ToolSurface {
    std::vector<ToolDefinition> definitions;
    bool unique_names;
};
using ToolBatch = Ref<ToolSurface>;
inline std::span<ToolDefinition const> tool_definitions(ToolBatch const* batch) noexcept {
    return *batch ? std::span<ToolDefinition const>((*batch)->definitions)
                  : std::span<ToolDefinition const>{};
}

// Detached effective settings, resolved before request assembly.
struct ResolvedPolicy {
    std::uint64_t max_output_tokens;
    std::optional<Thinking> thinking_level;
    std::optional<std::uint64_t> thinking_budget_tokens;
    ThinkingSelection thinking_selection;
    std::optional<ReasoningContext> reasoning_context;
};
struct Policy {
    std::uint64_t max_output_tokens = 0;
    std::optional<double> temperature;
    std::optional<Thinking> thinking_level{};
    std::optional<std::uint64_t> thinking_budget_tokens{};
    std::string tool_choice = "auto";
    ThinkingSelection thinking_selection = ThinkingSelection::configured;
    std::optional<ReasoningContext> reasoning_context{};
};
class MessageSlice {
    friend class NativeValues;
    MessageBatch batch_;
    std::size_t first_, count_;
    std::optional<Region> region_;
    MetadataSelection metadata_ = MetadataSelection::all;
    MessageSlice(MessageBatch batch, std::size_t first, std::size_t count,
                 std::optional<Region> region, MetadataSelection metadata) noexcept
        : batch_(transfer::move(batch)), first_(first), count_(count), region_(region),
          metadata_(metadata) {}
    MetadataSelection effective(MetadataSelection selection) const noexcept {
        return metadata_ == MetadataSelection::model ? MetadataSelection::model : selection;
    }
    MessageSlice subrange(std::size_t first, std::size_t count, std::optional<Region> region,
                          MetadataSelection selection) const noexcept {
        return MessageSlice(batch_, first_ + first, count, region ? region : region_,
                            effective(selection));
    }

  public:
    class View;
    class Identity {
        MessageBatch::Identity batch_;
        std::size_t first_, count_;
        MetadataSelection selection_;
        std::optional<Region> region_;
        friend class View;
        Identity(MessageBatch::Identity batch, std::size_t first, std::size_t count,
                 MetadataSelection selection, std::optional<Region> region) noexcept
            : batch_(transfer::move(batch)), first_(first), count_(count), selection_(selection),
              region_(region) {}

      public:
        [[nodiscard]] bool matches(View) const noexcept;
    };
    class View {
        MessageBatch batch_;
        std::size_t first_, count_;
        MetadataSelection selection_;
        std::optional<Region> region_;
        friend class Identity;
        friend class MessageSlice;
        View(MessageBatch batch, std::size_t first, std::size_t count, MetadataSelection selection,
             std::optional<Region> region) noexcept
            : batch_(transfer::move(batch)), first_(first), count_(count), selection_(selection),
              region_(region) {}

      public:
        [[nodiscard]] Identity identity() const noexcept {
            return {batch_.identity(), first_, count_, selection_, region_};
        }
        [[nodiscard]] MessageRange messages() const& noexcept {
            return {batch_, first_, count_, selection_, region_};
        }
        [[nodiscard]] MessageRange messages() && noexcept {
            return {std::exchange(batch_, {}), first_, count_, selection_, region_};
        }
    };
    [[nodiscard]] View view(MetadataSelection selection) const& noexcept {
        return {batch_, first_, count_, effective(selection), region_};
    }
    [[nodiscard]] View view() const& noexcept {
        return view(MetadataSelection::all);
    }
    View view() const&& = delete;
    View view(MetadataSelection) const&& = delete;
    [[nodiscard]] static Result<MessageSlice> select(MessageBatch const batch, std::size_t first,
                                                     std::size_t count) {
        if (!batch || first > batch->size() || count > batch->size() - first)
            return Error{ErrorKind::schema, "invalid frozen input range"};
        return MessageSlice(batch, first, count, {}, MetadataSelection::all);
    }
    [[nodiscard]] bool extend(MessageBatch const owner, std::size_t index) noexcept {
        if (!batch_ || owner != batch_ || region_ || metadata_ != MetadataSelection::all ||
            index != first_ + count_ || index >= batch_->size())
            return false;
        ++count_;
        return true;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return bool(batch_);
    }
};
inline bool MessageSlice::Identity::matches(View view) const noexcept {
    return selection_ == view.selection_ && region_ == view.region_ && first_ == view.first_ &&
           count_ == view.count_ && batch_.matches(view.batch_);
}
class MessageSlices {
    using Inventory = Ref<std::vector<MessageSlice>>;
    Inventory inventory_;
    MetadataSelection selection_;
    friend class NativeValues;
    MessageSlices(Inventory ranges, std::size_t count, MetadataSelection selection) noexcept
        : inventory_(transfer::move(ranges)), selection_(selection), count(count) {}

  public:
    std::size_t const count;
    [[nodiscard]] auto slices() const& noexcept {
        return MessageIndices(std::size_t{}, inventory_->size()) |
               std::views::transform(
                   [selection = selection_, inventory = inventory_](std::size_t i) {
                       return (*inventory.get())[i].view(selection);
                   });
    }
    auto slices() const&& = delete;
};
using FrozenInput = Ref<MessageSlices>;
using InputPin = std::variant<MessageBatch, FrozenInput>;
// A detached range selector; region is satellite metadata, never a
// mutation or copy of the underlying message and its replay payload.
struct InputRange {
    InputPin source;
    std::size_t first, count;
    std::optional<Region> region;
};
// Exact model-facing active R ranges, distinct from a detached compact
// source or frozen L. The seal owns the projected values, not a table.
class ActiveInput {
    FrozenInput value_;
    explicit ActiveInput(FrozenInput value) noexcept : value_(transfer::move(value)) {}
    friend class NativeValues;

  public:
    ActiveInput() noexcept = default;
    explicit operator bool() const noexcept {
        return bool(value_);
    }
    MessageSlices const* operator->() const noexcept {
        return value_.operator->();
    }
    FrozenInput pin() const noexcept {
        return value_;
    }
    friend bool operator==(ActiveInput, ActiveInput) = default;
};

// Provider-neutral semantic assistant fragments. These are immutable
// detached values, not transport state or execution authority.
struct AssistantItemCommit {
    std::string item_id;
    AssistantItemKind kind;
    std::optional<std::string> tool_call_id;
};
using AssistantDelta = std::variant<Text, Reasoning, ToolCall, AssistantItemCommit>;
using AssistantDeltaRef = Ref<AssistantDelta>;
// Persistent immutable preview prefix. Binary carry merges leaves into a
// balanced tree, so one receipt pins O(log n) roots, not a cumulative copy
// of text or an unbounded recursively destroyed linked chain.
struct AssistantPreviewNode {
    std::size_t count;
    AssistantDeltaRef delta;
    Ref<AssistantPreviewNode> left, right;
};
enum class PreviewPartKind { none, text, reasoning, tool };
struct AssistantPreview {
    std::vector<Ref<AssistantPreviewNode>> roots;
    std::uint64_t sequence = 0;
    std::size_t part_count = 0;
    bool has_tool_calls = false;
    PreviewPartKind last = PreviewPartKind::none;
    bool last_redacted = false;
};
using AssistantPreviewRef = Ref<AssistantPreview>;
// Derived, immutable projection view from the history owner. The stamp
// identifies the owner's cut; object identity, not a caller-supplied stamp,
// is the proof that already encoded wire bytes still belong to this value.
struct LeftStamp {
    std::string incarnation, cut_id;
    std::uint64_t cut_revision = 0, left_generation = 0;
};
class FrozenLeft;
using FrozenLeftRef = Ref<FrozenLeft>;
struct FrozenLeftData {
    LeftStamp stamp;
    FrozenLeftRef parent;
    MessageBatch segment;
    std::size_t message_count, depth;
};
class FrozenLeft final {
    const FrozenLeftData data_;
    lease::access::shared_access<FrozenLeftData const> read_;

  public:
    explicit FrozenLeft(FrozenLeftData data)
        : data_(transfer::move(data)), read_(lease::access::make_ro(data_)) {}
    FrozenLeft(FrozenLeft const&) = delete;
    FrozenLeft& operator=(FrozenLeft const&) = delete;
    [[nodiscard]] FrozenLeftRef parent() const noexcept {
        return read_->parent;
    }
    [[nodiscard]] MessageBatch segment() const noexcept {
        return read_->segment;
    }
    [[nodiscard]] std::size_t message_count() const noexcept {
        return read_->message_count;
    }
    [[nodiscard]] std::size_t depth() const noexcept {
        return read_->depth;
    }
    [[nodiscard]] bool permits(LeftStamp const* next) const noexcept {
        return next->incarnation == read_->stamp.incarnation &&
               next->left_generation == read_->stamp.left_generation &&
               next->cut_revision > read_->stamp.cut_revision &&
               next->cut_id != read_->stamp.cut_id;
    }
    // Borrow only on the owner loop. The enclosing Ref pins the stable
    // referent; Lease expresses access, not lifetime. Do not escape a view.
    template <class F> auto read(F fn) const {
        using Result = std::invoke_result_t<F, FrozenLeftData const&>;
        static_assert(std::is_void_v<Result> || std::is_integral_v<Result> ||
                          std::is_same_v<Result, FrozenLeftRef> ||
                          std::is_same_v<Result, MessageBatch> || std::is_same_v<Result, LeftStamp>,
                      "frozen read returns only owning/scalar values, not a borrowed view");
        auto ro = read_;
        return ro.read(transfer::move(fn));
    }
};
struct Request {
    MessageBatch messages;
    ToolBatch tools;
    Policy policy;
    std::optional<std::string> model_hint;
    std::string logical_scope_id;
    std::string request_instructions;
    // If present, messages is the mutable/current R projection only.
    // The sealed L chain is not rescanned at the request boundary.
    FrozenLeftRef left = {};
    FrozenInput frozen_input{}; // Detached operation prefix, independent of generation promotion.
    ActiveInput active_input{}; // Ordered after L / detached leading input, before authored tail.
    bool has_prefix() const noexcept {
        return bool(left) || bool(frozen_input) || bool(active_input);
    }
    // A projection keeps the endpoint contract but takes the complete input
    // layout explicitly. No intermediate request can carry stale prefix pins.
    [[nodiscard]] Request projected(MessageBatch tail, FrozenLeftRef stable, FrozenInput frozen,
                                    ActiveInput active) const {
        return {transfer::move(tail),
                tools,
                policy,
                model_hint,
                logical_scope_id,
                request_instructions,
                transfer::move(stable),
                transfer::move(frozen),
                transfer::move(active)};
    }

  private:
    friend class NativeValues;
    Status check_seal() const;
};
using RequestRef = Ref<Request>;
enum class Finish {
    stop,
    tool_calls,
    length,
    content_filter,
    error,
    stub,
    fallback,
    compact_required
};
using CounterValue = std::variant<std::int64_t, std::uint64_t, double>;
struct Counter {
    std::string name;
    CounterValue value;
};
struct Usage {
    std::int64_t input_tokens = 0, uncached_input_tokens = 0, cached_input_tokens = 0,
                 cache_write_input_tokens = 0, output_tokens = 0, reasoning_tokens = 0;
    bool reasoning_tokens_reported = false;
    double cost = 0;
    bool reported = false;
    std::string usage_anomaly;
    std::vector<std::string> reported_fields;
    std::vector<Counter> raw_counters;
    std::optional<std::int64_t> raw_input_tokens;
    std::string input_accounting = "unknown";
    bool final = false;
};
[[nodiscard]] Json encode_usage_facts(Usage const*);
struct Response {
    Message message;
    Finish finish_reason = Finish::error;
    Usage usage;
    std::uint64_t provider_response_count = 1;
    std::string provider_generation_id{}, returned_model{}, actual_provider{}, service_tier{};
    std::vector<std::string> attempt_ids{};
    std::string reasoning_context{};

  private:
    friend class NativeValues;
    Status import_record();
};

struct WireUnit;
class WireUnitBatch;
using WireUnitBatchRef = Ref<WireUnitBatch>;
struct WireDescriptionData;
class WireDescription;
using WireDescriptionRef = Ref<WireDescription>;

// Core-owned control blocks/deleters are essential across dlclose: a returned
// response may remain in history after its converter image has unloaded.
class NativeValues final {
  public:
    [[nodiscard]] static Result<ToolBatch> seal_tools(std::vector<ToolDefinition>);
    [[nodiscard]] static Result<ToolBatch> seal_provider_tools(std::vector<std::string>);
    [[nodiscard]] static Result<MessageBatch> seal_messages(std::vector<Message>);
    [[nodiscard]] static Result<FrozenInput> seal_input(std::vector<MessageSlice>);
    [[nodiscard]] static Result<FrozenInput> compose_input(std::vector<InputRange>);
    [[nodiscard]] static Result<ActiveInput> seal_active_input(std::vector<MessageSlice>);
    [[nodiscard]] static Result<ActiveInput> as_active_input(FrozenInput);
    [[nodiscard]] static Result<ActiveInput> join_active_input(ActiveInput, ActiveInput);
    [[nodiscard]] static Result<FrozenInput> append_active(FrozenInput const, ActiveInput const);
    [[nodiscard]] static Result<FrozenInput> insert_input(FrozenInput const, std::size_t,
                                                          MessageBatch);
    [[nodiscard]] static Result<FrozenInput> splice_input(FrozenInput const, std::size_t,
                                                          MessageBatch);
    [[nodiscard]] static Result<FrozenInput> model_input(FrozenInput const);
    [[nodiscard]] static Result<FrozenLeftRef> seal_left(LeftStamp, MessageBatch,
                                                         FrozenLeftRef parent);
    [[nodiscard]] static Result<FrozenLeftRef> seal_left(LeftStamp stamp, MessageBatch segment) {
        return seal_left(transfer::move(stamp), transfer::move(segment), {});
    }
    [[nodiscard]] static Result<RequestRef> seal_request(Request);
    [[nodiscard]] static Result<ResponseRef> seal_response(Response);
    [[nodiscard]] static Result<WireUnitBatchRef> seal_wire_units(std::vector<WireUnit>);
    [[nodiscard]] static Result<WireDescriptionRef> seal_wire_description(WireDescriptionData);
    [[nodiscard]] static Result<AssistantDeltaRef> seal_assistant_delta(AssistantDelta);
    [[nodiscard]] static Result<AssistantPreviewRef> append_assistant_preview(AssistantPreviewRef,
                                                                              AssistantDeltaRef);
};

// Canonical native boundary (not a replacement for the permissive legacy
// journal importer). Move open values out of the temporary JSON DOM. Reject
// duplicate keys and integers outside JSON's exact 64-bit native range.
[[nodiscard]] Result<Json> parse_json(std::string_view);
[[nodiscard]] Result<ToolResult> decode_tool_result(Json);
[[nodiscard]] Result<ToolResult> decode_authored_tool_result(AuthoredToolResult);
[[nodiscard]] Result<SnapshotRef> decode_snapshot_reference(Json);
[[nodiscard]] Result<Message> decode_message(Json);
[[nodiscard]] Result<Json> encode_message(Message const*);
[[nodiscard]] Result<Json> encode_message(MessageView);
[[nodiscard]] Result<Json> encode_semantic_message(MessageView);
[[nodiscard]] Result<MessageBatch> decode_messages(Json, std::size_t reserve_hint);
[[nodiscard]] inline Result<MessageBatch> decode_messages(Json input) {
    return decode_messages(transfer::move(input), 0);
}
[[nodiscard]] Result<Json> encode_messages(MessageBatch const);
[[nodiscard]] Result<RequestRef> decode_request(Json, std::size_t reserve_hint);
[[nodiscard]] inline Result<RequestRef> decode_request(Json input) {
    return decode_request(transfer::move(input), 0);
}
// The JSON envelope carries only externally authored suffix messages.
// A sealed owner batch is consumed directly, never serialized through it.
[[nodiscard]] Result<RequestRef> decode_request_with_prefix(Json, MessageBatch,
                                                            std::size_t reserve_hint);
[[nodiscard]] inline Result<RequestRef> decode_request_with_prefix(Json input,
                                                                   MessageBatch prefix) {
    return decode_request_with_prefix(transfer::move(input), transfer::move(prefix), 0);
}
[[nodiscard]] Result<RequestRef> decode_request_with_tools(Json, MessageBatch, ToolBatch,
                                                           std::size_t reserve_hint);
[[nodiscard]] inline Result<RequestRef> decode_request_with_tools(Json input, MessageBatch prefix,
                                                                  ToolBatch tools) {
    return decode_request_with_tools(transfer::move(input), transfer::move(prefix),
                                     transfer::move(tools), 0);
}
[[nodiscard]] Result<RequestRef> decode_request_with_input(Json, MessageBatch, ToolBatch,
                                                           FrozenInput, std::size_t reserve_hint);
[[nodiscard]] Result<RequestRef> decode_request_with_policy(Json, MessageBatch, ToolBatch,
                                                            FrozenInput,
                                                            std::optional<ResolvedPolicy>,
                                                            std::size_t reserve_hint,
                                                            ActiveInput active);
// A pinned replay tail has already been decoded. No wire suffix may accompany it.
[[nodiscard]] Result<RequestRef> decode_request_with_tail(Json, MessageBatch, ToolBatch,
                                                          FrozenInput,
                                                          std::optional<ResolvedPolicy>,
                                                          ActiveInput);
[[nodiscard]] Result<Json> encode_request(Request const*);
[[nodiscard]] Result<ResponseRef> decode_response(Json);
[[nodiscard]] Result<Json> encode_response(Response const*);
// Detached semantic/scalar receipt. It is intentionally a distinct type
// from the complete durable response encoding.
struct ReplayLocator {
    ShapeId shape;
    std::string endpoint_id, model_id;
    bool has_source;
};
struct ResponseFacts {
    Json semantic;
    ReplayLocator replay;
};
[[nodiscard]] Result<ResponseFacts> encode_response_facts(ResponseRef);
struct ToolCallLocator {
    std::string call_id;
    std::size_t part_index;
};
struct TerminalPartsFacts {
    std::size_t count = 0;
    std::string text, reasoning;
    std::vector<ToolCallLocator> calls;
};
struct TerminalFacts {
    Json semantic;
    ReplayLocator replay;
    TerminalPartsFacts parts;
};
[[nodiscard]] Result<TerminalFacts> encode_terminal_facts(ResponseRef);

struct TerminalPartsIndex {
    std::size_t count = 0, answer_bytes = 0, reasoning_bytes = 0;
    std::vector<ToolCallLocator> calls;
};
struct TerminalIndex {
    Json semantic;
    ReplayLocator replay;
    TerminalPartsIndex parts;
};
struct ClassifiedTerminalIndex {
    TerminalIndex index;
    bool has_nonblank_answer;
};
[[nodiscard]] Result<ClassifiedTerminalIndex> encode_classified_terminal_index(ResponseRef);
[[nodiscard]] Result<TerminalIndex> encode_terminal_index(ResponseRef);
// The consumer reads synchronously while the response (or joined buffer) is pinned.
template <class Member, class Consume>
    requires(std::is_same_v<Member, Text> || std::is_same_v<Member, Reasoning>)
[[nodiscard]] auto read_terminal_text(ResponseRef response, std::size_t expected, Consume consume)
    -> Result<std::invoke_result_t<Consume, std::string_view>> {
    using ResultValue = std::invoke_result_t<Consume, std::string_view>;
    static_assert(!std::is_reference_v<ResultValue> &&
                      !std::is_same_v<std::remove_cv_t<ResultValue>, std::string_view> &&
                      !(std::is_pointer_v<ResultValue> &&
                        std::is_same_v<std::remove_cv_t<std::remove_pointer_t<ResultValue>>, char>),
                  "terminal text must not escape the synchronous read");
    if (!response)
        return Error{ErrorKind::schema, "missing terminal response pin"};
    std::optional<std::string_view> single;
    std::size_t extent = 0;
    for (auto part = response->message.parts.cbegin(); part != response->message.parts.cend();
         ++part) {
        auto* member = std::get_if<Member>(&*part);
        if (!member || member->text.empty())
            continue;
        if (member->text.size() > expected - extent)
            return Error{ErrorKind::schema, "terminal text extent changed"};
        extent += member->text.size();
        single.emplace(member->text);
    }
    if (extent != expected)
        return Error{ErrorKind::schema, "terminal text extent changed"};
    if (!extent)
        return consume(std::string_view(""));
    if (single && single->size() == extent)
        return consume(*single);
    struct JoinedText {
        std::unique_ptr<char[]> bytes;
        std::size_t extent;
        std::string_view view() const noexcept {
            return {bytes.get(), extent};
        }
    };
    JoinedText joined{storage::try_array<char>(extent), extent};
    if (!joined.bytes)
        return Error{ErrorKind::limit, "terminal text allocation failed"};
    std::size_t position = 0;
    for (auto part = response->message.parts.cbegin(); part != response->message.parts.cend();
         ++part) {
        if (auto* member = std::get_if<Member>(&*part)) {
            std::memcpy(joined.bytes.get() + position, member->text.data(), member->text.size());
            position += member->text.size();
        }
    }
    return consume(joined.view());
}
[[nodiscard]] std::optional<std::string_view> finish_name(Finish) noexcept;

template <class Consume>
[[nodiscard]] auto present_terminal_text(ResponseRef response, std::size_t bytes, bool terminal,
                                         Consume consume)
    -> Result<std::invoke_result_t<Consume, std::string_view, std::string_view>> {
    if (!response || !response->message.replay || response->message.role != Role::assistant ||
        response->message.state != State::complete)
        return Error{ErrorKind::schema, "invalid accepted response pin"};
    auto reason = finish_name(response->finish_reason);
    if (!reason)
        return Error{ErrorKind::schema, "invalid accepted finish reason"};
    return read_terminal_text<Text>(
        transfer::move(response), bytes,
        [terminal, reason, consume = transfer::move(consume)](std::string_view text) {
            if (terminal && text.empty())
                return consume("The LLM completed this turn without producing a final answer.",
                               "fallback");
            return consume(text, terminal ? *reason : std::string_view("tool_calls"));
        });
}
enum class ReplayMember { canonical, source };
[[nodiscard]] Result<bool> response_replay_contains(ResponseRef, ReplayMember,
                                                    std::string_view key);
[[nodiscard]] Result<Json> read_response_parts(ResponseRef);
// Consume only the addressed call while the sealed owner is held for this synchronous read.
template <class Consume>
[[nodiscard]] auto visit_response_tool_call(ResponseRef response, std::size_t index,
                                            std::string_view call_id, Consume consume)
    -> Result<std::invoke_result_t<Consume, ToolCall const*>> {
    if (!response || index >= response->message.parts.size())
        return Error{ErrorKind::schema, "invalid native tool part locator"};
    auto const* call = std::get_if<ToolCall>(&response->message.parts[index]);
    if (!call || call->call_id != call_id)
        return Error{ErrorKind::schema, "native tool part identity changed"};
    return consume(call);
}
[[nodiscard]] Result<Json> read_response_tool_call(ResponseRef, std::size_t part_index,
                                                   std::string call_id);

[[nodiscard]] Result<Json> encode_assistant_preview_parts(AssistantPreviewRef);
[[nodiscard]] Result<Json> encode_assistant_preview_commits(AssistantPreviewRef);
} // namespace pal::native_v1::ir
