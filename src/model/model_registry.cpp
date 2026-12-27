#if defined(PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native model registry must compile with exceptions disabled"
#endif
#include "pal_native/model_registry.hpp"
#include "pal_native/thread_affinity.hpp"
#include "pal_native/interop/posix/symbol.hpp"
#include <lease/lease.hpp>
#include <tuple>
#include <functional>
#include <cmath>
#include <dlfcn.h>
#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <utility>
#define SM_DEF "registry_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "generation_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
namespace {
struct RegistryMachine final : jacquard::ModelRegistryPhase::Machine<RegistryMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
struct GenerationMachine final : jacquard::ModelGenerationPhase::Machine<GenerationMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(RegistryMachine::validate_rulebook() && GenerationMachine::validate_rulebook());
using CacheLifetimeKey = std::tuple<std::array<std::string, 6>, std::vector<std::string>,
                                    std::optional<std::uint64_t>, bool>;
struct GenerationState {
    GenerationMachine phase;
    std::size_t on_stack = 0;
    auto current() const noexcept {
        return phase.state();
    }
    template <GenerationMachine::Event E> bool advance() noexcept {
        return phase.dispatch<E>();
    }
    bool idle() const noexcept {
        return current() == GenerationMachine::State::Retired && !on_stack;
    }
    bool reclaim() noexcept {
        return !on_stack && advance<GenerationMachine::Event::Reclaim>();
    }
    bool enter() noexcept {
        if (on_stack == std::numeric_limits<std::size_t>::max())
            return false;
        ++on_stack;
        return true;
    }
    bool leave() noexcept {
        if (!on_stack)
            return false;
        --on_stack;
        return true;
    }
};
[[noreturn]] void invariant(char const* diagnostic) noexcept {
    std::fputs(diagnostic, stderr);
    std::fputc('\n', stderr);
    std::terminate();
}
}
class Generation final {
    GenerationState value_;
    lease::access::exclusive_access<GenerationState> state_ = lease::access::make_rw(value_);
    ThreadAffinity owner_;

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
        return owner_.here();
    }
    ~Generation() {
        if (!on_owner()) {
            std::fputs("Pal model module: foreign-owner generation quarantined\n", stderr);
            return;
        }
        auto state = state_.borrow_ro()->current();
        if (state == GenerationMachine::State::Candidate) {
            // Rejected detached candidates may unload only when the module has
            // not started work. Dynamic code is called outside any Lease scope.
            if (service && !service->quiescent()) {
                std::fputs("Pal model module: active bind candidate quarantined\n", stderr);
                return;
            }
            if (!state_->advance<GenerationMachine::Event::Discard>())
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
        return on_owner() && state_.borrow_ro()->current() == phase;
    }
    bool active() const noexcept {
        return phase_is(GenerationMachine::State::Active);
    }
    bool candidate() const noexcept {
        return phase_is(GenerationMachine::State::Candidate);
    }
    bool publish() noexcept {
        return on_owner() && state_->advance<GenerationMachine::Event::Publish>();
    }
    bool retire() noexcept {
        return on_owner() && state_->advance<GenerationMachine::Event::Retire>();
    }
    bool idle_retired() const noexcept {
        return on_owner() && state_.borrow_ro()->idle();
    }
    bool quiescent() const noexcept {
        return idle_retired() && (access_only || (service && service->quiescent()));
    }
    bool reclaim() noexcept {
        return on_owner() && state_->reclaim();
    }
    std::error_code admission(bool start) const noexcept {
        if (!on_owner())
            return std::make_error_code(std::errc::operation_not_permitted);
        auto state = state_.borrow_ro()->current();
        if (state == GenerationMachine::State::Active ||
            (!start && state == GenerationMachine::State::Retired))
            return {};
        return std::make_error_code(std::errc::operation_canceled);
    }
    void enter() noexcept {
        if (!on_owner() || !state_->enter())
            invariant("Pal model callback entry authority violated");
    }
    void leave() noexcept {
        if (!on_owner() || !state_->leave())
            invariant("Pal model callback exit authority violated");
    }
};
namespace detail {
std::error_code admission_error(Generation const* generation, bool new_work) noexcept {
    return generation->admission(new_work);
}
void enter(Generation* generation) noexcept {
    generation->enter();
}
void leave(Generation* generation) noexcept {
    generation->leave();
}
}
namespace {
using Pin = LanePin<Generation>;
// The assembly instance lives for one call. Only complete value receipts
// cross the image boundary. No method returns a view of its assembler.
class Assembler {
    std::unique_ptr<ModelAssembler, void (*)(ModelAssembler*) noexcept> owner_;

  public:
    explicit Assembler(ModelAssemblyV1 descriptor)
        : owner_(descriptor.create(), descriptor.destroy) {}
    explicit operator bool() const noexcept {
        return bool(owner_);
    }
    template <class Method, class... Args> auto invoke(Method method, Args... args) && noexcept {
        using Result = std::invoke_result_t<Method, ModelAssembler*, Args...>;
        static_assert(!std::is_reference_v<Result> && !std::is_pointer_v<Result>);
        return std::invoke(method, owner_.get(), transfer::move(args)...);
    }
};
class LoadedShapeFactory final : public ShapeFactory {
    ModuleV1 const* descriptor_; // borrowed only inside the pinned generation's assembly call
  public:
    explicit LoadedShapeFactory(ModuleV1 const* descriptor) noexcept : descriptor_(descriptor) {}
    ServiceBinding bind(EndpointConfig config, IoPorts ports) noexcept override {
        if (config.shape.value != descriptor_->shape_id)
            return {{RegistryCode::abi_mismatch}};
        auto* service = descriptor_->create(transfer::move(config), transfer::move(ports));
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
    auto generation = Pin::make();
    generation->library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!generation->library)
        return {{RegistryCode::open_failed}};
    ::dlerror();
    auto entry = interop::symbol<ModuleEntry>(generation->library, "pal_model_module_v1");
    if (::dlerror() || !entry)
        return {{RegistryCode::entry_missing}};
    auto* descriptor = entry();
    if (!descriptor || descriptor->version != module_abi || descriptor->size != sizeof(ModuleV1) ||
        !descriptor->shape_id || !descriptor->create || !descriptor->destroy)
        return {{RegistryCode::abi_mismatch}};
    auto factory = std::make_unique<LoadedShapeFactory>(descriptor);
    std::optional<ServiceBinding> result;
    if (assembly.empty()) {
        // Explicit lower-level shape tests only. Production mounts require a
        // model image and cannot select this entry after a failed assembly.
        result.emplace(factory->bind(transfer::move(config), transfer::move(ports)));
    } else {
        if (!assembly.is_absolute() || !std::filesystem::is_regular_file(assembly, error))
            return {{RegistryCode::invalid_path, error}};
        generation->assembly_library = ::dlopen(assembly.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!generation->assembly_library)
            return {{RegistryCode::open_failed}};
        ::dlerror();
        auto assemble =
            interop::symbol<AssemblyEntry>(generation->assembly_library, "pal_model_assembly_v1");
        if (::dlerror() || !assemble)
            return {{RegistryCode::entry_missing}};
        auto* model = assemble();
        if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
            !model->identity || !*model->identity || !model->create || !model->destroy)
            return {{RegistryCode::abi_mismatch}};
        auto owner = Assembler(*model);
        if (!owner)
            return {{RegistryCode::bind_refused}};
        if (!strategy.is_absolute() || !std::filesystem::is_regular_file(strategy, error))
            return {{RegistryCode::invalid_path, error}};
        generation->strategy_library = ::dlopen(strategy.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!generation->strategy_library)
            return {{RegistryCode::open_failed}};
        ::dlerror();
        auto policies =
            interop::symbol<StrategyEntry>(generation->strategy_library, "pal_model_strategy_v1");
        if (::dlerror() || !policies)
            return {{RegistryCode::entry_missing}};
        auto* common = policies();
        if (!common || common->version != module_abi || common->size != sizeof(StrategyModuleV1) ||
            !common->identity || !*common->identity || !common->policy || !common->resolve)
            return {{RegistryCode::abi_mismatch}};
        auto policy = common->policy();
        if (!policy)
            return {{RegistryCode::bind_refused}};
        result.emplace(transfer::move(owner).invoke(&ModelAssembler::bind, transfer::move(config),
                                                    transfer::move(ports), transfer::move(factory),
                                                    transfer::move(policy)));
    }
    auto binding = *transfer::move(result);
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
        generation->destroy_service.destroy = binding.value.get_deleter().destroy;
        generation->service = binding.value.release();
    }
    if (!binding)
        return {binding.status};
    if (!generation->service)
        return {{RegistryCode::bind_refused}};
    if (!generation->service->quiescent())
        return {{RegistryCode::bound_with_work}};
    return {{}, transfer::move(generation)};
}
std::error_code unbound(RegistryStatus status) noexcept {
    if (status.code == RegistryCode::wrong_owner)
        return std::make_error_code(std::errc::operation_not_permitted);
    if (status.code == RegistryCode::missing)
        return std::make_error_code(std::errc::no_such_file_or_directory);
    return std::make_error_code(std::errc::operation_canceled);
}
template <class R, class Arg, lane::Invocation<R> (Service::*Method)(Arg)>
BoundInvocation<R> prepare(Pin generation, RegistryStatus status, Arg arg, bool start) {
    if (!generation)
        return {{}, unbound(status), start};
    auto admission = generation->admission(start);
    if (admission)
        return {transfer::move(generation), admission, start};
    detail::CallGuard guard(generation.get());
    auto call = (generation->service->*Method)(transfer::move(arg));
    return {transfer::move(generation), transfer::move(call), start};
}

}
#define PAL_ADMISSION_start true
#define PAL_ADMISSION_settle false
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    BoundInvocation<Result> BoundService::Name(Argument value) const {                             \
        return prepare<Result, Argument, &Service::Name>(                                          \
            generation_, status(), transfer::move(value), PAL_ADMISSION_##Mode);                   \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
#undef PAL_ADMISSION_start
#undef PAL_ADMISSION_settle

bool BoundService::admits_new() const noexcept {
    return generation_ && !detail::admission_error(generation_.get(), true);
}
BoundInvocation<GenerateResult> BoundService::continue_generation(Generate value) const {
    // This port is private to a logical attempt admitted while active, with
    // an immutable command and a physically joined rejected carrier.
    return prepare<GenerateResult, Generate, &Service::generate>(generation_, status(),
                                                                 transfer::move(value), false);
}

BoundInvocation<RecoveryResult>
BoundService::continue_recovery_transform(RecoveryTransform value) const {
    return prepare<RecoveryResult, RecoveryTransform, &Service::recover_transform>(
        generation_, status(), transfer::move(value), false);
}

BoundInvocation<AuxPrepareResult> BoundService::continue_recovery_count(PrepareAux value) const {
    return prepare<AuxPrepareResult, PrepareAux, &Service::prepare_aux>(
        generation_, status(), transfer::move(value), false);
}

struct Registry::State {
    struct Directory {
        using Index = std::map<std::string, Pin, std::less<>>;
        RegistryMachine phase;
        Index active;
        std::vector<Pin> retired;
        bool open() const noexcept {
            return phase.state() == RegistryMachine::State::Open;
        }
        std::size_t retired_count() const noexcept {
            return retired.size();
        }
        RegistryStatus publish(Index prepared) {
            if (phase.state() != RegistryMachine::State::Open)
                return {RegistryCode::closed};
            auto candidate = prepared.begin();
            if (!candidate->second->candidate())
                return {RegistryCode::invariant};
            auto old = active.find(candidate->first);
            if (old == active.end()) {
                if (!candidate->second->publish())
                    invariant("Pal model candidate publication relation violated");
                active.merge(prepared);
                return {};
            }
            if (!old->second->active())
                return {RegistryCode::invariant};
            if (retired.size() == retired.max_size())
                return {RegistryCode::capacity};
            retired.reserve(retired.size() + 1);
            if (!old->second->retire() || !candidate->second->publish())
                invariant("Pal model replacement relation violated");
            retired.push_back(std::exchange(old->second, {}));
            active.erase(old);
            active.merge(prepared);
            return {};
        }
        bool pin_selection(Pin generation) {
            if (phase.state() != RegistryMachine::State::Open ||
                retired.size() == retired.max_size())
                return false;
            retired.reserve(retired.size() + 1);
            if (!generation->publish() || !generation->retire())
                invariant("model access selection generation relation violated");
            retired.push_back(generation);
            return true;
        }
        BoundService find(std::string id) const {
            if (phase.state() != RegistryMachine::State::Open)
                return BoundService(RegistryStatus{RegistryCode::closed});
            auto found = active.find(id);
            return found == active.end() ? BoundService(RegistryStatus{RegistryCode::missing})
                                         : BoundService(found->second);
        }
        RegistryValue<std::vector<BoundService>> settlement_services() const {
            if (phase.state() != RegistryMachine::State::Open)
                return {{RegistryCode::closed}};
            std::vector<BoundService> out;
            out.reserve(active.size() + retired.size());
            for (auto it = active.begin(); it != active.end(); ++it)
                out.push_back(BoundService(it->second));
            for (auto it = retired.begin(); it != retired.end(); ++it)
                out.push_back(BoundService(*it));
            return {{}, transfer::move(out)};
        }
        RegistryStatus retire(std::string id) {
            if (phase.state() != RegistryMachine::State::Open)
                return {RegistryCode::closed};
            auto found = active.find(id);
            if (found == active.end())
                return {RegistryCode::missing};
            if (retired.size() == retired.max_size())
                return {RegistryCode::capacity};
            if (!found->second->active())
                return {RegistryCode::invariant};
            retired.reserve(retired.size() + 1);
            if (!found->second->retire())
                invariant("Pal model retirement relation violated");
            retired.push_back(std::exchange(found->second, {}));
            active.erase(found);
            return {};
        }
        std::vector<Pin> candidates() const {
            std::vector<Pin> out;
            out.reserve(retired.size());
            for (auto it = retired.begin(); it != retired.end(); ++it)
                if (it->use_count() == 1 && (*it)->idle_retired())
                    out.push_back(*it);
            return out;
        }
        // Keep the candidate pins in the returned receipt until the Lease
        // has ended. Releasing the last pin can run arbitrary image destructors.
        struct Collection {
            std::vector<Pin> pins;
            std::size_t reclaimed = 0;
        };
        Collection reclaim(Collection batch) {
            for (auto it = batch.pins.begin(); it != batch.pins.end(); ++it) {
                auto found = std::find(retired.begin(), retired.end(), *it);
                // The registry and this detached candidate are the only pins.
                if (found == retired.end() || it->use_count() != 2 || !(*it)->idle_retired())
                    continue;
                if (!(*it)->reclaim())
                    invariant("Pal model generation reclaim relation violated");
                ++batch.reclaimed;
                retired.erase(found);
            }
            return batch;
        }
        RegistryStatus shutdown() {
            if (phase.state() != RegistryMachine::State::Open)
                return {};
            if (active.size() > retired.max_size() - retired.size())
                return {RegistryCode::capacity};
            for (auto it = active.begin(); it != active.end(); ++it)
                if (!it->second->active())
                    return {RegistryCode::invariant};
            retired.reserve(retired.size() + active.size());
            if (!phase.dispatch<RegistryMachine::Event::Shutdown>())
                invariant("Pal model registry shutdown relation violated");
            for (auto it = active.begin(); it != active.end(); ++it) {
                if (!it->second->retire())
                    invariant("Pal model shutdown retirement relation violated");
                retired.push_back(std::exchange(it->second, {}));
            }
            active.clear();
            return {};
        }
        RegistryJoin join() {
            if (phase.state() == RegistryMachine::State::Closed)
                return {{}, true};
            if (!retired.empty())
                return {{}, false};
            if (!phase.dispatch<RegistryMachine::Event::Joined>())
                invariant("Pal model registry join relation violated");
            return {{}, true};
        }
    };
    ThreadAffinity owner;
    Directory directory;
    lease::access::exclusive_access<Directory> data = lease::access::make_rw(directory);
    bool on_owner() const noexcept {
        return owner.here();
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
    return publish_impl({}, transfer::move(file), {}, transfer::move(config),
                        transfer::move(ports));
}
RegistryStatus Registry::publish_composed(std::filesystem::path assembly,
                                          std::filesystem::path shape,
                                          std::filesystem::path strategy, EndpointConfig config,
                                          IoPorts ports) noexcept {
    if (assembly.empty() || strategy.empty())
        return {RegistryCode::invalid_path};
    return publish_impl(transfer::move(assembly), transfer::move(shape), transfer::move(strategy),
                        transfer::move(config), transfer::move(ports));
}
RegistryStatus Registry::publish_impl(std::filesystem::path assembly, std::filesystem::path file,
                                      std::filesystem::path strategy, EndpointConfig config,
                                      IoPorts ports) noexcept {
    if (!state_->on_owner())
        return {RegistryCode::wrong_owner};
    if (!state_->data.borrow_ro()->open())
        return {RegistryCode::closed};
    if (config.endpoint_id.empty())
        return {RegistryCode::invalid_identity};
    // Load, validate and allocate a detached candidate outside all registry
    // Lease scopes. A rejected candidate is destroyed on this same owner.
    auto endpoint = config.endpoint_id;
    auto next = load(transfer::move(assembly), transfer::move(file), transfer::move(strategy),
                     transfer::move(config), transfer::move(ports));
    if (!next)
        return next.status;
    std::map<std::string, Pin, std::less<>> prepared;
    // Anchor the candidate outside the write lease, even on a failed publication.
    prepared.emplace(transfer::move(endpoint), next.value);
    return state_->data->publish(transfer::move(prepared));
}
namespace {
template <class Descriptor, class Entry, class Result, class Check>
Result validate_descriptor(std::filesystem::path image, char const* symbol, Check check) noexcept {
    std::error_code error;
    if (!image.is_absolute() || !std::filesystem::is_regular_file(image, error))
        return Result{RegistryStatus{RegistryCode::invalid_path, error}};
    struct Image {
        void* library;
        ~Image() {
            if (library && ::dlclose(library) != 0)
                std::fputs("Pal model descriptor loader close failed\n", stderr);
        }
    } handle{::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL)};
    if (!handle.library)
        return Result{RegistryStatus{RegistryCode::open_failed}};
    ::dlerror();
    auto entry = interop::symbol<Entry>(handle.library, symbol);
    if (::dlerror() || !entry)
        return Result{RegistryStatus{RegistryCode::entry_missing}};
    auto* descriptor = entry();
    if (!descriptor || descriptor->version != module_abi || descriptor->size != sizeof(Descriptor))
        return Result{RegistryStatus{RegistryCode::abi_mismatch}};
    return check(descriptor);
}
template <class Result, class Query, class Describe>
RegistryValue<Result> describe_loaded_assembly(void* library, Query query, Describe describe,
                                               std::string expected_identity = {}) noexcept {
    if (!library)
        return {{RegistryCode::missing}};
    ::dlerror();
    auto entry = interop::symbol<AssemblyEntry>(library, "pal_model_assembly_v1");
    if (::dlerror() || !entry)
        return {{RegistryCode::entry_missing}};
    auto* model = entry();
    if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
        !model->identity || !*model->identity || !model->create || !model->destroy)
        return {{RegistryCode::abi_mismatch}};
    if (!expected_identity.empty() && expected_identity != model->identity)
        return {{RegistryCode::invalid_identity}};
    auto owner = Assembler(*model);
    if (!owner)
        return {{RegistryCode::bind_refused}};
    return {{}, transfer::move(owner).invoke(describe, transfer::move(query))};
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
    return describe_loaded_assembly<Result>(handle.library, transfer::move(query),
                                            transfer::move(describe),
                                            transfer::move(expected_identity));
}
}
Registry::AccessSelection Registry::on_user_selected(std::filesystem::path image,
                                                     ColdAccessSelection input,
                                                     IoPorts ports) noexcept {
    auto fail = [](FailureKind kind, std::string diagnostic) -> AccessSelection {
        return AccessSelectionResult(
            Failure{kind, Extent::not_submitted, transfer::move(diagnostic), {}});
    };
    if (!state_->on_owner() || !state_->data.borrow_ro()->open())
        return fail(FailureKind::closed, "model access selection registry unavailable");
    if (input.endpoint.empty() || input.model.empty() || input.url.empty() || input.shape.empty())
        return fail(FailureKind::invalid_request, "invalid cold endpoint selection");
    std::error_code error;
    if (!image.is_absolute() || !std::filesystem::is_regular_file(image, error))
        return fail(FailureKind::invalid_request, "invalid model access image");
    auto generation = Pin::make();
    generation->assembly_library = ::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!generation->assembly_library)
        return fail(FailureKind::unavailable, "model access image open failed");
    ::dlerror();
    auto entry =
        interop::symbol<AssemblyEntry>(generation->assembly_library, "pal_model_assembly_v1");
    if (::dlerror() || !entry)
        return fail(FailureKind::unsupported, "model access image entry missing");
    auto* model = entry();
    if (!model || model->version != module_abi || model->size != sizeof(ModelAssemblyV1) ||
        !model->identity || !*model->identity || !model->create || !model->destroy)
        return fail(FailureKind::unsupported, "model access image ABI mismatch");
    auto owner = Assembler(*model);
    if (!owner)
        return fail(FailureKind::unavailable, "model access image construction refused");
    auto prepared = transfer::move(owner).invoke(&ModelAssembler::on_user_selected,
                                                 transfer::move(input), transfer::move(ports));
    if (std::holds_alternative<AccessSelectionResult>(prepared))
        return std::get<AccessSelectionResult>(transfer::move(prepared));
    // An access-only operation has no active generation mapping. Anchor its
    // image as retired for the same joined collection boundary as stream work.
    // The one prepared invocation is the only settlement authority.
    generation->access_only = true;
    if (!state_->data->pin_selection(generation))
        return fail(FailureKind::unavailable, "model access selection capacity");
    return BoundInvocation<AccessSelectionResult>(
        transfer::move(generation),
        std::get<lane::Invocation<AccessSelectionResult>>(transfer::move(prepared)), false);
}
namespace {
RegistryValue<CacheLifetime>
validate_cache_descriptor(RegistryValue<CacheLifetime> result) noexcept {
    if (!result)
        return result;
    auto value = transfer::move(result).value;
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
    return {{}, transfer::move(value)};
}
}
RegistryValue<CacheLifetime> Registry::describe_cache(std::filesystem::path image,
                                                      CacheLifetimeQuery query) const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (!state_->data.borrow_ro()->open())
        return {{RegistryCode::closed}};
    return validate_cache_descriptor(describe_assembly<CacheLifetime>(
        transfer::move(image), transfer::move(query), &ModelAssembler::describe_cache));
}
RegistryValue<CacheLifetime>
BoundService::describe_cache_descriptor(CacheLifetimeQuery value) const noexcept {
    if (!generation_)
        return {status()};
    if (!generation_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (generation_->admission(false))
        return {{RegistryCode::closed}};
    auto key = CacheLifetimeKey{std::array<std::string, 6>{value.provider, value.model, value.shape,
                                                           value.url, value.auth, value.transport},
                                value.requested_ttls, value.reminder_ttl, value.general};
    auto* cached = &generation_->cache_lifetimes;
    if (auto found = cached->find(key); found != cached->end())
        return {{}, found->second};
    detail::CallGuard guard(generation_.get());
    auto result = validate_cache_descriptor(describe_loaded_assembly<CacheLifetime>(
        generation_->assembly_library, transfer::move(value), &ModelAssembler::describe_cache));
    if (result) {
        if (cached->size() >= 256)
            cached->clear();
        cached->emplace(transfer::move(key), result.value);
    }
    return result;
}

RegistryValue<CacheLifetime> BoundService::describe_cache(CacheLifetimeQuery value) const noexcept {
    auto result = describe_cache_descriptor(transfer::move(value));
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
    if (!state_->data.borrow_ro()->open())
        return {{RegistryCode::closed}};
    auto shape_status = validate_descriptor<ModuleV1, ModuleEntry, RegistryStatus>(
        transfer::move(shape), "pal_model_module_v1",
        [id = transfer::move(shape_id)](ModuleV1 const* value) -> RegistryStatus {
            if (!value->shape_id || !value->create || !value->destroy)
                return {RegistryCode::abi_mismatch};
            return id == value->shape_id ? RegistryStatus{}
                                         : RegistryStatus{RegistryCode::invalid_identity};
        });
    if (!shape_status)
        return {shape_status};
    using Plan = RegistryValue<BindingStrategyPlan>;
    return validate_descriptor<StrategyModuleV1, StrategyEntry, Plan>(
        transfer::move(strategy), "pal_model_strategy_v1",
        [id = transfer::move(strategy_id),
         request = std::optional<BindingPolicyQuery>(transfer::move(query))](
            StrategyModuleV1 const* policy) mutable -> Plan {
            if (!policy->identity || !policy->policy || !policy->resolve)
                return {{RegistryCode::abi_mismatch}};
            if (id != policy->identity)
                return {{RegistryCode::invalid_identity}};
            return {{}, policy->resolve(*std::exchange(request, std::nullopt))};
        });
}
RegistryValue<BindingPolicy>
Registry::describe_binding(std::filesystem::path image, BindingPolicyQuery query,
                           std::string expected_identity) const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    if (!state_->data.borrow_ro()->open())
        return {{RegistryCode::closed}};
    auto result = describe_assembly<BindingPolicy>(transfer::move(image), transfer::move(query),
                                                   &ModelAssembler::describe_binding,
                                                   transfer::move(expected_identity));
    if (result && result.value.valid &&
        (!result.value.wire_options.is_object() || result.value.mode.empty() ||
         result.value.dialect.empty()))
        return {{RegistryCode::bind_refused}};
    return result;
}
BoundService Registry::bind(std::string id) const noexcept {
    if (!state_->on_owner())
        return BoundService(RegistryStatus{RegistryCode::wrong_owner});
    return state_->data.borrow_ro()->find(transfer::move(id));
}
RegistryValue<std::vector<BoundService>> Registry::settlement_services() const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    return state_->data.borrow_ro()->settlement_services();
}
RegistryStatus Registry::retire(std::string id) noexcept {
    if (!state_->on_owner())
        return {RegistryCode::wrong_owner};
    return state_->data->retire(transfer::move(id));
}
RegistryValue<std::size_t> Registry::collect_retired() noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    // The temporary owning pins are detached from the registry read lease.
    // Quiescence and dynamic destruction must never run under that lease.
    auto candidates = state_->data.borrow_ro()->candidates();
    std::erase_if(candidates, [](Pin generation) { return !generation->quiescent(); });
    auto batch = state_->data->reclaim({transfer::move(candidates)});
    return {{}, batch.reclaimed};
}
RegistryJoin Registry::shutdown() noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    auto status = state_->data->shutdown();
    if (!status)
        return {status};
    auto collected = collect_retired();
    if (!collected)
        return {collected.status};
    return state_->data->join();
}
RegistryValue<std::size_t> Registry::retired_count() const noexcept {
    if (!state_->on_owner())
        return {{RegistryCode::wrong_owner}};
    return {{}, state_->data.borrow_ro()->retired_count()};
}
}
