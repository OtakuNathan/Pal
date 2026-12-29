#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::config::packages {
enum class Kind { builtin, plugin, provider };
struct Record {
    Kind kind;
    std::string id;
};
struct Jobs {
    std::optional<std::string> id;
};
struct Failure {
    std::string diagnostic;
    int system{};
};
using Outcome = std::variant<ir::Json, Failure>;
[[nodiscard]] bool package_id(std::string_view value) noexcept;
[[nodiscard]] bool job_id(std::string_view value) noexcept;
[[nodiscard]] Outcome project_record(ir::Json value);
// Read committed records only. The package owner supplies live membership,
// never a status inferred from timestamps or process identifiers.
[[nodiscard]] Outcome inspect(std::string root, std::variant<Record, Jobs> query,
                              std::optional<std::string> active);
[[nodiscard]] inline Outcome inspect(std::string root, std::variant<Record, Jobs> query) {
    return inspect(transfer::move(root), transfer::move(query), {});
}

}
