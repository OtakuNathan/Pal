#pragma once
#include "pal_native/transfer.hpp"
#include "../../detail/notification.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include <memory>
#include <type_traits>
#include <utility>

namespace pal::native_v1::ir {
class NativeValues;
class MessageBatch;
class BatchSeries;
class FrozenLeft;
struct AssistantPreviewNode;
struct Response;
class WireUnitBatch;
class WireDescription;

// Immutable values can be pinned by several projections at once. Only the
// factories below can publish a seal. Identities retain the retirement
// signal alone, never a pointer into the payload or a way to resurrect it.
template <class T> class Ref {
    using Token = flux_foundry::lite_ptr<detail::Notification>;
    // The public handle may precede T's definition, including recursive
    // preview and history nodes. Only these values need an out-of-line body.
    static constexpr bool indirect = std::is_same_v<T, Response> || std::is_same_v<T, FrozenLeft> ||
                                     std::is_same_v<T, AssistantPreviewNode> ||
                                     std::is_same_v<T, WireUnitBatch> ||
                                     std::is_same_v<T, WireDescription>;
    struct Body {
        virtual ~Body() noexcept = default;
    };
    struct Box final : Body {
        const T value;
        template <class V> explicit Box(V input) noexcept : value(transfer::move(input)) {}
    };
    struct Seal {
        Token retired{flux_foundry::in_place};
        const std::conditional_t<indirect, std::unique_ptr<const Body>, T> data;
        template <class V>
        explicit Seal(V input) noexcept
            requires(!indirect)
            : data(transfer::move(input)) {}
        template <class V>
        explicit Seal(V input) noexcept
            requires indirect
            : data(std::make_unique<const Box>(transfer::move(input))) {}
        ~Seal() noexcept {
            retired->notify();
        }
    };
    flux_foundry::lite_ptr<Seal> seal_;
    template <class V>
    explicit Ref(std::in_place_t, V input) noexcept
        : seal_(flux_foundry::in_place, transfer::move(input)) {}
    friend class NativeValues;
    friend class MessageBatch;
    friend class BatchSeries;

  public:
    class Identity {
        Token token_;
        explicit Identity(Token token) noexcept : token_(transfer::move(token)) {}
        friend class Ref;

      public:
        [[nodiscard]] bool matches(Ref value) const noexcept {
            return value ? token_ == value.seal_->retired : !token_;
        }
        [[nodiscard]] bool expired() const noexcept {
            return !token_ || token_->sent();
        }
    };
    Ref() noexcept = default;
    [[nodiscard]] Identity identity() const noexcept {
        return Identity(seal_ ? seal_->retired : Token{});
    }
    explicit operator bool() const noexcept {
        return bool(seal_);
    }
    // A synchronous projection only. Retain the Ref itself across boundaries.
    [[nodiscard]] T const* get() const noexcept {
        if (!seal_)
            return nullptr;
        if constexpr (indirect)
            return &static_cast<Box const*>(seal_->data.get())->value;
        else
            return &seal_->data;
    }
    T const* operator->() const noexcept {
        return get();
    }
    bool operator==(Ref other) const noexcept {
        return seal_ == other.seal_;
    }
};
using ResponseRef = Ref<Response>;
}
