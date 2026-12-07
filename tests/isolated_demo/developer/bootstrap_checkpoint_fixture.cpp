#include "journal.hpp"
#include "runtime_key.hpp"
#include <filesystem>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Private checkpoint fixture must compile without exceptions
#endif
using namespace pal::native_v1::persistence;
int main(int argc, char** argv) {
  if(argc != 2) return 2;
  // Test data only. Never overwrite an existing runtime directory.
  std::error_code error;
  if(!std::filesystem::is_empty(argv[1], error) || error) return 2;
  auto key = runtime_key::resolve(argv[1], runtime_key::Policy::create_if_pristine);
  if(!key.failure.ok() || !key.key) return 3;
  Journal journal(argv[1], std::move(*key.key), false);
  Json snapshot = {{"schema_version", "1"},
                   {"logical_coroutine_id", "pal:resident"},
                   {"workflow_id", "pal:resident"},
                   {"stage_key", "fixture"},
                   {"sequence", 1},
                   {"producer_fencing_token", 1},
                   {"runtime_spec_hash", "PRIVATE_FIXTURE_VALUE"},
                   {"modules", {{"memory", {{"schema_version", "6"}, {"payload", {{"l1_turns", Json::array()}}}}}}}};
  for(unsigned sequence = 1; sequence <= 2; ++sequence) {
    snapshot["modules"]["memory"]["payload"]["context_epoch"] = sequence;
    auto packed = encode_value(snapshot);
    if(!packed.failure.ok()) return 4;
    auto receipt = journal.save({std::move(packed.value)}, false);
    if(!receipt.failure.ok() || receipt.sequence != sequence) return 5;
  }
  journal.close();
}
