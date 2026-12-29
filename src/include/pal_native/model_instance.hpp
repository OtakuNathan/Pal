#pragma once
#include "pal_native/storage/owner.hpp"

namespace pal::native_v1::model::image {
// A registry generation pins the defining image. A single allocation owns
// both the dispatch header and the concrete implementation. The table and
// destruction thunk are instantiated together in that same image.
template <class Api> struct Release {
  void operator()(Api* instance) const noexcept { instance->ops_->destroy(instance); }
};
template <class Api> using Owner = std::unique_ptr<Api, Release<Api>>;

template <class Api, class Impl> class Instance final : public Api {
  Impl impl_;
  friend Api;
  static auto table() noexcept {
    static constexpr auto ops = Api::template bind<Instance>();
    return &ops;
  }

public:
  template <class... Args> explicit Instance(Args... args) : Api(table()), impl_(transfer::move(args)...) {}

private:
  static Impl* get(Api* self) noexcept { return &static_cast<Instance*>(self)->impl_; }
  static Impl const* get(Api const* self) noexcept { return &static_cast<Instance const*>(self)->impl_; }
  static void destroy(Api* self) noexcept { std::unique_ptr<Instance> retired(static_cast<Instance*>(self)); }
};
template <class Api, class Impl, class... Args> [[nodiscard]] Owner<Api> create(Args... args) noexcept {
  return Owner<Api>(storage::try_owner<Instance<Api, Impl>>(transfer::move(args)...).release());
}
}
