#pragma once
#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "index_dispatch.hpp"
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
class ImageBinding final : public ReviewBindingOperation, public RefreshImage {
    // A dlopen pin is a loader credit, not an owned allocation. RTLD_NOLOAD
    // adds one credit to precisely the same image for every admitted operation.
    class ImagePin {
        void* image_;

      public:
        explicit ImagePin(std::string path, int flags) noexcept
            : image_(::dlopen(path.c_str(), flags)) {}
        ImagePin(ImagePin const&) = delete;
        ImagePin& operator=(ImagePin const&) = delete;
        ImagePin(ImagePin&& other) noexcept : image_(std::exchange(other.image_, nullptr)) {}
        ImagePin& operator=(ImagePin&&) = delete;
        ~ImagePin() noexcept {
            if (image_ && ::dlclose(image_))
                std::fputs("Memory image cleanup refused\n", stderr);
        }
        void* get() const noexcept {
            return image_;
        }
        explicit operator bool() const noexcept {
            return image_ != nullptr;
        }
    };
    ImagePin pin_;
    ReviewImageV1 api_;
    ReviewProviderSelection selection_;

  public:
    ImageBinding(ImagePin pin, ReviewImageV1 api, ReviewProviderSelection selection)
        : pin_(transfer::move(pin)), api_(api), selection_(transfer::move(selection)) {}
    ReviewBindingProof invoke() noexcept override {
        return api_.binding(std::exchange(selection_, {}));
    }
    static std::unique_ptr<ImageBinding> load(std::string path,
                                              ReviewProviderSelection selection) noexcept {
        persistence::Descriptor file(
            ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        struct stat initial{}, after{}, named{};
        if (!file.valid() || ::fstat(file.get(), &initial) || !S_ISREG(initial.st_mode))
            return {};
        ImagePin pin(path, RTLD_NOW | RTLD_LOCAL);
        if (!pin)
            return {};
        Dl_info loaded{};
        auto entry = interop::symbol<ReviewImageEntry>(pin.get(), "pal_review_image_v1", &loaded);
        std::error_code error;
        if (!entry || !loaded.dli_fname ||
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
    std::unique_ptr<RefreshImage> pin(std::string path) const noexcept override {
        return operation(transfer::move(path));
    }
    refresh::Receipt describe() const noexcept override {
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
    refresh::Receipt private_publish(RefreshBatch batch, RefreshVectors vectors,
                                     std::string error) noexcept {
        return api_.private_publish(selection_, transfer::move(batch), transfer::move(vectors),
                                    transfer::move(error));
    }
    bool private_search(std::string document, std::uint64_t count,
                        RefreshVectors vectors) noexcept {
        return api_.private_search(selection_, transfer::move(document), count,
                                   transfer::move(vectors));
    }
    refresh::Binding target() const {
        return {selection_.root, selection_.provider, selection_.generation};
    }
    RefreshPlan prepare(refresh::Request request) noexcept override {
        return api_.prepare(selection_, transfer::move(request));
    }
    refresh::Receipt apply(RefreshBatch batch, RefreshVectors vectors, std::string error,
                           bool swap) noexcept override {
        return api_.apply(std::exchange(selection_, {}), transfer::move(batch),
                          transfer::move(vectors), transfer::move(error), swap);
    }
    ReviewEmbeddingConfiguration settings() const override {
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
        // Never substitute a freshly installed generation for this mount.
        ImagePin pin(transfer::move(path), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
        if (!pin || pin.get() != pin_.get())
            return {};
        return storage::try_owner<ImageBinding>(transfer::move(pin), api_, selection_);
    }
};
class MountedBatch final : public ReviewProviderOperation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenizer_;

  public:
    MountedBatch(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
    memory::review_coordinator::FacetReply
    invoke(memory::review_coordinator::FacetRequest request) noexcept override {
        return image_->review(transfer::move(request), tokenizer_);
    }
};
class MountedMutation final : public memory::mutation::Operation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenizer_;

  public:
    MountedMutation(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
    memory::mutation::Reply invoke(memory::mutation::Request request) noexcept override {
        return image_->mutate(transfer::move(request), tokenizer_);
    }
};
class MountedRecall final : public memory::recall::Operation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenizer_;
    struct Resume final : ollama_query::Reply {
        std::unique_ptr<ImageBinding> image;
        ArchiveTokenizer tokenizer;
        memory::recall::Query query;
        std::unique_ptr<memory::recall::Reply> reply;
        std::string expected;
        Resume(std::unique_ptr<ImageBinding> owner, ArchiveTokenizer terms,
               memory::recall::Query request, std::unique_ptr<memory::recall::Reply> sink,
               std::string text)
            : image(transfer::move(owner)), tokenizer(transfer::move(terms)),
              query(transfer::move(request)), reply(transfer::move(sink)),
              expected(transfer::move(text)) {}
        void finish(VectorSnapshot value) noexcept override {
            auto result =
                image->search(std::exchange(query, {}), std::exchange(tokenizer, {}),
                              [input = std::exchange(expected, {}),
                               snapshot = transfer::move(value)](std::string actual) mutable {
                                  if (input != actual)
                                      return VectorSnapshot{};
                                  return std::exchange(snapshot, {});
                              });
            reply->finish(transfer::move(result));
        }
    };

  public:
    MountedRecall(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
    void start(uv_loop_s* loop, memory::recall::Query query,
               std::unique_ptr<memory::recall::Reply> reply) noexcept override {
        if (!query.mem_ref.empty())
            return reply->finish(image_->exact(transfer::move(query)));
        auto text = image_->embedding_input(query);
        if (!text)
            return reply->finish(
                {false, query.provider, {}, {}, "Memory embedding selection unavailable"});
        auto settings = image_->settings();
        auto resume =
            std::make_unique<Resume>(std::exchange(image_, {}), std::exchange(tokenizer_, {}),
                                     transfer::move(query), transfer::move(reply), *text);
        if (text->empty())
            return resume->finish({});
        ollama_query::start(loop, transfer::move(settings), *transfer::move(text),
                            transfer::move(resume));
    }
};
class MountedGeneration final : public memory::swap_facet::Operation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenize_;
    memory::swap_facet::Binding binding_;

  public:
    MountedGeneration(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenize,
                      memory::swap_facet::Binding binding)
        : image_(transfer::move(image)), tokenize_(transfer::move(tokenize)),
          binding_(transfer::move(binding)) {}
    memory::swap_facet::Binding binding() const noexcept override {
        return binding_;
    }
    memory::swap_facet::Reply invoke(memory::swap_facet::Request request) noexcept override {
        return image_->generation(binding_.source, transfer::move(request), tokenize_);
    }
};
class MountedReview final : public ReviewProviderFactory {
    std::string path_;
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenize_;

  public:
    bool enabled_;
    MountedReview(bool enabled, std::string path, std::unique_ptr<ImageBinding> image,
                  ArchiveTokenizer tokenize)
        : path_(transfer::move(path)), image_(transfer::move(image)),
          tokenize_(transfer::move(tokenize)), enabled_(enabled) {}
    std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override {
        return image_->operation(path_);
    }
    ArchiveTokenizer archive_tokenizer() noexcept override {
        return tokenize_;
    }
    std::unique_ptr<memory::mutation::Operation> make_mutation() noexcept override {
        if (image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedMutation>(transfer::move(pin), tokenize_);
    }
    std::unique_ptr<memory::recall::Operation> make_recall() noexcept override {
        auto image = image_->operation(path_);
        if (!image)
            return {};
        return storage::try_owner<MountedRecall>(transfer::move(image), tokenize_);
    }
    std::unique_ptr<ReviewProviderOperation> make() noexcept override {
        if (image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedBatch>(transfer::move(pin), tokenize_);
    }
    std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
        if (!enabled_ || image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedIndex>(image_->target(), transfer::move(pin));
    }
    std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
        if (!enabled_ || image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedIndex>(image_->target(), transfer::move(pin), path_);
    }
    std::unique_ptr<memory::swap_facet::Operation>
    make_swap_generation(memory::swap_facet::Source input) noexcept override {
        auto target = image_->target();
        if (!enabled_ || input.root != target.root || input.provider.empty() ||
            input.generation.empty() ||
            (!target.generation.empty() &&
             (input.provider != target.provider || input.generation != target.generation)))
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedGeneration>(
            transfer::move(pin), tokenize_,
            memory::swap_facet::Binding{transfer::move(input), target.provider});
    }
};

inline std::unique_ptr<ReviewProviderFactory>
mount(ReviewProviderSelection selection, bool index_refresh, ArchiveTokenizer tokenize) noexcept {
    auto located = native_bundle_directory();
    if (!tokenize || std::holds_alternative<BundleFailure>(located))
        return {};
    auto path =
        (fs::path(std::get<std::string>(transfer::move(located))) / "sqlite_vec_l3.so").string();
    auto image = ImageBinding::load(path, transfer::move(selection));
    if (!image) {
        std::fputs("Memory provider image unavailable or incompatible: sqlite_vec_l3.so\n", stderr);
        return {};
    }
    return std::make_unique<MountedReview>(index_refresh, transfer::move(path),
                                           transfer::move(image), transfer::move(tokenize));
}
}
