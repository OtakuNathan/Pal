#pragma once
#include "channel_management.hpp"

namespace pal::native_v1::bootstrap::channel_management {
struct Rotation {
    EndpointCall op;
    Json acknowledgement;
    void success() const {
        op.finish(acknowledgement, {InvocationKind::complete, ir::Effect::applied},
                  "Channel endpoint auth material updated:\n");
    }
    void restored() const {
        op.failure("channel_auth_activation_failed", "Previous channel configuration restored",
                   true);
    }
    void reconcile() const {
        op.failure("channel_auth_unconfirmed",
                   "Inspect endpoint configuration and transport before retrying", true);
    }
    void saved(PreferenceReceipt result) const {
        if (!result.saved)
            return op.failure("channel_auth_write_failed", "Channel credential update failed",
                              result.uncertain, result.system);
        if (!result.undo)
            return success();
        op.owner->change_endpoint(
            op.name, A::reload,
            [self = *this, undo = std::move(*result.undo)](ToolPluginReceipt activation) mutable {
                if (activation.ok && activation.attached)
                    return self.success();
                self.op.owner->save_auth(
                    self.op.name, self.op.kind, std::move(undo),
                    [self, attached = activation.attached](PreferenceReceipt rollback) {
                        if (!rollback.saved)
                            return self.reconcile();
                        if (attached)
                            return self.restored();
                        self.op.owner->change_endpoint(self.op.name, A::attach,
                                                       [self](ToolPluginReceipt recovered) {
                                                           if (!recovered.ok || !recovered.attached)
                                                               return self.reconcile();
                                                           self.restored();
                                                       });
                    });
            });
    }
    void start(Json args) {
        if (!args.contains("name"))
            return op.reject("invalid_arguments", "name is required");
        if (!args["name"].is_string())
            return op.reject("invalid_arguments", "name must be a string");
        if (!args.contains("material"))
            return op.reject("invalid_arguments", "material is required");
        if (!args["material"].is_object())
            return op.reject("invalid_arguments", "material must be an object");
        if (args.size() != 2)
            return op.reject("invalid_arguments",
                             "unexpected argument; accepted fields: name, material");
        auto endpoint = text::strip(args["name"].get<std::string>());
        if (endpoint.empty() || endpoint.find('\0') != endpoint.npos)
            return op.reject("invalid_arguments", "name must be nonblank and contain no NUL");
        op.name = std::move(endpoint);
        auto view = op.owner->channel_inventory(op.name);
        if (view.code != channel::HubCode::ok)
            return op.failure("channel_unavailable", "Channel observation failed", false);
        if (view.rows.size() != 1 || !view.rows.front().attached || !view.rows.front().accepts)
            return op.reject("unknown_target");
        auto const& row = view.rows.front();
        op.kind = row.kind;
        auto& material = args["material"];
        std::vector<std::string> keys;
        for (auto it = material.begin(); it != material.end(); ++it)
            keys.push_back(it.key());
        std::ranges::sort(keys);
        Json patch = {{"auth_keys", keys}};
        acknowledgement = {{"accepted_keys", keys}, {"provider_id", row.provider}};
        if (row.kind == "socket" || row.kind == "null") {
            patch["paired"] = row.paired.value_or(false);
            acknowledgement["authorized"] = true;
            if (row.kind == "null")
                acknowledgement["requires_auth"] = false;
            else {
                if (!row.details || !row.details->socket)
                    return op.reject("unknown_target");
                acknowledgement["paired"] = true;
                acknowledgement["socket_path"] = row.details->socket->path;
            }
        } else {
            auto fields = Json::parse(op.owner->auth_fields(op.name), nullptr, false);
            if (!fields.is_array())
                return op.failure("channel_auth_unavailable",
                                  "Physical endpoint busy or unavailable", false);
            if (fields.empty())
                return op.reject("channel_auth_unsupported");
            for (auto const& field : fields) {
                if (!field.is_string())
                    return op.reject("invalid_auth_contract");
                auto key = field.get<std::string>();
                if (key.empty() || key == "paired" || patch.contains(key))
                    return op.reject("invalid_auth_contract");
                // Only the provider's declared credential keys are eligible for diagnostics; never echo supplied keys or values.
                auto identifier = [](unsigned char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '_' || c == '-';
                };
                auto label = key.size() <= 64 && std::ranges::all_of(key, identifier)
                                 ? "material." + key
                                 : "a required material field";
                if (!material.contains(key))
                    return op.reject("invalid_material", label + " is required");
                if (!material[key].is_string())
                    return op.reject("invalid_material", label + " must be a string");
                auto value = text::strip(material[key].get<std::string>());
                if (value.empty() || value.find('\0') != value.npos)
                    return op.reject("invalid_material",
                                     label + " must be nonblank and contain no NUL");
                patch[key] = std::move(value);
            }
            if (fields.size() != keys.size())
                return op.reject(
                    "invalid_material",
                    "material contains unexpected credential fields; use only the endpoint's declared fields");
        }
        op.owner->save_auth(
            op.name, op.kind, channel::AuthPatch{patch.dump()},
            [self = *this](PreferenceReceipt result) { self.saved(std::move(result)); });
    }
};
inline NativeToolSpec auth_declaration(Access owner) {
    NativeToolSpec tool;
    tool.definition.name = "set_channel_endpoint_auth_material";
    tool.canonical = "op_channel_endpoint_set_auth_material";
    tool.domain = "channel";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Apply endpoint authorization material (tokens, credentials) without exposing secrets in output.";
    tool.definition.input_schema = {
        {"type", "object"},
        {"additionalProperties", false},
        {"required", Json::array({"material", "name"})},
        {"properties",
         {{"name",
           {{"type", "string"},
            {"description", "Unique endpoint name returned by list_channel_endpoints."}}},
          {"material",
           {{"type", "object"},
            {"description", "Provider-specific auth credentials (key-value pairs)"},
            {"additionalProperties", true}}}}}};
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"set", "channel", "endpoint", "auth", "material"};
    rank.alias_action = rank.primary = {"set"};
    rank.objects = {"material", "materials", "credential", "credentials", "token", "tokens"};
    rank.vocabulary = {"authentication"};
    rank.domain_base =
        rank.purpose = {"apply",       "endpoint", "authorization", "material", "tokens",
                        "credentials", "without",  "exposing",      "secrets",  "output"};
    tool.discovery = NativeDiscovery{
        "channel",
        "operation",
        "endpoint",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_write"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "An endpoint needs credentials to authenticate (e.g. Telegram bot token, API key)."},
         {"do_not_use_when", "Reading current auth state (use inspect_channel_endpoint)."}}};
    tool.handler = NativeToolStart{[owner](ToolCallRequest request, NativeToolDone done) {
        Rotation rotation{{owner,
                           std::move(request.call_id),
                           {},
                           {},
                           std::move(done),
                           "set_channel_endpoint_auth_material"},
                          {}};
        rotation.start(std::move(request.arguments));
    }};
    return tool;
}
}
