#include "journal.hpp"
#include "runtime_key.hpp"
#ifdef PAL_NATIVE_BOOTSTRAP_RESTORE_TEST
#include "pal_native/resident_manifest.hpp"
#endif
#include <filesystem>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Private checkpoint fixture must compile without exceptions
#endif
using namespace pal::native_v1::persistence;
int main(int argc, char** argv) {
    if (argc != 2 && argc != 3)
        return 2;
    std::string mode;
#ifdef PAL_NATIVE_BOOTSTRAP_RESTORE_TEST
    if (argc == 3) {
        mode = argv[2];
        if (mode != "saved-root" && mode != "legacy-root" && mode != "bad-root" &&
            mode != "bad-ledger")
            return 2;
    }
#else
    if (argc != 2)
        return 2;
#endif
    // Test data only. Never overwrite an existing runtime directory.
    std::error_code error;
    if (!std::filesystem::is_empty(argv[1], error) || error)
        return 2;
    auto key = runtime_key::resolve(argv[1], runtime_key::Policy::create_if_pristine);
    if (!key.failure.ok() || !key.key)
        return 3;
    Journal journal(argv[1], std::move(*key.key), false);
    Json snapshot = {
        {"schema_version", "1"},
        {"logical_coroutine_id", "pal:resident"},
        {"workflow_id", "pal:resident"},
        {"stage_key", "fixture"},
        {"sequence", 1},
        {"producer_fencing_token", 1},
        {"runtime_spec_hash", "PRIVATE_FIXTURE_VALUE"},
        {"modules",
         {{"memory", {{"schema_version", "6"}, {"payload", {{"l1_turns", Json::array()}}}}}}}};
#ifdef PAL_NATIVE_BOOTSTRAP_RESTORE_TEST
    if (!mode.empty()) {
        auto receipt = manifest::plan(
            {"pal:resident", {{"memory", "6", {"6"}, 100}}, manifest::Mode::compile, {}, {}});
        if (receipt.code != manifest::Code::ok)
            return 6;
        snapshot["runtime_spec_hash"] = receipt.digest;
        auto& payload = snapshot["modules"]["memory"]["payload"];
        payload["l1_turns"] = Json::array({{{"turn_id", "PRIVATE_SAVED_TURN"},
                                            {"state", "settled"},
                                            {"revision", 1},
                                            {"metadata", Json::object()},
                                            {"messages", Json::array()}},
                                           {{"turn_id", "PRIVATE_TAIL"},
                                            {"state", "settled"},
                                            {"revision", 2},
                                            {"metadata", Json::object()},
                                            {"messages", Json::array()}}});
        if (mode != "legacy-root")
            payload["history_root"] = {{"incarnation", "PRIVATE_INCARNATION"},
                                       {"left_generation", 3},
                                       {"cut",
                                        {{"turn_count", 1},
                                         {"intra_messages", 0},
                                         {"revision", 2},
                                         {"cut_id", "PRIVATE_CUT"}}}};
        if (mode == "bad-root")
            payload["history_root"]["cut"]["revision"] = true;
    }
#endif
    for (unsigned sequence = 1; sequence <= 2; ++sequence) {
        snapshot["modules"]["memory"]["payload"]["context_epoch"] =
            mode == "bad-ledger" && sequence == 2 ? Json(-1) : Json(sequence);
        auto packed = encode_value(snapshot);
        if (!packed.failure.ok())
            return 4;
        auto receipt = journal.save({std::move(packed.value)}, false);
        if (!receipt.failure.ok() || receipt.sequence != sequence)
            return 5;
    }
    journal.close();
}
