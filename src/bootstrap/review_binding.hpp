#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/interop/posix/loader/credit.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "review_image.hpp"
#include "bundle_deployment.hpp"
#include "../persistence/io.hpp"
#include <filesystem>
#include <dlfcn.h>
namespace pal::native_v1::bootstrap::mounted_review {
namespace fs = std::filesystem;
inline bool same_image(struct stat before, struct stat after) noexcept {
    if (before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mode != after.st_mode)
        return false;
#ifdef __APPLE__
    return before.st_mtimespec.tv_sec == after.st_mtimespec.tv_sec &&
           before.st_mtimespec.tv_nsec == after.st_mtimespec.tv_nsec &&
           before.st_ctimespec.tv_sec == after.st_ctimespec.tv_sec &&
           before.st_ctimespec.tv_nsec == after.st_ctimespec.tv_nsec;
#else
    return before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
           before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
           before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
           before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
#endif
}
// A factory pins its image until retirement. An admitted operation takes
// its own loader pin and may finish after the factory has been detached.
class ImageBinding final {
    // A dlopen pin is a loader credit, not an owned allocation. RTLD_NOLOAD
    // adds one credit to precisely the same image for every admitted operation.
    using ImagePin = interop::Library;
    ImagePin pin_;
    ReviewImageV1 api_;
    ReviewProviderSelection selection_;

  public:
    ImageBinding(ImagePin pin, ReviewImageV1 api, ReviewProviderSelection selection)
        : pin_(transfer::move(pin)), api_(api), selection_(transfer::move(selection)) {}
    ReviewBindingProof invoke() noexcept {
        return api_.binding(std::exchange(selection_, {}));
    }
    static std::unique_ptr<ImageBinding> load(std::string path,
                                              ReviewProviderSelection selection) noexcept {
        persistence::Descriptor file(::pal::native_v1::posix::open_file(
            path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        struct stat initial{}, after{}, named{};
        if (!file.valid() || ::fstat(file.get(), &initial) || !S_ISREG(initial.st_mode))
            return {};
        ImagePin pin;
        if (!pin.open(path.c_str(), RTLD_NOW | RTLD_LOCAL))
            return {};
        Dl_info loaded{};
        auto entry = pin.entry<ReviewImageEntry>("pal_review_image_v1");
        std::error_code error;
        if (!entry || !interop::image_location(entry, &loaded) || !loaded.dli_fname ||
            fs::canonical(loaded.dli_fname, error) != fs::path(path) || error ||
            ::fstat(file.get(), &after) || ::lstat(path.c_str(), &named) ||
            !same_image(initial, after) || !same_image(initial, named) || file.close())
            return {};
        auto* api = entry();
        if (!api || api->size != sizeof(ReviewImageV1) || !api->private_identity ||
            !api->private_prepare || !api->private_check || !api->private_merge ||
            !api->private_pending || !api->private_collect || !api->private_publish ||
            !api->private_search || !api->generation || !api->review || !api->mutate ||
            !api->binding || !api->exact || !api->search || !api->describe || !api->prepare ||
            !api->apply || !api->embedding_input)
            return {};
        return storage::try_owner<ImageBinding>(transfer::move(pin), *api,
                                                transfer::move(selection));
    }
    std::optional<std::string> embedding_input(memory::recall::Query query) const noexcept {
        return api_.embedding_input(selection_, transfer::move(query));
    }
    memory::index_refresh::Receipt describe() const noexcept {
        return api_.describe(selection_);
    }
    memory::mutation::Reply mutate(memory::mutation::Request request,
                                   ArchiveTokenizer tokenizer) noexcept {
        return api_.mutate(selection_, transfer::move(request), transfer::move(tokenizer));
    }
    memory::review_coordinator::FacetReply review(memory::review_coordinator::FacetRequest request,
                                                  ArchiveTokenizer tokenizer) noexcept {
        return api_.review(selection_, transfer::move(request), transfer::move(tokenizer));
    }
    memory::swap_facet::Reply generation(memory::swap_facet::Source source,
                                         memory::swap_facet::Request request,
                                         ArchiveTokenizer tokenize) noexcept {
        return api_.generation(selection_, transfer::move(source), transfer::move(request),
                               transfer::move(tokenize));
    }
    std::optional<std::string> private_identity() noexcept {
        return api_.private_identity(selection_);
    }
    bool private_prepare(bool rebuild, ArchiveTokenizer tokenize) noexcept {
        return api_.private_prepare(selection_, rebuild, transfer::move(tokenize));
    }
    CandidateReceipt private_check(CandidateAudit input) noexcept {
        return api_.private_check(selection_, transfer::move(input));
    }
    MergeReceipt private_merge(std::vector<ReviewedMerge> rows,
                               ArchiveTokenizer tokenize) noexcept {
        return api_.private_merge(selection_, transfer::move(rows), transfer::move(tokenize));
    }
    std::optional<RefreshBatch> private_pending(std::uint32_t limit) noexcept {
        return api_.private_pending(selection_, limit);
    }
    std::optional<RefreshBatch> private_collect(std::uint32_t limit) noexcept {
        return api_.private_collect(selection_, limit);
    }
    memory::index_refresh::Receipt private_publish(RefreshBatch batch, RefreshVectors vectors,
                                                   std::string error) noexcept {
        return api_.private_publish(selection_, transfer::move(batch), transfer::move(vectors),
                                    transfer::move(error));
    }
    bool private_search(std::string document, std::uint64_t count,
                        RefreshVectors vectors) noexcept {
        return api_.private_search(selection_, transfer::move(document), count,
                                   transfer::move(vectors));
    }
    memory::index_refresh::Binding target() const {
        return {selection_.root, selection_.provider, selection_.generation};
    }
    RefreshPlan prepare(memory::index_refresh::Request request) noexcept {
        return api_.prepare(selection_, transfer::move(request));
    }
    memory::index_refresh::Receipt apply(RefreshBatch batch, RefreshVectors vectors,
                                         std::string error, bool swap) noexcept {
        return api_.apply(std::exchange(selection_, {}), transfer::move(batch),
                          transfer::move(vectors), transfer::move(error), swap);
    }
    ReviewEmbeddingConfiguration settings() const {
        return selection_.embedding;
    }
    memory::recall::FacetReply search(memory::recall::Query query, ArchiveTokenizer tokenizer,
                                      VectorProbe probe) noexcept {
        return api_.search(std::exchange(selection_, {}), transfer::move(query),
                           transfer::move(tokenizer), transfer::move(probe));
    }
    memory::recall::FacetReply exact(memory::recall::Query query) noexcept {
        return api_.exact(std::exchange(selection_, {}), transfer::move(query));
    }
    std::unique_ptr<ImageBinding> operation(std::string path) const noexcept {
        auto pin = retain(transfer::move(path));
        if (!pin)
            return {};
        return storage::try_owner<ImageBinding>(transfer::move(pin), api_, selection_);
    }
    port::Owner<ReviewBindingOperation> binding(std::string path) const noexcept {
        auto pin = retain(transfer::move(path));
        if (!pin)
            return {};
        return port::create<ReviewBindingOperation, ImageBinding>(transfer::move(pin), api_,
                                                                  selection_);
    }

  private:
    ImagePin retain(std::string path) const noexcept {
        // Never substitute a freshly installed generation for this mount.
        ImagePin pin;
        if (!pin.open(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD) || !pin.same_image(&pin_))
            return {};
        return pin;
    }
};
}
