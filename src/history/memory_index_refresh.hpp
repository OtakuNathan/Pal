#pragma once
#include "../include/pal_native/command_port.hpp"
#include "../include/pal_native/completion_port.hpp"
#include "../include/pal_native/submission_port.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <variant>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

struct uv_loop_s;
namespace pal::native_v1::memory::index_refresh {
// Human configuration request only; not an LLM tool declaration.
struct Request {
    std::optional<std::string> provider;
    std::uint32_t limit = 32;
    bool retry_failed = false;
};
enum class Code { completed, refused, unconfirmed };
struct Receipt {
    Code code = Code::unconfirmed;
    std::string provider, state, diagnostic;
};
struct Binding {
    std::string root, provider, generation;
    bool operator==(Binding other) const noexcept {
        return root == other.root && provider == other.provider && generation == other.generation;
    }
};
// The continuation either owns a terminal receipt or has to publish a
// prepared effect on its storage lane before it can settle the request.
using Publication = port::Command<Receipt>;
using Delivery = std::variant<Receipt, port::Owner<Publication>>;
// Consume the image operation on the storage lane. No code or references
// owned by that operation may escape through the returned receipt.
inline Receipt settle(Delivery delivery) noexcept {
    if (std::holds_alternative<Receipt>(delivery))
        return std::get<Receipt>(transfer::move(delivery));
    auto effect = std::get<port::Owner<Publication>>(transfer::move(delivery));
    if (!effect)
        return {Code::unconfirmed, {}, {}, "Index refresh publication unavailable"};
    auto value = effect->invoke();
    return {value.code, std::exchange(value.provider, {}), std::exchange(value.state, {}),
            std::exchange(value.diagnostic, {})};
}
using Reply = port::Completion<Delivery>;
// The owner joins physical requests before retiring its borrowed loop.
using Dispatch = port::Submission<uv_loop_s*, port::Owner<Reply>>;
class Operation {
    struct Operations {
        Binding (*binding)(Operation const*) noexcept;
        Receipt (*invoke)(Operation*, Request) noexcept;
        port::Owner<Dispatch> (*detach)(Operation*, Request) noexcept;
        void (*destroy)(Operation*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Operation>;
    explicit Operation(Operations const* ops) noexcept : ops_(ops) {}
    ~Operation() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {Box::template method<&Impl::binding>(), Box::template method<&Impl::invoke>(),
                Box::template method<&Impl::detach>(), Box::destroy};
    }

  public:
    Operation(Operation const&) = delete;
    Operation& operator=(Operation const&) = delete;
    Binding binding() const noexcept {
        return ops_->binding(this);
    }
    Receipt invoke(Request request) noexcept {
        return ops_->invoke(this, transfer::move(request));
    }
    port::Owner<Dispatch> detach(Request request) noexcept {
        return ops_->detach(this, transfer::move(request));
    }
};
}
