#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
inline std::string reason(o::Outcome const* outcome) noexcept {
    if (auto error = std::get_if<o::Failure>(outcome)) {
        if (error->code == o::Error::http_status)
            return "Ollama HTTP status " + std::to_string(error->status);
        return "Invalid Ollama response (" + std::to_string(static_cast<unsigned>(error->code)) +
               ")";
    }
    if (auto error = std::get_if<http::Failure>(outcome)) {
        if (error->kind == http::FailureKind::timeout)
            return "Ollama request timed out";
        return "Ollama transport failed (code " + std::to_string(error->transport_code) +
               ", extent " + std::to_string(static_cast<unsigned>(error->extent)) + ")";
    }
    if (std::holds_alternative<o::Cancelled>(*outcome))
        return "Ollama request cancelled";
    if (std::holds_alternative<o::PullRefusal>(*outcome))
        return "Ollama response admission refused";
    return {};
}
inline std::string label(o::Route const* route, std::size_t index) noexcept {
    return route->local ? "ollama_local_embedding"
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
        : owner(std::exchange(work.owner, {})), reply(std::exchange(work.reply, {})),
          health(transfer::move(summary)) {}
    void finish(o::PoolAccess access, o::Delivery value) noexcept override {
        access->shutdown();
        if (std::holds_alternative<o::Cancelled>(value.result) ||
            std::holds_alternative<o::PullRefusal>(value.result))
            return reply->finish({});
        Json vector = Json::array();
        auto failure = reason(&value.result);
        if (auto* rows = std::get_if<o::Vectors>(&value.result)) {
            if (rows->size() != 1)
                return reply->finish({});
            wire_json::replace(&vector, std::exchange(rows->front(), {}));
            failure.assign(health["last_error"].get<std::string>());
        }
        if (failure.empty() && vector.empty())
            return reply->finish({});
        reply->finish({true, true, vector.dump(), health.dump(), transfer::move(failure)});
    }
};
inline void next(o::PoolAccess, Work) noexcept;
struct Inspected final : o::Completion {
    flux_foundry::inplace_t<Work> pending;
    explicit Inspected(Work input) noexcept : pending(transfer::move(input)) {}
    void finish(o::PoolAccess pool, o::Outcome value) noexcept override {
        auto work = pending.steal();
        if (std::holds_alternative<o::Cancelled>(value) ||
            std::holds_alternative<o::PullRefusal>(value))
            return work.reply->finish({});
        auto index = work.providers.size();
        auto const* target = &work.routes.targets[index];
        auto inventory = std::get_if<o::Inventory>(&value);
        Json row = {{"healthy", inventory != nullptr},
                    {"provider_id", label(target, index)},
                    {"transport", "http"},
                    {"base_url", target->endpoint.base_url},
                    {"model_name", target->endpoint.model},
                    {"last_error", reason(&value)}};
        if (inventory) {
            wire_json::put(&row, "model_available", inventory->available);
            wire_json::put(&row, "installed_model_count", inventory->installed);
        }
        if (work.routes.targets.size() > 1) {
            wire_json::put(&row, "priority", index);
            wire_json::put(&row, "cooling_down", false);
            wire_json::put(&row, "cooldown_remaining_seconds", 0.0);
        }
        work.providers.push_back(transfer::move(row));
        next(transfer::move(pool), transfer::move(work));
    }
};
inline void next(o::PoolAccess pool, Work work) noexcept {
    auto index = work.providers.size();
    if (index < work.routes.targets.size()) {
        auto endpoint = work.routes.targets[index].endpoint;
        return o::health(transfer::move(pool), transfer::move(endpoint),
                         std::make_unique<Inspected>(transfer::move(work)));
    }
    Json summary;
    if (index == 1)
        wire_json::replace(&summary, std::exchange(work.providers.front(), {}));
    else {
        std::string active, url, errors;
        for (auto row = work.providers.cbegin(); row != work.providers.cend(); ++row) {
            if (active.empty() && (*row)["healthy"] == true && row->contains("model_available") &&
                (*row)["model_available"] == true) {
                active.assign((*row)["provider_id"].get<std::string>());
                url.assign((*row)["base_url"].get<std::string>());
            }
            auto error = (*row)["last_error"].get<std::string>();
            if (!error.empty()) {
                if (!errors.empty())
                    errors += "; ";
                errors += error;
            }
        }
        wire_json::replace(&summary, {{"healthy", !active.empty()},
                                      {"provider_id", "ollama_local_embedding"},
                                      {"transport", "ollama-fallback"},
                                      {"model_name", work.routes.targets.front().endpoint.model},
                                      {"active_provider_id", active},
                                      {"active_base_url", url},
                                      {"provider_count", index},
                                      {"providers", std::exchange(work.providers, {})},
                                      {"last_error", active.empty() ? errors : ""}});
    }
    if (ir::validate_wire_json(&summary))
        return work.reply->finish({});
    auto routes = std::exchange(work.routes, {});
    std::vector<std::string> batch;
    batch.push_back(std::exchange(work.text, {}));
    o::submit(transfer::move(pool), transfer::move(routes), transfer::move(batch), {}, 0,
              std::make_unique<Embedded>(transfer::move(work), transfer::move(summary)));
}
inline auto plan_for(ReviewEmbeddingConfiguration settings) noexcept {
    config::RuntimeConfig config;
    config.embedding_ollama_model_name.assign(std::exchange(settings.model, {}));
    config.embedding_ollama_keep_alive.assign(std::exchange(settings.keep_alive, {}));
    config.embedding_ollama_local_base_url.assign(std::exchange(settings.local_url, {}));
    config.embedding_ollama_remote_base_urls.assign(
        std::make_move_iterator(settings.remote_urls.begin()),
        std::make_move_iterator(settings.remote_urls.end()));
    config.embedding_ollama_remote_timeout_seconds = settings.remote_timeout;
    config.embedding_ollama_local_timeout_seconds = settings.local_timeout;
    config.embedding_ollama_fallback_cooldown_seconds = settings.cooldown;
    return o::routes(transfer::move(config));
}
inline void start(uv_loop_s* loop, ReviewEmbeddingConfiguration settings, std::string text,
                  std::unique_ptr<Reply> reply) noexcept {
    auto plan = plan_for(transfer::move(settings));
    if (!std::holds_alternative<o::Routes>(plan))
        return reply->finish({});
    auto initialized = http::Pool::create(loop, 1, {}, http::ProxyPolicy::direct);
    if (!initialized)
        return reply->finish({});
    flux_foundry::inplace_t<Work> initial;
    initial.emplace(Work{transfer::move(initialized).pool, transfer::move(reply),
                         std::get<o::Routes>(transfer::move(plan)), transfer::move(text)});
    auto access = lease::access::make_rw(*initial.get().owner);
    next(transfer::move(access), initial.steal());
}
}
