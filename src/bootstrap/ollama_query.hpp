#pragma once
#include "review_image.hpp"
#include "../history/ollama_routes.hpp"
#include "pal_native/json_values.hpp"
namespace pal::native_v1::bootstrap::ollama_query {
namespace o = memory::ollama;
using Json = ir::Json;
struct Reply {
    virtual void finish(VectorSnapshot) noexcept = 0;
    virtual ~Reply() = default;
};
inline std::string reason(o::Outcome const& outcome) noexcept {
    if (auto error = std::get_if<o::Failure>(&outcome)) {
        if (error->code == o::Error::http_status)
            return "Ollama HTTP status " + std::to_string(error->status);
        return "Invalid Ollama response (" + std::to_string(static_cast<unsigned>(error->code)) +
               ")";
    }
    if (auto error = std::get_if<http::Failure>(&outcome)) {
        if (error->kind == http::FailureKind::timeout)
            return "Ollama request timed out";
        return "Ollama transport failed (code " + std::to_string(error->transport_code) +
               ", extent " + std::to_string(static_cast<unsigned>(error->extent)) + ")";
    }
    if (std::holds_alternative<o::Cancelled>(outcome))
        return "Ollama request cancelled";
    if (std::holds_alternative<o::PullRefusal>(outcome))
        return "Ollama response admission refused";
    return {};
}
inline std::string label(o::Route const& route, std::size_t index) noexcept {
    return route.local ? "ollama_local_embedding"
                       : "ollama_remote_embedding_" + std::to_string(index + 1);
}
struct Work {
    std::unique_ptr<http::Pool> owner;
    std::unique_ptr<Reply> reply;
    o::Routes routes;
    std::string text;
    Json providers = Json::array();
};
struct Embedded final : o::RouteReply {
    std::unique_ptr<http::Pool> owner;
    std::unique_ptr<Reply> reply;
    Json health;
    explicit Embedded(Work work, Json summary) noexcept
        : owner(std::move(work.owner)), reply(std::move(work.reply)), health(std::move(summary)) {}
    void finish(o::PoolAccess access, o::Delivery value) noexcept override {
        access->shutdown();
        if (std::holds_alternative<o::Cancelled>(value.result) ||
            std::holds_alternative<o::PullRefusal>(value.result))
            return reply->finish({});
        Json vector = Json::array();
        auto failure = reason(value.result);
        if (auto* rows = std::get_if<o::Vectors>(&value.result)) {
            if (rows->size() != 1)
                return reply->finish({});
            vector = std::move(rows->front());
            failure = health["last_error"].get<std::string>();
        }
        if (failure.empty() && vector.empty())
            return reply->finish({});
        reply->finish({true, true, vector.dump(), health.dump(), std::move(failure)});
    }
};
inline void next(o::PoolAccess, Work) noexcept;
struct Inspected final : o::Completion {
    Work work;
    explicit Inspected(Work input) noexcept : work(std::move(input)) {}
    void finish(o::PoolAccess pool, o::Outcome value) noexcept override {
        if (std::holds_alternative<o::Cancelled>(value) ||
            std::holds_alternative<o::PullRefusal>(value))
            return work.reply->finish({});
        auto index = work.providers.size();
        auto const& target = work.routes.targets[index];
        auto inventory = std::get_if<o::Inventory>(&value);
        Json row = {{"healthy", inventory != nullptr},
                    {"provider_id", label(target, index)},
                    {"transport", "http"},
                    {"base_url", target.endpoint.base_url},
                    {"model_name", target.endpoint.model},
                    {"last_error", reason(value)}};
        if (inventory) {
            row["model_available"] = inventory->available;
            row["installed_model_count"] = inventory->installed;
        }
        if (work.routes.targets.size() > 1) {
            row["priority"] = index;
            row["cooling_down"] = false;
            row["cooldown_remaining_seconds"] = 0.0;
        }
        work.providers.push_back(std::move(row));
        next(std::move(pool), std::move(work));
    }
};
inline void next(o::PoolAccess pool, Work work) noexcept {
    auto index = work.providers.size();
    if (index < work.routes.targets.size()) {
        auto endpoint = work.routes.targets[index].endpoint;
        return o::health(std::move(pool), std::move(endpoint),
                         std::make_unique<Inspected>(std::move(work)));
    }
    Json summary;
    if (index == 1)
        summary = std::move(work.providers.front());
    else {
        std::string active, url, errors;
        for (auto const& row : work.providers) {
            if (active.empty() && row["healthy"] == true && row.contains("model_available") &&
                row["model_available"] == true) {
                active = row["provider_id"].get<std::string>();
                url = row["base_url"].get<std::string>();
            }
            auto error = row["last_error"].get<std::string>();
            if (!error.empty()) {
                if (!errors.empty())
                    errors += "; ";
                errors += error;
            }
        }
        summary = {{"healthy", !active.empty()},
                   {"provider_id", "ollama_local_embedding"},
                   {"transport", "ollama-fallback"},
                   {"model_name", work.routes.targets.front().endpoint.model},
                   {"active_provider_id", active},
                   {"active_base_url", url},
                   {"provider_count", index},
                   {"providers", std::move(work.providers)},
                   {"last_error", active.empty() ? errors : ""}};
    }
    if (ir::validate_wire_json(summary))
        return work.reply->finish({});
    auto routes = std::move(work.routes);
    std::vector<std::string> batch;
    batch.push_back(std::move(work.text));
    o::submit(std::move(pool), std::move(routes), std::move(batch), {}, 0,
              std::make_unique<Embedded>(std::move(work), std::move(summary)));
}
inline auto plan_for(ReviewEmbeddingConfiguration settings) noexcept {
    config::RuntimeConfig config;
    config.embedding_ollama_model_name = std::move(settings.model);
    config.embedding_ollama_keep_alive = std::move(settings.keep_alive);
    config.embedding_ollama_local_base_url = std::move(settings.local_url);
    config.embedding_ollama_remote_base_urls = std::move(settings.remote_urls);
    config.embedding_ollama_remote_timeout_seconds = settings.remote_timeout;
    config.embedding_ollama_local_timeout_seconds = settings.local_timeout;
    config.embedding_ollama_fallback_cooldown_seconds = settings.cooldown;
    return o::routes(std::move(config));
}
inline void start(uv_loop_s& loop, ReviewEmbeddingConfiguration settings, std::string text,
                  std::unique_ptr<Reply> reply) noexcept {
    auto plan = plan_for(std::move(settings));
    if (!std::holds_alternative<o::Routes>(plan))
        return reply->finish({});
    auto initialized = http::Pool::create(loop, 1, {}, http::ProxyPolicy::direct);
    if (!initialized)
        return reply->finish({});
    auto access = lease::access::make_rw(*initialized.pool);
    next(std::move(access), {std::move(initialized.pool), std::move(reply),
                             std::get<o::Routes>(std::move(plan)), std::move(text)});
}
}
