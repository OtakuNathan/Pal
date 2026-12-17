#pragma once
#include "pal_native/model_settings_values.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::model::endpoints {
struct Row {
#define PAL_ENDPOINT_TEXT(field) std::string field;
#define PAL_ENDPOINT_OPTIONAL_TEXT(field) std::optional<std::string> field;
#define PAL_ENDPOINT_OPTIONAL_INT(field) std::optional<std::int64_t> field;
#define PAL_ENDPOINT_INT(field) std::int64_t field = 0;
#define PAL_ENDPOINT_BOOL(field) bool field = false;
#define PAL_ENDPOINT_JSON(field) std::string field;
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
    bool operator==(Row const&) const = default;
};
struct Query {
    bool enabled_only = true;
};
struct Inventory {
    settings::Code code = settings::Code::ok;
    int sqlite_code = 0;
    std::string diagnostic;
    std::vector<Row> rows;
    explicit operator bool() const noexcept {
        return code == settings::Code::ok;
    }
};
struct RevisionKey {
    std::string endpoint_id;
    std::uint64_t token{};
};
struct RevisionQuery {
    bool enabled_only = true;
    std::vector<RevisionKey> known;
};
struct RevisionRow {
    RevisionKey key;
    std::optional<Row> changed;
};
struct RevisionInventory {
    settings::Code code = settings::Code::ok;
    int sqlite_code = 0;
    std::string diagnostic;
    std::vector<RevisionRow> rows;
};

}
