#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "endpoint_migration_fence.hpp"
#include "../model/endpoint_inventory.hpp"
#include "../persistence/legacy_display.hpp"
#include "../persistence/io.hpp"
#include <array>
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace e = model::endpoints;
using Json = nlohmann::ordered_json;
int error(std::string_view stage, int code, int system) {
    auto output =
        Json{{"status", "error"}, {"stage", stage}, {"code", code}, {"system", system}}.dump();
    stdio::line(stderr, {"pal-native llm: ", output.c_str()});
    return 2;
}
int inventory_error(e::InventoryFault fault) {
    static constexpr std::string_view stages[] = {"open",      "begin",  "schema",
                                                  "catalogue", "active", "finish"};
    auto output = Json{{"status", "error"},
                       {"stage", "inventory"},
                       {"inventory_stage", stages[static_cast<unsigned>(fault.stage)]},
                       {"storage_code", static_cast<int>(fault.code)},
                       {"sqlite_code", fault.sqlite_code}}
                      .dump();
    stdio::line(stderr, {"pal-native llm: ", output.c_str()});
    return 2;
}
Json optional_text(std::optional<std::string> value) {
    return value ? Json(*transfer::move(value)) : Json(nullptr);
}
Json optional_int(std::optional<std::int64_t> value) {
    return value ? Json(*value) : Json(nullptr);
}
std::optional<std::string> row_json(e::Row row, bool active) {
    using namespace persistence::legacy_display;
    auto capabilities = parse(row.capabilities_blob), levels = parse(row.thinking_levels_blob);
    if (!capabilities || !levels ||
        !(capabilities->kind == Kind::object ||
          (capabilities->kind == Kind::constant && capabilities->text == "None")) ||
        levels->kind != Kind::array)
        return {};
    auto cap_json = capabilities->kind == Kind::object ? canonical_json(row.capabilities_blob)
                                                       : std::optional<std::string>("{}");
    auto level_json = canonical_json(row.thinking_levels_blob);
    if (!cap_json || !level_json)
        return {};
    // Only the original CLI's public fields. Auth references, raw secrets
    // and model images are not part of this diagnostic contract.
    Json values{{"endpoint_id", std::exchange(row.endpoint_id, {})},
                {"model_id", std::exchange(row.model_id, {})},
                {"provider", std::exchange(row.provider, {})},
                {"display_name", optional_text(std::exchange(row.display_name, {}))},
                {"wire_shape", std::exchange(row.wire_shape, {})},
                {"transport", std::exchange(row.transport, {})},
                {"base_url", std::exchange(row.base_url, {})},
                {"context_window", optional_int(row.context_window)},
                {"max_output_tokens", optional_int(row.max_output_tokens)},
                {"thinking_levels", nullptr},
                {"default_thinking_level", std::exchange(row.default_thinking_level, {})},
                {"supports_tools", row.supports_tools},
                {"supports_streaming", row.supports_streaming},
                {"supports_vision", row.supports_vision},
                {"priority", row.priority},
                {"enabled", row.enabled},
                {"active", active},
                {"capabilities", nullptr}};
    std::string result = "{";
    bool first = true;
    for (auto value = values.begin(); value != values.end(); ++value) {
        if (!first)
            result += ',';
        first = false;
        result += Json(value.key()).dump();
        result += ':';
        if (value.key() == "thinking_levels")
            result += *level_json;
        else if (value.key() == "capabilities")
            result += *cap_json;
        else
            result += value->dump();
    }
    result += '}';
    return result;
}
std::size_t characters(std::string_view text) {
    // All text has already passed the persisted declaration's UTF-8 check.
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](unsigned char c) { return (c & 0xc0) != 0x80; }));
}
std::string table(e::PersistedInventory inventory) {
    if (inventory.rows.empty())
        return "No configured LLM endpoints.\n";
    using Columns = std::array<std::string, 8>;
    std::vector<Columns> lines{
        {"ACTIVE", "ENDPOINT", "MODEL", "PROVIDER", "SHAPE", "TRANSPORT", "PRIORITY", "ENABLED"}};
    for (auto row = inventory.rows.begin(); row != inventory.rows.end(); ++row) {
        bool active = inventory.active == row->endpoint_id;
        lines.push_back({active ? "*" : "", std::exchange(row->endpoint_id, {}),
                         std::exchange(row->model_id, {}), std::exchange(row->provider, {}),
                         std::exchange(row->wire_shape, {}), std::exchange(row->transport, {}),
                         std::to_string(row->priority), row->enabled ? "yes" : "no"});
    }
    std::array<std::size_t, 8> width{};
    for (auto line = lines.cbegin(); line != lines.cend(); ++line)
        for (std::size_t i = 0; i < width.size(); ++i)
            width[i] = std::max(width[i], characters((*line)[i]));
    std::string result;
    auto append = [width, out = &result](Columns const* line) {
        for (std::size_t i = 0; i < width.size(); ++i) {
            if (i)
                *out += "  ";
            auto count = characters((*line)[i]);
            *out += (*line)[i];
            if (i + 1 < width.size())
                out->append(width[i] - count, ' ');
        }
        *out += '\n';
    };
    append(&lines.front());
    Columns separators;
    for (std::size_t i = 0; i < width.size(); ++i)
        separators[i].assign(width[i], '-');
    append(&separators);
    for (std::size_t i = 1; i < lines.size(); ++i)
        append(&lines[i]);
    return result;
}
}
int inspect_endpoints(std::string root, bool all, bool json) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec)
        return error("root", 1, ec.value());
    persistence::Descriptor descriptor(::pal::native_v1::posix::open_file(
        directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!descriptor.valid())
        return error("root", 1, errno);
    if (auto marker = inspect_endpoint_migration_marker(descriptor.get()))
        return error("endpoint_migration", static_cast<int>(marker->code), marker->system);
    auto database = directory / "pal.sqlite3";
    if (!std::filesystem::is_regular_file(database, ec) || ec)
        return error("database", 1, ec.value());
    auto outcome = e::inspect_persisted(database.string(), all);
    if (auto* fault = std::get_if<e::InventoryFault>(&outcome))
        return inventory_error(*fault);
    // Observe the same migration marker again after the coherent database
    // snapshot, before emitting any rows. Inspection never claims the
    // exclusive resident runtime lease or opens the credential store.
    if (auto marker = inspect_endpoint_migration_marker(descriptor.get()))
        return error("endpoint_migration", static_cast<int>(marker->code), marker->system);
    if (auto close_error = descriptor.close())
        return error("root_close", 1, close_error);
    auto inventory = std::get<e::PersistedInventory>(transfer::move(outcome));
    std::string output;
    if (json) {
        output.assign("{\"active_endpoint_id\":" + optional_text(inventory.active).dump() +
                      ",\"items\":[");
        bool first = true;
        for (auto row = inventory.rows.begin(); row != inventory.rows.end(); ++row) {
            bool active = inventory.active == row->endpoint_id;
            auto value = row_json(std::exchange(*row, {}), active);
            if (!value)
                return error("projection", 1, 0);
            if (!first)
                output += ',';
            first = false;
            output += *value;
        }
        output += "]}\n";
    } else
        output.assign(table(transfer::move(inventory)));
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return error("output", 1, errno);
    return 0;
}
}
