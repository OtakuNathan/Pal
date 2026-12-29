#pragma once
#include "pal_native/model_types.hpp"

namespace pal::native_v1::model {
// Model-lane local, single-slot exchange. Never retain a shape, callback,
// arena append authority or history owner across image replacement.
struct ClosedInput {
    std::string contract, endpoint, model;
    std::optional<ir::Thinking> thinking;
    std::vector<ir::MessageSlice::Identity> ranges;
    std::vector<http::UploadChunk> chunks;
    std::size_t items = 0;
};
struct ExchangeStorage {
    std::optional<ClosedInput> latest;
};
}
