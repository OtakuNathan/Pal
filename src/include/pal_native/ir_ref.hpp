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
    // Names one native seal without keeping its payload alive. Control-block
    // identity remains distinct after retirement, even if an address is reused.
    class Identity {
        std::weak_ptr<const T> owner_;
        explicit Identity(Ref const& value) noexcept : owner_(value.value_) {}
        friend class Ref;

      public:
        [[nodiscard]] bool matches(Ref const& value) const noexcept {
            return !owner_.owner_before(value.value_) && !value.value_.owner_before(owner_);
        }
        [[nodiscard]] bool expired() const noexcept {
            return owner_.expired();
        }
    };
    Ref() noexcept = default;
    [[nodiscard]] Identity identity() const noexcept {
        return Identity(*this);
    }
    explicit operator bool() const noexcept {
        return bool(value_);
    }
    T const& operator*() const noexcept {
        return *value_;
    }
    T const* operator->() const noexcept {
        return value_.get();
    }
    friend bool operator==(Ref const&, Ref const&) = default;
};
struct Response;
using ResponseRef = Ref<Response>;
}
