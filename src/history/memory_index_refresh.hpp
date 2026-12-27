#pragma once
#include "pal_native/transfer.hpp"
#include <utility>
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
struct Publication {
    virtual Receipt apply() noexcept = 0;
    virtual ~Publication() = default;
};
struct Reply {
    virtual void publish(std::unique_ptr<Publication> effect) noexcept {
        auto value = effect->apply();
        Receipt owned{value.code, std::exchange(value.provider, {}), std::exchange(value.state, {}),
                      std::exchange(value.diagnostic, {})};
        // Release the image effect before publishing its owned receipt.
        effect.reset();
        finish(transfer::move(owned));
    }
    virtual void finish(Receipt) noexcept = 0;
    virtual ~Reply() = default;
};
struct Dispatch {
    // Borrow the calling lane’s libuv handle for synchronous transport setup.
    // The lane joins its physical requests before retiring the loop.
    virtual void start(uv_loop_s*, std::unique_ptr<Reply>) noexcept = 0;
    virtual ~Dispatch() = default;
};
class Operation {
  public:
    virtual Binding binding() const noexcept = 0;
    virtual std::unique_ptr<Dispatch> detach(Request) noexcept {
        return {};
    }
    virtual Receipt invoke(Request) noexcept = 0;
    virtual ~Operation() = default;
};
}
