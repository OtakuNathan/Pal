#include "legacy_display.hpp"
#include "pal_native/text_trim.hpp"
#include "pal_native/resident_manifest.hpp"
#include "values.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <utility>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Resident manifest must compile without exceptions
#endif

namespace pal::native_v1::persistence::manifest {
HeaderCode validate_header(HeaderQuery query) noexcept {
    auto actual = decode_value(std::move(query.snapshot));
    if (!actual.failure.ok() || !identity(actual.value, false) || !actual.value["modules"].empty())
        return HeaderCode::invalid;
    if (query.expected.empty())
        return HeaderCode::ok;
    auto expected = decode_value(std::move(query.expected));
    if (!expected.failure.ok() || !identity(expected.value, false) ||
        !expected.value["modules"].empty())
        return HeaderCode::invalid;
    return semantic_equal(actual.value, expected.value) ? HeaderCode::ok
                                                        : HeaderCode::identity_mismatch;
}
namespace {
using SchemaPair = std::pair<std::string, std::string>;
std::optional<std::string> fingerprint(std::string host, std::vector<SchemaPair> schemas) {
    if (!valid_utf8(host))
        return {};
    std::sort(schemas.begin(), schemas.end());
    auto rows = Json::array();
    for (auto& [id, schema] : schemas) {
        if (!valid_utf8(id) || !valid_utf8(schema))
            return {};
        rows.push_back(Json::array({std::move(id), std::move(schema)}));
    }
    // Maintain the disk identity of the legacy Python json.dumps call:
    // UTF-8, sorted object keys, compact separators, sorted module pairs.
    auto canonical =
        Json{{"identity", Json{{"host", std::move(host)}}}, {"modules", std::move(rows)}}.dump();
    auto hashed = sha256(
        std::span(reinterpret_cast<unsigned char const*>(canonical.data()), canonical.size()));
    if (!hashed.failure.ok())
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string digest;
    digest.reserve(hashed.value.size() * 2);
    for (auto byte : hashed.value) {
        digest.push_back(hex[byte >> 4]);
        digest.push_back(hex[byte & 15]);
    }
    return digest;
}
bool readable(Module const& module, std::string_view schema) {
    return std::find(module.readable.begin(), module.readable.end(), schema) !=
           module.readable.end();
}
}

Receipt plan(Query query) noexcept {
    Receipt out;
    if (query.host.empty() || !valid_utf8(query.host)) {
        out.code = Code::invalid_descriptor;
        return out;
    }
    std::set<std::string, std::less<>> seen, duplicates;
    std::vector<SchemaPair> current;
    current.reserve(query.current.size());
    for (auto const& module : query.current) {
        if (module.id.empty() || module.schema.empty() || !valid_utf8(module.id) ||
            !valid_utf8(module.schema)) {
            out.code = Code::invalid_descriptor;
            out.module = module.id;
            return out;
        }
        if (!seen.insert(module.id).second)
            duplicates.insert(module.id);
        current.emplace_back(module.id, module.schema);
    }
    if (!duplicates.empty()) {
        out.code = Code::duplicate_module;
        out.duplicates.assign(duplicates.begin(), duplicates.end());
        return out;
    }
    auto hash = fingerprint(query.host, std::move(current));
    if (!hash) {
        out.code = Code::hash_unavailable;
        return out;
    }
    out.digest = std::move(*hash);
    std::sort(query.current.begin(), query.current.end(), [](Module const& a, Module const& b) {
        return a.order != b.order ? a.order < b.order : a.id < b.id;
    });
    out.order.reserve(query.current.size());
    for (auto const& module : query.current)
        out.order.push_back(module.id);
    if (query.mode == Mode::compile) {
        if (!query.stored.empty() || !query.stored_digest.empty())
            out.code = Code::invalid_descriptor;
        return out;
    }
    if (query.mode != Mode::exact && query.mode != Mode::upgrade) {
        out.code = Code::invalid_descriptor;
        return out;
    }

    std::map<std::string, StoredModule, std::less<>> stored;
    for (auto& entry : query.stored) {
        if (!valid_utf8(entry.id) || stored.contains(entry.id)) {
            out.code = Code::invalid_record;
            out.module = entry.id;
            return out;
        }
        auto id = entry.id;
        stored.emplace(std::move(id), std::move(entry));
    }
    for (auto const& id : seen)
        if (!stored.contains(id))
            out.missing.push_back(id);
    for (auto const& [id, value] : stored) {
        (void)value;
        if (!seen.contains(id))
            out.extra.push_back(id);
    }
    if (query.mode == Mode::upgrade && out.missing == std::vector<std::string>{"checklist"}) {
        auto checklist =
            std::find_if(query.current.begin(), query.current.end(),
                         [](Module const& module) { return module.id == "checklist"; });
        out.add_checklist = checklist != query.current.end() && checklist->schema == "1";
    }
    if (!out.extra.empty() || (!out.missing.empty() && !out.add_checklist)) {
        out.code = Code::module_set;
        return out;
    }
    std::vector<SchemaPair> recorded;
    recorded.reserve(stored.size());
    for (auto const& module : query.current) {
        auto found = stored.find(module.id);
        if (found == stored.end())
            continue;
        auto const& entry = found->second;
        if (!entry.record || !valid_utf8(entry.schema)) {
            out.code = Code::invalid_record;
            out.module = module.id;
            return out;
        }
        if (!readable(module, entry.schema)) {
            out.code = Code::unsupported_schema;
            out.module = module.id;
            return out;
        }
        if (query.mode == Mode::exact && !entry.payload) {
            out.code = Code::invalid_payload;
            out.module = module.id;
            return out;
        }
        recorded.emplace_back(entry.id, entry.schema);
    }
    if (query.mode == Mode::upgrade) {
        auto legacy = fingerprint(std::move(query.host), std::move(recorded));
        if (!legacy) {
            out.code = Code::hash_unavailable;
            return out;
        }
        out.legacy_digest = std::move(*legacy);
        if (query.stored_digest != out.legacy_digest)
            out.code = Code::hash_mismatch;
    }
    return out;
}
namespace {
// Bound retained data, not the valid input domain. Count element overhead
// as well as UTF-8 storage, including the duplicate sorted order in the receipt.
bool retainable(Query const& query) noexcept {
    std::size_t remaining = 64 * 1024;
    auto charge = [&remaining](std::size_t size) {
        if (size > remaining)
            return false;
        remaining -= size;
        return true;
    };
    if (!charge(query.host.size()))
        return false;
    for (auto const& m : query.current) {
        if (!charge(sizeof(Module) + sizeof(std::string)) || !charge(m.id.size()) ||
            !charge(m.id.size()) || !charge(m.schema.size()))
            return false;
        for (auto const& version : m.readable)
            if (!charge(sizeof(std::string)) || !charge(version.size()))
                return false;
    }
    return true;
}
}

namespace {
std::optional<std::string> legacy_schema(Json const& record) {
    auto field = record.find("schema_version");
    if (field == record.end() || field->is_null())
        return std::string{};
    if (field->is_string())
        return field->get<std::string>();
    // Historical integer version declarations were normalized to text at
    // the DTO edge. Container values are not native schema identifiers.
    if (field->is_number_unsigned()) {
        auto value = field->get<std::uint64_t>();
        return value ? std::to_string(value) : std::string{};
    }
    if (field->is_number_integer()) {
        auto value = field->get<std::int64_t>();
        return value ? std::to_string(value) : std::string{};
    }
    if (field->is_boolean())
        return field->get<bool>() ? std::string("True") : std::string{};
    return std::nullopt;
}
std::vector<StoredModule> stored_modules(Json const& modules) {
    std::vector<StoredModule> result;
    result.reserve(modules.size());
    for (auto it = modules.begin(); it != modules.end(); ++it) {
        auto record = it.value().is_object();
        auto payload =
            record && it.value().contains("payload") && it.value()["payload"].is_object();
        auto schema = record ? legacy_schema(it.value()) : std::nullopt;
        result.push_back({it.key(), schema ? std::move(*schema) : std::string{},
                          record && schema.has_value(), payload});
    }
    return result;
}
}

namespace {
bool legacy_truthy(Json const& value) noexcept {
    if (value.is_null())
        return false;
    if (value.is_boolean())
        return value.get<bool>();
    if (value.is_number())
        return value.get<double>() != 0;
    if (value.is_string())
        return !value.get_ref<std::string const&>().empty();
    return !value.empty();
}
// The old cold adapter applied str(value or "").strip() to just these
// identity fields. Use the shared legacy display codec for non-string
// values rather than coercing or discarding any other part of the root.
bool normalize_root_identity(Json& object, char const* key) {
    if (!object.is_object())
        return true;
    auto found = object.find(key);
    if (found == object.end())
        return true;
    if (!legacy_truthy(*found)) {
        *found = "";
        return true;
    }
    if (found->is_string()) {
        *found = text::strip(std::move(found->get_ref<std::string&>()));
        return true;
    }
    auto rendered = legacy_display::display(found->dump());
    if (!rendered)
        return false;
    *found = std::move(*rendered);
    return true;
}
bool normalize_root(Json& root) {
    if (!root.is_object())
        return true;
    if (!normalize_root_identity(root, "incarnation"))
        return false;
    if (auto cut = root.find("cut"); cut != root.end() && !normalize_root_identity(*cut, "cut_id"))
        return false;
    if (auto run = root.find("abandoned_run");
        run != root.end() && !normalize_root_identity(*run, "run_id"))
        return false;
    return true;
}
}
RecoveryReceipt Owner::admit_recovery(RecoveryQuery value) noexcept {
    auto compiled = query(value.descriptors);
    if (compiled.code != Code::ok || value.descriptors.mode != Mode::compile) {
        if (compiled.code == Code::ok)
            compiled.code = Code::invalid_descriptor;
        return {RecoveryCode::invalid_manifest, std::move(compiled)};
    }
    auto decoded = decode_value(std::move(value.snapshot));
    if (!decoded.failure.ok() || !identity(decoded.value, false))
        return {RecoveryCode::invalid_header};
    auto snapshot = std::move(decoded.value);
    auto stored_digest = snapshot["runtime_spec_hash"].get<std::string>();
    if (!value.sequence || snapshot["sequence"].get<std::uint64_t>() != value.sequence ||
        stored_digest != value.stored_digest)
        return {RecoveryCode::identity_mismatch};
    auto upgraded = stored_digest != compiled.digest;
    auto& modules = snapshot["modules"];
    auto descriptors = std::move(value.descriptors);
    descriptors.mode = upgraded ? Mode::upgrade : Mode::exact;
    descriptors.stored_digest = std::move(stored_digest);
    descriptors.stored = stored_modules(modules);
    auto admitted = plan(descriptors);
    if (admitted.code != Code::ok)
        return {RecoveryCode::invalid_manifest, std::move(admitted), upgraded};
    if (!upgraded) {
        // "Readable" is codec compatibility, not identity. Even when the
        // head advertises today's hash, authenticate the recorded versions.
        // Otherwise an old schema relabelled with a current hash bypasses
        // the migration identity check.
        auto recorded = descriptors;
        recorded.mode = Mode::upgrade;
        auto verified = plan(std::move(recorded));
        if (verified.code != Code::ok)
            return {RecoveryCode::invalid_manifest, std::move(verified), false};
    }
    if (upgraded) {
        if (admitted.add_checklist)
            modules.emplace("checklist",
                            Json{{"schema_version", "1"}, {"payload", {{"plan", nullptr}}}});
        snapshot["runtime_spec_hash"] = admitted.digest;
        // Upgraded envelopes must also meet the actual restore payload
        // contract before any module callback or ownership installation.
        descriptors.mode = Mode::exact;
        descriptors.stored_digest.clear();
        descriptors.stored = stored_modules(modules);
        auto exact = plan(std::move(descriptors));
        if (exact.code != Code::ok)
            return {RecoveryCode::invalid_manifest, std::move(exact), false};
    }
    Bytes history, metadata, root_wire;
    std::uint64_t history_count = 0;
    if (value.detach_history) {
        auto memory = modules.find("memory");
        if (memory == modules.end())
            return {RecoveryCode::invalid_history, std::move(admitted), upgraded};
        auto& payload = (*memory)["payload"];
        auto records = payload.find("l1_turns");
        if (records == payload.end() || !records->is_array())
            return {RecoveryCode::invalid_history, std::move(admitted), upgraded};
        history_count = records->size();
        auto detached = encode_value(*records);
        if (!detached.failure.ok())
            return {RecoveryCode::encode_failure, std::move(admitted), upgraded};
        history = std::move(detached.value);
        payload.erase(records);
        if (auto root = payload.find("history_root"); root != payload.end()) {
            if (!root->is_null()) {
                if (!normalize_root(*root))
                    return {RecoveryCode::invalid_history, std::move(admitted), upgraded};
                auto detached_root = encode_value(*root);
                if (!detached_root.failure.ok())
                    return {RecoveryCode::encode_failure, std::move(admitted), upgraded};
                root_wire = std::move(detached_root.value);
            }
            payload.erase(root);
        }
        auto owner = std::move(payload);
        payload = Json::object();
        auto detached_metadata = encode_value(owner);
        if (!detached_metadata.failure.ok())
            return {RecoveryCode::encode_failure, std::move(admitted), upgraded};
        metadata = std::move(detached_metadata.value);
    }
    auto packed = encode_value(snapshot);
    if (!packed.failure.ok())
        return {RecoveryCode::encode_failure, std::move(admitted), upgraded};
    return {RecoveryCode::ok,        std::move(admitted), upgraded,
            std::move(packed.value), std::move(history),  history_count,
            std::move(metadata),     std::move(root_wire)};
}

Receipt Owner::query(Query value) noexcept {
    if (version_ != 1) {
        Receipt out;
        out.code = Code::invalid_descriptor;
        return out;
    }
    if (value.mode != Mode::compile || !value.stored.empty() || !value.stored_digest.empty())
        return plan(std::move(value));
    if (entry_ && entry_->host == value.host && entry_->current == value.current)
        return entry_->compiled;
    if (!retainable(value))
        return plan(std::move(value));
    auto compiled = plan(value);
    if (compiled.code == Code::ok)
        entry_.emplace(Entry{std::move(value.host), std::move(value.current), compiled});
    return compiled;
}

}
