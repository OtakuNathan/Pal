#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <variant>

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
// Validated cold inputs for the independent ordinary human session.
// Protocol and provider-specific policy remain with their actual owners.
struct DialogueConfig {
    LoadCode source;
    std::uint64_t fallback_output, context_margin, recovery_attempts;
    std::uint32_t request_ms, compact_ms;
};
enum class DialogueConfigCode {
    load,
    field_diagnostics,
    request_timeout,
    compact_timeout,
    context_margin,
    fallback_output,
    recovery_attempts
};
struct DialogueConfigFailure {
    DialogueConfigCode code;
    LoadCode source;
    std::uint32_t line, column;
    std::vector<FieldDiagnostic> diagnostics;
};
using DialogueConfigReceipt = std::variant<DialogueConfig, DialogueConfigFailure>;
// Cold startup operation. No provider access, runtime execution or Python
// objects are required. Missing and malformed files are distinguishable
// even though the legacy configuration policy uses defaults for both.
[[nodiscard]] LoadReceipt load_runtime_config(std::string path) noexcept;
[[nodiscard]] LoadReceipt parse_runtime_config(std::string contents) noexcept;
// The embedding migration is the only writer of these five authored keys.
// Values are detached from the JSON/Portal wire before entering the editor.
enum class EmbeddingField {
    model_name,
    model_revision,
    text_processing_version,
    local_base_url,
    remote_base_urls
};
using EmbeddingValue = std::variant<std::string, std::vector<std::string>>;
struct EmbeddingEdit {
    EmbeddingField field;
    EmbeddingValue value;
};
enum class EmbeddingEditCode {
    invalid_source,
    invalid_patch,
    invalid_target,
    changed_unmanaged_data
};
struct EmbeddingRender {
    std::string bytes;
    RuntimeConfig configuration;
};
using EmbeddingRenderReceipt = std::variant<EmbeddingRender, EmbeddingEditCode>;
[[nodiscard]] EmbeddingRenderReceipt
render_embedding_config(std::string source, std::vector<EmbeddingEdit> edits) noexcept;

// Startup owns one immutable typed value and its original load evidence.
// Consumers obtain detached values; they cannot mutate or reload this owner.
class Owner {
    const LoadReceipt receipt_;

  public:
    explicit Owner(std::string path) noexcept;
    [[nodiscard]] LoadReceipt read() const;
    [[nodiscard]] RuntimeConfig value() const;
    [[nodiscard]] DialogueConfigReceipt dialogue() const;
};
}
