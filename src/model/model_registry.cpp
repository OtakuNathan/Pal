#if defined(PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native model registry must compile with exceptions disabled"
#endif
#include "pal_native/model_registry.hpp"
#include "../execution/owner_cell.hpp"
#include <cmath>
#include <dlfcn.h>
#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <thread>
#include <utility>
#define SM_DEF "registry_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "generation_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
namespace {
struct RegistryMachine final : jacquard::ModelRegistryPhase::Machine<RegistryMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RegistryMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct GenerationMachine final : jacquard::ModelGenerationPhase::Machine<GenerationMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, GenerationMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(RegistryMachine::validate_rulebook() && GenerationMachine::validate_rulebook());
struct CacheLifetimeKey {
    std::array<std::string, 6> identity;
    std::vector<std::string> ttls;
    std::optional<std::uint64_t> override_ttl;
    bool general;
    auto operator<=>(CacheLifetimeKey const&) const = default;
};
struct GenerationState {
    GenerationMachine phase;
    std::size_t on_stack = 0;
};
[[noreturn]] void invariant(char const* diagnostic) noexcept {
    std::fputs(diagnostic, stderr);
    std::fputc('\n', stderr);
    std::terminate();
}
}
class Generation final {
    execution::OwnerCell<GenerationState> state_;
    const std::thread::id owner_ = std::this_thread::get_id();

  public:
    // Local dynamic-image ABI resources. Nothing outside this owning
    // generation retains the descriptor or the service pointer.
    void* library = nullptr;
    void* assembly_library = nullptr;
    void* strategy_library = nullptr;
    ServiceDestroy destroy_service{};
    Service* service = nullptr;
    bool access_only = false;
    // Data-only descriptor memoization on the exact dynamic-image generation.
    // No additional image pin or resource is retained after reclamation.
    std::map<CacheLifetimeKey, CacheLifetime> cache_lifetimes;
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }
    ~Generation() {
        if (!on_owner()) {
            std::fputs("Pal model module: foreign-owner generation quarantined\n", stderr);
            return;
        }
        auto state = state_.read([](GenerationState const& s) { return s.phase.state(); });
        if (state == GenerationMachine::State::Candidate) {
            // Rejected detached candidates may unload only when the module has
            // not started work. Dynamic code is called outside any Lease scope.
            if (service && !service->quiescent()) {
                std::fputs("Pal model module: active bind candidate quarantined\n", stderr);
                return;
            }
            if (!state_.write([](GenerationState& s) {
                    return s.phase.dispatch<GenerationMachine::Event::Discard>();
                }))
                invariant("Pal model candidate discard relation violated");
        } else if (state != GenerationMachine::State::Reclaimable) {
            std::fputs("Pal model module: unjoined generation quarantined\n", stderr);
            return;
        }
        if (service)
            destroy_service(service);
        if (strategy_library && ::dlclose(strategy_library) != 0)
            std::fputs("Pal model strategy: loader close failed\n", stderr);
        if (assembly_library && ::dlclose(assembly_library) != 0)
            std::fputs("Pal model assembly: loader close failed\n", stderr);
        if (library && ::dlclose(library) != 0)
            std::fputs("Pal model module: loader close failed\n", stderr);
    }
    bool phase_is(GenerationMachine::State phase) const noexcept {
        return on_owner() &&
               state_.read([phase](GenerationState const& s) { return s.phase.state() == phase; });
    }
    bool active() const noexcept {
        return phase_is(GenerationMachine::State::Active);
    }
    bool candidate() const noexcept {
        return phase_is(GenerationMachine::State::Candidate);
    }
    bool publish() noexcept {
        return on_owner() && state_.write([](GenerationState& s) {
            return s.phase.dispatch<GenerationMachine::Event::Publish>();
        });
    }
    bool retire() noexcept {
        return on_owner() && state_.write([](GenerationState& s) {
            return s.phase.dispatch<GenerationMachine::Event::Retire>();
        });
    }
    bool idle_retired() const noexcept {
        return on_owner() && state_.read([](GenerationState const& s) {
            return s.phase.state() == GenerationMachine::State::Retired && s.on_stack == 0;
        });
    }
    bool quiescent() const noexcept {
        return idle_retired() && (access_only || (service && service->quiescent()));
    }
    bool reclaim() noexcept {
        return on_owner() && state_.write([](GenerationState& s) {
            return s.on_stack == 0 && s.phase.dispatch<GenerationMachine::Event::Reclaim>();
        });
    }
    std::error_code admission(bool start) const noexcept {
        if (!on_owner())
            return std::make_error_code(std::errc::operation_not_permitted);
        auto state = state_.read([](GenerationState const& s) { return s.phase.state(); });
        if (state == GenerationMachine::State::Active ||
            (!start && state == GenerationMachine::State::Retired))
            return {};
        return std::make_error_code(std::errc::operation_canceled);
    }
    void enter() noexcept {
        if (!on_owner() || !state_.write([](GenerationState& s) {
                if (s.on_stack == std::numeric_limits<std::size_t>::max())
                    return false;
                ++s.on_stack;
                return true;
            }))
            invariant("Pal model callback entry authority violated");
    }
    void leave() noexcept {
        if (!on_owner() || !state_.write([](GenerationState& s) {
                if (!s.on_stack)
                    return false;
                --s.on_stack;
                return true;
            }))
            invariant("Pal model callback exit authority violated");
    }
};
namespace detail {
std::error_code admission_error(Generation const& generation, bool new_work) noexcept {
    return generation.admission(new_work);
}
void enter(Generation& generation) noexcept {
    generation.enter();
}
void leave(Generation& generation) noexcept {
    generation.leave();
}
}
namespace {
using Pin = std::shared_ptr<Generation>;
class LoadedShapeFactory final : public ShapeFactory {
    ModuleV1 const* descriptor_; // borrowed only inside the pinned generation's assembly call
  public:
    explicit LoadedShapeFactory(ModuleV1 const* descriptor) noexcept : descriptor_(descriptor) {}
    ServiceBinding bind(EndpointConfig config, IoPorts ports) noexcept override {
        if (config.shape.value != descriptor_->shape_id)
            return {{RegistryCode::abi_mismatch}};
        auto* service = descriptor_->create(config, std::move(ports));
        if (!service)
            return {{RegistryCode::bind_refused}};
        return {{}, OwnedService(service, ServiceDestroy{descriptor_->destroy})};
    }
};
RegistryValue<Pin> load(std::filesystem::path assembly, std::filesystem::path path,
                        std::filesystem::path strategy, EndpointConfig config,
                        IoPorts ports) noexcept {
    std::error_code error;
    if (!path.is_absolute() || !std::filesystem::is_regular_file(path, error))
        return {{RegistryCode::invalid_path, error}};
    auto generation = std::make_shared<Generation>();
    generation->library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!generation->library)
        return {{RegistryCode::open_failed}};
    ::dlerror();
    auto entry = reinterpret_cast<ModuleEntry>(::dlsym(generation->library, "pal_model_module_v1"));
    if (::dlerror() || !entry)
        return {{RegistryCode::entry_missing}};
    auto* descriptor = entry();
    if (!descriptor || descriptor->version != module_abi || descriptor->size != sizeof(ModuleV1) ||
        !descriptor->shape_id || !descriptor->create || !descriptor->destroy)
        return {{RegistryCode::abi_mismatch}};
    auto factory = std::make_unique<LoadedShapeFactory>(descriptor);
    ServiceBinding binding;
    if (assembly.empty()) {
        // Explicit lower-level shape tests only. Production mounts require a
        // model image and cannot select this entry after a failed assembly.
        binding = factory->bind(std::move(config), std::move(ports));
    } else {
        if (!assembly.is_absolute() || !std::filesystem::is_regular_file(assembly, error))
            return {{RegistryCode::invalid_path, error}};
        generation->assembly_library = ::dlopen(assembly.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!generation->assembly_library)
            return {{RegistryCode::open_failed}};
        ::dlerror();
        auto assemble = reinterpret_cast<AssemblyEntry>(
            ::dlsym(generation->assembly_library, "pal_model_assembly_v1"));
        if (::dlerror() || !assemble)
            return {{RegistryCode::entry_missing}};
        auto* model = assemble();
        if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
            !model->identity || !*model->identity || !model->create || !model->destroy)
            return {{RegistryCode::abi_mismatch}};
        auto owner = std::unique_ptr<ModelAssembler, void (*)(ModelAssembler*) noexcept>(
            model->create(), model->destroy);
        if (!owner)
            return {{RegistryCode::bind_refused}};
        if (!strategy.is_absolute() || !std::filesystem::is_regular_file(strategy, error))
            return {{RegistryCode::invalid_path, error}};
        generation->strategy_library = ::dlopen(strategy.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!generation->strategy_library)
            return {{RegistryCode::open_failed}};
        ::dlerror();
        auto policies = reinterpret_cast<StrategyEntry>(
            ::dlsym(generation->strategy_library, "pal_model_strategy_v1"));
        if (::dlerror() || !policies)
            return {{RegistryCode::entry_missing}};
        auto* common = policies();
        if (!common || common->version != module_abi || common->size != sizeof(StrategyModuleV1) ||
            !common->identity || !*common->identity || !common->policy || !common->resolve)
            return {{RegistryCode::abi_mismatch}};
        auto policy = common->policy();
        if (!policy)
            return {{RegistryCode::bind_refused}};
        binding =
            owner->bind(std::move(config), std::move(ports), std::move(factory), std::move(policy));
    }
    // A broken trusted image must not make the registry call a null
    // destructor or unload executable code from a service it cannot join.
    if (binding.value && !binding.value.get_deleter().destroy) {
        (void)binding.value.release();
        generation->library = nullptr;
        generation->assembly_library = nullptr;
        generation->strategy_library = nullptr;
        std::fputs("Pal model assembly: service without a destroy contract quarantined\n", stderr);
        return {{RegistryCode::bind_refused}};
    }
    if (binding.value) {
        generation->destroy_service = binding.value.get_deleter();
        generation->service = binding.value.release();
    }
    if (!binding)
        return {binding.status};
    if (!generation->service)
        return {{RegistryCode::bind_refused}};
    if (!generation->service->quiescent())
        return {{RegistryCode::bound_with_work}};
    return {{}, std::move(generation)};
}
std::error_code unbound(RegistryStatus status) noexcept {
    if (status.code == RegistryCode::wrong_owner)
        return std::make_error_code(std::errc::operation_not_permitted);
    if (status.code == RegistryCode::missing)
        return std::make_error_code(std::errc::no_such_file_or_directory);
    return std::make_error_code(std::errc::operation_canceled);
}
template <class R, class Arg, portal::invocation<R> (Service::*Method)(Arg)>
BoundInvocation<R> prepare(Pin generation, RegistryStatus status, Arg arg, bool start) {
    if (!generation)
        return {nullptr, {}, start, unbound(status)};
    auto admission = generation->admission(start);
    if (admission)
        return {std::move(generation), {}, start, admission};
    detail::CallGuard guard(*generation);
    auto call = (generation->service->*Method)(std::move(arg));
    return {std::move(generation), std::optional<portal::invocation<R>>(std::move(call)), start};
}
struct RegistryData {
    RegistryMachine phase;
    std::map<std::string, Pin, std::less<>> active;
    std::vector<Pin> retired;
};
}
#define PAL_ADMISSION_start true
#define PAL_ADMISSION_settle false
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    BoundInvocation<Result> BoundService::Name(Argument value) const {                             \
        return prepare<Result, Argument, &Service::Name>(generation_, status(), std::move(value),  \
                                                         PAL_ADMISSION_##Mode);                    \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
#undef PAL_ADMISSION_start
#undef PAL_ADMISSION_settle

bool BoundService::admits_new() const noexcept {
    return generation_ && !detail::admission_error(*generation_, true);
}
BoundInvocation<GenerateResult> BoundService::continue_generation(Generate value) const {
    // This port is private to a logical attempt admitted while active, with
    // an immutable command and a physically joined rejected carrier.
    return prepare<GenerateResult, Generate, &Service::generate>(generation_, status(),
                                                                 std::move(value), false);
}

BoundInvocation<RecoveryResult>
BoundService::continue_recovery_transform(RecoveryTransform value) const {
    return prepare<RecoveryResult, RecoveryTransform, &Service::recover_transform>(
        generation_, status(), std::move(value), false);
}

BoundInvocation<AuxPrepareResult> BoundService::continue_recovery_count(PrepareAux value) const {
    return prepare<AuxPrepareResult, PrepareAux, &Service::prepare_aux>(generation_, status(),
                                                                        std::move(value), false);
}

struct Registry::State {
    const std::thread::id owner = std::this_thread::get_id();
    execution::OwnerCell<RegistryData> data;
    bool on_owner() const noexcept {
        return owner == std::this_thread::get_id();
    }
};
Registry::Registry() : state_(std::make_unique<State>()) {}
Registry::~Registry() {
    if (!state_->on_owner()) {
        std::fputs("Pal model registry: wrong-owner destruction; generations quarantined\n",
                   stderr);
        return;
    }
    auto result = shutdown();
    if (!result)
        std::fputs("Pal model registry: unjoined generations quarantined\n", stderr);
}
RegistryStatus Registry::publish(std::filesystem::path file, EndpointConfig config,
                                 IoPorts ports) noexcept {
    return publish_impl({}, std::move(file), {}, std::move(config), std::move(ports));
}
RegistryStatus Registry::publish_composed(std::filesystem::path assembly,
                                          std::filesystem::path shape,
                                          std::filesystem::path strategy, EndpointConfig config,
                                          IoPorts ports) noexcept {
    if (assembly.empty() || strategy.empty())
        return {RegistryCode::invalid_path};
    return publish_impl(std::move(assembly), std::move(shape), std::move(strategy),
                        std::move(config), std::move(ports));
}
RegistryStatus Registry::publish_impl(std::filesystem::path assembly, std::filesystem::path file,
                                      std::filesystem::path strategy, EndpointConfig config,
                                      IoPorts ports) noexcept {
    if (!state_->on_owner())
        return {RegistryCode::wrong_owner};
    if (!state_->data.read(
            [](RegistryData const& d) { return d.phase.state() == RegistryMachine::State::Open; }))
        return {RegistryCode::closed};
    if (config.endpoint_id.empty())
        return {RegistryCode::invalid_identity};
    // Load, validate and allocate a detached candidate outside all registry
    // Lease scopes. A rejected candidate is destroyed on this same owner.
    auto endpoint = config.endpoint_id;
    auto next = load(std::move(assembly), std::move(file), std::move(strategy), std::move(config),
                     std::move(ports));
    if (!next)
        return next.status;
    std::map<std::string, Pin, std::less<>> prepared;
    prepared.emplace(std::move(endpoint), std::move(next.value));
    return state_->data.write([&prepared](RegistryData& data) -> RegistryStatus {
        if (data.phase.state() != RegistryMachine::State::Open)
            return {RegistryCode::closed};
        auto candidate = prepared.begin();
        if (!candidate->second->candidate())
            return {RegistryCode::invariant};
        auto old = data.active.find(candidate->first);
        if (old == data.active.end()) {
            if (!candidate->second->publish())
                invariant("Pal model candidate publication relation violated");
            data.active.merge(prepared);
            return {};
        }
        if (!old->second->active())
            return {RegistryCode::invariant};
        if (data.retired.size() == data.retired.max_size())
            return {RegistryCode::capacity};
        data.retired.reserve(data.retired.size() + 1);
        if (!old->second->retire() || !candidate->second->publish())
            invariant("Pal model replacement relation violated");
        data.retired.push_back(std::move(old->second));
        old->second = std::move(candidate->second);
        return {};
    });
}
namespace {
template <class Descriptor, class Entry, class Check>
RegistryStatus validate_descriptor(std::filesystem::path image, char const* symbol,
                                   Check check) noexcept {
    std::error_code error;
    if (!image.is_absolute() || !std::filesystem::is_regular_file(image, error))
        return {RegistryCode::invalid_path, error};
    struct Image {
        void* library;
        ~Image() {
            if (library && ::dlclose(library) != 0)
                std::fputs("Pal model descriptor loader close failed\n", stderr);
        }
    } handle{::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL)};
    if (!handle.library)
        return {RegistryCode::open_failed};
    ::dlerror();
    auto entry = reinterpret_cast<Entry>(::dlsym(handle.library, symbol));
    if (::dlerror() || !entry)
        return {RegistryCode::entry_missing};
    auto* descriptor = entry();
    if (!descriptor || descriptor->version != module_abi || descriptor->size != sizeof(Descriptor))
        return {RegistryCode::abi_mismatch};
    return check(*descriptor);
}
template <class Result, class Query, class Describe>
RegistryValue<Result> describe_loaded_assembly(void* library, Query query, Describe describe,
                                               std::string expected_identity = {}) noexcept {
    if (!library)
        return {{RegistryCode::missing}};
    ::dlerror();
    auto entry = reinterpret_cast<AssemblyEntry>(::dlsym(library, "pal_model_assembly_v1"));
    if (::dlerror() || !entry)
        return {{RegistryCode::entry_missing}};
    auto* model = entry();
    if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
        !model->identity || !*model->identity || !model->create || !model->destroy)
        return {{RegistryCode::abi_mismatch}};
    if (!expected_identity.empty() && expected_identity != model->identity)
        return {{RegistryCode::invalid_identity}};
    auto owner = std::unique_ptr<ModelAssembler, void (*)(ModelAssembler*) noexcept>(
        model->create(), model->destroy);
    if (!owner)
        return {{RegistryCode::bind_refused}};
    return {{}, describe(*owner, std::move(query))};
}
template <class Result, class Query, class Describe>
RegistryValue<Result> describe_assembly(std::filesystem::path image, Query query, Describe describe,
                                        std::string expected_identity = {}) noexcept {
    std::error_code error;
    if (!image.is_absolute() || !std::filesystem::is_regular_file(image, error))
        return {{RegistryCode::invalid_path, error}};
    struct Image {
        void* library;
        ~Image() {
            if (library && ::dlclose(library) != 0)
                std::fputs("Pal model descriptor loader close failed\n", stderr);
        }
    } handle{::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL)};
    if (!handle.library)
        return {{RegistryCode::open_failed}};
    return describe_loaded_assembly<Result>(handle.library, std::move(query), std::move(describe),
                                            std::move(expected_identity));
}
}
Registry::AccessSelection Registry::on_user_selected(std::filesystem::path image,
                                                     ColdAccessSelection input,
                                                     IoPorts ports) noexcept {
    auto fail = [](FailureKind kind, std::string diagnostic) -> AccessSelection {
        return AccessSelectionResult(
            Failure{kind, Extent::not_submitted, std::move(diagnostic), {}});
    };
    if (!state_->on_owner() || !state_->data.read([](RegistryData const& d) {
            return d.phase.state() == RegistryMachine::State::Open;
        }))
        return fail(FailureKind::closed, "model access selection registry unavailable");
    if (input.endpoint.empty() || input.model.empty() || input.url.empty() || input.shape.empty())
        return fail(FailureKind::invalid_request, "invalid cold endpoint selection");
    std::error_code error;
    if (!image.is_absolute() || !std::filesystem::is_regular_file(image, error))
        return fail(FailureKind::invalid_request, "invalid model access image");
    auto generation = std::make_shared<Generation>();
    generation->assembly_library = ::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!generation->assembly_library)
        return fail(FailureKind::unavailable, "model access image open failed");
    ::dlerror();
    auto entry = reinterpret_cast<AssemblyEntry>(
        ::dlsym(generation->assembly_library, "pal_model_assembly_v1"));
    if (::dlerror() || !entry)
        return fail(FailureKind::unsupported, "model access image entry missing");
    auto* model = entry();
    if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
        !model->identity || !*model->identity || !model->create || !model->destroy)
        return fail(FailureKind::unsupported, "model access image ABI mismatch");
    auto owner = std::unique_ptr<ModelAssembler, void (*)(ModelAssembler*) noexcept>(
        model->create(), model->destroy);
    if (!owner)
        return fail(FailureKind::unavailable, "model access image construction refused");
    auto prepared = owner->on_user_selected(std::move(input), std::move(ports));
    if (auto* immediate = std::get_if<AccessSelectionResult>(&prepared))
        return std::move(*immediate);
    // An access-only operation has no active generation mapping. Anchor its
    // image as retired for the same joined collection boundary as stream work.
    // The one prepared invocation is the only settlement authority.
    generation->access_only = true;
    if (!state_->data.write([generation](RegistryData& data) {
            if (data.phase.state() != RegistryMachine::State::Open ||
                data.retired.size() == data.retired.max_size())
                return false;
            data.retired.reserve(data.retired.size() + 1);
            if (!generation->publish() || !generation->retire())
                invariant("model access selection generation relation violated");
            data.retired.push_back(generation);
            return true;
        }))
        return fail(FailureKind::unavailable, "model access selection capacity");
    return BoundInvocation<AccessSelectionResult>(
        std::move(generation),
        std::move(std::get<portal::invocation<AccessSelectionResult>>(prepared)), false);
}
namespace {
RegistryValue<CacheLifetime>
validate_cache_descriptor(RegistryValue<CacheLifetime> result) noexcept {
    if (!result)
        return result;
    auto value = std::move(result.value);
    if (!value.ttl ||
        static_cast<unsigned>(value.source) > static_cast<unsigned>(CacheLifetimeSource::request))
        return {{RegistryCode::bind_refused}};
    if (value.paid) {
        auto terms = *value.paid;
        if (!std::isfinite(terms.read) || terms.read <= 0 || !std::isfinite(terms.write) ||
            terms.write <= 0 || !std::isfinite(terms.output) || terms.output < 0 ||
            !std::isfinite(terms.price) || terms.price < 0 || !terms.ttl)
            return {{RegistryCode::bind_refused}};
    }
    return {{}, std::move(value)};
}
}
RegistryValue<CacheLifetime> Registry::describe_cache(std::filesystem::path image,
                                                      CacheLifetimeQuery query) const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (!state_->data.read(
            [](RegistryData const& d) { return d.phase.state() == RegistryMachine::State::Open; }))
        return {{RegistryCode::closed}};
    return validate_cache_descriptor(
        describe_assembly<CacheLifetime>(std::move(image), std::move(query),
                                         [](ModelAssembler const& model, CacheLifetimeQuery value) {
                                             return model.describe_cache(std::move(value));
                                         }));
}
RegistryValue<CacheLifetime>
BoundService::describe_cache_descriptor(CacheLifetimeQuery value) const noexcept {
    if (!generation_)
        return {status()};
    if (!generation_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (generation_->admission(false))
        return {{RegistryCode::closed}};
    auto key = CacheLifetimeKey{
        {value.provider, value.model, value.shape, value.url, value.auth, value.transport},
        value.requested_ttls,
        value.reminder_ttl,
        value.general};
    auto& cached = generation_->cache_lifetimes;
    if (auto found = cached.find(key); found != cached.end())
        return {{}, found->second};
    detail::CallGuard guard(*generation_);
    auto result = validate_cache_descriptor(describe_loaded_assembly<CacheLifetime>(
        generation_->assembly_library, std::move(value),
        [](ModelAssembler const& model, CacheLifetimeQuery query) {
            return model.describe_cache(std::move(query));
        }));
    if (result) {
        if (cached.size() >= 256)
            cached.clear();
        cached.emplace(std::move(key), result.value);
    }
    return result;
}

RegistryValue<CacheLifetime> BoundService::describe_cache(CacheLifetimeQuery value) const noexcept {
    auto result = describe_cache_descriptor(std::move(value));
    if (result)
        result.value.paid.reset(); // observer-only projection
    return result;
}

RegistryValue<BindingStrategyPlan>
Registry::resolve_shape_strategy(std::filesystem::path shape, std::string shape_id,
                                 std::filesystem::path strategy, std::string strategy_id,
                                 BindingPolicyQuery query) const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (!state_->data.read(
            [](RegistryData const& d) { return d.phase.state() == RegistryMachine::State::Open; }))
        return {{RegistryCode::closed}};
    auto shape_status = validate_descriptor<ModuleV1, ModuleEntry>(
        std::move(shape), "pal_model_module_v1", [&](ModuleV1 const& value) -> RegistryStatus {
            if (!value.shape_id || !value.create || !value.destroy)
                return {RegistryCode::abi_mismatch};
            return shape_id == value.shape_id ? RegistryStatus{}
                                              : RegistryStatus{RegistryCode::invalid_identity};
        });
    if (!shape_status)
        return {shape_status};
    RegistryValue<BindingStrategyPlan> result;
    result.status = validate_descriptor<StrategyModuleV1, StrategyEntry>(
        std::move(strategy), "pal_model_strategy_v1",
        [&](StrategyModuleV1 const& value) -> RegistryStatus {
            if (!value.identity || !value.policy || !value.resolve)
                return {RegistryCode::abi_mismatch};
            if (strategy_id != value.identity)
                return {RegistryCode::invalid_identity};
            result.value = value.resolve(std::move(query));
            return {};
        });
    return result;
}
RegistryValue<BindingPolicy>
Registry::describe_binding(std::filesystem::path image, BindingPolicyQuery query,
                           std::string expected_identity) const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (!state_->data.read(
            [](RegistryData const& d) { return d.phase.state() == RegistryMachine::State::Open; }))
        return {{RegistryCode::closed}};
    auto result = describe_assembly<BindingPolicy>(
        std::move(image), std::move(query),
        [](ModelAssembler const& model, BindingPolicyQuery value) {
            return model.describe_binding(std::move(value));
        },
        std::move(expected_identity));
    if (result && result.value.valid &&
        (!result.value.wire_options.is_object() || result.value.mode.empty() ||
         result.value.dialect.empty()))
        return {{RegistryCode::bind_refused}};
    return result;
}
BoundService Registry::bind(std::string id) const noexcept {
    if (!state_->on_owner())
        return BoundService(RegistryStatus{RegistryCode::wrong_owner});
    return state_->data.read([id = std::move(id)](RegistryData const& data) {
        if (data.phase.state() != RegistryMachine::State::Open)
            return BoundService(RegistryStatus{RegistryCode::closed});
        auto found = data.active.find(id);
        return found == data.active.end() ? BoundService(RegistryStatus{RegistryCode::missing})
                                          : BoundService(found->second);
    });
}
RegistryValue<std::vector<BoundService>> Registry::settlement_services() const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    return state_->data.read(
        [](RegistryData const& data) -> RegistryValue<std::vector<BoundService>> {
            if (data.phase.state() != RegistryMachine::State::Open)
                return {{RegistryCode::closed}};
            std::vector<BoundService> out;
            out.reserve(data.active.size() + data.retired.size());
            for (auto const& [id, generation] : data.active)
                out.push_back(BoundService(generation));
            for (auto const& generation : data.retired)
                out.push_back(BoundService(generation));
            return {{}, std::move(out)};
        });
}
RegistryStatus Registry::retire(std::string id) noexcept {
    if (!state_->on_owner())
        return {RegistryCode::wrong_owner};
    return state_->data.write([id = std::move(id)](RegistryData& data) -> RegistryStatus {
        if (data.phase.state() != RegistryMachine::State::Open)
            return {RegistryCode::closed};
        auto found = data.active.find(id);
        if (found == data.active.end())
            return {RegistryCode::missing};
        if (data.retired.size() == data.retired.max_size())
            return {RegistryCode::capacity};
        if (!found->second->active())
            return {RegistryCode::invariant};
        data.retired.reserve(data.retired.size() + 1);
        if (!found->second->retire())
            invariant("Pal model retirement relation violated");
        data.retired.push_back(std::move(found->second));
        data.active.erase(found);
        return {};
    });
}
RegistryValue<std::size_t> Registry::collect_retired() noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    // The temporary owning pins are detached from the registry read lease.
    // Quiescence and dynamic destruction must never run under that lease.
    auto candidates = state_->data.read([](RegistryData const& data) {
        std::vector<Pin> out;
        out.reserve(data.retired.size());
        for (auto const& generation : data.retired)
            if (generation.use_count() == 1 && generation->idle_retired())
                out.push_back(generation);
        return out;
    });
    std::erase_if(candidates, [](Pin const& generation) { return !generation->quiescent(); });
    std::vector<Pin> reclaimed;
    reclaimed.reserve(candidates.size());
    state_->data.write([&](RegistryData& data) {
        for (auto const& generation : candidates) {
            auto found = std::find(data.retired.begin(), data.retired.end(), generation);
            // The registry and this detached candidate are the only pins.
            if (found == data.retired.end() || generation.use_count() != 2 ||
                !generation->idle_retired())
                continue;
            if (!generation->reclaim())
                invariant("Pal model generation reclaim relation violated");
            reclaimed.push_back(std::move(*found));
            data.retired.erase(found);
        }
    });
    return {{}, reclaimed.size()};
}
RegistryJoin Registry::shutdown() noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    auto status = state_->data.write([](RegistryData& data) -> RegistryStatus {
        if (data.phase.state() != RegistryMachine::State::Open)
            return {};
        if (data.active.size() > data.retired.max_size() - data.retired.size())
            return {RegistryCode::capacity};
        for (auto const& [id, generation] : data.active)
            if (!generation->active())
                return {RegistryCode::invariant};
        data.retired.reserve(data.retired.size() + data.active.size());
        if (!data.phase.dispatch<RegistryMachine::Event::Shutdown>())
            invariant("Pal model registry shutdown relation violated");
        for (auto& [id, generation] : data.active) {
            if (!generation->retire())
                invariant("Pal model shutdown retirement relation violated");
            data.retired.push_back(std::move(generation));
        }
        data.active.clear();
        return {};
    });
    if (!status)
        return {status};
    auto collected = collect_retired();
    if (!collected)
        return {collected.status};
    return state_->data.write([](RegistryData& data) -> RegistryJoin {
        if (data.phase.state() == RegistryMachine::State::Closed)
            return {{}, true};
        if (!data.retired.empty())
            return {{}, false};
        if (!data.phase.dispatch<RegistryMachine::Event::Joined>())
            invariant("Pal model registry join relation violated");
        return {{}, true};
    });
}
RegistryValue<std::size_t> Registry::retired_count() const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    return {{}, state_->data.read([](RegistryData const& data) { return data.retired.size(); })};
}
}
