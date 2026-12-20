#pragma once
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
    struct Close {
        void operator()(void* handle) const noexcept {
            if (::dlclose(handle))
                std::fputs("Memory image cleanup refused\n", stderr);
        }
    };
    std::unique_ptr<void, Close> pin_;
    ReviewImageV1 api_;
    ReviewProviderSelection selection_;

  public:
    ImageBinding(std::unique_ptr<void, Close> pin, ReviewImageV1 api,
                 ReviewProviderSelection selection)
        : pin_(std::move(pin)), api_(api), selection_(std::move(selection)) {}
    ReviewBindingProof invoke() noexcept override {
        return api_.binding(std::move(selection_));
    }
    static std::unique_ptr<ImageBinding> load(std::string path,
                                              ReviewProviderSelection selection) noexcept {
        persistence::Descriptor file(
            ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        struct stat initial{}, after{}, named{};
        if (!file.valid() || ::fstat(file.get(), &initial) || !S_ISREG(initial.st_mode))
            return {};
        std::unique_ptr<void, Close> pin(::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL));
        if (!pin)
            return {};
        auto entry = reinterpret_cast<ReviewImageEntry>(::dlsym(pin.get(), "pal_review_image_v1"));
        Dl_info loaded{};
        std::error_code error;
        if (!entry || !::dladdr(reinterpret_cast<void const*>(entry), &loaded) ||
            !loaded.dli_fname || fs::canonical(loaded.dli_fname, error) != fs::path(path) ||
            error || ::fstat(file.get(), &after) || ::lstat(path.c_str(), &named) ||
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
        return std::unique_ptr<ImageBinding>(
            new (std::nothrow) ImageBinding(std::move(pin), *api, std::move(selection)));
    }
    std::optional<std::string> embedding_input(memory::recall::Query query) const noexcept {
        return api_.embedding_input(selection_, std::move(query));
    }
    std::unique_ptr<RefreshImage> pin(std::string path) const noexcept override {
        return operation(std::move(path));
    }
    refresh::Receipt describe() const noexcept override {
        return api_.describe(selection_);
    }
    memory::mutation::Reply mutate(memory::mutation::Request request,
                                   ArchiveTokenizer tokenizer) noexcept {
        return api_.mutate(selection_, std::move(request), std::move(tokenizer));
    }
    memory::review_coordinator::FacetReply review(memory::review_coordinator::FacetRequest request,
                                                  ArchiveTokenizer tokenizer) noexcept {
        return api_.review(selection_, std::move(request), std::move(tokenizer));
    }
    memory::swap_facet::Reply generation(memory::swap_facet::Source source,
                                         memory::swap_facet::Request request,
                                         ArchiveTokenizer tokenize) noexcept {
        return api_.generation(selection_, std::move(source), std::move(request),
                               std::move(tokenize));
    }
    std::optional<std::string> private_identity() noexcept {
        return api_.private_identity(selection_);
    }
    bool private_prepare(bool rebuild, ArchiveTokenizer tokenize) noexcept {
        return api_.private_prepare(selection_, rebuild, std::move(tokenize));
    }
    CandidateReceipt private_check(CandidateAudit input) noexcept {
        return api_.private_check(selection_, std::move(input));
    }
    MergeReceipt private_merge(std::vector<ReviewedMerge> rows,
                               ArchiveTokenizer tokenize) noexcept {
        return api_.private_merge(selection_, std::move(rows), std::move(tokenize));
    }
    std::optional<RefreshBatch> private_pending(std::uint32_t limit) noexcept {
        return api_.private_pending(selection_, limit);
    }
    std::optional<RefreshBatch> private_collect(std::uint32_t limit) noexcept {
        return api_.private_collect(selection_, limit);
    }
    refresh::Receipt private_publish(RefreshBatch batch, RefreshVectors vectors,
                                     std::string error) noexcept {
        return api_.private_publish(selection_, std::move(batch), std::move(vectors),
                                    std::move(error));
    }
    bool private_search(std::string document, std::uint64_t count,
                        RefreshVectors vectors) noexcept {
        return api_.private_search(selection_, std::move(document), count, std::move(vectors));
    }
    refresh::Binding target() const {
        return {selection_.root, selection_.provider, selection_.generation};
    }
    RefreshPlan prepare(refresh::Request request) noexcept override {
        return api_.prepare(selection_, std::move(request));
    }
    refresh::Receipt apply(RefreshBatch batch, RefreshVectors vectors, std::string error,
                           bool swap) noexcept override {
        return api_.apply(std::move(selection_), std::move(batch), std::move(vectors),
                          std::move(error), swap);
    }
    ReviewEmbeddingConfiguration settings() const override {
        return selection_.embedding;
    }
    memory::recall::FacetReply search(memory::recall::Query query, ArchiveTokenizer tokenizer,
                                      VectorProbe probe) noexcept {
        return api_.search(std::move(selection_), std::move(query), std::move(tokenizer),
                           std::move(probe));
    }
    memory::recall::FacetReply exact(memory::recall::Query query) noexcept {
        return api_.exact(std::move(selection_), std::move(query));
    }
    std::unique_ptr<ImageBinding> operation(std::string path) const noexcept {
        // Never substitute a freshly installed generation for this mount.
        std::unique_ptr<void, Close> pin(
            ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD));
        if (!pin || pin.get() != pin_.get())
            return {};
        return std::unique_ptr<ImageBinding>(new (std::nothrow)
                                                 ImageBinding(std::move(pin), api_, selection_));
    }
};
class MountedBatch final : public ReviewProviderOperation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenizer_;

  public:
    MountedBatch(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
    memory::review_coordinator::FacetReply
    invoke(memory::review_coordinator::FacetRequest request) noexcept override {
        return image_->review(std::move(request), tokenizer_);
    }
};
class MountedMutation final : public memory::mutation::Operation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenizer_;

  public:
    MountedMutation(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
    memory::mutation::Reply invoke(memory::mutation::Request request) noexcept override {
        return image_->mutate(std::move(request), tokenizer_);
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
        void finish(VectorSnapshot value) noexcept override {
            auto result = image->search(std::move(query), std::move(tokenizer),
                                        [input = std::move(expected),
                                         snapshot = std::move(value)](std::string actual) mutable {
                                            if (input != actual)
                                                return VectorSnapshot{};
                                            return std::move(snapshot);
                                        });
            reply->finish(std::move(result));
        }
    };

  public:
    MountedRecall(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer)
        : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
    void start(uv_loop_s& loop, memory::recall::Query query,
               std::unique_ptr<memory::recall::Reply> reply) noexcept override {
        if (!query.mem_ref.empty())
            return reply->finish(image_->exact(std::move(query)));
        auto text = image_->embedding_input(query);
        if (!text)
            return reply->finish(
                {false, query.provider, {}, {}, "Memory embedding selection unavailable"});
        auto resume = std::make_unique<Resume>();
        resume->image = std::move(image_);
        resume->tokenizer = std::move(tokenizer_);
        resume->query = std::move(query);
        resume->reply = std::move(reply);
        if (text->empty())
            return resume->finish({});
        resume->expected = *text;
        auto settings = resume->image->settings();
        ollama_query::start(loop, std::move(settings), std::move(*text), std::move(resume));
    }
};
class MountedGeneration final : public memory::swap_facet::Operation {
    std::unique_ptr<ImageBinding> image_;
    ArchiveTokenizer tokenize_;
    memory::swap_facet::Binding binding_;

  public:
    MountedGeneration(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenize,
                      memory::swap_facet::Binding binding)
        : image_(std::move(image)), tokenize_(std::move(tokenize)), binding_(std::move(binding)) {}
    memory::swap_facet::Binding binding() const noexcept override {
        return binding_;
    }
    memory::swap_facet::Reply invoke(memory::swap_facet::Request request) noexcept override {
        return image_->generation(binding_.source, std::move(request), tokenize_);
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
        : path_(std::move(path)), image_(std::move(image)), tokenize_(std::move(tokenize)),
          enabled_(enabled) {}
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
        return std::make_unique<MountedMutation>(std::move(pin), tokenize_);
    }
    std::unique_ptr<memory::recall::Operation> make_recall() noexcept override {
        auto image = image_->operation(path_);
        if (!image)
            return {};
        return std::unique_ptr<memory::recall::Operation>(
            new (std::nothrow) MountedRecall(std::move(image), tokenize_));
    }
    std::unique_ptr<ReviewProviderOperation> make() noexcept override {
        if (image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedBatch>(std::move(pin), tokenize_);
    }
    std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
        if (!enabled_ || image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedIndex>(image_->target(), std::move(pin));
    }
    std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
        if (!enabled_ || image_->target().generation.empty())
            return {};
        auto pin = image_->operation(path_);
        if (!pin)
            return {};
        return std::make_unique<MountedIndex>(image_->target(), std::move(pin), path_);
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
            std::move(pin), tokenize_,
            memory::swap_facet::Binding{std::move(input), target.provider});
    }
};

inline std::unique_ptr<ReviewProviderFactory>
mount(ReviewProviderSelection selection, bool index_refresh, ArchiveTokenizer tokenize) noexcept {
    auto located = native_bundle_directory();
    if (!tokenize || std::holds_alternative<BundleFailure>(located))
        return {};
    auto path = (fs::path(std::get<std::string>(std::move(located))) / "sqlite_vec_l3.so").string();
    auto image = ImageBinding::load(path, std::move(selection));
    if (!image) {
        std::fputs("Memory provider image unavailable or incompatible: sqlite_vec_l3.so\n", stderr);
        return {};
    }
    return std::make_unique<MountedReview>(index_refresh, std::move(path), std::move(image),
                                           std::move(tokenize));
}
}
