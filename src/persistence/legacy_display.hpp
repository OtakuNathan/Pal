#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace pal::native_v1::persistence::legacy_display {
// Owning parsed DTO; lexical offsets address the supplied source value only.
enum class Kind { string, array, object, constant, number };
struct Node {
    Kind kind{};
    std::size_t first{}, last{};
    std::string text;
    std::vector<Node> children;
    std::vector<std::string> keys;
};
[[nodiscard]] std::optional<Node> parse(std::string_view source);
[[nodiscard]] std::optional<std::string> render(Node const& node, std::string_view source);
[[nodiscard]] std::optional<std::string> display(std::string source);
// Original Python compact, sorted-key, ensure_ascii=False JSON spelling.
// This is distinct from the human display representation and preserves
// arbitrary integer tokens rather than routing them through binary64.
[[nodiscard]] std::optional<std::string> canonical_json(std::string_view source);
}
