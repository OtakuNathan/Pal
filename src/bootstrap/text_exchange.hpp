#pragma once
#include "pal_native/port.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dialogue_effects.hpp"

namespace pal::native_v1::bootstrap {
// No resident authority comes from the plugin. A malformed body still has
// a return address so the caller can be told it was never submitted.
struct PluginTextRequest {
    TextOperation operation;
    std::string endpoint, scope, purpose, system, user;
    std::uint64_t output;
    std::optional<ir::Thinking> effort;
    std::uint32_t timeout_ms;
};
struct PluginTextRead {
    std::string ticket;
    std::optional<PluginTextRequest> request{};
};
class PluginTextPort {
    using Self = PluginTextPort;
    struct Operations {
        PluginTextRead (*take)(Self*) noexcept;
        bool (*settle)(Self*, std::string, TextRunResult) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Self>;
    explicit PluginTextPort(Operations const* ops) noexcept : ops_(ops) {}
    ~PluginTextPort() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.take = Box::template method<&Impl::take>(),
                .settle = Box::template method<&Impl::settle>(),
                .destroy = Box::destroy};
    }

  public:
    PluginTextPort(PluginTextPort const&) = delete;
    PluginTextPort& operator=(PluginTextPort const&) = delete;
    PluginTextRead take() noexcept {
        return ops_->take(this);
    }
    bool settle(std::string ticket, TextRunResult result) noexcept {
        return ops_->settle(this, transfer::move(ticket), transfer::move(result));
    }
};
struct PluginTextGrant {
    std::string scope, purpose;
    model::replay::CatalogBinding binding;
};
using PluginTextWork = std::pair<IsolatedText, TextOperation>;
inline std::optional<PluginTextWork> bind_plugin_text(PluginTextRead read, PluginTextGrant grant) {
    if (read.ticket.empty() || !read.request)
        return {};
    auto input = std::exchange(read.request, {}).value();
    if (input.endpoint != grant.binding.endpoint || input.scope != grant.scope ||
        input.purpose.empty() || input.purpose != grant.purpose)
        return {};
    return PluginTextWork{IsolatedText{transfer::move(read).ticket, std::exchange(input.scope, {}),
                                       std::exchange(input.system, {}),
                                       std::exchange(input.user, {}), transfer::move(grant).binding,
                                       input.output, input.effort, input.timeout_ms},
                          input.operation};
}
// The caller holds the facet generation and dialogue owner through Done.
// The facet closes its writer after its last settled operation. The duplicate
// read descriptor prevents reuse of an fd still being watched by libuv.
enum class TextExchangeCode { joined, watch, take, settle, worker };
struct TextExchangeJoin {
    TextExchangeCode code;
    int system{};
    int cleanup{}, disconnect{};
    std::uint64_t settled{};
    std::string outstanding{};
};
using TextExchangeDone = std::function<void(TextExchangeJoin)>;
[[nodiscard]] int attach_text_exchange(uv_loop_s* loop, int descriptor,
                                       port::Owner<PluginTextPort> port,
                                       lease::access::exclusive_access<DialogueTextEffects> effects,
                                       std::vector<PluginTextGrant> grants,
                                       TextExchangeDone done) noexcept;
}
