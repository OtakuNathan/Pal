#include "pal_native/model_assembly.hpp"
#include <algorithm>
#include <deque>

namespace pal::native_v1::model {
namespace {
std::string lowercase(std::string value) {
  for(auto& c : value)
    if(c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  return value;
}
class InteractionParents final : public ContinuationPolicy {
  std::deque<ParentRecord> records_;

public:
  std::vector<std::string> known(std::string scope) const noexcept override {
    std::vector<std::string> ids;
    for(auto const& record : records_)
      if(record.scope == scope) ids.push_back(record.coordinate.message_id);
    return ids;
  }
  std::optional<ParentChoice> choose(ParentQuery query) const noexcept override {
    std::optional<ParentChoice> chosen;
    if(query.scope.empty()) return chosen;
    for(auto const& candidate : query.candidates) {
      if(!candidate.items || candidate.items >= query.items || (chosen && chosen->coordinate.items >= candidate.items)) continue;
      auto found = std::find_if(records_.begin(), records_.end(), [&](auto const& record) {
        return record.scope == query.scope && record.root_digest == query.root_digest && record.coordinate.message_id == candidate.message_id &&
               record.coordinate.items == candidate.items && record.coordinate.digest == candidate.digest;
      });
      if(found != records_.end()) chosen = ParentChoice{found->provider_id, candidate};
    }
    return chosen;
  }
  bool remember(ParentRecord record) noexcept override {
    if(record.scope.empty() || record.root_digest.size() != 64 || record.provider_id.empty() || record.coordinate.message_id.empty() ||
       !record.coordinate.items || record.coordinate.digest.size() != 64)
      return false;
    std::erase_if(records_, [&](auto const& old) { return old.scope == record.scope && old.coordinate.message_id == record.coordinate.message_id; });
    records_.push_back(std::move(record));
    if(records_.size() > 256) records_.pop_front();
    return true;
  }
  bool stale(ParentRejection failure) const noexcept override {
    if(failure.status != 404 || failure.parent_id.empty()) return false;
    auto message = lowercase(std::move(failure.message));
    if(failure.error_status == "NOT_FOUND" && message == "requested entity was not found.") return true;
    return (message.find("not found") != std::string::npos || message.find("expired") != std::string::npos) &&
           (message.find(lowercase(std::move(failure.parent_id))) != std::string::npos || message.find("previous interaction") != std::string::npos ||
            message.find("previous_interaction_id") != std::string::npos);
  }
  void retire(std::string provider_id) noexcept override {
    std::erase_if(records_, [&](auto const& record) { return record.provider_id == provider_id; });
  }
};
class InteractionFactory final : public ContinuationFactory {
public:
  std::unique_ptr<ContinuationPolicy> create() const noexcept override { return std::make_unique<InteractionParents>(); }
};
class GeminiAssembler final : public ModelAssembler {
public:
  ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape, StrategyAccess strategy) noexcept override {
    if(!shape || config.model_id.empty() || config.base_url.empty()) return {{RegistryCode::invalid_identity}};
    if(config.shape.value != "gemini_interactions") return {{RegistryCode::bind_refused}};
    auto store = config.model_options.find("store");
    if(store == config.model_options.end() || !store->is_boolean() || !store->get<bool>()) return {{RegistryCode::bind_refused}};
    static const InteractionFactory factory;
    config.strategy.emplace(std::move(strategy));
    config.continuation.emplace(lease::access::make_ro(static_cast<ContinuationFactory const&>(factory)));
    return shape->bind(std::move(config), std::move(ports));
  }
};
ModelAssembler* create() noexcept { return new GeminiAssembler; }
void destroy(ModelAssembler* value) noexcept { delete value; }
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const* pal_model_assembly_v1() noexcept {
  using namespace pal::native_v1::model;
  static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1), "gemini_assembly", create, destroy};
  return &descriptor;
}
