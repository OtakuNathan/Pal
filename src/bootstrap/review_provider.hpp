#pragma once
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
class ReviewBindingOperation {
  public:
    virtual ReviewBindingProof invoke() noexcept = 0;
    virtual ~ReviewBindingOperation() = default;
};
// Read-only observation of the original producer, not a provider mutation.
struct ReviewSourceReceipt {
    memory::review_coordinator::FacetCode code;
    std::string diagnostic;
};
class ReviewSourceOperation {
  public:
    virtual ReviewSourceReceipt invoke(std::string source_json) noexcept = 0;
    virtual ~ReviewSourceOperation() = default;
};
class ReviewProviderOperation {
  public:
    virtual memory::review_coordinator::FacetReply
        invoke(memory::review_coordinator::FacetRequest) noexcept = 0;
    virtual ~ReviewProviderOperation() = default;
};
using ArchiveTokenizer = std::function<std::string(std::string)>;
class ReviewProviderFactory {
  public:
    virtual ArchiveTokenizer archive_tokenizer() noexcept {
        return {};
    }
    virtual std::unique_ptr<memory::mutation::Operation> make_mutation() noexcept {
        return {};
    }
    virtual std::unique_ptr<memory::recall::Operation> make_recall() noexcept {
        return {};
    }
    virtual std::unique_ptr<ReviewBindingOperation> make_binding() noexcept = 0;
    virtual std::unique_ptr<ReviewProviderOperation> make() noexcept = 0;
    virtual std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept {
        return {};
    }
    virtual std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept {
        return {};
    }
    virtual std::unique_ptr<memory::swap_facet::Operation>
    make_swap_generation(memory::swap_facet::Source) noexcept {
        return {};
    }
    virtual ~ReviewProviderFactory() = default;
};
}
