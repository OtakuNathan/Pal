#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "../strategy/parent_book.hpp"
#include "chatgpt/access_service.hpp"

namespace pal::native_v1::model {
namespace {
class SubscriptionWire final {
  public:
    static ir::Result<ir::Json> input_item(ir::Json value) noexcept {
        if (!value.is_object())
            return ir::Error{ir::ErrorKind::schema, "subscription input item is not an object"};
        if (value.contains("role") && value.at("role") == "system")
            wire_json::put(&value, "role", "developer");
        if (value.contains("type") && value.at("type") == "function_call")
            wire_json::put(&value, "namespace", "pal");
        return value;
    }
    static ir::Result<ir::Json> request_root(ir::Json value) noexcept {
        if (!value.is_object())
            return ir::Error{ir::ErrorKind::schema, "subscription root is not an object"};
        for (auto field :
             {"background", "conversation", "max_output_tokens", "max_tool_calls", "metadata",
              "moderation", "multi_agent", "prompt", "prompt_cache_retention", "safety_identifier",
              "temperature", "top_logprobs", "top_p", "truncation", "user", "previous_response_id"})
            value.erase(field);
        wire_json::put(&value, "store", false);
        if (auto tools = value.find("tools"); tools != value.end()) {
            if (!tools->is_array())
                return ir::Error{ir::ErrorKind::schema, "subscription tools are not an array"};
            auto entries = std::exchange(*tools, {});
            wire_json::replace(&*tools, ir::Json::array({{{"type", "namespace"},
                                                          {"name", "pal"},
                                                          {"description", "Pal tools"},
                                                          {"tools", transfer::move(entries)}}}));
        }
        return value;
    }
    static ir::Status
    validate_response_item(lease::access::shared_access<ir::Json const> value) noexcept {
        if (!value->is_object())
            return ir::Error{ir::ErrorKind::schema, "subscription response item is not an object"};
        auto field = value->find("namespace");
        if (field != value->end() && !field->is_null() && *field != "pal")
            return ir::Error{ir::ErrorKind::schema, "unexpected subscription tool namespace"};
        return {};
    }
    static bool requires_completed_event() noexcept {
        return true;
    }
    static std::optional<SocketReusePolicy> socket_reuse() noexcept {
        return SocketReusePolicy{55ull * 60 * 1000};
    }
};
bool stale(ParentRejection failure) noexcept {
    return failure.status == 0 && !failure.parent_id.empty() &&
           failure.error_status == "previous_response_not_found";
}
struct SubscriptionAssembler final {
    static BindingPolicy describe_binding(BindingPolicyQuery query) noexcept {
        return assembly::binding::compile(transfer::move(query), true, false, false);
    }
    static CacheLifetime describe_cache(CacheLifetimeQuery query) noexcept {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }

    static PreparedAccessSelection on_user_selected(ColdAccessSelection input,
                                                    IoPorts io) noexcept {
        if (input.auth != "oauth")
            return key_or_local_selection(transfer::move(input), transfer::move(io));
        constexpr std::string_view prefix = "pal.chatgpt:";
        while (input.url.ends_with('/'))
            input.url.pop_back();
        if (input.shape != "openai_response" || input.transport != "websocket" ||
            input.url != subscription::api_url || input.profile != subscription::profile ||
            !input.credential_ref.starts_with(prefix) ||
            input.credential_ref.size() == prefix.size() || !io.secrets)
            return AccessSelectionResult(subscription::access_failure(
                "invalid_access_selection", FailureKind::invalid_request));
        auto account = input.credential_ref.substr(prefix.size());
        if (account.find_first_of(" \t\r\n") != std::string::npos ||
            account.find('\0') != std::string::npos)
            return AccessSelectionResult(subscription::access_failure(
                "invalid_access_selection", FailureKind::invalid_request));
        // Resume only mutates the local pause bit; no HTTP authority is needed.
        auto access = flux_foundry::make_lite_ptr<subscription::SubscriptionAccess>(
            transfer::move(io).secrets, IoPort<HttpIo>{}, transfer::move(account));
        return access->user_selected();
    }
    static ServiceBinding bind(EndpointConfig config, IoPorts io, ShapeFactory shape,
                               StrategyAccess strategy) noexcept {
        if (!shape || config.shape.value != "openai_response" || config.model_id.empty() ||
            config.base_url.empty())
            return {{RegistryCode::bind_refused}};
        // Subscription's public profile has semantic checkpoint only and no
        // explicit provider marker/count/compact operation. Do not silently
        // discard those incompatible model options.
        if (config.model_options.contains("cache_marker_policy") ||
            config.model_options.contains("compact_cache_marker_policy"))
            return {{RegistryCode::bind_refused}};
        for (auto field : {"count_input", "compact"}) {
            auto at = config.model_options.find(field);
            if (at != config.model_options.end() && (!at->is_boolean() || at->get<bool>()))
                return {{RegistryCode::bind_refused}};
        }
        if (auto transport = config.model_options.find("generation_transport");
            transport != config.model_options.end()) {
            if (*transport == "websocket")
                config.generation_transport = GenerationTransport::websocket;
            else if (*transport != "http")
                return {{RegistryCode::bind_refused}};
            config.model_options.erase(transport);
        }
        bool continuation = true;
        if (auto mode = config.model_options.find("continuation_mode");
            mode != config.model_options.end()) {
            if (*mode == "full")
                continuation = false;
            else if (*mode != "auto")
                return {{RegistryCode::bind_refused}};
            config.model_options.erase(mode);
        }
        if (continuation && config.generation_transport == GenerationTransport::websocket) {
            static constexpr auto parents = ContinuationFactory::bind<ParentBook<stale>>();
            static const auto parents_root = lease::access::make_ro(parents);
            config.continuation.emplace(parents_root);
        }
        std::optional<flux_foundry::lite_ptr<subscription::SubscriptionAccess>> access;
        if (auto account = config.model_options.find("access_account");
            account != config.model_options.end()) {
            if (!account->is_string() || account->get_ref<std::string const&>().empty() ||
                !io.secrets || !io.http ||
                config.generation_transport != GenerationTransport::websocket ||
                config.base_url != subscription::api_url || !config.headers.empty())
                return {{RegistryCode::bind_refused}};
            access.emplace(flux_foundry::in_place, io.secrets, io.http,
                           account->get<std::string>());
            config.model_options.erase(account);
        }
        static constexpr auto policy = ModelWirePolicy::bind<SubscriptionWire>();
        static const auto policy_root = lease::access::make_ro(policy);
        config.strategy.emplace(transfer::move(strategy));
        config.wire_policy.emplace(policy_root);
        auto bound = transfer::move(shape).bind(transfer::move(config), transfer::move(io));
        if (!bound || !access)
            return bound;
        auto instance = Service::create<subscription::AccessService>(transfer::move(bound).value,
                                                                     *transfer::move(access));
        if (!instance)
            return {{RegistryCode::capacity}};
        return {{}, OwnedService(instance, ServiceDestroy{subscription::destroy_access_service})};
    }
};

}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi,
                                                sizeof(ModelAssemblyV1),
                                                "chatgpt_assembly",
                                                SubscriptionAssembler::bind,
                                                SubscriptionAssembler::describe_cache,
                                                SubscriptionAssembler::describe_binding,
                                                SubscriptionAssembler::on_user_selected};
    return &descriptor;
}
