#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "../strategy/parent_book.hpp"
#include "chatgpt/access_service.hpp"

namespace pal::native_v1::model {
namespace {
class SubscriptionWire final : public ModelWirePolicy {
  public:
    ir::Result<ir::Json> input_item(ir::Json value) const noexcept override {
        if (!value.is_object())
            return ir::Error{ir::ErrorKind::schema, "subscription input item is not an object"};
        if (value.contains("role") && value.at("role") == "system")
            value["role"] = "developer";
        if (value.contains("type") && value.at("type") == "function_call")
            value["namespace"] = "pal";
        return value;
    }
    ir::Result<ir::Json> request_root(ir::Json value) const noexcept override {
        if (!value.is_object())
            return ir::Error{ir::ErrorKind::schema, "subscription root is not an object"};
        for (auto field :
             {"background", "conversation", "max_output_tokens", "max_tool_calls", "metadata",
              "moderation", "multi_agent", "prompt", "prompt_cache_retention", "safety_identifier",
              "temperature", "top_logprobs", "top_p", "truncation", "user", "previous_response_id"})
            value.erase(field);
        value["store"] = false;
        if (auto tools = value.find("tools"); tools != value.end()) {
            if (!tools->is_array())
                return ir::Error{ir::ErrorKind::schema, "subscription tools are not an array"};
            auto entries = std::move(*tools);
            *tools = ir::Json::array({{{"type", "namespace"},
                                       {"name", "pal"},
                                       {"description", "Pal tools"},
                                       {"tools", std::move(entries)}}});
        }
        return value;
    }
    ir::Status validate_response_item(
        lease::access::shared_access<ir::Json const> value) const noexcept override {
        return value.read([](auto const& item) -> ir::Status {
            if (!item.is_object())
                return ir::Error{ir::ErrorKind::schema,
                                 "subscription response item is not an object"};
            auto field = item.find("namespace");
            if (field != item.end() && !field->is_null() && *field != "pal")
                return ir::Error{ir::ErrorKind::schema, "unexpected subscription tool namespace"};
            return {};
        });
    }
    bool requires_completed_event() const noexcept override {
        return true;
    }
    std::optional<SocketReusePolicy> socket_reuse() const noexcept override {
        return SocketReusePolicy{55ull * 60 * 1000};
    }
};
class ResponseParents final : public ParentBook {
  public:
    bool stale(ParentRejection failure) const noexcept override {
        return failure.status == 0 && !failure.parent_id.empty() &&
               failure.error_status == "previous_response_not_found";
    }
};
class ResponseParentFactory final : public ContinuationFactory {
  public:
    std::unique_ptr<ContinuationPolicy> create() const noexcept override {
        return std::make_unique<ResponseParents>();
    }
};
class SubscriptionAssembler final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        return assembly::binding::compile(std::move(query), true, false);
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(std::move(query));
    }

    PreparedAccessSelection on_user_selected(ColdAccessSelection input,
                                             IoPorts io) noexcept override {
        if (input.auth != "oauth")
            return ModelAssembler::on_user_selected(std::move(input), std::move(io));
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
        auto access = std::make_shared<subscription::SubscriptionAccess>(
            std::move(io.secrets), nullptr, std::move(account));
        return access->user_selected();
    }
    ServiceBinding bind(EndpointConfig config, IoPorts io, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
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
            static const ResponseParentFactory parents;
            static const auto parents_root =
                lease::access::make_ro(static_cast<ContinuationFactory const&>(parents));
            config.continuation.emplace(parents_root);
        }
        std::shared_ptr<subscription::SubscriptionAccess> access;
        if (auto account = config.model_options.find("access_account");
            account != config.model_options.end()) {
            if (!account->is_string() || account->get_ref<std::string const&>().empty() ||
                !io.secrets || !io.http ||
                config.generation_transport != GenerationTransport::websocket ||
                config.base_url != subscription::api_url || !config.headers.empty())
                return {{RegistryCode::bind_refused}};
            access = std::make_shared<subscription::SubscriptionAccess>(
                io.secrets, io.http, account->get<std::string>());
            config.model_options.erase(account);
        }
        static const SubscriptionWire policy;
        static const auto policy_root =
            lease::access::make_ro(static_cast<ModelWirePolicy const&>(policy));
        config.strategy.emplace(std::move(strategy));
        config.wire_policy.emplace(policy_root);
        auto bound = shape->bind(std::move(config), std::move(io));
        if (!bound || !access)
            return bound;
        return {
            {},
            OwnedService(new subscription::AccessService(std::move(bound.value), std::move(access)),
                         ServiceDestroy{subscription::destroy_access_service})};
    }
};
ModelAssembler* create() noexcept {
    return new SubscriptionAssembler;
}
void destroy(ModelAssembler* value) noexcept {
    delete value;
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1),
                                                "chatgpt_assembly", create, destroy};
    return &descriptor;
}
