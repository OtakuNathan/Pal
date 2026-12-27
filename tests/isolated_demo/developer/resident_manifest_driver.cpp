#include "pal_native/resident_manifest.hpp"
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "pal_native/archive_plan.hpp"
#include <nlohmann/json.hpp>
#include <thread>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Resident manifest driver must compile without exceptions
#endif
using namespace pal::native_v1::persistence::manifest;
int main() {
    Query query{"pal:resident",
                {{"memory", "6", {"5", "6"}, 20},
                 {"checklist", "1", {"1"}, 10},
                 {"中文", "v\"\\", {"v\"\\"}, 10}},
                Mode::compile,
                {},
                {}};
    auto compiled = plan(query);
    if (compiled.code != Code::ok ||
        compiled.digest != "de13964e79ed51f9692714e0208ce5a542b5f91d777328c885af0a38133a03b0" ||
        compiled.order != std::vector<std::string>{"checklist", "中文", "memory"})
        return 1;
    Owner owner(1);
    {
        using Json = nlohmann::json;
        Query current{"pal:resident",
                      {{"memory", "6", {"5", "6"}, 20}, {"checklist", "1", {"1"}, 10}},
                      Mode::compile,
                      {},
                      {}};
        Query old{"pal:resident", {{"memory", "5", {"5"}, 20}}, Mode::compile, {}, {}};
        auto digest = plan(old).digest;
        Json snapshot = {
            {"schema_version", "1"},
            {"logical_coroutine_id", "pal:resident"},
            {"workflow_id", "resident"},
            {"stage_key", "snapshot"},
            {"sequence", 2},
            {"producer_fencing_token", 1},
            {"runtime_spec_hash", digest},
            {"modules", {{"memory", {{"schema_version", 5}, {"payload", {{"text", "value"}}}}}}}};
        auto recovery = owner.admit_recovery({current, 2, digest, Json::to_msgpack(snapshot)});
        if (recovery.code != RecoveryCode::ok || !recovery.upgraded ||
            !recovery.manifest.add_checklist || !recovery.memory_metadata.empty() ||
            !recovery.history_root.empty())
            return 80;
        auto restored = Json::from_msgpack(recovery.snapshot, true, false);
        if (restored.is_discarded() ||
            restored["modules"]["memory"] != snapshot["modules"]["memory"] ||
            restored["modules"]["checklist"]["payload"]["plan"] != nullptr ||
            restored["runtime_spec_hash"] != plan(current).digest)
            return 81;
        // A readable historical payload is not a current-schema envelope.
        // The upgraded detached value must be recaptured by its owner, not
        // re-admitted as if those recorded schema versions had changed.
        auto relabel =
            owner.admit_recovery({current, 2, plan(current).digest, Json::to_msgpack(restored)});
        if (relabel.code != RecoveryCode::invalid_manifest ||
            relabel.manifest.code != Code::hash_mismatch || !relabel.snapshot.empty())
            return 87;
        restored["modules"]["memory"]["schema_version"] = "6";
        auto exact =
            owner.admit_recovery({current, 2, plan(current).digest, Json::to_msgpack(restored)});
        if (exact.code != RecoveryCode::ok || exact.upgraded)
            return 88;
        auto absent = owner.admit_recovery({current, 2, digest, Json::to_msgpack(snapshot), true});
        if (absent.code != RecoveryCode::invalid_history || !absent.snapshot.empty() ||
            !absent.history.empty())
            return 84;
        auto records = Json::array({Json{{"turn_id", "saved"}, {"messages", Json::array()}}});
        snapshot["modules"]["memory"]["payload"]["l1_turns"] = records;
        auto detached =
            owner.admit_recovery({current, 2, digest, Json::to_msgpack(snapshot), true});
        if (detached.code != RecoveryCode::ok || !detached.upgraded ||
            detached.history_count != 1 || !detached.history_root.empty())
            return 85;
        auto shell = Json::from_msgpack(detached.snapshot, true, false);
        auto saved = Json::from_msgpack(detached.history, true, false);
        auto metadata = Json::from_msgpack(detached.memory_metadata, true, false);
        if (shell.is_discarded() || shell["modules"]["memory"]["payload"].contains("l1_turns") ||
            saved != records || shell["modules"]["memory"]["payload"].contains("text") ||
            metadata != Json{{"text", "value"}} ||
            shell["runtime_spec_hash"] != plan(current).digest)
            return 86;
        auto ordered_records = nlohmann::ordered_json::array({nlohmann::ordered_json{
            {"turn_id", "saved"},
            {"messages",
             nlohmann::ordered_json::array({nlohmann::ordered_json{
                 {"role", "assistant"},
                 {"replay", nlohmann::ordered_json{
                                {"content", nlohmann::ordered_json::array({nlohmann::ordered_json{
                                                {"type", "tool_use"},
                                                {"id", "call_1"},
                                                {"name", "edit_file"},
                                                {"input", nlohmann::ordered_json{
                                                              {"path", "a.py"},
                                                              {"target", "foo"},
                                                              {"replacement", "bar"}}}}})}}}}})}}});
        auto ordered_snapshot =
            nlohmann::ordered_json::from_msgpack(Json::to_msgpack(snapshot), true, false);
        ordered_snapshot["modules"]["memory"]["payload"]["l1_turns"] = ordered_records;
        auto detached_ordered = owner.admit_recovery(
            {current, 2, digest, nlohmann::ordered_json::to_msgpack(ordered_snapshot), true});
        if (detached_ordered.code != RecoveryCode::ok || detached_ordered.history_count != 1)
            return 89;
        auto detached_parsed =
            nlohmann::ordered_json::from_msgpack(detached_ordered.history, true, false);
        if (detached_parsed.is_discarded() || detached_parsed.dump() != ordered_records.dump())
            return 90;
        auto bad = owner.admit_recovery({current, 3, digest, Json::to_msgpack(snapshot)});
        if (bad.code != RecoveryCode::identity_mismatch || !bad.snapshot.empty())
            return 82;
        snapshot["modules"]["memory"]["payload"] = "invalid";
        bad = owner.admit_recovery({current, 2, digest, Json::to_msgpack(snapshot)});
        if (bad.code != RecoveryCode::invalid_manifest ||
            bad.manifest.code != Code::invalid_payload || !bad.snapshot.empty())
            return 83;
    }
    for (unsigned i = 0; i < 2; ++i) {
        auto receipt = owner.query(query);
        if (receipt.code != Code::ok || receipt.digest != compiled.digest ||
            receipt.order != compiled.order)
            return 40;
    }
    auto reordered = query;
    reordered.current.front().order = 0;
    auto changed_order = owner.query(std::move(reordered));
    if (changed_order.code != Code::ok || changed_order.digest != compiled.digest ||
        changed_order.order.front() != "memory")
        return 41;
    auto invalid_compile = query;
    invalid_compile.stored_digest = "not empty";
    if (owner.query(std::move(invalid_compile)).code != Code::invalid_descriptor ||
        Owner(0).query(query).code != Code::invalid_descriptor)
        return 42;
    auto large = query;
    large.current.front().schema.assign(70000, 'x');
    if (owner.query(large).digest != plan(large).digest ||
        owner.query(query).digest != compiled.digest)
        return 43;
    auto duplicate = query;
    duplicate.current.push_back(duplicate.current.front());
    if (plan(std::move(duplicate)).code != Code::duplicate_module)
        return 2;
    query.mode = Mode::exact;
    query.stored = {
        {"memory", "5", true, true}, {"checklist", "1", true, true}, {"中文", "v\"\\", true, true}};
    if (plan(query).code != Code::ok)
        return 3;
    query.stored[0].payload = false;
    if (plan(query).code != Code::invalid_payload)
        return 4;
    query.stored[0].payload = true;
    query.stored[0].schema = "4";
    if (plan(query).code != Code::unsupported_schema)
        return 5;
    query.stored[0].schema = "5";
    query.stored.erase(query.stored.begin() + 1);
    if (plan(query).code != Code::module_set)
        return 6;
    query.mode = Mode::upgrade;
    query.stored_digest = "6df978aa9c1e7a7aa5fc848a9642f8a72ebfca3e7c8a2563ee60ea06dcfca035";
    auto upgraded = plan(query);
    if (upgraded.code != Code::ok || !upgraded.add_checklist ||
        upgraded.digest != compiled.digest || upgraded.legacy_digest != query.stored_digest)
        return 7;
    auto bad = query;
    bad.stored_digest[0] = '0';
    if (plan(std::move(bad)).code != Code::hash_mismatch)
        return 8;
    bad = query;
    bad.stored.push_back({"other", "1", true, true});
    if (plan(std::move(bad)).code != Code::module_set)
        return 9;
    bad = query;
    bad.stored[0].record = false;
    if (plan(std::move(bad)).code != Code::invalid_record)
        return 10;
    bad = query;
    bad.stored.pop_back();
    if (plan(std::move(bad)).code != Code::module_set)
        return 11;
    // Independent MessagePack header fixture, including a zero sequence.
    constexpr char raw[] = "\x88"
                           "\xae"
                           "schema_version"
                           "\xa1"
                           "1"
                           "\xb4"
                           "logical_coroutine_id"
                           "\xac"
                           "pal:resident"
                           "\xab"
                           "workflow_id"
                           "\xa8"
                           "resident"
                           "\xa9"
                           "stage_key"
                           "\xa8"
                           "snapshot"
                           "\xa8"
                           "sequence"
                           "\x00"
                           "\xb6"
                           "producer_fencing_token"
                           "\x01"
                           "\xb1"
                           "runtime_spec_hash"
                           "\xa6"
                           "digest"
                           "\xa7"
                           "modules"
                           "\x80";
    std::vector<unsigned char> header(raw, raw + sizeof(raw) - 1);
    if (validate_header({header, {}}) != HeaderCode::ok ||
        validate_header({header, header}) != HeaderCode::ok)
        return 12;
    auto wrong = header;
    wrong[wrong.size() - 10] = 'D';
    if (validate_header({header, wrong}) != HeaderCode::identity_mismatch)
        return 13;
    header.pop_back();
    if (validate_header({header, {}}) != HeaderCode::invalid)
        return 14;
    namespace meta = pal::native_v1::persistence::memory_metadata;
    constexpr char metadata[] = "\x81"
                                "\xad"
                                "context_epoch"
                                "\x07";
    auto decoded = meta::decode({{metadata, metadata + sizeof(metadata) - 1}});
    if (decoded.code != meta::Code::ok || decoded.context_epoch != 7 || !decoded.receipts.empty())
        return 15;
    auto refused = meta::decode({{metadata, metadata + sizeof(metadata) - 2}});
    if (refused.code != meta::Code::invalid_wire || refused.context_epoch ||
        !refused.receipts.empty())
        return 16;
    constexpr char invalid_projection[] = "\x81"
                                          "\xaa"
                                          "l2_entries"
                                          "\x91"
                                          "\x80";
    auto legacy =
        meta::decode({{invalid_projection, invalid_projection + sizeof(invalid_projection) - 1},
                      meta::Projection::retired});
    if (legacy.code != meta::Code::invalid_legacy_projection || legacy.field != "l2_entries")
        return 17;
    meta::CompactionRecord durable{"op",      "installed",  1,         2,
                                   "summary", "source",     "turn",    3,
                                   {"old"},   {"snapshot"}, "pending", "time"};
    auto written = meta::encode({9, {"z", "a"}, {durable}});
    if (written.code != meta::EncodeCode::ok || written.bytes.empty())
        return 31;
    auto readback = meta::decode({std::move(written.bytes)});
    if (readback.code != meta::Code::ok || readback.context_epoch != 9 ||
        readback.background_ids != std::vector<std::string>{"a", "z"} ||
        readback.receipts.size() != 1 || readback.receipts[0].op_id != "op" ||
        readback.receipts[0].removed_result_refs != std::vector<std::string>{"snapshot"})
        return 32;
    meta::Owner metadata_owner;
    if (metadata_owner.replace({9, {"z", "a", "z"}, {durable}}).code != meta::Code::ok)
        return 80;
    auto snapshot = metadata_owner.read();
    if (snapshot.context_epoch != 9 ||
        snapshot.background_ids != std::vector<std::string>{"a", "z"} ||
        snapshot.receipts.size() != 1)
        return 81;
    snapshot.receipts.clear();
    if (metadata_owner.read().receipts.size() != 1)
        return 82;
    if (metadata_owner.replace({10, {"a"}, {durable, durable}}).code !=
            meta::Code::identity_mismatch ||
        metadata_owner.read().context_epoch != 9)
        return 83;
    meta::Code foreign = meta::Code::ok;
    std::thread worker([&] { foreign = metadata_owner.replace({10, {"b"}, {}}).code; });
    worker.join();
    if (foreign != meta::Code::wrong_owner || metadata_owner.read().context_epoch != 9)
        return 84;
    namespace archive = pal::native_v1::persistence::archive;
    archive::Query archive_query{
        "current",
        {{"current", "live"}},
        {"summary"},
        {{archive::Kind::compact, archive::State::prepared, "late", "old", {}, {"a"}},
         {archive::Kind::reset,
          archive::State::prepared,
          "reset",
          "old",
          std::string("current"),
          {"a"}},
         {archive::Kind::compact, archive::State::prepared, "summary", "current", {}, {"live"}},
         {archive::Kind::compact, archive::State::prepared, "uncertain", "old", {}, {"b"}}}};
    auto planned = archive::plan(archive_query);
    if (planned.code != archive::Code::ok || planned.decisions.size() != 4)
        return 18;
    using D = archive::Disposition;
    if (planned.decisions[0].index != 1 || planned.decisions[0].disposition != D::publish ||
        planned.decisions[1].index != 2 || planned.decisions[1].disposition != D::overlap ||
        planned.decisions[2].index != 0 || planned.decisions[2].disposition != D::retire_covered ||
        planned.decisions[3].index != 3 || planned.decisions[3].disposition != D::verify_published)
        return 19;
    archive_query.batches.back().kind = static_cast<archive::Kind>(99);
    auto invalid = archive::plan(std::move(archive_query));
    if (invalid.code != archive::Code::invalid || !invalid.decisions.empty())
        return 20;
    archive::AdmissionQuery admission;
    admission.filename = "9bf5a24e4aa779981ac41f1a0f8713ec758e12df95fa51866869849c06e51175.json";
    admission.kind = "reset";
    admission.state = "prepared";
    admission.operation = "operation";
    admission.source = "old";
    admission.target = "current";
    admission.timezone = "UTC";
    admission.rows = std::vector<archive::RowFacts>{{"message", "a", "old"}};
    auto admitted = archive::admit(admission);
    if (admitted.code != archive::AdmissionCode::ok || !admitted.batch ||
        admitted.batch->message_ids != std::vector<std::string>{"a"})
        return 21;
    auto wrong_name = admission;
    wrong_name.filename[0] = '0';
    if (archive::admit(std::move(wrong_name)).code != archive::AdmissionCode::invalid_batch)
        return 22;
    auto valid_batch = admission;
    admission.rows->push_back({"message", "b", "foreign"});
    auto refused_batch = archive::admit(admission);
    if (refused_batch.code != archive::AdmissionCode::invalid_record || refused_batch.batch)
        return 23;
    auto inventory = archive::admit_and_plan({"current", {}, {}, {valid_batch}});
    if (inventory.code != archive::Code::ok || inventory.decisions.size() != 1 ||
        inventory.decisions.front().disposition != D::publish)
        return 24;
    auto bad_inventory = archive::admit_and_plan(
        {"current", {}, {}, {std::move(valid_batch), std::move(admission)}});
    if (bad_inventory.code != archive::Code::invalid_record || !bad_inventory.decisions.empty())
        return 25;
}
