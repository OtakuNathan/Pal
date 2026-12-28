#include "../../../src/bootstrap/configuration_directory.hpp"
#include <cassert>
#include <thread>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native configuration directory must compile without exceptions
#endif
namespace b = pal::native_v1::bootstrap;
namespace c = b::configuration;
namespace k = pal::native_v1::kernel;
using Q = b::ConfigurationQuery;
using D = c::Domain;
std::vector<c::Declaration> declarations() {
    return {{D::identity, {Q::identity_inspect, Q::identity_refresh}},
            {D::control, {Q::control_inspect}},
            {D::model, {Q::cache_inspect, Q::cache_configure}},
            {D::memory,
             {Q::memory_providers, Q::memory_inspect, Q::memory_refresh, Q::memory_swap_status,
              Q::memory_swap_cancel, Q::memory_swap_resume, Q::memory_swap_start, Q::memory_attach,
              Q::memory_detach}}};
}
int main() {
    auto missing = declarations();
    missing.pop_back();
    assert(std::holds_alternative<c::Fault>(c::Directory::build(std::move(missing))));
    auto duplicate = declarations();
    duplicate[1].queries.push_back(Q::identity_inspect);
    assert(std::holds_alternative<c::Fault>(c::Directory::build(std::move(duplicate))));
    auto invalid = declarations();
    invalid[0].queries.push_back(static_cast<Q>(999));
    assert(std::holds_alternative<c::Fault>(c::Directory::build(std::move(invalid))));
    auto no_cache = declarations();
    no_cache.erase(no_cache.begin() + 2);
    assert(std::holds_alternative<c::Fault>(c::Directory::build(no_cache)));
    assert(std::holds_alternative<c::Fault>(
        c::Directory::build(declarations(), b::CacheControlMount::absent)));
    auto half_cache = declarations();
    half_cache[2].queries.pop_back();
    assert(std::holds_alternative<c::Fault>(c::Directory::build(std::move(half_cache))));
    auto passive = std::get<std::unique_ptr<c::Directory>>(
        c::Directory::build(std::move(no_cache), b::CacheControlMount::absent));
    assert(passive->admitted());
    assert(std::holds_alternative<c::Fault>(passive->acquire(Q::cache_inspect)));
    assert(std::holds_alternative<c::Fault>(passive->acquire(Q::cache_configure)));
    auto retained = std::get<c::Lease>(passive->acquire(Q::control_inspect));
    assert(!passive->settle(lease::access::make_rw(retained)));
    assert(!passive->close());
    auto installed = declarations();
    installed.push_back({D::plugins, {Q::plugins_inspect}});
    assert(std::holds_alternative<c::Fault>(c::Directory::build(installed)));
    assert(std::holds_alternative<c::Fault>(
        c::Directory::build(declarations(), b::CacheControlMount::configured, true)));
    auto wrong_domain = installed;
    wrong_domain.back().queries = {Q::memory_inspect};
    wrong_domain[3].queries[1] = Q::plugins_inspect;
    assert(std::holds_alternative<c::Fault>(
        c::Directory::build(std::move(wrong_domain), b::CacheControlMount::configured, true)));
    auto with_plugins = std::get<std::unique_ptr<c::Directory>>(
        c::Directory::build(std::move(installed), b::CacheControlMount::configured, true));
    auto plugins = std::get<c::Lease>(with_plugins->acquire(Q::plugins_inspect));
    assert(plugins.domain() == D::plugins && with_plugins->close()->module == k::ModuleCode::busy);
    assert(!with_plugins->settle(lease::access::make_rw(plugins)) && !with_plugins->close());
    auto a = std::get<std::unique_ptr<c::Directory>>(c::Directory::build(declarations()));
    auto other = std::get<std::unique_ptr<c::Directory>>(c::Directory::build(declarations()));
    assert(a->admitted() && other->admitted());
    assert(std::holds_alternative<c::Fault>(a->acquire(Q::plugins_inspect)));
    auto identity = std::get<c::Lease>(a->acquire(Q::identity_inspect));
    auto memory = std::get<c::Lease>(a->acquire(Q::memory_inspect));
    assert(identity.domain() == D::identity && memory.domain() == D::memory);
    auto stopped = a->close();
    assert(stopped && stopped->stage == c::Stage::retirement &&
           stopped->module == k::ModuleCode::busy);
    assert(a->admitted());
    auto model = std::get<c::Lease>(a->acquire(Q::cache_configure));
    assert(model.domain() == D::model);
    auto refused = other->settle(lease::access::make_rw(model));
    assert(refused && model.valid());
    c::Lease moved(std::move(model));
    assert(moved.valid() && !model.valid());
    assert(a->settle(lease::access::make_rw(model)));
    bool foreign = false;
    std::thread worker([&] {
        auto response = a->acquire(Q::control_inspect);
        auto* fault = std::get_if<c::Fault>(&response);
        foreign = fault && fault->module == k::ModuleCode::foreign_owner &&
                  a->close()->module == k::ModuleCode::foreign_owner;
    });
    worker.join();
    assert(foreign && a->admitted());
    assert(!a->settle(lease::access::make_rw(identity)) && !identity.valid());
    assert(!a->settle(lease::access::make_rw(moved)) && !moved.valid());
    assert(a->close()->module == k::ModuleCode::busy);
    assert(!a->settle(lease::access::make_rw(memory)) && !memory.valid());
    assert(!a->close() && !a->admitted());
    assert(std::holds_alternative<c::Fault>(a->acquire(Q::memory_inspect)));
    assert(!a->close());
    assert(!other->close());
}
