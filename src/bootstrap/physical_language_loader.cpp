#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "mounted_review.hpp"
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
    persistence::Descriptor file(
        ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
    struct stat info{};
    if (!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > max_descriptor)
        return {};
    std::string value;
    value.reserve(static_cast<std::size_t>(info.st_size));
    char buffer[4096];
    for (;;) {
        auto count = ::read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || static_cast<std::size_t>(count) > max_descriptor - value.size())
            return {};
        if (!count)
            break;
        value.append(buffer, static_cast<std::size_t>(count));
    }
    if (file.close())
        return {};
    return value;
}
std::optional<std::string> field(Json const* value, std::string_view key) {
    auto found = value->find(std::string(key));
    if (found == value->end() || !found->is_string())
        return {};
    auto result = found->get<std::string>();
    if (result.empty() || result.size() > 4096 || result.find('\0') != result.npos)
        return {};
    return result;
}
bool module_name(std::string_view value) noexcept {
    bool first = true;
    for (char raw_byte : value) {
        auto ch = static_cast<unsigned char>(raw_byte);
        if (ch == '.') {
            if (first)
                return false;
            first = true;
            continue;
        }
        const bool letter = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
        if (!letter && (first || ch < '0' || ch > '9'))
            return false;
        first = false;
    }
    return !first;
}
std::optional<std::vector<std::string>> strings(Json const* value, std::string_view key,
                                                bool empty_allowed) {
    auto found = value->find(std::string(key));
    if (found == value->end() || !found->is_array() || found->size() > max_count ||
        (!empty_allowed && found->empty()))
        return {};
    std::vector<std::string> result;
    for (auto entry = found->cbegin(); entry != found->cend(); ++entry) {
        if (!entry->is_string())
            return {};
        auto text = entry->get<std::string>();
        if (text.empty() || text.size() > 4096 || text.find('\0') != text.npos)
            return {};
        result.push_back(transfer::move(text));
    }
    return result;
}
bool validate_runtime_options(LanguageRuntimeOptions* options) {
    std::error_code error;
    if (options->python_executable.empty() || options->python_executable.size() > 4096 ||
        options->python_executable.find('\0') != options->python_executable.npos ||
        !fs::path(options->python_executable).is_absolute() ||
        !fs::is_regular_file(options->python_executable, error) || error ||
        options->search_paths.size() > max_count)
        return false;
    // Preserve venv interpreter spelling while canonicalizing import roots.
    for (auto path = options->search_paths.begin(); path != options->search_paths.end(); ++path) {
        if (path->empty() || path->size() > 4096 || path->find('\0') != path->npos ||
            !fs::path(*path).is_absolute())
            return false;
        auto canonical = fs::canonical(*path, error);
        if (error || !fs::is_directory(canonical, error) || error)
            return false;
        path->assign(canonical.string());
    }
    return true;
}
std::optional<Registry> parse_registry(std::string text) {
    if (!std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(text)))
        return {};
    auto parsed = ir::parse_json(text);
    auto* value = std::get_if<Json>(&parsed);
    if (!value || !value->is_object())
        return {};
    auto schema = value->find("schema");
    if (schema == value->end() || !schema->is_number_integer() ||
        (*schema != 1 && *schema != 2 && *schema != 3))
        return {};
    bool review_registry = *schema != 1;
    if (value->size() != (review_registry ? 5 : 4))
        return {};
    auto executable = field(value, "python_executable");
    auto paths = strings(value, "search_paths", true);
    auto providers = value->find("providers");
    if (!executable || !paths || providers == value->end() || !providers->is_array() ||
        (!review_registry && providers->empty()) || providers->size() > max_count)
        return {};
    Registry result{{transfer::move(executable).value(), transfer::move(paths).value()}, {}};
    if (!validate_runtime_options(&result.runtime))
        return {};
    for (auto provider = providers->cbegin(); provider != providers->cend(); ++provider) {
        if (!provider->is_object() || provider->size() != 4)
            return {};
        auto id = field(&*provider, "provider"), version = field(&*provider, "version"),
             module = field(&*provider, "module");
        auto kinds = strings(&*provider, "kinds", false);
        if (!id || !version || !module || !kinds || !module_name(*module))
            return {};
        result.providers.push_back({transfer::move(id).value(), transfer::move(version).value(),
                                    transfer::move(module).value(), transfer::move(kinds).value()});
    }
    auto add_review = [entries = &result.reviews](Json::const_iterator review) {
        if (!review->is_object() || (review->size() != 2 && review->size() != 3))
            return false;
        auto id = field(&*review, "provider"), module = field(&*review, "module");
        if (!id || !module || !module_name(*module))
            return false;
        auto refresh = review->find("index_refresh");
        if ((review->size() == 3 && refresh == review->end()) ||
            (refresh != review->end() && !refresh->is_boolean()))
            return false;
        entries->push_back({transfer::move(id).value(), transfer::move(module).value(),
                            refresh != review->end() && refresh->get<bool>()});
        return true;
    };
    if (*schema == 2) {
        auto review = value->find("review_provider");
        if (review == value->end() || !add_review(review))
            return {};
    } else if (*schema == 3) {
        auto reviews = value->find("review_providers");
        if (reviews == value->end() || !reviews->is_array() || reviews->empty() ||
            reviews->size() > max_count)
            return {};
        for (auto review = reviews->cbegin(); review != reviews->cend(); ++review)
            if (!add_review(review))
                return {};
    }
    return result;
}
// The host owns this lazy loader; it never links or initializes CPython
// without a selected physical provider, even with a configured registry.
class DynamicLanguagePorts final : public LanguagePortFactory {
    std::string image_;
    LanguageRuntimeOptions options_;
    void* library_ = nullptr; // OS dynamic loader ABI handle
    std::unique_ptr<LanguagePortFactory> ports_;
    bool failed_ = false;
    bool initialize() noexcept {
        if (ports_)
            return true;
        if (failed_)
            return false;
        failed_ = true;
        persistence::Descriptor pinned(
            ::open(image_.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
        struct stat before{};
        if (!pinned.valid() || ::fstat(pinned.get(), &before) || !S_ISREG(before.st_mode) ||
            before.st_size <= 0)
            return refuse("image missing or not regular");
        // CPython extension modules resolve libpython symbols through the
        // process namespace; only this fixed bundle image is promoted.
        library_ = ::dlopen(image_.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (!library_)
            return refuse("image load refused");
        // libpython may register thread-specific destructors at dlopen, even
        // before make or interpreter initialization. Keep only the runtime code
        // mapped through thread exit. The adapter still follows ordinary dlclose.
        // Resolve the actual dependency, never a guessed Python path or version.
        if (auto* symbol = ::dlsym(library_, "Py_IsInitialized")) {
            Dl_info python{};
            void* runtime = nullptr;
            if (::dladdr(symbol, &python) && python.dli_fname)
                runtime = ::dlopen(python.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
            if (!runtime || ::dlclose(runtime)) {
                // Unloading now could invalidate a destructor. Refuse startup and
                // retain this handle until process exit just as for an unjoined port.
                std::fputs(
                    "Native physical language: runtime lifetime unconfirmed, retaining image at shutdown\n",
                    stderr);
                return false;
            }
        }
        auto entry = interop::symbol<PhysicalLanguageEntry>(library_, physical_language_symbol);
        if (!entry)
            return refuse("entry symbol absent");
        Dl_info loaded{};
        struct stat after{}, named{};
        std::error_code error;
        if (!interop::image_location(entry, &loaded) || !loaded.dli_fname ||
            fs::canonical(loaded.dli_fname, error) != fs::path(image_) || error ||
            ::fstat(pinned.get(), &after) || ::lstat(image_.c_str(), &named) ||
            !mounted_review::same_image(before, after) ||
            !mounted_review::same_image(before, named) || pinned.close())
            return refuse("image identity changed");
        auto* api = entry();
        if (!api || api->abi != physical_language_abi ||
            api->size != sizeof(PhysicalLanguageImage) || !api->make)
            return refuse("image ABI mismatch");
        auto created = api->make(std::exchange(options_, {}));
        lease::access::make_rw(ports_).assign(transfer::move(created));
        if (!ports_)
            return refuse("image port factory refused");
        failed_ = false;
        return true;
    }
    bool refuse(char const* reason) noexcept {
        std::fprintf(stderr, "Native physical language: %s\n", reason);
        if (library_ && ::dlclose(std::exchange(library_, nullptr)))
            std::fputs("Native physical language: image cleanup refused\n", stderr);
        return false;
    }

  public:
    DynamicLanguagePorts(std::string image, LanguageRuntimeOptions options)
        : image_(transfer::move(image)), options_(transfer::move(options)) {}
    std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket,
                                           channel::CommandMenu menu,
                                           ChannelGeneration generation) noexcept override {
        if (!initialize())
            return {};
        return ports_->create(transfer::move(module), transfer::move(ticket), transfer::move(menu),
                              transfer::move(generation));
    }
    bool refresh_channel_menu(ChannelGeneration generation,
                              channel::CommandMenu menu) noexcept override {
        return ports_ &&
               ports_->refresh_channel_menu(transfer::move(generation), transfer::move(menu));
    }
    ChannelRelease release_channel(std::string module,
                                   ChannelGeneration generation) noexcept override {
        return ports_ ? ports_->release_channel(transfer::move(module), transfer::move(generation))
                      : ChannelRelease::failed;
    }
    std::unique_ptr<ReviewProviderFactory> create_review(std::string module,
                                                         ReviewProviderSelection selection,
                                                         bool index_refresh) noexcept override {
        if (!initialize())
            return {};
        if (!has_native_review_image(module, selection.provider))
            return ports_->create_review(transfer::move(module), transfer::move(selection),
                                         index_refresh);
        return mounted_review::mount(transfer::move(selection), index_refresh,
                                     ports_->archive_tokenizer());
    }
    std::unique_ptr<ReviewSourceOperation>
    create_bunshin_review_source(std::string root) noexcept override {
        if (!initialize())
            return {};
        return ports_->create_bunshin_review_source(transfer::move(root));
    }
    std::function<bool(std::string)> observation_port(std::string root) noexcept override {
        if (!initialize())
            return {};
        return ports_->observation_port(transfer::move(root));
    }
    ArchiveTokenizer archive_tokenizer() noexcept override {
        if (!initialize())
            return {};
        return ports_->archive_tokenizer();
    }
    ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept override {
        if (!initialize())
            return {};
        return ports_->create_tool_facet(transfer::move(root), transfer::move(mount));
    }
    std::unique_ptr<PluginTextPort> create_text(std::string token) noexcept override {
        // A text mailbox belongs to an already attached facet.
        if (!ports_)
            return {};
        return ports_->create_text(transfer::move(token));
    }
    bool retire(bool all_joined) noexcept override {
        if (!ports_)
            return all_joined && !failed_;
        if (!ports_->retire(all_joined)) {
            // Do not unload live language code or falsely finalize a worker
            // whose cleanup was not joined. The failed process retains it.
            return false;
        }
        ports_.reset();
        if (library_ && ::dlclose(std::exchange(library_, nullptr))) {
            std::fputs("Native physical language: image retirement refused\n", stderr);
            return false;
        }
        return true;
    }
    ~DynamicLanguagePorts() override = default;
};
}
LanguageLoad load_physical_language_registry(std::string descriptor) noexcept {
    auto contents = read_descriptor(transfer::move(descriptor));
    if (!contents)
        return LanguageLoadCode::descriptor;
    auto registry = parse_registry(transfer::move(contents).value());
    if (!registry)
        return LanguageLoadCode::invalid_registry;
    auto located = native_bundle_directory();
    if (std::holds_alternative<BundleFailure>(located))
        return LanguageLoadCode::bundle;
    auto path = fs::path(std::get<std::string>(transfer::move(located))) /
                PAL_NATIVE_PHYSICAL_LANGUAGE_FILENAME;
    auto ports = storage::try_owner<DynamicLanguagePorts>(path.string(),
                                                          std::exchange(registry->runtime, {}));
    if (!ports)
        return LanguageLoadCode::allocation;
    auto factory = make_registered_language_factory(std::exchange(registry->providers, {}),
                                                    transfer::move(ports),
                                                    std::exchange(registry->reviews, {}));
    if (std::holds_alternative<LanguageComposition>(factory))
        return std::get<LanguageComposition>(transfer::move(factory));
    return LanguageLoadCode::invalid_registry;
}
}
