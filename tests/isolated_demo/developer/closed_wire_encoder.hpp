#pragma once
#include "closed_encoder.hpp"

namespace pal::native_v1::receipt_probe {
using model::closed_receipt::Layout;
struct Contract {
    Layout layout;
    char const* shape;
    char const* field;
};
Contract contract() noexcept;
using model::closed_receipt::Encoded;
using model::closed_receipt::Refusal;
using model::closed_receipt::Boundary;
struct Encoder {
    model::closed_receipt::Encoder owner;
    bool open(std::string_view executable, Boundary boundary);
    bool open(std::string_view executable) {
        return open(executable, Boundary::turn);
    }
    bool close() noexcept {
        return owner.close();
    }
    auto encode(ir::MessageBatch source, std::size_t previous_items) const {
        return owner.encode(transfer::move(source), previous_items);
    }
};
}
