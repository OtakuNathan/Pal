#pragma once
#include <pal_native/closed_receipt.hpp>
#include <pal_native/interop/posix/loader/credit.hpp>

namespace pal::native_v1::receipt_probe {
using model::closed_receipt::Layout;
struct Contract {
  Layout layout;
  char const* shape;
  char const* field;
};
Contract contract() noexcept;
// A receipt owns its source batch and the exact sealed run. No external
// offsets, text or substitute message batch enter the fast capture path.
struct Encoded {
  ir::MessageBatch source;
  http::UploadChunk pin;
  std::vector<std::size_t> ends;
  std::vector<std::size_t> message_ends;
};
using model::closed_receipt::Refusal;
using Result = std::variant<Encoded, Refusal>;
class Encoder {
  interop::Library library_;
  std::optional<model::closed_receipt::Image> image_;

public:
  bool open(std::string_view executable);
  bool close() noexcept {
    image_.reset();
    return library_.close();
  }
  Result encode(ir::MessageBatch source, std::size_t previous_items) const;
};
}
