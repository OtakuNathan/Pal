#include "index_dispatch.hpp"
#include "ollama_query.hpp"
#include "review_image.hpp"
#include "text_exchange.hpp"
#include "physical_language_loader.hpp"
#include "bundle_deployment.hpp"
#include "../persistence/io.hpp"
#include "pal_native/json_tokens.hpp"
#include <filesystem>
#include <dlfcn.h>
#include <cstdio>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native language image loader must use explicit outcomes
#endif
#ifndef PAL_NATIVE_PHYSICAL_LANGUAGE_FILENAME
#error The physical language image must be bound to the actual bundle target
#endif

namespace pal::native_v1::bootstrap {
namespace {
namespace fs = std::filesystem;
using Json = ir::Json;
constexpr std::size_t max_descriptor = 1024 * 1024, max_count = 64;
struct Registry {
  LanguageRuntimeOptions runtime;
  std::vector<PythonProviderRegistration> providers;
  std::vector<ReviewProviderRegistration> reviews;
};
std::optional<std::string> read_descriptor(std::string path) noexcept {
  persistence::Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
  struct stat info{};
  if(!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > max_descriptor)
    return {};
  std::string value;
  value.reserve(static_cast<std::size_t>(info.st_size));
  char buffer[4096];
  for(;;) {
    auto count = ::read(file.get(), buffer, sizeof(buffer));
    if(count < 0 && errno == EINTR) continue;
    if(count < 0 || static_cast<std::size_t>(count) > max_descriptor - value.size()) return {};
    if(!count) break;
    value.append(buffer, static_cast<std::size_t>(count));
  }
  if(file.close()) return {};
  return value;
}
std::optional<std::string> field(Json const& value, std::string_view key) {
  auto found = value.find(std::string(key));
  if(found == value.end() || !found->is_string()) return {};
  auto result = found->get<std::string>();
  if(result.empty() || result.size() > 4096 || result.find('\0') != result.npos) return {};
  return result;
}
bool module_name(std::string_view value) noexcept {
  bool first = true;
  for(unsigned char ch : value) {
    if(ch == '.') {
      if(first) return false;
      first = true;
      continue;
    }
    const bool letter = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
    if(!letter && (first || ch < '0' || ch > '9')) return false;
    first = false;
  }
  return !first;
}
std::optional<std::vector<std::string>> strings(Json const& value, std::string_view key, bool empty_allowed) {
  auto found = value.find(std::string(key));
  if(found == value.end() || !found->is_array() || found->size() > max_count || (!empty_allowed && found->empty())) return {};
  std::vector<std::string> result;
  for(auto const& entry : *found) {
    if(!entry.is_string()) return {};
    auto text = entry.get<std::string>();
    if(text.empty() || text.size() > 4096 || text.find('\0') != text.npos) return {};
    result.push_back(std::move(text));
  }
  return result;
}
bool validate_runtime_options(LanguageRuntimeOptions& options) {
  std::error_code error;
  if(options.python_executable.empty() || options.python_executable.size() > 4096 || options.python_executable.find('\0') != options.python_executable.npos ||
     !fs::path(options.python_executable).is_absolute() || !fs::is_regular_file(options.python_executable, error) || error ||
     options.search_paths.size() > max_count)
    return false;
  // Preserve venv interpreter spelling while canonicalizing import roots.
  for(auto& path : options.search_paths) {
    if(path.empty() || path.size() > 4096 || path.find('\0') != path.npos || !fs::path(path).is_absolute()) return false;
    auto canonical = fs::canonical(path, error);
    if(error || !fs::is_directory(canonical, error) || error) return false;
    path = canonical.string();
  }
  return true;
}
std::optional<Registry> parse_registry(std::string text) {
  if(!std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(text))) return {};
  auto parsed = ir::parse_json(text);
  auto* value = std::get_if<Json>(&parsed);
  if(!value || !value->is_object()) return {};
  auto schema = value->find("schema");
  if(schema == value->end() || !schema->is_number_integer() || (*schema != 1 && *schema != 2 && *schema != 3)) return {};
  bool review_registry = *schema != 1;
  if(value->size() != (review_registry ? 5 : 4)) return {};
  auto executable = field(*value, "python_executable");
  auto paths = strings(*value, "search_paths", true);
  auto providers = value->find("providers");
  if(!executable || !paths || providers == value->end() || !providers->is_array() || (!review_registry && providers->empty()) || providers->size() > max_count)
    return {};
  Registry result{{std::move(*executable), std::move(*paths)}, {}};
  if(!validate_runtime_options(result.runtime)) return {};
  for(auto const& provider : *providers) {
    if(!provider.is_object() || provider.size() != 4) return {};
    auto id = field(provider, "provider"), version = field(provider, "version"), module = field(provider, "module");
    auto kinds = strings(provider, "kinds", false);
    if(!id || !version || !module || !kinds || !module_name(*module)) return {};
    result.providers.push_back({std::move(*id), std::move(*version), std::move(*module), std::move(*kinds)});
  }
  auto add_review = [&](Json const& review) {
    if(!review.is_object() || (review.size() != 2 && review.size() != 3)) return false;
    auto id = field(review, "provider"), module = field(review, "module");
    if(!id || !module || !module_name(*module)) return false;
    auto refresh = review.find("index_refresh");
    if((review.size() == 3 && refresh == review.end()) || (refresh != review.end() && !refresh->is_boolean())) return false;
    result.reviews.push_back({std::move(*id), std::move(*module), refresh != review.end() && refresh->get<bool>()});
    return true;
  };
  if(*schema == 2) {
    auto review = value->find("review_provider");
    if(review == value->end() || !add_review(*review)) return {};
  } else if(*schema == 3) {
    auto reviews = value->find("review_providers");
    if(reviews == value->end() || !reviews->is_array() || reviews->empty() || reviews->size() > max_count) return {};
    for(auto const& review : *reviews)
      if(!add_review(review)) return {};
  }
  return result;
}
bool same_image(struct stat before, struct stat after) noexcept {
  if(before.st_dev != after.st_dev || before.st_ino != after.st_ino || before.st_size != after.st_size || before.st_mode != after.st_mode) return false;
#ifdef __APPLE__
  return before.st_mtimespec.tv_sec == after.st_mtimespec.tv_sec && before.st_mtimespec.tv_nsec == after.st_mtimespec.tv_nsec &&
         before.st_ctimespec.tv_sec == after.st_ctimespec.tv_sec && before.st_ctimespec.tv_nsec == after.st_ctimespec.tv_nsec;
#else
  return before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec && before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
         before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
#endif
}
// A factory pins its image until retirement. An admitted operation takes
// its own loader pin and may finish after the factory has been detached.
class ImageBinding final : public ReviewBindingOperation, public RefreshImage {
  struct Close {
    void operator()(void* handle) const noexcept {
      if(::dlclose(handle)) std::fputs("Memory image cleanup refused\n", stderr);
    }
  };
  std::unique_ptr<void, Close> pin_;
  ReviewImageV1 api_;
  ReviewProviderSelection selection_;

public:
  ImageBinding(std::unique_ptr<void, Close> pin, ReviewImageV1 api, ReviewProviderSelection selection)
      : pin_(std::move(pin)), api_(api), selection_(std::move(selection)) {}
  ReviewBindingProof invoke() noexcept override { return api_.binding(std::move(selection_)); }
  static std::unique_ptr<ImageBinding> load(std::string path, ReviewProviderSelection selection) noexcept {
    persistence::Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat initial{}, after{}, named{};
    if(!file.valid() || ::fstat(file.get(), &initial) || !S_ISREG(initial.st_mode)) return {};
    std::unique_ptr<void, Close> pin(::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL));
    if(!pin) return {};
    auto entry = reinterpret_cast<ReviewImageEntry>(::dlsym(pin.get(), "pal_review_image_v1"));
    Dl_info loaded{};
    std::error_code error;
    if(!entry || !::dladdr(reinterpret_cast<void const*>(entry), &loaded) || !loaded.dli_fname || fs::canonical(loaded.dli_fname, error) != fs::path(path) ||
       error || ::fstat(file.get(), &after) || ::lstat(path.c_str(), &named) || !same_image(initial, after) || !same_image(initial, named) || file.close())
      return {};
    auto* api = entry();
    if(!api || api->size != sizeof(ReviewImageV1) || !api->review || !api->mutate || !api->binding || !api->exact || !api->search || !api->describe ||
       !api->prepare || !api->apply || !api->embedding_input)
      return {};
    return std::unique_ptr<ImageBinding>(new(std::nothrow) ImageBinding(std::move(pin), *api, std::move(selection)));
  }
  std::optional<std::string> embedding_input(memory::recall::Query query) const noexcept { return api_.embedding_input(selection_, std::move(query)); }
  std::unique_ptr<RefreshImage> pin(std::string path) const noexcept override { return operation(std::move(path)); }
  refresh::Receipt describe() const noexcept override { return api_.describe(selection_); }
  memory::mutation::Reply mutate(memory::mutation::Request request, ArchiveTokenizer tokenizer) noexcept {
    return api_.mutate(selection_, std::move(request), std::move(tokenizer));
  }
  memory::review_coordinator::FacetReply review(memory::review_coordinator::FacetRequest request, ArchiveTokenizer tokenizer) noexcept {
    return api_.review(selection_, std::move(request), std::move(tokenizer));
  }
  refresh::Binding target() const { return {selection_.root, selection_.provider, selection_.generation}; }
  RefreshPlan prepare(refresh::Request request) noexcept override { return api_.prepare(selection_, std::move(request)); }
  refresh::Receipt apply(RefreshBatch batch, RefreshVectors vectors, std::string error, bool swap) noexcept override {
    return api_.apply(std::move(selection_), std::move(batch), std::move(vectors), std::move(error), swap);
  }
  ReviewEmbeddingConfiguration settings() const override { return selection_.embedding; }
  memory::recall::FacetReply search(memory::recall::Query query, ArchiveTokenizer tokenizer, VectorProbe probe) noexcept {
    return api_.search(std::move(selection_), std::move(query), std::move(tokenizer), std::move(probe));
  }
  memory::recall::FacetReply exact(memory::recall::Query query) noexcept { return api_.exact(std::move(selection_), std::move(query)); }
  std::unique_ptr<ImageBinding> operation(std::string path) const noexcept {
    // Never substitute a freshly installed generation for this mount.
    std::unique_ptr<void, Close> pin(::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD));
    if(!pin || pin.get() != pin_.get()) return {};
    return std::unique_ptr<ImageBinding>(new(std::nothrow) ImageBinding(std::move(pin), api_, selection_));
  }
};
class MountedBatch final : public ReviewProviderOperation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenizer_;

public:
  MountedBatch(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
  memory::review_coordinator::FacetReply invoke(memory::review_coordinator::FacetRequest request) noexcept override {
    return image_->review(std::move(request), tokenizer_);
  }
};
class MountedMutation final : public memory::mutation::Operation {
  std::unique_ptr<ImageBinding> image_;
  ArchiveTokenizer tokenizer_;

public:
  MountedMutation(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
  memory::mutation::Reply invoke(memory::mutation::Request request) noexcept override { return image_->mutate(std::move(request), tokenizer_); }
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
      auto result =
          image->search(std::move(query), std::move(tokenizer), [input = std::move(expected), snapshot = std::move(value)](std::string actual) mutable {
            if(input != actual) return VectorSnapshot{};
            return std::move(snapshot);
          });
      reply->finish(std::move(result));
    }
  };

public:
  MountedRecall(std::unique_ptr<ImageBinding> image, ArchiveTokenizer tokenizer) : image_(std::move(image)), tokenizer_(std::move(tokenizer)) {}
  void start(uv_loop_s& loop, memory::recall::Query query, std::unique_ptr<memory::recall::Reply> reply) noexcept override {
    if(!query.mem_ref.empty()) return reply->finish(image_->exact(std::move(query)));
    auto text = image_->embedding_input(query);
    if(!text) return reply->finish({false, query.provider, {}, {}, "Memory embedding selection unavailable"});
    auto resume = std::make_unique<Resume>();
    resume->image = std::move(image_);
    resume->tokenizer = std::move(tokenizer_);
    resume->query = std::move(query);
    resume->reply = std::move(reply);
    if(text->empty()) return resume->finish({});
    resume->expected = *text;
    auto settings = resume->image->settings();
    ollama_query::start(loop, std::move(settings), std::move(*text), std::move(resume));
  }
};
class MountedReview final : public ReviewProviderFactory {
  std::string path_;
  std::unique_ptr<ImageBinding> image_;
  std::unique_ptr<ReviewProviderFactory> effects_;

public:
  bool enabled_;
  MountedReview(bool enabled, std::string path, std::unique_ptr<ImageBinding> image, std::unique_ptr<ReviewProviderFactory> effects)
      : path_(std::move(path)), image_(std::move(image)), effects_(std::move(effects)), enabled_(enabled) {}
  std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override { return image_->operation(path_); }
  ArchiveTokenizer archive_tokenizer() noexcept override { return effects_->archive_tokenizer(); }
  std::unique_ptr<memory::mutation::Operation> make_mutation() noexcept override {
    if(image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedMutation>(std::move(pin), effects_->archive_tokenizer());
  }
  std::unique_ptr<memory::recall::Operation> make_recall() noexcept override {
    auto image = image_->operation(path_);
    if(!image) return {};
    return std::unique_ptr<memory::recall::Operation>(new(std::nothrow) MountedRecall(std::move(image), effects_->archive_tokenizer()));
  }
  std::unique_ptr<ReviewProviderOperation> make() noexcept override {
    if(image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedBatch>(std::move(pin), effects_->archive_tokenizer());
  }
  std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
    if(!enabled_ || image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedIndex>(image_->target(), std::move(pin));
  }
  std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
    if(!enabled_ || image_->target().generation.empty()) return {};
    auto pin = image_->operation(path_);
    if(!pin) return {};
    return std::make_unique<MountedIndex>(image_->target(), std::move(pin), path_);
  }
  std::unique_ptr<memory::swap_facet::Operation> make_swap_generation(memory::swap_facet::Source input) noexcept override {
    return effects_->make_swap_generation(std::move(input));
  }
};
// The host owns this lazy loader; it never links or initializes CPython
// without a selected physical provider, even with a configured registry.
class DynamicLanguagePorts final : public LanguagePortFactory {
  std::string image_;
  LanguageRuntimeOptions options_;
  void* library_ = nullptr; // OS dynamic loader ABI handle
  std::unique_ptr<LanguagePortFactory> ports_;
  bool failed_ = false;
  bool initialize() noexcept {
    if(ports_) return true;
    if(failed_) return false;
    failed_ = true;
    persistence::Descriptor pinned(::open(image_.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
    struct stat before{};
    if(!pinned.valid() || ::fstat(pinned.get(), &before) || !S_ISREG(before.st_mode) || before.st_size <= 0) return refuse("image missing or not regular");
    // CPython extension modules resolve libpython symbols through the
    // process namespace; only this fixed bundle image is promoted.
    library_ = ::dlopen(image_.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if(!library_) return refuse("image load refused");
    // libpython may register thread-specific destructors at dlopen, even
    // before make or interpreter initialization. Keep only the runtime code
    // mapped through thread exit. The adapter still follows ordinary dlclose.
    // Resolve the actual dependency, never a guessed Python path or version.
    if(auto* symbol = ::dlsym(library_, "Py_IsInitialized")) {
      Dl_info python{};
      void* runtime = nullptr;
      if(::dladdr(symbol, &python) && python.dli_fname) runtime = ::dlopen(python.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
      if(!runtime || ::dlclose(runtime)) {
        // Unloading now could invalidate a destructor. Refuse startup and
        // retain this handle until process exit just as for an unjoined port.
        std::fputs("Native physical language: runtime lifetime unconfirmed, retaining image at shutdown\n", stderr);
        return false;
      }
    }
    auto entry = reinterpret_cast<PhysicalLanguageEntry>(::dlsym(library_, physical_language_symbol));
    if(!entry) return refuse("entry symbol absent");
    Dl_info loaded{};
    struct stat after{}, named{};
    std::error_code error;
    if(!::dladdr(reinterpret_cast<void const*>(entry), &loaded) || !loaded.dli_fname || fs::canonical(loaded.dli_fname, error) != fs::path(image_) || error ||
       ::fstat(pinned.get(), &after) || ::lstat(image_.c_str(), &named) || !same_image(before, after) || !same_image(before, named) || pinned.close())
      return refuse("image identity changed");
    auto* api = entry();
    if(!api || api->abi != physical_language_abi || api->size != sizeof(PhysicalLanguageImage) || !api->make) return refuse("image ABI mismatch");
    ports_ = api->make(std::move(options_));
    if(!ports_) return refuse("image port factory refused");
    failed_ = false;
    return true;
  }
  bool refuse(char const* reason) noexcept {
    std::fprintf(stderr, "Native physical language: %s\n", reason);
    if(library_ && ::dlclose(std::exchange(library_, nullptr))) std::fputs("Native physical language: image cleanup refused\n", stderr);
    return false;
  }

public:
  DynamicLanguagePorts(std::string image, LanguageRuntimeOptions options) : image_(std::move(image)), options_(std::move(options)) {}
  std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket, channel::CommandMenu menu, ChannelGeneration generation) noexcept override {
    if(!initialize()) return {};
    return ports_->create(std::move(module), std::move(ticket), std::move(menu), std::move(generation));
  }
  bool refresh_channel_menu(ChannelGeneration generation, channel::CommandMenu menu) noexcept override {
    return ports_ && ports_->refresh_channel_menu(std::move(generation), std::move(menu));
  }
  ChannelRelease release_channel(std::string module, ChannelGeneration generation) noexcept override {
    return ports_ ? ports_->release_channel(std::move(module), std::move(generation)) : ChannelRelease::failed;
  }
  std::unique_ptr<ReviewProviderFactory> create_review(std::string module, ReviewProviderSelection selection, bool index_refresh) noexcept override {
    if(!initialize()) return {};
    if(!has_native_review_image(module, selection.provider)) return ports_->create_review(std::move(module), std::move(selection), index_refresh);
    auto path = (fs::path(image_).parent_path() / "sqlite_vec_l3.so").string();
    auto image = ImageBinding::load(path, selection);
    if(!image) {
      std::fputs("Memory provider image unavailable or incompatible: sqlite_vec_l3.so\n", stderr);
      return {};
    }
    auto effects = ports_->create_review(std::move(module), std::move(selection), index_refresh);
    if(!effects) return {};
    return std::unique_ptr<ReviewProviderFactory>(new(std::nothrow) MountedReview(index_refresh, std::move(path), std::move(image), std::move(effects)));
  }
  std::unique_ptr<ReviewSourceOperation> create_bunshin_review_source(std::string root) noexcept override {
    if(!initialize()) return {};
    return ports_->create_bunshin_review_source(std::move(root));
  }
  EmbeddingScope create_embedding(std::string root) noexcept override {
    if(!initialize()) return {};
    return ports_->create_embedding(std::move(root));
  }
  ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept override {
    if(!initialize()) return {};
    return ports_->create_tool_facet(std::move(root), std::move(mount));
  }
  std::unique_ptr<PluginTextPort> create_text(std::string token) noexcept override {
    // A text mailbox belongs to an already attached facet.
    if(!ports_) return {};
    return ports_->create_text(std::move(token));
  }
  bool retire(bool all_joined) noexcept override {
    if(!ports_) return all_joined && !failed_;
    if(!ports_->retire(all_joined)) {
      // Do not unload live language code or falsely finalize a worker
      // whose cleanup was not joined. The failed process retains it.
      return false;
    }
    ports_.reset();
    if(library_ && ::dlclose(std::exchange(library_, nullptr))) {
      std::fputs("Native physical language: image retirement refused\n", stderr);
      return false;
    }
    return true;
  }
  ~DynamicLanguagePorts() override = default;
};
}
LanguagePortsLoad load_physical_language_ports(LanguageRuntimeOptions options) noexcept {
  if(!validate_runtime_options(options) || options.search_paths.empty()) return LanguageLoadCode::invalid_registry;
  auto located = native_bundle_directory();
  if(std::holds_alternative<BundleFailure>(located)) return LanguageLoadCode::bundle;
  auto path = fs::path(std::get<std::string>(std::move(located))) / PAL_NATIVE_PHYSICAL_LANGUAGE_FILENAME;
  auto ports = std::unique_ptr<LanguagePortFactory>(new(std::nothrow) DynamicLanguagePorts(path.string(), std::move(options)));
  if(!ports) return LanguageLoadCode::allocation;
  return ports;
}
LanguageLoad load_physical_language_registry(std::string descriptor) noexcept {
  auto contents = read_descriptor(std::move(descriptor));
  if(!contents) return LanguageLoadCode::descriptor;
  auto registry = parse_registry(std::move(*contents));
  if(!registry) return LanguageLoadCode::invalid_registry;
  auto located = native_bundle_directory();
  if(std::holds_alternative<BundleFailure>(located)) return LanguageLoadCode::bundle;
  auto path = fs::path(std::get<std::string>(std::move(located))) / PAL_NATIVE_PHYSICAL_LANGUAGE_FILENAME;
  auto ports = std::unique_ptr<LanguagePortFactory>(new(std::nothrow) DynamicLanguagePorts(path.string(), std::move(registry->runtime)));
  if(!ports) return LanguageLoadCode::allocation;
  auto factory = make_registered_language_factory(std::move(registry->providers), std::move(ports), std::move(registry->reviews));
  if(auto* result = std::get_if<LanguageComposition>(&factory)) return std::move(*result);
  return LanguageLoadCode::invalid_registry;
}
}
