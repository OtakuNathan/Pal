#pragma once
#include "logical_state.hpp"
namespace pal::native_v1::execution::logical {
// Stable pool and its sole owner-local Lease. Public operations return owning
// receipts; a scoped writer is used only by the synchronous FF owner turn.
class PoolOwner final {
    OwnerCell<StorePool> cell_;

  public:
    Receipt<StoreNumber> create() {
        return cell_.write([](StorePool& pool) { return pool.create(); });
    }
    Status retire(StoreNumber id) {
        return cell_.write([id](StorePool& pool) { return pool.retire(id); });
    }
    Code close_all() {
        return cell_.write([](StorePool& pool) { return pool.close_all(); });
    }
    template <class R, class F> R apply(StoreNumber id, F function) {
        return cell_.write([id, function = std::move(function)](StorePool& pool) mutable {
            return pool.apply<R>(id, std::move(function));
        });
    }
    template <class R, class F> R inspect(StoreNumber id, F function) const {
        return cell_.read([id, function = std::move(function)](StorePool const& pool) mutable {
            return pool.inspect<R>(id, std::move(function));
        });
    }
    template <class F> auto write(F function) {
        return cell_.write(std::move(function));
    }
};
}
