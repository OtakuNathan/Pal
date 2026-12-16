#pragma once
#include "configuration_query.hpp"
#include "configuration_directory_values.hpp"
#include "../kernel/module_roster.hpp"
#include "../kernel/port_roster.hpp"
#include <atomic>
#include <memory>
#include <variant>

namespace pal::native_v1::bootstrap::configuration {
struct Declaration {
    Domain domain;
    std::vector<ConfigurationQuery> queries;
};
inline std::string_view domain_name(Domain domain) noexcept {
    switch (domain) {
    case Domain::identity:
        return "identity";
    case Domain::control:
        return "control";
    case Domain::model:
        return "model";
    case Domain::memory:
        return "memory";
    case Domain::plugins:
        return "plugins";
    }
    return {};
}
class Directory;
class Lease final {
    friend class Directory;
    std::uint64_t directory_, module_, work_, binding_;
    Domain domain_;
    ConfigurationQuery query_;
    Lease(std::uint64_t directory, std::uint64_t module, std::uint64_t work, std::uint64_t binding,
          Domain domain, ConfigurationQuery query)
        : directory_(directory), module_(module), work_(work), binding_(binding), domain_(domain),
          query_(query) {}

  public:
    Lease(Lease const&) = delete;
    Lease& operator=(Lease const&) = delete;
    Lease(Lease&& other) noexcept
        : directory_(other.directory_), module_(other.module_),
          work_(std::exchange(other.work_, 0)), binding_(other.binding_), domain_(other.domain_),
          query_(other.query_) {}
    Lease& operator=(Lease&&) = delete;
    [[nodiscard]] Domain domain() const noexcept {
        return domain_;
    }
    [[nodiscard]] ConfigurationQuery query() const noexcept {
        return query_;
    }
    [[nodiscard]] bool valid() const noexcept {
        return work_ != 0;
    }
};

// The directory publishes the actual admitted native configuration
// domains, not model tools. The rosters own all membership and exact
// work generations; no separate state machine or callback map is retained.
class Directory final {
    struct Binding {
        std::uint64_t payload, contract, module;
        Domain domain;
        ConfigurationQuery query;
    };
    const std::uint64_t identity_;
    const std::thread::id owner_ = std::this_thread::get_id();
    kernel::ResidentModuleRoster modules_;
    kernel::ResidentPortRoster ports_;
    std::vector<Binding> bindings_;
    explicit Directory(std::uint64_t identity) : identity_(identity) {}
    static std::uint64_t next_identity() noexcept {
        // Cold allocation only; route/settlement stays resident-affine.
        static std::atomic_uint64_t next{1};
        auto observed = next.load(std::memory_order_relaxed);
        do {
            if (observed == std::numeric_limits<std::uint64_t>::max())
                return 0;
        } while (!next.compare_exchange_weak(observed, observed + 1, std::memory_order_relaxed));
        return observed;
    }
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }
    auto find(std::uint64_t token) const {
        return std::ranges::find(bindings_, token, &Binding::payload);
    }
    static std::uint64_t contract(ConfigurationQuery query) noexcept {
        return static_cast<std::uint64_t>(query) + 1;
    }
    std::optional<Fault> validate(Binding binding) const {
        auto name = std::string(domain_name(binding.domain));
        auto module = modules_.lookup(std::move(name));
        if (module.code != kernel::ModuleCode::ok || module.ticket != binding.module ||
            module.payload != static_cast<std::uint64_t>(binding.domain))
            return Fault{Stage::binding, kernel::ModuleCode::invalid};
        auto port = ports_.lookup(std::string(configuration_method(binding.query)));
        if (port.code != kernel::PortCode::ok || port.contract != binding.contract ||
            port.payload != binding.payload)
            return Fault{Stage::binding, kernel::ModuleCode::ok, kernel::PortCode::conflict};
        return {};
    }

  public:
    Directory(Directory const&) = delete;
    Directory& operator=(Directory const&) = delete;
    using Creation = std::variant<std::unique_ptr<Directory>, Fault>;
    using Acquisition = std::variant<Lease, Fault>;
    [[nodiscard]] static Creation build(std::vector<Declaration> declarations,
                                        CacheControlMount cache = CacheControlMount::configured,
                                        bool plugins = false) {
        auto identity = next_identity();
        if (!identity)
            return Fault{Stage::declaration, kernel::ModuleCode::exhausted};
        auto directory = std::unique_ptr<Directory>(new Directory(identity));
        std::set<Domain> domains;
        std::set<ConfigurationQuery> queries;
        kernel::PortBatch ports;
        std::uint64_t next = 1;
        for (auto declaration : std::move(declarations)) {
            auto name = domain_name(declaration.domain);
            if (name.empty() || declaration.queries.empty() ||
                !domains.insert(declaration.domain).second)
                return Fault{Stage::declaration, kernel::ModuleCode::invalid};
            auto claimed = directory->modules_.claim(
                {std::string(name), static_cast<std::uint64_t>(declaration.domain)});
            if (claimed.code != kernel::ModuleCode::ok || !claimed.ticket)
                return Fault{Stage::module, claimed.code};
            for (auto query : declaration.queries) {
                if ((query == ConfigurationQuery::plugins_inspect) !=
                    (declaration.domain == Domain::plugins))
                    return Fault{Stage::declaration, kernel::ModuleCode::invalid};
                auto method = configuration_method(query);
                if (method.empty() || !queries.insert(query).second)
                    return Fault{Stage::declaration, kernel::ModuleCode::invalid};
                auto id = contract(query);
                auto declared = directory->ports_.declare({std::string(method), id});
                if (declared.code != kernel::PortCode::ok || declared.contract != id)
                    return Fault{Stage::port, kernel::ModuleCode::ok, declared.code};
                directory->bindings_.push_back(
                    {next, id, claimed.ticket, declaration.domain, query});
                ports.rows.push_back({std::string(method), next++});
            }
        }
        // These are the closed human configuration contracts of this host.
        // An omitted declaration is not a partial ready graph.
        const bool cache_expected = cache == CacheControlMount::configured;
        if (domains.size() != (cache_expected ? 4u : 3u) + unsigned(plugins) ||
            domains.contains(Domain::model) != cache_expected ||
            domains.contains(Domain::plugins) != plugins)
            return Fault{Stage::declaration, kernel::ModuleCode::invalid};
        for (auto query : configuration_queries)
            if (queries.contains(query) != (query == ConfigurationQuery::plugins_inspect
                                                ? plugins
                                                : (!cache_control_query(query) || cache_expected)))
                return Fault{Stage::declaration, kernel::ModuleCode::invalid};
        auto published = directory->ports_.publish(std::move(ports));
        if (published.code != kernel::PortCode::ok)
            return Fault{Stage::port, kernel::ModuleCode::ok, published.code};
        for (auto binding : directory->bindings_)
            if (auto fault = directory->validate(binding))
                return *fault;
        return directory;
    }
    [[nodiscard]] bool admitted() {
        if (!on_owner() || bindings_.empty())
            return false;
        for (auto const& binding : bindings_) {
            auto observed =
                modules_.background({binding.module, kernel::ModuleWorkAction::inspect});
            if (observed.code != kernel::ModuleCode::ok || observed.retired)
                return false;
        }
        return true;
    }
    [[nodiscard]] Acquisition acquire(ConfigurationQuery query) {
        if (!on_owner())
            return Fault{Stage::admission, kernel::ModuleCode::foreign_owner};
        auto method = configuration_method(query);
        if (method.empty())
            return Fault{Stage::admission, kernel::ModuleCode::invalid};
        auto port = ports_.lookup(std::string(method));
        if (port.code != kernel::PortCode::ok)
            return Fault{Stage::port, kernel::ModuleCode::ok, port.code};
        auto found = find(port.payload);
        if (found == bindings_.end() || found->query != query || found->contract != port.contract)
            return Fault{Stage::admission, kernel::ModuleCode::invalid};
        if (auto fault = validate(*found))
            return *fault;
        auto work = modules_.background({found->module, kernel::ModuleWorkAction::acquire});
        if (work.code != kernel::ModuleCode::ok || !work.token || work.retired)
            return Fault{Stage::admission, work.code == kernel::ModuleCode::ok
                                               ? kernel::ModuleCode::busy
                                               : work.code};
        return Lease(identity_, found->module, work.token, found->payload, found->domain, query);
    }
    // Synchronous owner-local transfer only. On a refused/foreign
    // settlement the caller retains its original exact token.
    [[nodiscard]] std::optional<Fault> settle(Lease&& lease) {
        if (!on_owner())
            return Fault{Stage::settlement, kernel::ModuleCode::foreign_owner};
        if (lease.directory_ != identity_ || !lease.valid())
            return Fault{Stage::settlement, kernel::ModuleCode::invalid};
        auto found = find(lease.binding_);
        if (found == bindings_.end() || found->module != lease.module_ ||
            found->query != lease.query_ || found->domain != lease.domain_)
            return Fault{Stage::settlement, kernel::ModuleCode::invalid};
        if (auto fault = validate(*found))
            return fault;
        auto closed =
            modules_.background({lease.module_, kernel::ModuleWorkAction::close, lease.work_});
        if (closed.code != kernel::ModuleCode::ok)
            return Fault{Stage::settlement, closed.code};
        lease.work_ = 0;
        return {};
    }
    [[nodiscard]] std::optional<Fault> can_close() {
        if (!on_owner())
            return Fault{Stage::retirement, kernel::ModuleCode::foreign_owner};
        for (auto const& binding : bindings_) {
            auto work = modules_.background({binding.module, kernel::ModuleWorkAction::inspect});
            if (work.code != kernel::ModuleCode::ok)
                return Fault{Stage::retirement, work.code};
            if (work.active)
                return Fault{Stage::retirement, kernel::ModuleCode::busy};
        }
        return {};
    }
    [[nodiscard]] std::optional<Fault> close() {
        if (auto fault = can_close())
            return fault;
        auto modules = modules_.read();
        for (auto const& row : modules.rows) {
            auto work = modules_.background({row.ticket, kernel::ModuleWorkAction::retire});
            if (work.code != kernel::ModuleCode::ok || !work.retired)
                return Fault{Stage::retirement, work.code == kernel::ModuleCode::ok
                                                    ? kernel::ModuleCode::invalid
                                                    : work.code};
        }
        auto ports = ports_.read();
        if (ports.code != kernel::PortCode::ok)
            return Fault{Stage::port, kernel::ModuleCode::ok, ports.code};
        auto withdrawn = ports_.withdraw({std::move(ports.rows)});
        if (withdrawn.code != kernel::PortCode::ok)
            return Fault{Stage::port, kernel::ModuleCode::ok, withdrawn.code};
        for (auto row : std::move(modules.rows)) {
            auto released = modules_.release({std::move(row.id), row.ticket});
            if (released.code != kernel::ModuleCode::ok || released.ticket != row.ticket)
                return Fault{Stage::retirement, released.code == kernel::ModuleCode::ok
                                                    ? kernel::ModuleCode::invalid
                                                    : released.code};
        }
        bindings_.clear();
        return {};
    }
};
}
