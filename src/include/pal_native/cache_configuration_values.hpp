#pragma once
#include "pal_native/model_settings_values.hpp"
#include <optional>
#include <string>

namespace pal::native_v1::model::cache_configuration {
enum class Mode { reminder, keep_alive };
struct Patch {
    std::optional<Mode> mode;
    std::optional<bool> enabled;
    std::optional<std::string> lead_seconds, min_prefix_tokens;
    [[nodiscard]] bool empty() const noexcept {
        return !mode && !enabled && !lead_seconds && !min_prefix_tokens;
    }
};
struct View {
    Mode mode = Mode::reminder;
    bool enabled = true;
    std::string lead_seconds = "300", min_prefix_tokens = "32768";
};
struct Command {
    Patch patch;
    std::string timestamp;
};
struct Receipt {
    settings::Reply storage;
    std::optional<View> previous{}, current{};
};
}
