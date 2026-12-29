#pragma once
#include "../include/pal_native/command_port.hpp"
#include "../history/memory_mutation_facet.hpp"
#include "../history/memory_recall_facet.hpp"
#include "../history/review_facet.hpp"
#include "../history/memory_index_refresh.hpp"
#include "../history/memory_swap_facet.hpp"
#include <memory>
#include <functional>

namespace pal::native_v1::bootstrap {
// The provider plugin owns these physical repository effects. The
// Resident transfers an operation object into its FF storage worker;
// no interpreter object, repository or mutable borrow crosses threads.
struct ReviewEmbeddingConfiguration {
    std::string model, revision, processing, keep_alive, local_url;
    std::vector<std::string> remote_urls;
    double local_timeout, remote_timeout, cooldown;
};
struct ReviewProviderRegistration {
    std::string provider, module;
    bool index_refresh = false;
    // Installed declaration identity, not a physical mount ticket.
    std::string plugin{}, version{};
    bool matches(ReviewProviderRegistration const* other) const noexcept {
        return provider == other->provider && module == other->module &&
               index_refresh == other->index_refresh && plugin == other->plugin &&
               version == other->version;
    }
};
struct ReviewProviderSelection {
    std::string root, provider, generation;
    ReviewEmbeddingConfiguration embedding;
};
enum class ReviewBindingCode { complete, refused, unconfirmed };
struct ReviewBindingProof {
    ReviewBindingCode code = ReviewBindingCode::unconfirmed;
    std::string provider, generation, repository_generation;
    bool ready = false;
    std::string diagnostic;
};
using ReviewBindingOperation = port::Command<ReviewBindingProof>;
// Read-only observation of the original producer, not a provider mutation.
struct ReviewSourceReceipt {
    memory::review_coordinator::FacetCode code;
    std::string diagnostic;
};
using ReviewSourceOperation = port::Command<ReviewSourceReceipt, std::string>;
using ReviewProviderOperation =
    port::Command<memory::review_coordinator::FacetReply, memory::review_coordinator::FacetRequest>;
using ArchiveTokenizer = std::function<std::string(std::string)>;
class ReviewProviderFactory {
    using Self = ReviewProviderFactory;
    struct Operations {
        ArchiveTokenizer (*archive_tokenizer)(Self*) noexcept;
        port::Owner<memory::mutation::Operation> (*make_mutation)(Self*) noexcept;
        port::Owner<memory::recall::Operation> (*make_recall)(Self*) noexcept;
        port::Owner<ReviewBindingOperation> (*make_binding)(Self*) noexcept;
        port::Owner<ReviewProviderOperation> (*make)(Self*) noexcept;
        port::Owner<memory::index_refresh::Operation> (*make_refresh)(Self*) noexcept;
        port::Owner<memory::index_refresh::Operation> (*make_swap_index)(Self*) noexcept;
        port::Owner<memory::swap_facet::Operation> (*make_swap_generation)(
            Self*, memory::swap_facet::Source) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Self>;
    explicit ReviewProviderFactory(Operations const* ops) noexcept : ops_(ops) {}
    ~ReviewProviderFactory() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.archive_tokenizer = Box::template method<&Impl::archive_tokenizer>(),
                .make_mutation = Box::template method<&Impl::make_mutation>(),
                .make_recall = Box::template method<&Impl::make_recall>(),
                .make_binding = Box::template method<&Impl::make_binding>(),
                .make = Box::template method<&Impl::make>(),
                .make_refresh = Box::template method<&Impl::make_refresh>(),
                .make_swap_index = Box::template method<&Impl::make_swap_index>(),
                .make_swap_generation = Box::template method<&Impl::make_swap_generation>(),
                .destroy = Box::destroy};
    }

  public:
    ReviewProviderFactory(ReviewProviderFactory const&) = delete;
    ReviewProviderFactory& operator=(ReviewProviderFactory const&) = delete;
    ArchiveTokenizer archive_tokenizer() noexcept {
        return ops_->archive_tokenizer(this);
    }
    port::Owner<memory::mutation::Operation> make_mutation() noexcept {
        return ops_->make_mutation(this);
    }
    port::Owner<memory::recall::Operation> make_recall() noexcept {
        return ops_->make_recall(this);
    }
    port::Owner<ReviewBindingOperation> make_binding() noexcept {
        return ops_->make_binding(this);
    }
    port::Owner<ReviewProviderOperation> make() noexcept {
        return ops_->make(this);
    }
    port::Owner<memory::index_refresh::Operation> make_refresh() noexcept {
        return ops_->make_refresh(this);
    }
    port::Owner<memory::index_refresh::Operation> make_swap_index() noexcept {
        return ops_->make_swap_index(this);
    }
    port::Owner<memory::swap_facet::Operation>
    make_swap_generation(memory::swap_facet::Source source) noexcept {
        return ops_->make_swap_generation(this, transfer::move(source));
    }
};
}
