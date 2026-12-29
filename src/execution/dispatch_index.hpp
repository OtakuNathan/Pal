#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace pal::native_v1::execution {
enum class Mode : int { any = 0, direct = 1, indirect = 2 };
enum class Code : int {
    ok = 0,
    invalid_manifest = 1,
    duplicate = 2,
    unknown_alias = 3,
    wrong_mode = 4,
    unknown_binding = 5,
    invalid_mode = 6
};
struct Outcome {
    Code code = Code::ok;
    std::string_view diagnostic;
    explicit operator bool() const noexcept {
        return code == Code::ok;
    }
};
struct AliasEntry {
    std::string alias, canonical;
    Mode mode;
    bool provider_visible;
    std::uint64_t token;
};
struct BindingEntry {
    std::string canonical, target;
    std::uint64_t token;
};
struct Manifest {
    std::uint64_t generation;
    std::vector<AliasEntry> aliases;
    std::vector<BindingEntry> bindings;
};
struct BuildReceipt {
    Outcome outcome;
    std::uint64_t generation;
};
struct RouteReceipt {
    Outcome outcome;
    std::uint64_t token = 0;
    Mode mode = Mode::any;
};
struct ModelRouteReceipt {
    RouteReceipt route;
    Mode intent = Mode::direct;
};
struct BindingReceipt {
    Outcome outcome;
    std::uint64_t token = 0;
};
struct CanonicalReceipt {
    Outcome outcome;
    std::string canonical;
};
struct TargetsReceipt {
    Outcome outcome;
    std::vector<std::string> targets;
};
inline constexpr std::string_view singleton = "__singleton__";

// A fully constructed generation is immutable. C++ never calls a handler,
// knows no plugin RPC details, and does not grant invocation admission.
// The Python compatibility slots refer to that same generation's callbacks.
class DispatchIndex final {
    struct Route {
        std::string canonical;
        Mode mode;
        bool provider_visible;
        std::uint64_t token;
    };
    struct NameHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view key) const noexcept {
            return std::hash<std::string_view>{}(key);
        }
    };
    template <class T> using Table = std::unordered_map<std::string, T, NameHash, std::equal_to<>>;
    struct Group {
        Table<std::uint64_t> bindings;
        std::vector<std::string> targets;
    };
    std::uint64_t generation_ = 0;
    Table<Route> routes_;
    Table<Group> groups_;
    static bool identity(std::string_view s) noexcept {
        return s.find_first_not_of(" \t\r\n\v\f") != s.npos && s.find('\0') == s.npos;
    }
    static bool alias_ok(std::string_view s) noexcept {
        if (s.empty() || s.size() > 64 || s.starts_with("op_") || s.starts_with("intro_"))
            return false;
        return std::all_of(s.begin(), s.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-';
        });
    }
    DispatchIndex() = default;

  public:
    using Build = std::variant<DispatchIndex, Outcome>;
    [[nodiscard]] static Build compile(Manifest manifest) {
        DispatchIndex result;
        result.generation_ = manifest.generation;
        std::vector<std::uint8_t> binding_tokens(manifest.bindings.size(), false),
            route_tokens(manifest.aliases.size(), false);
        result.groups_.reserve(manifest.bindings.size());
        result.routes_.reserve(manifest.aliases.size());
        for (auto binding_it = (manifest.bindings).begin(); binding_it != (manifest.bindings).end();
             ++binding_it) {
            auto* binding = &*binding_it;
            if (!identity(binding->canonical) || !identity(binding->target) || !binding->token ||
                binding->token > binding_tokens.size())
                return Outcome{Code::invalid_manifest, "invalid binding entry"};
            if (binding_tokens[binding->token - 1])
                return Outcome{Code::duplicate, "duplicate binding token"};
            binding_tokens[binding->token - 1] = true;
            auto* group = &result.groups_[std::exchange(binding->canonical, {})];
            if (binding->target != singleton)
                group->targets.push_back(binding->target);
            if (!group->bindings.emplace(std::exchange(binding->target, {}), binding->token).second)
                return Outcome{Code::duplicate, "duplicate canonical target"};
        }
        for (auto group = result.groups_.begin(); group != result.groups_.end(); ++group)
            std::ranges::sort(group->second.targets);
        for (auto entry_it = (manifest.aliases).begin(); entry_it != (manifest.aliases).end();
             ++entry_it) {
            auto* entry = &*entry_it;
            if (!alias_ok(entry->alias) || entry->alias == entry->canonical ||
                !result.groups_.contains(entry->canonical) ||
                (entry->mode != Mode::direct && entry->mode != Mode::indirect) ||
                (entry->mode == Mode::direct && !entry->provider_visible) || !entry->token ||
                entry->token > route_tokens.size())
                return Outcome{Code::invalid_manifest, "invalid alias entry"};
            if (route_tokens[entry->token - 1])
                return Outcome{Code::duplicate, "duplicate alias token"};
            route_tokens[entry->token - 1] = true;
            if (!result.routes_
                     .emplace(std::exchange(entry->alias, {}),
                              Route{std::exchange(entry->canonical, {}), entry->mode,
                                    entry->provider_visible, entry->token})
                     .second)
                return Outcome{Code::duplicate, "duplicate alias"};
        }
        return result;
    }
    [[nodiscard]] std::uint64_t generation() const noexcept {
        return generation_;
    }
    [[nodiscard]] RouteReceipt resolve(std::string_view alias, Mode intent) const noexcept {
        if (intent != Mode::any && intent != Mode::direct && intent != Mode::indirect)
            return {{Code::invalid_mode, "invalid invocation mode"}};
        auto found = routes_.find(alias);
        if (found == routes_.end())
            return {{Code::unknown_alias, "unknown alias"}};
        auto const* route = &found->second;
        if (intent != Mode::any && intent != route->mode)
            return {{Code::wrong_mode, "wrong invocation mode"}, route->token, route->mode};
        return {{}, route->token, route->mode};
    }
    [[nodiscard]] ModelRouteReceipt select_model(std::string_view exact,
                                                 std::string_view normalized) const noexcept {
        auto found = routes_.find(normalized);
        if (found == routes_.end())
            return {{{Code::unknown_alias, "unknown alias"}}, Mode::direct};
        auto const* route = &found->second;
        // Manifest aliases cannot contain whitespace. Only an exact published
        // indirect alias is exposed directly to the model.
        auto intent =
            exact == normalized && route->mode == Mode::indirect && route->provider_visible
                ? Mode::indirect
                : Mode::direct;
        if (intent != route->mode)
            return {{{Code::wrong_mode, "wrong invocation mode"}, route->token, route->mode},
                    intent};
        return {{{}, route->token, route->mode}, intent};
    }
    [[nodiscard]] Mode model_mode(std::string_view exact_alias) const noexcept {
        auto found = routes_.find(exact_alias);
        // Preserve the existing exact provider-window lookup: an unexposed
        // indirect alias (or a whitespace-altered name) must not become direct.
        return found != routes_.end() && found->second.mode == Mode::indirect &&
                       found->second.provider_visible
                   ? Mode::indirect
                   : Mode::direct;
    }
    [[nodiscard]] BindingReceipt binding(std::string_view canonical,
                                         std::string_view target) const noexcept {
        auto group = groups_.find(canonical);
        if (group == groups_.end())
            return {{Code::unknown_binding, "unknown canonical path"}};
        auto route = group->second.bindings.find(target);
        if (route == group->second.bindings.end())
            return {{Code::unknown_binding, "unknown canonical target"}};
        return {{}, route->second};
    }
    [[nodiscard]] CanonicalReceipt canonical(std::string_view alias) const {
        auto found = routes_.find(alias);
        if (found == routes_.end())
            return {{Code::unknown_alias, "unknown alias"}, {}};
        return {{}, found->second.canonical};
    }
    [[nodiscard]] TargetsReceipt targets(std::string_view canonical) const {
        auto found = groups_.find(canonical);
        if (found == groups_.end())
            return {{Code::unknown_binding, "unknown canonical path"}, {}};
        return {{}, found->second.targets};
    }
};
}
