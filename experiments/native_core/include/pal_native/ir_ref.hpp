#pragma once
#include <memory>
#include <utility>

namespace pal::native_v1::ir {
class NativeValues;
template <class T> class Ref {
  std::shared_ptr<const T> value_;
  explicit Ref(std::shared_ptr<const T> value) noexcept : value_(std::move(value)) {}
  friend class NativeValues;

public:
  Ref() noexcept = default;
  explicit operator bool() const noexcept { return bool(value_); }
  T const& operator*() const noexcept { return *value_; }
  T const* operator->() const noexcept { return value_.get(); }
  friend bool operator==(Ref const&, Ref const&) = default;
};
struct Response;
using ResponseRef = Ref<Response>;
}
