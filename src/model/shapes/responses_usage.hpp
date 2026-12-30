#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/variant_access.hpp"
#include "pal_native/drain.hpp"
#include <algorithm>
#include "codec_values.hpp"
#include <array>
#include <charconv>
#include <cmath>
#include <limits>

namespace pal::native_v1::model::shapes {
// Shared exact provider accounting vocabulary. Shape chooses input convention. The first valid alias in each
// observation owns that field; every valid raw alias remains in its original
// first-observed order. A later partial snapshot cannot erase an untouched
// counter or an anomaly. No exception-based numeric conversions.
class ResponsesUsage {
    enum class Kind : std::uint8_t { input, output, read, write, reasoning, cost, count };
    struct Alias {
        Kind kind;
        std::string_view root, leaf, path;
    };
    static constexpr std::array names{"input_tokens",        "output_tokens",
                                      "cached_input_tokens", "cache_write_input_tokens",
                                      "reasoning_tokens",    "cost"};
    static constexpr Alias aliases[] = {
        {Kind::input, "input_tokens", {}, "input_tokens"},
        {Kind::input, "prompt_tokens", {}, "prompt_tokens"},
        {Kind::input, "total_input_tokens", {}, "total_input_tokens"},
        {Kind::output, "output_tokens", {}, "output_tokens"},
        {Kind::output, "completion_tokens", {}, "completion_tokens"},
        {Kind::output, "total_output_tokens", {}, "total_output_tokens"},
        {Kind::read, "cached_input_tokens", {}, "cached_input_tokens"},
        {Kind::read, "cache_read_input_tokens", {}, "cache_read_input_tokens"},
        {Kind::read, "total_cached_tokens", {}, "total_cached_tokens"},
        {Kind::read, "prompt_tokens_details", "cached_tokens",
         "prompt_tokens_details.cached_tokens"},
        {Kind::read, "input_tokens_details", "cached_tokens", "input_tokens_details.cached_tokens"},
        {Kind::write, "cache_creation_input_tokens", {}, "cache_creation_input_tokens"},
        {Kind::write, "cache_write_input_tokens", {}, "cache_write_input_tokens"},
        {Kind::write, "prompt_tokens_details", "cache_write_tokens",
         "prompt_tokens_details.cache_write_tokens"},
        {Kind::write, "input_tokens_details", "cache_write_tokens",
         "input_tokens_details.cache_write_tokens"},
        {Kind::reasoning, "reasoning_tokens", {}, "reasoning_tokens"},
        {Kind::reasoning, "thinking_tokens", {}, "thinking_tokens"},
        {Kind::reasoning, "total_thought_tokens", {}, "total_thought_tokens"},
        {Kind::reasoning, "completion_tokens_details", "reasoning_tokens",
         "completion_tokens_details.reasoning_tokens"},
        {Kind::reasoning, "output_tokens_details", "reasoning_tokens",
         "output_tokens_details.reasoning_tokens"},
        {Kind::reasoning, "completion_tokens_details", "thinking_tokens",
         "completion_tokens_details.thinking_tokens"},
        {Kind::reasoning, "output_tokens_details", "thinking_tokens",
         "output_tokens_details.thinking_tokens"},
        {Kind::cost, "cost", {}, "cost"},
        {Kind::cost, "total_cost", {}, "total_cost"}};
    struct Anomaly {
        Kind kind;
        std::string text;
    };
    std::array<bool, static_cast<std::size_t>(Kind::count)> present_{};
    std::array<std::int64_t, static_cast<std::size_t>(Kind::cost)> counts_{};
    double cost_ = 0;
    bool reported_ = false, final_ = false;
    std::vector<ir::Counter> raw_;
    std::vector<Anomaly> anomalies_;
    static constexpr std::size_t index(Kind kind) noexcept {
        return static_cast<std::size_t>(kind);
    }
    static std::string_view trim(std::string_view value) noexcept {
        auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first == value.npos)
            return {};
        return value.substr(first, value.find_last_not_of(" \t\r\n\v\f") - first + 1);
    }
    template <class T> static std::optional<T> parse_text(std::string_view raw) {
        auto value = trim(raw);
        if (value.starts_with('+')) {
            value.remove_prefix(1);
            if (value.starts_with('-') || value.starts_with('+'))
                return {};
        }
        if (value.empty())
            return {};
        std::string normalized;
        if (value.find('_') != value.npos) {
            auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
            normalized.reserve(value.size());
            for (std::size_t i = 0; i < value.size(); ++i) {
                if (value[i] != '_')
                    normalized += value[i];
                else if (i == 0 || i + 1 == value.size() || !digit(value[i - 1]) ||
                         !digit(value[i + 1]))
                    return {};
            }
        }
        T result{};
        auto digits = normalized.empty() ? value : std::string_view(normalized);
        auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), result);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size())
            return {};
        return result;
    }
    static std::optional<std::int64_t> integer(ir::Json const* value) {
        if (value->is_boolean())
            return value->get<bool>() ? 1 : 0;
        if (value->is_number_unsigned()) {
            auto n = value->get<std::uint64_t>();
            if (n > std::uint64_t(std::numeric_limits<std::int64_t>::max()))
                return {};
            return static_cast<std::int64_t>(n);
        }
        if (value->is_number_integer())
            return value->get<std::int64_t>();
        if (value->is_number_float()) {
            auto n = value->get<double>();
            if (!std::isfinite(n) || n >= 0x1p63 || n < -0x1p63)
                return {};
            return static_cast<std::int64_t>(n);
        }
        if (value->is_string())
            return parse_text<std::int64_t>(value->get_ref<std::string const&>());
        return {};
    }
    static std::optional<double> real(ir::Json const* value) {
        if (value->is_boolean())
            return value->get<bool>() ? 1. : 0.;
        auto result = value->is_number() ? std::optional<double>{value->get<double>()}
                      : value->is_string()
                          ? parse_text<double>(value->get_ref<std::string const&>())
                          : std::nullopt;
        if (result && !std::isfinite(*result))
            return {};
        return result;
    }
    void retain(std::string_view path, ir::CounterValue value) {
        auto found = std::ranges::find(raw_, path, &ir::Counter::name);
        if (found == raw_.end())
            raw_.push_back({std::string(path), value});
        else
            transfer::install(&found->value, value);
    }

  public:
    // Provider counter storage is borrowed only for this owner-local fold.
    // The usage accumulator receives an explicit read capability and retains
    // only detached numeric/anomaly facts.
    bool observe(JsonRead input, bool terminal) {
        if (!input->is_object() || (final_ && !terminal))
            return false;
        reported_ = true;
        final_ |= terminal;
        std::array<bool, static_cast<std::size_t>(Kind::count)> seen{};
        std::vector<Anomaly> next;
        for (auto alias : aliases) {
            auto found = input->find(alias.root);
            if (found == input->end())
                continue;
            auto const* raw = &*found;
            if (!alias.leaf.empty()) {
                if (!raw->is_object())
                    continue;
                auto child = raw->find(alias.leaf);
                if (child == raw->end())
                    continue;
                raw = &*child;
            }
            if (raw->is_null())
                continue;
            auto anomaly = [out = &next, alias](std::string_view cause) {
                out->push_back({alias.kind, std::string(cause) + ":" + std::string(alias.path)});
            };
            auto i = index(alias.kind);
            if (alias.kind == Kind::cost) {
                auto n = real(&*raw);
                if (!n) {
                    anomaly("invalid");
                    continue;
                }
                retain(alias.path, *n);
                if (*n < 0)
                    anomaly("negative");
                if (!seen[i])
                    cost_ = std::max(0., *n);
            } else {
                auto n = integer(&*raw);
                if (!n) {
                    anomaly("invalid");
                    continue;
                }
                retain(alias.path, *n);
                if (*n < 0)
                    anomaly("negative");
                if (!seen[i])
                    counts_[i] = std::max(std::int64_t{0}, *n);
            }
            present_[i] = true;
            seen[i] = true;
        }
        auto obsolete = std::ranges::remove_if(
            anomalies_, [seen](Kind kind) { return seen[index(kind)]; }, &Anomaly::kind);
        anomalies_.erase(obsolete.begin(), obsolete.end());
        for (auto item : transfer::Drain{transfer::move(next)})
            if (std::ranges::find(anomalies_, item.text, &Anomaly::text) == anomalies_.end())
                anomalies_.push_back(transfer::move(item));
        return true;
    }
    bool reported() const noexcept {
        return reported_;
    }

  private:
    static void append_anomaly(ir::Usage* usage, std::string_view message) {
        if (!usage->usage_anomaly.empty())
            usage->usage_anomaly += ',';
        usage->usage_anomaly += message;
    }
    ir::Usage snapshot_fields() const {
        ir::Usage usage;
        if (!reported_)
            return usage;
        usage.reported = true;
        usage.final = final_;
        usage.input_tokens = counts_[index(Kind::input)];
        usage.output_tokens = counts_[index(Kind::output)];
        usage.cached_input_tokens = counts_[index(Kind::read)];
        usage.cache_write_input_tokens = counts_[index(Kind::write)];
        usage.reasoning_tokens = counts_[index(Kind::reasoning)];
        usage.reasoning_tokens_reported = present_[index(Kind::reasoning)];
        usage.cost = cost_;
        usage.raw_input_tokens.emplace(usage.input_tokens);
        usage.raw_counters.assign(raw_.begin(), raw_.end());
        for (std::size_t i = 0; i < present_.size(); ++i)
            if (present_[i])
                usage.reported_fields.emplace_back(names[i]);
        for (auto anomaly = anomalies_.cbegin(); anomaly != anomalies_.cend(); ++anomaly)
            append_anomaly(&usage, anomaly->text);
        return usage;
    }

  public:
    ir::Usage snapshot() const {
        auto usage = snapshot_fields();
        if (!usage.reported)
            return usage;
        usage.input_accounting.assign("inclusive_cache");
        // Compare in two steps so even hostile but representable counters cannot overflow.
        if (usage.cached_input_tokens > usage.input_tokens ||
            usage.cache_write_input_tokens > usage.input_tokens - usage.cached_input_tokens) {
            if (present_[index(Kind::input)])
                append_anomaly(&usage, "input_lt_read_write");
        } else
            usage.uncached_input_tokens =
                usage.input_tokens - usage.cached_input_tokens - usage.cache_write_input_tokens;
        return usage;
    }
    ir::Result<ir::Usage> exclusive_snapshot() const {
        auto usage = snapshot_fields();
        if (!usage.reported)
            return usage;
        usage.input_accounting.assign("exclusive_cache");
        auto limit = std::numeric_limits<std::int64_t>::max();
        if (usage.cache_write_input_tokens > limit - usage.cached_input_tokens ||
            usage.input_tokens > limit - usage.cached_input_tokens - usage.cache_write_input_tokens)
            return semantic_error("exclusive usage token extent");
        usage.uncached_input_tokens = usage.input_tokens;
        usage.input_tokens += usage.cached_input_tokens + usage.cache_write_input_tokens;
        return usage;
    }
};
}
