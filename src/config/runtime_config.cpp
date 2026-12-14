#include "pal_native/runtime_config.hpp"
#include "pal_native/text_trim.hpp"
#include <toml++/toml.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#if defined(PAL_NATIVE_REQUIRE_CONFIG_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Runtime configuration must compile without exceptions
#endif
#if TOML_LIB_MAJOR != 3
#error Runtime configuration requires toml++ 3.x
#endif
#if TOML_EXCEPTIONS
#error Runtime configuration parser must use explicit outcomes
#endif

namespace pal::native_v1::config {
namespace {
std::optional<std::string> numeric_string(std::string value) {
    value = text::strip(std::move(value));
    if (value.empty())
        return {};
    std::string result;
    result.reserve(value.size());
    auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '_') {
            if (i == 0 || i + 1 == value.size() || !digit(value[i - 1]) || !digit(value[i + 1]))
                return {};
            continue;
        }
        result.push_back(value[i]);
    }
    if (result.starts_with('+')) {
        result.erase(0, 1);
        if (result.starts_with('+') || result.starts_with('-'))
            return {};
    }
    if (result.empty())
        return {};
    return result;
}
std::optional<std::int64_t> integer(toml::node const* node) {
    if (auto value = node->as_integer())
        return value->get();
    if (auto value = node->as_boolean())
        return value->get() ? 1 : 0;
    if (auto value = node->as_floating_point()) {
        auto number = value->get();
        // The upper bound is exclusive: int64 max rounds to 2^63 in double.
        if (!std::isfinite(number) || number < -9223372036854775808.0 ||
            number >= 9223372036854775808.0)
            return {};
        return static_cast<std::int64_t>(number);
    }
    if (auto value = node->as_string()) {
        auto raw = numeric_string(value->get());
        if (!raw)
            return {};
        std::int64_t number{};
        auto end = raw->data() + raw->size();
        auto parsed = std::from_chars(raw->data(), end, number);
        if (parsed.ec == std::errc{} && parsed.ptr == end)
            return number;
    }
    return {};
}
std::optional<double> number(toml::node const* node) {
    double result;
    if (auto value = node->as_floating_point())
        result = value->get();
    else if (auto value = node->as_integer())
        result = static_cast<double>(value->get());
    else if (auto value = node->as_boolean())
        result = value->get() ? 1.0 : 0.0;
    else if (auto value = node->as_string()) {
        auto raw = numeric_string(value->get());
        if (!raw)
            return {};
        auto end = raw->data() + raw->size();
        auto parsed = std::from_chars(raw->data(), end, result, std::chars_format::general);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
            return {};
    } else
        return {};
    return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
}
std::string float_text(double value) {
    if (std::isnan(value))
        return "nan";
    if (std::isinf(value))
        return value < 0 ? "-inf" : "inf";
    char buffer[128];
    auto magnitude = std::abs(value);
    auto format = magnitude == 0 || (magnitude >= 1e-4 && magnitude < 1e16)
                      ? std::chars_format::fixed
                      : std::chars_format::scientific;
    auto out = std::to_chars(buffer, buffer + sizeof(buffer), value, format);
    if (out.ec != std::errc{})
        return {};
    std::string result(buffer, out.ptr);
    if (result.find_first_of(".e") == std::string::npos)
        result += ".0";
    return result;
}
std::string date_text(toml::date value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u", static_cast<unsigned>(value.year),
                  static_cast<unsigned>(value.month), static_cast<unsigned>(value.day));
    return buffer;
}
std::string time_text(toml::time value) {
    char buffer[32];
    auto count =
        std::snprintf(buffer, sizeof(buffer), "%02u:%02u:%02u", static_cast<unsigned>(value.hour),
                      static_cast<unsigned>(value.minute), static_cast<unsigned>(value.second));
    auto microseconds = value.nanosecond / 1000;
    if (count > 0 && microseconds)
        std::snprintf(buffer + count, sizeof(buffer) - static_cast<std::size_t>(count), ".%06u",
                      microseconds);
    return buffer;
}
std::optional<std::string> scalar_text(toml::node const* node) {
    if (auto value = node->as_string())
        return value->get();
    if (auto value = node->as_integer())
        return std::to_string(value->get());
    if (auto value = node->as_boolean())
        return value->get() ? "True" : "False";
    if (auto value = node->as_floating_point())
        return float_text(value->get());
    if (auto value = node->as_date())
        return date_text(value->get());
    if (auto value = node->as_time())
        return time_text(value->get());
    if (auto value = node->as_date_time()) {
        auto date = value->get();
        auto result = date_text(date.date) + " " + time_text(date.time);
        if (date.offset) {
            int minutes = date.offset->minutes;
            char buffer[16];
            auto absolute = std::abs(minutes);
            std::snprintf(buffer, sizeof(buffer), "%c%02d:%02d", minutes < 0 ? '-' : '+',
                          absolute / 60, absolute % 60);
            result += buffer;
        }
        return result;
    }
    return {};
}
bool falsey(toml::node const* node) {
    if (auto value = node->as_boolean())
        return !value->get();
    if (auto value = node->as_integer())
        return !value->get();
    if (auto value = node->as_floating_point())
        return value->get() == 0.0;
    if (auto value = node->as_string())
        return value->get().empty();
    if (auto value = node->as_array())
        return value->empty();
    if (auto value = node->as_table())
        return value->empty();
    return false;
}
class Loader {
    // Own the parsed document; local parser-node views never escape.
    toml::table input_;
    LoadReceipt value_;
    void diagnostic(std::string field, FieldCode code) {
        value_.diagnostics.push_back({std::move(field), code});
    }
    toml::node const* field(std::string_view section, std::string_view key) const {
        auto node = input_.get(section);
        auto table = node ? node->as_table() : nullptr;
        return table ? table->get(key) : nullptr;
    }
    template <class T, class Parse>
    void scalar(std::string_view section, std::string_view key, T& field_value, Parse parse) {
        if (auto node = field(section, key)) {
            auto parsed = parse(node);
            if (parsed)
                field_value = std::move(*parsed);
            else
                diagnostic(std::string(section) + "." + std::string(key), FieldCode::invalid_value);
        }
    }
    void schedule(std::string_view section, std::string_view key,
                  std::vector<double>& field_value) {
        auto node = field(section, key);
        if (!node)
            return;
        auto array = node->as_array();
        auto label = std::string(section) + "." + std::string(key);
        if (!array) {
            diagnostic(std::move(label), FieldCode::invalid_value);
            return;
        }
        std::vector<double> values;
        values.reserve(array->size());
        for (auto const& item : *array) {
            auto parsed = number(&item);
            if (parsed && *parsed > 0)
                values.push_back(*parsed);
            else
                diagnostic(label, FieldCode::dropped_entry);
        }
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        if (!values.empty())
            field_value = std::move(values);
        else
            diagnostic(std::move(label), FieldCode::invalid_value);
    }
    void urls(std::string_view section, std::string_view key, std::string_view legacy,
              std::vector<std::string>& field_value) {
        auto node = field(section, key);
        if (!node)
            node = field(section, legacy);
        if (!node)
            return;
        auto label = std::string(section) + "." + std::string(key);
        std::vector<std::string> values;
        auto add = [&values](std::string value) {
            value = text::strip(std::move(value));
            if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end())
                values.push_back(std::move(value));
        };
        if (auto input = node->as_string()) {
            std::string_view remaining = input->get();
            for (;;) {
                auto end = remaining.find_first_of(",\n");
                add(std::string(remaining.substr(0, end)));
                if (end == std::string_view::npos)
                    break;
                remaining.remove_prefix(end + 1);
            }
        } else if (auto array = node->as_array()) {
            for (auto const& item : *array) {
                if (falsey(&item))
                    continue;
                auto parsed = scalar_text(&item);
                if (parsed)
                    add(std::move(*parsed));
                else
                    diagnostic(label, FieldCode::dropped_entry);
            }
        } else
            diagnostic(std::move(label), FieldCode::invalid_value);
        field_value = std::move(values);
    }

  public:
    explicit Loader(toml::table table) : input_(std::move(table)) {}
    [[nodiscard]] LoadReceipt load() {
        value_.code = LoadCode::loaded;
        for (auto section : {"read", "budget", "stagnation", "llm", "memory"}) {
            auto node = input_.get(section);
            if (node && !node->is_table())
                diagnostic(section, FieldCode::invalid_section);
        }
#define PAL_CONFIG_INT(section, key, field, initial)                                               \
    scalar(#section, #key, value_.value.field, integer);
#define PAL_CONFIG_FLOAT(section, key, field, initial)                                             \
    scalar(#section, #key, value_.value.field, number);
#define PAL_CONFIG_TEXT(section, key, field, initial)                                              \
    scalar(#section, #key, value_.value.field, scalar_text);
#define PAL_CONFIG_SCHEDULE(section, key, field, ...) schedule(#section, #key, value_.value.field);
#define PAL_CONFIG_URLS(section, key, legacy, field)                                               \
    urls(#section, #key, #legacy, value_.value.field);
#include "pal_native/runtime_config_fields.def"
#undef PAL_CONFIG_INT
#undef PAL_CONFIG_FLOAT
#undef PAL_CONFIG_TEXT
#undef PAL_CONFIG_SCHEDULE
#undef PAL_CONFIG_URLS
        return std::move(value_);
    }
};
}

LoadReceipt load_runtime_config(std::string path) noexcept {
    if (path.empty())
        return {};
    if (path.find('\0') != std::string::npos)
        return {LoadCode::unreadable};
    std::error_code error;
    auto status = std::filesystem::status(path, error);
    if (error == std::errc::no_such_file_or_directory ||
        (!error && !std::filesystem::exists(status)))
        return {};
    if (error || !std::filesystem::is_regular_file(status))
        return {LoadCode::unreadable};
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return {LoadCode::unreadable};
    std::string contents;
    char buffer[16 * 1024];
    while (input.read(buffer, sizeof(buffer)) || input.gcount())
        contents.append(buffer, static_cast<std::size_t>(input.gcount()));
    if (input.bad() || !input.eof())
        return {LoadCode::unreadable};
    return parse_runtime_config(std::move(contents));
}
LoadReceipt parse_runtime_config(std::string contents) noexcept {
    auto parsed = toml::parse(std::string_view(contents));
    if (!parsed) {
        auto where = parsed.error().source().begin;
        return {LoadCode::malformed, static_cast<std::uint32_t>(where.line),
                static_cast<std::uint32_t>(where.column)};
    }
    return Loader(std::move(parsed).table()).load();
}
namespace {
constexpr std::string_view embedding_key(EmbeddingField field) {
    switch (field) {
    case EmbeddingField::model_name:
        return "embedding_ollama_model_name";
    case EmbeddingField::model_revision:
        return "embedding_model_revision";
    case EmbeddingField::text_processing_version:
        return "embedding_text_processing_version";
    case EmbeddingField::local_base_url:
        return "embedding_ollama_local_base_url";
    case EmbeddingField::remote_base_urls:
        return "embedding_ollama_remote_base_urls";
    }
    return {};
}
// Legacy uses json.dumps(ensure_ascii=False) for TOML basic strings.
std::string quote_embedding(std::string_view text) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char ch : text) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 32) {
                out += "\\u00";
                out += digits[ch >> 4];
                out += digits[ch & 15];
            } else
                out += static_cast<char>(ch);
        }
    }
    return out + '"';
}
std::optional<std::string> section_name(std::string line) {
    auto text = text::strip(std::move(line));
    if (!text.starts_with('[') || text.starts_with("[["))
        return {};
    auto end = text.find(']');
    if (end == text.npos)
        return {};
    auto tail = text::strip(text.substr(end + 1));
    if (!tail.empty() && !tail.starts_with('#'))
        return {};
    return text::strip(text.substr(1, end - 1));
}
std::string line_key(std::string line) {
    auto text = text::strip(std::move(line));
    auto equal = text.find('=');
    if (text.starts_with('#') || equal == text.npos)
        return {};
    return text::strip(text.substr(0, equal));
}
std::vector<std::string> split_lines(std::string source) {
    std::vector<std::string> lines;
    std::size_t first = 0;
    for (std::size_t i = 0; i < source.size();) {
        auto view = std::string_view(source).substr(i);
        auto c = source[i];
        std::size_t width =
            (c == '\n' || c == '\r' || c == '\v' || c == '\f' || (c >= 0x1c && c <= 0x1e)) ? 1
            : view.starts_with("\xc2\x85")                                                 ? 2
            : (view.starts_with("\xe2\x80\xa8") || view.starts_with("\xe2\x80\xa9"))       ? 3
                                                                                           : 0;
        if (!width) {
            ++i;
            continue;
        }
        if (c == '\r' && view.starts_with("\r\n"))
            width = 2;
        lines.push_back(source.substr(first, i - first));
        first = i += width;
    }
    if (first != source.size())
        lines.push_back(source.substr(first));
    return lines;
}
}
EmbeddingRenderReceipt render_embedding_config(std::string source,
                                               std::vector<EmbeddingEdit> edits) noexcept {
    auto parsed = toml::parse(std::string_view(source));
    if (!parsed)
        return EmbeddingEditCode::invalid_source;
    if (edits.empty())
        return EmbeddingEditCode::invalid_patch;
    auto expected = std::move(parsed).table();
    if (!expected.contains("memory"))
        expected.insert("memory", toml::table{});
    auto* memory = expected.get_as<toml::table>("memory");
    if (!memory)
        return EmbeddingEditCode::invalid_source;
    std::set<std::string, std::less<>> keys;
    std::vector<std::string> managed;
    for (auto& edit : edits) {
        auto key = embedding_key(edit.field);
        if (key.empty() || !keys.emplace(key).second)
            return EmbeddingEditCode::invalid_patch;
        std::string lexeme;
        if (edit.field == EmbeddingField::remote_base_urls) {
            auto* urls = std::get_if<std::vector<std::string>>(&edit.value);
            if (!urls)
                return EmbeddingEditCode::invalid_patch;
            toml::array array;
            lexeme = "[";
            for (auto& url : *urls) {
                if (lexeme.size() != 1)
                    lexeme += ", ";
                lexeme += quote_embedding(url);
                array.push_back(std::move(url));
            }
            lexeme += ']';
            memory->insert_or_assign(key, std::move(array));
        } else {
            auto* value = std::get_if<std::string>(&edit.value);
            if (!value || value->empty())
                return EmbeddingEditCode::invalid_patch;
            lexeme = quote_embedding(*value);
            memory->insert_or_assign(key, std::move(*value));
        }
        managed.push_back(std::string(key) + " = " + lexeme);
    }
    std::vector<std::string> out;
    bool in_memory = false, saw_memory = false, inserted = false;
    auto append = [&] {
        if (!out.empty() && !text::strip(out.back()).empty())
            out.emplace_back();
        for (auto& line : managed)
            out.push_back(std::move(line));
    };
    for (auto& line : split_lines(std::move(source))) {
        if (auto section = section_name(line)) {
            if (in_memory && !inserted) {
                append();
                inserted = true;
            }
            in_memory = *section == "memory";
            saw_memory |= in_memory;
        } else if (in_memory && keys.contains(line_key(line)))
            continue;
        out.push_back(std::move(line));
    }
    if (in_memory && !inserted)
        append();
    if (!saw_memory) {
        if (!out.empty() && !text::strip(out.back()).empty())
            out.emplace_back();
        out.emplace_back("[memory]");
        append();
    }
    std::string generated;
    for (auto& line : out) {
        generated += line;
        generated += '\n';
    }
    // This preserves legacy's exact trailing whitespace normalization, but
    // parsing the complete candidate below prevents edits inside multiline
    // values or unusual section syntax from changing unmanaged TOML data.
    std::size_t last = 0;
    for (std::size_t i = 0; i < generated.size();) {
        if (auto width = text::space_width(std::string_view(generated).substr(i)))
            i += width;
        else
            last = ++i;
    }
    generated.resize(last);
    generated += '\n';
    auto target = toml::parse(std::string_view(generated));
    if (!target)
        return EmbeddingEditCode::invalid_target;
    if (target.table() != expected)
        return EmbeddingEditCode::changed_unmanaged_data;
    auto config = Loader(std::move(target).table()).load();
    return EmbeddingRender{std::move(generated), std::move(config.value)};
}
Owner::Owner(std::string path) noexcept : receipt_(load_runtime_config(std::move(path))) {}
LoadReceipt Owner::read() const {
    return receipt_;
}
RuntimeConfig Owner::value() const {
    return receipt_.value;
}
DialogueConfigReceipt Owner::dialogue() const {
    auto failure = [&](DialogueConfigCode code) -> DialogueConfigReceipt {
        return DialogueConfigFailure{code, receipt_.code, receipt_.line, receipt_.column,
                                     receipt_.diagnostics};
    };
    if (receipt_.code != LoadCode::loaded && receipt_.code != LoadCode::missing)
        return failure(DialogueConfigCode::load);
    if (!receipt_.diagnostics.empty())
        return failure(DialogueConfigCode::field_diagnostics);
    auto milliseconds = [](double seconds) -> std::optional<std::uint32_t> {
        auto value = seconds * 1000;
        if (!std::isfinite(value) || value < 1 || value > UINT32_MAX)
            return {};
        return static_cast<std::uint32_t>(value);
    };
    auto const& cfg = receipt_.value;
    auto request = milliseconds(cfg.llm_request_timeout_seconds);
    auto compact = milliseconds(cfg.llm_compaction_timeout_seconds);
    if (!request)
        return failure(DialogueConfigCode::request_timeout);
    if (!compact)
        return failure(DialogueConfigCode::compact_timeout);
    if (cfg.context_margin_min < 0)
        return failure(DialogueConfigCode::context_margin);
    if (cfg.fallback_max_output_tokens <= 0)
        return failure(DialogueConfigCode::fallback_output);
    if (cfg.llm_max_output_recovery_attempts < 0)
        return failure(DialogueConfigCode::recovery_attempts);
    return DialogueConfig{receipt_.code,
                          static_cast<std::uint64_t>(cfg.fallback_max_output_tokens),
                          static_cast<std::uint64_t>(cfg.context_margin_min),
                          static_cast<std::uint64_t>(cfg.llm_max_output_recovery_attempts),
                          *request,
                          *compact};
}

}
