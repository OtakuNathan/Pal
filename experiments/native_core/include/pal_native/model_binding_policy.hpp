#pragma once
#include "pal_native/prompt_ir.hpp"
#include <optional>

namespace pal::native_v1::model {
struct BindingPolicyQuery {
  std::string provider, model, shape, url;
  ir::Json capabilities;
  std::uint64_t minimum = 1024, threshold = 1024;
  std::string auth = "api_key_ref", transport = "http";
  std::uint64_t context_window = 0;
  // Cold strict route policy: image owns the capability validation.
  bool strict_endpoint = false;
  std::string credential_ref;
};
struct BindingEconomics {
  bool gateway = false;
  std::uint64_t minimum = 0, threshold = 0;
  double read = 0, anchor = 0, frontier = 0;
  std::string generation;
};
struct BindingMarker {
  bool gateway = false;
  std::uint64_t limit = 0;
};
struct BindingRoutePolicy {
  std::string counter, compact = "semantic_checkpoint";
  std::uint64_t physical_window = 0, max_input = 0, standard_input = 0;
};
struct BindingPolicy {
  bool valid = false;
  std::string diagnostic;
  std::string mode, dialect, profile_id, strategy, affinity, affinity_profile;
  std::optional<BindingMarker> marker;
  std::optional<BindingEconomics> economic;
  ir::Json wire_options = ir::Json::object();
  BindingRoutePolicy route;
};
}
