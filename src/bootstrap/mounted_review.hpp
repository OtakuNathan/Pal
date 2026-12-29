#pragma once
#include "index_dispatch.hpp"
namespace pal::native_v1::bootstrap::mounted_review {
class MountedBatch final : public ReviewProviderOperation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenizer_;

public:
  MountedBatch(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
  memory::review_coordinator::FacetReply invoke(memory::review_coordinator::FacetRequest request) noexcept override {
    return image_->review(transfer::move(request), tokenizer_);
  }
};
class MountedMutation final : public memory::mutation::Operation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenizer_;

public:
  MountedMutation(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
  memory::mutation::Reply invoke(memory::mutation::Request request) noexcept override { return image_->mutate(transfer::move(request), tokenizer_); }
};
class MountedRecall final : public memory::recall::Operation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenizer_;
  struct Resume final {
    std::unique_ptr<ImageBinding> image;
    ArchiveTokenizer tokenizer;
    memory::recall::Query query;
    std::unique_ptr<memory::recall::Reply> reply;
    std::string expected;
    Resume(std::unique_ptr<ImageBinding> owner, ArchiveTokenizer terms, memory::recall::Query request, std::unique_ptr<memory::recall::Reply> sink,
           std::string text)
        : image(transfer::move(owner)), tokenizer(transfer::move(terms)), query(transfer::move(request)), reply(transfer::move(sink)),
          expected(transfer::move(text)) {}
    struct VectorProbeResult {
      std::string expected;
      VectorSnapshot snapshot;
      VectorSnapshot operator()(std::string actual) {
        if(expected != actual) return {};
        return std::exchange(snapshot, {});
      }
    };
    void finish(VectorSnapshot value) noexcept {
      auto result =
          image->search(std::exchange(query, {}), std::exchange(tokenizer, {}), VectorProbeResult{std::exchange(expected, {}), transfer::move(value)});
      reply->finish(transfer::move(result));
    }
  };

public:
  MountedRecall(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(transfer::move(image)), tokenizer_(transfer::move(tokenizer)) {}
  void start(uv_loop_s* loop, memory::recall::Query query, std::unique_ptr<memory::recall::Reply> reply) noexcept override {
    if(!query.mem_ref.empty()) return reply->finish(image_->exact(transfer::move(query)));
    auto text = image_->embedding_input(query);
    if(!text) return reply->finish({false, query.provider, {}, {}, "Memory embedding selection unavailable"});
    auto settings = image_->settings();
    auto resume =
        port::make<ollama_query::Reply, Resume>(std::exchange(image_, {}), std::exchange(tokenizer_, {}), transfer::move(query), transfer::move(reply), *text);
    if(text->empty()) return resume->finish({});
    ollama_query::start(loop, transfer::move(settings), *transfer::move(text), transfer::move(resume));
  }
};
class MountedGeneration final : public memory::swap_facet::Operation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenize_;
  memory::swap_facet::Binding binding_;

public:
  MountedGeneration(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenize, memory::swap_facet::Binding binding)
      : image_(transfer::move(image)), tokenize_(transfer::move(tokenize)), binding_(transfer::move(binding)) {}
  memory::swap_facet::Binding binding() const noexcept override { return binding_; }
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
  MountedReview(bool enabled, std::string path, std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenize)
      : path_(transfer::move(path)), image_(transfer::move(image)), tokenize_(transfer::move(tokenize)), enabled_(enabled) {}
  std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override { return image_->operation(path_); }
  ArchiveTokenizer archive_tokenizer() noexcept override { return tokenize_; }
  std::unique_ptr<memory::mutation::Operation> make_mutation() noexcept override {
    if(image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedMutation>(transfer::move(pin), tokenize_);
  }
  std::unique_ptr<memory::recall::Operation> make_recall() noexcept override {
    auto image = image_->operation(path_);
    if(!image) return {};
    return storage::try_owner<MountedRecall>(transfer::move(image), tokenize_);
  }
  std::unique_ptr<ReviewProviderOperation> make() noexcept override {
    if(image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedBatch>(transfer::move(pin), tokenize_);
  }
  std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
    if(!enabled_ || image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedIndex>(image_->target(), transfer::move(pin));
  }
  std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
    if(!enabled_ || image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedIndex>(image_->target(), transfer::move(pin), path_);
  }
  std::unique_ptr<memory::swap_facet::Operation> make_swap_generation(memory::swap_facet::Source input) noexcept override {
    auto target = image_->target();
    if(!enabled_ || input.root != target.root || input.provider.empty() || input.generation.empty() ||
       (!target.generation.empty() && (input.provider != target.provider || input.generation != target.generation)))
      return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedGeneration>(transfer::move(pin), tokenize_, memory::swap_facet::Binding{transfer::move(input), target.provider});
  }
};

inline std::unique_ptr<ReviewProviderFactory> mount(ReviewProviderSelection selection, bool index_refresh, ArchiveTokenizer tokenize) noexcept {
  auto located = native_bundle_directory();
  if(!tokenize || std::holds_alternative<BundleFailure>(located)) return {};
  auto path = (fs::path(std::get<std::string>(transfer::move(located))) / "sqlite_vec_l3.so").string();
  auto image = ImageBinding::load(path, transfer::move(selection));
  if(!image) {
    std::fputs("Memory provider image unavailable or incompatible: sqlite_vec_l3.so\n", stderr);
    return {};
  }
  return std::make_unique<MountedReview>(index_refresh, transfer::move(path), transfer::move(image), transfer::move(tokenize));
}
}
