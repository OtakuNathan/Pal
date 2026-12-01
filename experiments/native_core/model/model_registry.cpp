#include "pal_native/model_registry.hpp"
#include <dlfcn.h>
#include <cstdio>
#include <utility>

namespace pal::native_v1::model {
class Generation final {
public:
  void* library = nullptr;
  ModuleV1 const* descriptor = nullptr;
  Service* service = nullptr;
  const std::thread::id owner = std::this_thread::get_id();
  bool retired = false, unload_allowed = true;
  unsigned on_stack = 0;
  ~Generation() {
    // Unsafe unload is worse than keeping an unjoined image pinned. A
    // correct Registry shutdown retires and joins everything first.
    if(service && (!unload_allowed || std::this_thread::get_id() != owner || on_stack || !service->quiescent())) {
      std::fputs("Pal model module: unjoined generation quarantined\n", stderr);
      return;
    }
    if(service) descriptor->destroy(service);
    if(library) ::dlclose(library);
  }
};
namespace detail {
std::error_code admission_error(Generation const& g, bool new_work) noexcept {
  if(std::this_thread::get_id() != g.owner) return std::make_error_code(std::errc::operation_not_permitted);
  if(new_work && g.retired) return std::make_error_code(std::errc::operation_canceled);
  return {};
}
void enter(Generation& g) noexcept {
  if(std::this_thread::get_id() != g.owner) std::terminate();
  ++g.on_stack;
}
void leave(Generation& g) noexcept { --g.on_stack; }
}
namespace {
std::shared_ptr<Generation> load(std::filesystem::path const& path, EndpointConfig const& config, IoPorts ports) {
  if(!path.is_absolute() || !std::filesystem::is_regular_file(path)) throw std::invalid_argument("expected a trusted absolute model module path");
  auto g = std::make_shared<Generation>();
  g->library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if(!g->library) throw std::runtime_error("cannot open trusted model module");
  ::dlerror();
  auto entry = reinterpret_cast<ModuleEntry>(::dlsym(g->library, "pal_model_module_v1"));
  if(::dlerror() || !entry) throw std::runtime_error("model module entry missing");
  g->descriptor = entry();
  auto* d = g->descriptor;
  if(!d || d->version != module_abi || d->size != sizeof(ModuleV1) || !d->shape_id || config.shape.value != d->shape_id || !d->create || !d->destroy)
    throw std::runtime_error("model module contract mismatch");
  g->service = d->create(config, ports);
  if(!g->service) throw std::runtime_error("model module bind refused");
  if(!g->service->quiescent()) throw std::runtime_error("model module bound with active work");
  return g;
}
template <class R, class Arg, portal::invocation<R> (Service::*Method)(Arg)> BoundInvocation<R> prepare(std::shared_ptr<Generation> gen, Arg arg, bool start) {
  if(!gen || std::this_thread::get_id() != gen->owner) throw std::logic_error("model service used outside owner loop");
  if(start && gen->retired) return BoundInvocation<R>(std::move(gen), {}, true);
  detail::CallGuard guard(*gen);
  auto call = (gen->service->*Method)(std::move(arg));
  return BoundInvocation<R>(std::move(gen), std::optional<portal::invocation<R>>(std::move(call)), start);
}
}
#define PAL_ADMISSION_start true
#define PAL_ADMISSION_settle false
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                                                                            \
  BoundInvocation<Result> BoundService::Name(Argument value) const {                                                                                           \
    return prepare<Result, Argument, &Service::Name>(generation_, std::move(value), PAL_ADMISSION_##Mode);                                                     \
  }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
#undef PAL_ADMISSION_start
#undef PAL_ADMISSION_settle
Registry::Registry() : owner_(std::this_thread::get_id()) {}
Registry::~Registry() {
  // A service handle or an invocation is the other strong pin. Never
  // unload a module from its own callback stack at registry destruction.
  auto allow = [](auto const& g) noexcept {
    g->retired = true;
    g->unload_allowed = std::this_thread::get_id() == g->owner && g.use_count() == 1 && g->on_stack == 0 && g->service->quiescent();
  };
  for(auto const& [id, g] : active_) allow(g);
  for(auto const& g : retired_) allow(g);
}
void Registry::require_owner() const {
  if(std::this_thread::get_id() != owner_) throw std::logic_error("model registry wrong owner");
}
void Registry::publish(std::filesystem::path const& file, EndpointConfig const& config, IoPorts ports) {
  require_owner();
  if(!accepting_) throw std::logic_error("model registry closed");
  if(config.endpoint_id.empty()) throw std::invalid_argument("empty endpoint identity");
  auto next = load(file, config, ports);
  auto found = active_.find(config.endpoint_id);
  if(found == active_.end()) {
    auto [where, ok] = active_.emplace(config.endpoint_id, std::move(next));
    (void)ok;
    where->second->unload_allowed = false;
    return;
  }
  retired_.push_back(found->second);
  found->second->retired = true;
  next->unload_allowed = false;
  found->second = std::move(next);
}
BoundService Registry::bind(std::string const& id) const {
  require_owner();
  auto it = active_.find(id);
  return it == active_.end() ? BoundService{} : BoundService(it->second);
}
bool Registry::retire(std::string const& id) {
  require_owner();
  auto it = active_.find(id);
  if(it == active_.end()) return false;
  retired_.push_back(it->second);
  it->second->retired = true;
  active_.erase(it);
  return true;
}
std::size_t Registry::collect_retired() {
  require_owner();
  auto before = retired_.size();
  std::erase_if(retired_, [](auto const& g) {
    if(g.use_count() != 1 || g->on_stack || !g->service->quiescent()) return false;
    g->unload_allowed = true;
    return true;
  });
  return before - retired_.size();
}
bool Registry::shutdown() {
  require_owner();
  if(active_.size() > retired_.max_size() - retired_.size()) throw std::length_error("too many retired model generations");
  retired_.reserve(retired_.size() + active_.size());
  accepting_ = false;
  for(auto& [id, g] : active_) {
    g->retired = true;
    retired_.push_back(std::move(g));
  }
  active_.clear();
  collect_retired();
  return retired_.empty();
}
}
