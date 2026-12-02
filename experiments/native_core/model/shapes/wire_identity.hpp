#pragma once
#include <string>

namespace pal::native_v1::model::shapes {
// Empty or absent provider identity is semantically unchanged. The
// shape parser validates actual wire types before constructing this.
struct ProviderIdentity {
  std::string generation, model, tier, provider;
};
}
