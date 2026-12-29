#include "observable_compare.hpp"
#include "evidence_compare.hpp"
#include "../detail/json.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace pal::native_v1::demo {
namespace {
using namespace detail::json;
using LaneKey = std::pair<std::uint64_t, EvidenceLane>;

JsonArray const& array(JsonValue const& value) {
    if (auto p = std::get_if<JsonArray>(&value.content))
        return *p;
    throw std::runtime_error("observable evidence expected an array");
}
JsonObject& object(JsonValue& value) {
    if (auto p = std::get_if<JsonObject>(&value.content))
        return *p;
    throw std::runtime_error("observable evidence expected an object");
}
JsonObject const& object(JsonValue const& value) {
    if (auto p = std::get_if<JsonObject>(&value.content))
        return *p;
    throw std::runtime_error("observable evidence expected an object");
}
std::string const& string(JsonValue const& value) {
    if (auto p = std::get_if<std::string>(&value.content))
        return *p;
    throw std::runtime_error("observable evidence expected a string");
}
JsonValue const* find(JsonObject const& obj, std::string_view key) {
    auto it =
        std::find_if(obj.begin(), obj.end(), [&](auto const& item) { return item.first == key; });
    return it == obj.end() ? nullptr : &it->second;
}
JsonValue const& field(JsonObject const& obj, std::string_view key) {
    if (auto p = find(obj, key))
        return *p;
    throw std::runtime_error("observable evidence missing field " + std::string(key));
}
void erase_field(JsonObject& obj, std::string_view key) {
    std::erase_if(obj, [&](auto const& item) { return item.first == key; });
}
JsonValue text(std::string s) {
    return JsonValue{std::move(s)};
}
JsonValue items(JsonArray values) {
    return JsonValue{std::move(values)};
}

// Visit all paired records, including fields after a known prompt mismatch.
// Bound retained paths independently of the number of requests or turns.
struct LaneDifferences {
    struct Sample {
        std::string path;
        std::size_t first, hits;
    };
    std::vector<Sample> samples;
    bool truncated = false;
    void note(std::size_t ordinal, std::string path) {
        for (auto& sample : samples)
            if (sample.path == path) {
                ++sample.hits;
                return;
            }
        if (samples.size() == kMaxDifferences) {
            truncated = true;
            return;
        }
        samples.push_back({std::move(path), ordinal, 1});
    }
    void compare(JsonValue const& a, JsonValue const& b, std::size_t ordinal,
                 std::string path = {}) {
        if (a.content.index() != b.content.index())
            return note(ordinal, path + " (type)");
        if (auto left = std::get_if<JsonArray>(&a.content)) {
            auto const& right = std::get<JsonArray>(b.content);
            if (left->size() != right.size())
                note(ordinal, path + " (length)");
            for (std::size_t i = 0; i < std::min(left->size(), right.size()); ++i)
                compare((*left)[i], right[i], ordinal, path + "[" + std::to_string(i) + "]");
            return;
        }
        if (auto left = std::get_if<JsonObject>(&a.content)) {
            auto const& right = std::get<JsonObject>(b.content);
            if (left->size() != right.size())
                note(ordinal, path + " (object fields)");
            for (auto const& [key, value] : *left) {
                auto r = find(right, key);
                if (!r)
                    note(ordinal, path + "." + key + " (missing)");
                else
                    compare(value, *r, ordinal, path + "." + key);
            }
            return;
        }
        std::visit(
            [&](auto const& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (!std::is_same_v<T, JsonArray> && !std::is_same_v<T, JsonObject>)
                    if (value != std::get<T>(b.content))
                        note(ordinal, path + " (value)");
            },
            a.content);
    }
};

// The separately launched private experiments have distinct archive directories.
// Only the known generated memory-guide path is substituted, not arbitrary paths,
// user content, or request IDs embedded in provider payloads.
void private_archive_path(JsonValue& value, std::string const& path) {
    if (auto p = std::get_if<std::string>(&value.content)) {
        std::string const prefix = "For original dialogue removed by compact or reset, look in ";
        std::string const needle = prefix + path + ".";
        std::string const marker = "<pal_defaults key=\"memory_guide\">";
        for (auto section = p->find(marker); section != std::string::npos;
             section = p->find(marker, section + marker.size())) {
            auto end = p->find("</pal_defaults>", section);
            auto at = p->find(needle, section);
            if (at != std::string::npos && end != std::string::npos && at + needle.size() <= end) {
                p->replace(at, needle.size(), prefix + "<fixture-archive>.");
                break;
            }
        }
    } else if (auto a = std::get_if<JsonArray>(&value.content)) {
        for (auto& i : *a)
            private_archive_path(i, path);
    } else if (auto o = std::get_if<JsonObject>(&value.content)) {
        for (auto& [key, i] : *o)
            private_archive_path(i, path);
    }
}

JsonValue project_part(JsonValue part) {
    auto& obj = object(part);
    if (!find(obj, "kind")) {
        // Legacy dataclass serialization omits the discriminator. Accept only
        // the three unambiguous fixture IR shapes; do not discard a new kind.
        std::string kind;
        if (obj.size() == 1 && find(obj, "text"))
            kind = "text";
        else if (obj.size() == 3 && find(obj, "call_id") && find(obj, "name") &&
                 find(obj, "arguments"))
            kind = "tool_call";
        else if (find(obj, "call_id") && find(obj, "name") && find(obj, "content") &&
                 find(obj, "ok") && find(obj, "status"))
            kind = "tool_result";
        else
            throw std::runtime_error("unrecognized legacy history part shape");
        obj.emplace_back("kind", text(std::move(kind)));
    }
    return part;
}
JsonValue history_messages(JsonValue const& history) {
    JsonArray turns;
    for (auto const& turn : array(history)) {
        auto const& t = object(turn);
        JsonArray messages;
        for (auto const& message : array(field(t, "messages"))) {
            auto const& m = object(message);
            JsonArray parts;
            for (auto const& part : array(field(m, "parts")))
                parts.push_back(project_part(part));
            JsonValue metadata = field(m, "metadata");
            erase_field(object(metadata), "conversation_timestamp"); // generated per observation
            // Anthropic synthesizes message block IDs as <own message_id>:<index>
            // when the provider has supplied no item ID. Relabel only that
            // exact self-reference, keeping the block ordinal and real tool IDs.
            for (auto& [key, value] : object(metadata))
                if (key == "committed_items") {
                    auto prefix = string(field(m, "message_id")) + ":";
                    for (auto& item : std::get<JsonArray>(value.content)) {
                        auto& fields = object(item);
                        if (string(field(fields, "item_kind")) != "message")
                            continue;
                        for (auto& [name, id] : fields)
                            if (name == "item_id") {
                                auto const& old = string(id);
                                if (old.starts_with(prefix) && old.size() > prefix.size() &&
                                    std::all_of(
                                        old.begin() + static_cast<std::ptrdiff_t>(prefix.size()),
                                        old.end(), [](char c) { return c >= '0' && c <= '9'; }))
                                    id = text("<own-message>:" + old.substr(prefix.size()));
                            }
                    }
                }
            auto const* scope = find(m, "instruction_scope");
            messages.push_back(
                items({field(m, "role"), field(m, "state"), field(m, "semantic_kind"),
                       field(m, "prompt_region"), scope ? *scope : text("persistent"),
                       field(m, "replay"), std::move(metadata), items(std::move(parts))}));
        }
        turns.push_back(
            items({field(t, "turn_id"), field(t, "state"), items(std::move(messages))}));
    }
    return items(std::move(turns));
}

std::optional<JsonValue> project(EvidenceRecord const& record, EvidenceOrigin origin,
                                 std::string const& archive) {
    auto decoded = JsonParser(record.payload).document();
    if (!decoded)
        throw std::runtime_error("invalid observable JSON");
    auto const& p = array(*decoded);
    // Generation lease and internal effect ordinals are not public identity.
    // Retain the logical turn, incarnation (in the lane key) and round for
    // provider/tool/reply order. History/closure are observed at named boundaries.
    switch (record.id.lane) {
    case EvidenceLane::resident:
        return std::nullopt;
    case EvidenceLane::history:
        if (string(p.at(3)) == "round")
            return std::nullopt;
        return items({p.at(0), p.at(3), history_messages(p.at(4))});
    case EvidenceLane::provider: {
        JsonValue route = p.at(7);
        auto& o = object(route);
        auto id = string(field(o, "request_id"));
        if (id.size() != 36 || !id.starts_with("llm_") ||
            !std::all_of(id.begin() + 4, id.end(),
                         [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            throw std::runtime_error("unexpected generated provider request identity");
        erase_field(o, "request_id");
        JsonValue body = p.at(3), prefix = p.at(4);
        private_archive_path(body, archive);
        private_archive_path(prefix, archive);
        return items({p.at(0), p.at(2), std::move(body), std::move(prefix), p.at(5), p.at(6),
                      std::move(route)});
    }
    case EvidenceLane::tool: {
        JsonValue value = p.at(6);
        if (origin == EvidenceOrigin::reference && string(p.at(3)) == "result") {
            auto const& o = object(value);
            if (o.size() != 4 || string(field(o, "call_id")) != string(p.at(4)) ||
                string(field(o, "outcome")) != "return" ||
                std::get<std::int64_t>(field(o, "incarnation").content) !=
                    static_cast<std::int64_t>(record.id.incarnation))
                throw std::runtime_error(
                    "reference tool result wrapper does not identify its observed call");
            JsonValue unwrapped = field(o, "value");
            value = std::move(unwrapped);
        }
        return items({p.at(0), p.at(2), p.at(3), p.at(4), p.at(5), std::move(value)});
    }
    case EvidenceLane::outbox: {
        JsonValue binding = p.at(5);
        auto& o = object(binding);
        // The reference fixture records its offline endpoint but does not
        // record the original response handle. Routing is a declared gap.
        if (origin == EvidenceOrigin::native) {
            if (string(field(o, "binding")).empty())
                throw std::runtime_error("empty native binding");
            erase_field(o, "binding");
        } else {
            if (string(field(o, "endpoint")) != "reference-offline")
                throw std::runtime_error("unexpected reference endpoint");
            erase_field(o, "endpoint");
        }
        return items({p.at(0), p.at(2), p.at(3), p.at(4), std::move(binding), p.at(6)});
    }
    case EvidenceLane::delivery: {
        JsonValue status = p.at(5);
        auto& o = object(status);
        auto const& stage = string(p.at(3));
        if (origin == EvidenceOrigin::reference && find(o, "endpoint")) {
            if (string(field(o, "endpoint")) != "reference-offline")
                throw std::runtime_error("unexpected reference delivery endpoint");
            erase_field(o, "endpoint");
        }
        if (stage == "delivered" && origin == EvidenceOrigin::native) {
            if (!std::get<bool>(field(o, "delivered").content))
                throw std::runtime_error("inconsistent delivery receipt");
            erase_field(o, "delivered");
        }
        if (stage == "failed" && origin == EvidenceOrigin::native && find(o, "kind") &&
            string(field(o, "kind")) == "transport")
            erase_field(o, "kind");
        return items({p.at(0), p.at(2), p.at(3), p.at(4), std::move(status)});
    }
    case EvidenceLane::closure:
        return items({p.at(0), p.at(3), p.at(4), p.at(5), p.at(6), p.at(7), p.at(8)});
    }
    throw std::runtime_error("unknown evidence lane");
}
struct Observation {
    LaneKey key;
    JsonValue value;
};
std::optional<Observation> next_observation(EvidenceReader& reader, EvidenceOrigin origin,
                                            std::string const& archive) {
    while (auto record = reader.next()) {
        if (auto value = project(*record, origin, archive))
            return Observation{{record->id.incarnation, record->id.lane}, std::move(*value)};
    }
    return std::nullopt;
}
} // namespace
ObservableComparison compare_observables(EvidenceReader& native, EvidenceReader& reference,
                                         FixtureCorpus const& corpus,
                                         std::filesystem::path const& native_root,
                                         std::filesystem::path const& reference_root) {
    auto check = [&](EvidenceHeader const& h, EvidenceOrigin origin) {
        return h.origin == origin && h.selection.script == corpus.selection.script &&
               h.selection.wire == corpus.selection.wire && h.corpus_sha256 == corpus.sha256;
    };
    if (!check(native.header(), EvidenceOrigin::native) ||
        !check(reference.header(), EvidenceOrigin::reference))
        throw std::runtime_error(
            "observable comparison requires matching validated corpus identities");
    auto native_archive = (native_root / "data" / "conversation-history").string();
    auto reference_archive = (reference_root / "data" / "conversation-history").string();
    auto left = next_observation(native, EvidenceOrigin::native, native_archive);
    auto right = next_observation(reference, EvidenceOrigin::reference, reference_archive);
    ObservableComparison result;
    auto note = [&](std::string msg) {
        result.matched = false;
        if (result.differences.size() < kMaxDifferences)
            result.differences.push_back(std::move(msg));
        else
            result.truncated = true;
    };
    // The evidence reader is already incarnation/lane ordered. Consume just
    // one projected record at a time; a long fixture does not accumulate prompts.
    while (left || right) {
        auto key = (!right || (left && left->key < right->key)) ? left->key : right->key;
        std::string label =
            "incarnation " + std::to_string(key.first) + " " + std::string(lane_name(key.second));
        std::size_t lcount = 0, rcount = 0;
        LaneDifferences differences;
        while (left && right && left->key == key && right->key == key) {
            ++lcount;
            ++rcount;
            differences.compare(left->value, right->value, lcount);
            left = next_observation(native, EvidenceOrigin::native, native_archive);
            right = next_observation(reference, EvidenceOrigin::reference, reference_archive);
        }
        while (left && left->key == key) {
            ++lcount;
            left = next_observation(native, EvidenceOrigin::native, native_archive);
        }
        while (right && right->key == key) {
            ++rcount;
            right = next_observation(reference, EvidenceOrigin::reference, reference_archive);
        }
        for (auto& sample : differences.samples) {
            if (sample.hits > 1)
                sample.path += " x" + std::to_string(sample.hits);
            note(label + " #" + std::to_string(sample.first) + sample.path);
        }
        if (differences.truncated)
            result.truncated = true;
        if (lcount != rcount)
            note(label + " count: native " + std::to_string(lcount) + ", reference " +
                 std::to_string(rcount));
    }
    return result;
}
} // namespace pal::native_v1::demo
