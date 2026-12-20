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
struct ExchangeStorage : WireStorage {
    std::optional<ClosedInput> latest;
};
// Optional instrumentation at the encoder boundary. No index is allocated
// by ordinary transports. The observer owns offsets, never borrowed bytes.
struct IndexedWireStorage : ExchangeStorage {
    virtual void closed_run(http::UploadChunk, std::vector<std::size_t>) = 0;
};

}
