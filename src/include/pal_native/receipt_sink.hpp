#pragma once
#include <functional>
#include "transfer.hpp"
#include <type_traits>
#include <utility>

namespace pal::native_v1 {
// An erased, owning terminal-notification capability. The receiver returns
// whether it accepted the receipt. Legacy throwing receivers are adapted at
// construction in exception-enabled boundary code, never in the resident.
enum class ReceiptDelivery { delivered, refused };
namespace receipt_detail {
template <class F, class Receipt> ReceiptDelivery invoke(F* fn, Receipt value) {
    if constexpr (std::is_same_v<std::invoke_result_t<F&, Receipt>, void>) {
        std::invoke(*fn, transfer::move(value));
        return ReceiptDelivery::delivered;
    } else
        return std::invoke(*fn, transfer::move(value));
}
#if defined(__cpp_exceptions)
template <class F, class Receipt> ReceiptDelivery legacy(F* fn, Receipt value) noexcept {
    try {
        return invoke(fn, transfer::move(value));
    } catch (...) {
        return ReceiptDelivery::refused;
    }
}
#else
template <class F, class Receipt> ReceiptDelivery legacy(F*, Receipt) noexcept = delete;
#endif
}
template <class Receipt> class ReceiptSink {
    std::function<ReceiptDelivery(Receipt)> sink_;

    template <class F> struct Receiver {
        F fn;
        ReceiptDelivery operator()(Receipt value) noexcept {
            if constexpr (std::is_nothrow_invocable_v<F&, Receipt>)
                return receipt_detail::invoke(&fn, transfer::move(value));
            else
                return receipt_detail::legacy(&fn, transfer::move(value));
        }
    };
    template <class F> static std::function<ReceiptDelivery(Receipt)> bind(F fn) {
        using Result = std::invoke_result_t<F&, Receipt>;
        static_assert(std::is_same_v<Result, void> || std::is_same_v<Result, ReceiptDelivery>,
                      "receipt sink must return delivery evidence");
        if constexpr (std::is_pointer_v<F> || std::is_same_v<F, std::function<void(Receipt)>> ||
                      std::is_same_v<F, std::function<ReceiptDelivery(Receipt)>>)
            if (!fn)
                return {};
        return Receiver<F>{transfer::move(fn)};
    }

  public:
    ReceiptSink() noexcept = default;
    template <class F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, ReceiptSink> &&
                 std::is_invocable_v<F&, Receipt>)
    explicit ReceiptSink(F fn) : sink_(bind(transfer::move(fn))) {}
    explicit operator bool() const noexcept {
        return bool(sink_);
    }
    [[nodiscard]] ReceiptDelivery operator()(Receipt value) const noexcept {
        return sink_ ? sink_(transfer::move(value)) : ReceiptDelivery::refused;
    }
};
}
