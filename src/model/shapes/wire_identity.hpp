#pragma once
#include <string>

namespace pal::native_v1::model::shapes {
// Empty or absent identity fields leave prior evidence unchanged. Generation,
// model and provider bind the stream; tier reports the effective service mode
// and can resolve during the stream. The shape parser validates wire types.
struct ProviderIdentity {
    std::string generation, model, tier, provider;
};
}
