#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace pal::native_v1::config {
struct RuntimeConfig {
#define PAL_CONFIG_INT(section, key, field, initial) std::int64_t field = initial;
#define PAL_CONFIG_FLOAT(section, key, field, initial) double field = initial;
#define PAL_CONFIG_TEXT(section, key, field, initial) std::string field = initial;
#define PAL_CONFIG_SCHEDULE(section, key, field, ...) std::vector<double> field{__VA_ARGS__};
#define PAL_CONFIG_URLS(section, key, legacy, field) std::vector<std::string> field;
#include "pal_native/runtime_config_fields.def"
#undef PAL_CONFIG_INT
#undef PAL_CONFIG_FLOAT
#undef PAL_CONFIG_TEXT
#undef PAL_CONFIG_SCHEDULE
#undef PAL_CONFIG_URLS
};
enum class LoadCode { loaded, missing, unreadable, malformed };
enum class FieldCode { invalid_section, invalid_value, dropped_entry };
struct FieldDiagnostic {
  std::string field;
  FieldCode code;
};
struct LoadReceipt {
  LoadCode code = LoadCode::missing;
  std::uint32_t line = 0, column = 0;
  RuntimeConfig value;
  std::vector<FieldDiagnostic> diagnostics;
};
// Cold startup operation. No provider access, runtime execution or Python
// objects are required. Missing and malformed files are distinguishable
// even though the legacy configuration policy uses defaults for both.
[[nodiscard]] LoadReceipt load_runtime_config(std::string path) noexcept;
// Startup owns one immutable typed value and its original load evidence.
// Consumers obtain detached values; they cannot mutate or reload this owner.
class Owner {
  const LoadReceipt receipt_;

public:
  explicit Owner(std::string path) noexcept;
  [[nodiscard]] LoadReceipt read() const;
  [[nodiscard]] RuntimeConfig value() const;
};
}
