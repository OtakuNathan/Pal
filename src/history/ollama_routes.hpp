#pragma once
#include "ollama_client.hpp"
#include "pal_native/runtime_config.hpp"
#include <chrono>
#include <set>

namespace pal::native_v1::memory::ollama {
using Clock = std::chrono::steady_clock;
struct Route {
    Endpoint endpoint;
    bool local;
    Clock::time_point retry_at{};
};
struct Routes {
    std::vector<Route> targets;
    std::chrono::milliseconds cooldown;
    bool remote_only = false;
    std::vector<std::size_t> candidates(Clock::time_point now) const noexcept {
        std::vector<std::size_t> active, cooled;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            auto const& target = targets[i];
            if (remote_only && target.local)
                continue;
            (target.retry_at > now ? cooled : active).push_back(i);
        }
        return active.empty() ? std::move(cooled) : std::move(active);
    }
};
namespace routing {
inline std::optional<std::uint32_t> millis(double seconds) noexcept {
    if (!std::isfinite(seconds) || seconds < 0 ||
        seconds * 1000 > std::numeric_limits<std::uint32_t>::max())
        return {};
    return static_cast<std::uint32_t>(seconds * 1000);
}
inline std::string normalize_url(std::string input) noexcept {
    auto start = input.find_first_not_of(" \t\r\n");
    if (start == input.npos)
        return {};
    input.erase(0, start);
    input.erase(input.find_last_not_of(" \t\r\n/") + 1);
    if (!input.empty() && input.find("://") == input.npos)
        input = "http://" + input;
    return input;
}
}
// Configuration has already passed the embedding URL policy. Do not
// change provider identity when a role disables its local endpoint.
inline Result<Routes> routes(config::RuntimeConfig config, bool remote_only = false) noexcept {
    auto cooldown = routing::millis(config.embedding_ollama_fallback_cooldown_seconds);
    auto remote = routing::millis(config.embedding_ollama_remote_timeout_seconds);
    auto local = routing::millis(config.embedding_ollama_local_timeout_seconds);
    if (!cooldown || !remote || !local || !*local || !*remote)
        return Failure{Error::invalid_configuration};
    Routes result{{}, std::chrono::milliseconds(*cooldown), remote_only};
    auto model = std::move(config.embedding_ollama_model_name);
    if (model.empty())
        model = "bge-m3";
    std::set<std::string> seen;
    for (auto& raw : config.embedding_ollama_remote_base_urls) {
        auto url = routing::normalize_url(std::move(raw));
        if (url.empty() || !seen.insert(url).second)
            continue;
        result.targets.push_back(
            {{std::move(url), model, config.embedding_ollama_keep_alive, *remote}, false});
    }
    auto url = routing::normalize_url(std::move(config.embedding_ollama_local_base_url));
    if (url.empty())
        url = "http://127.0.0.1:11434";
    result.targets.push_back(
        {{std::move(url), std::move(model), std::move(config.embedding_ollama_keep_alive), *local},
         true});
    if (remote_only && result.targets.size() == 1)
        return Failure{Error::invalid_configuration};
    return result;
}
struct Attempt {
    std::size_t index;
    std::variant<Failure, http::Failure> error;
};
struct Delivery {
    Routes routes;
    std::vector<Attempt> failures;
    std::optional<std::size_t> selected;
    Outcome result;
};
struct RouteReply {
    virtual void finish(PoolAccess, Delivery) noexcept = 0;
    virtual ~RouteReply() = default;
};
namespace routing {
struct Work {
    Routes plan;
    std::vector<std::size_t> order;
    std::vector<Attempt> failures;
    std::unique_ptr<RouteReply> reply;
    std::vector<std::string> texts;
    std::optional<std::string> digest;
    std::size_t dimension;
};
inline void dispatch(PoolAccess, Work) noexcept;
struct Receipt final : Completion {
    Work work;
    explicit Receipt(Work incoming) noexcept : work(std::move(incoming)) {}
    void finish(PoolAccess pool, Outcome result) noexcept override {
        auto index = work.order[work.failures.size()];
        auto& target = work.plan.targets[index];
        std::optional<std::size_t> selected;
        if (std::holds_alternative<Vectors>(result)) {
            target.retry_at = {};
            selected = index;
        } else {
            // Only endpoint-specific errors allow fallback. Shutdown, invalid
            // local input and failed pull admission must not start another call.
            if (auto error = std::get_if<Failure>(&result);
                error && error->code != Error::invalid_input &&
                error->code != Error::invalid_configuration)
                work.failures.push_back({index, *error});
            else if (auto transport = std::get_if<http::Failure>(&result);
                     transport && (transport->kind == http::FailureKind::network ||
                                   transport->kind == http::FailureKind::timeout ||
                                   transport->kind == http::FailureKind::protocol))
                work.failures.push_back({index, *transport});
            if (!work.failures.empty() && work.failures.back().index == index) {
                target.retry_at = Clock::now() + work.plan.cooldown;
                if (work.failures.size() < work.order.size())
                    return dispatch(std::move(pool), std::move(work));
            }
        }
        work.reply->finish(std::move(pool), {std::move(work.plan), std::move(work.failures),
                                             selected, std::move(result)});
    }
};
inline void dispatch(PoolAccess pool, Work work) noexcept {
    auto index = work.order[work.failures.size()];
    auto& target = work.plan.targets[index];
    Batch batch{target.endpoint, work.digest,
                work.failures.size() + 1 == work.order.size() ? std::move(work.texts) : work.texts,
                work.dimension};
    submit(std::move(pool), std::move(batch), std::make_unique<Receipt>(std::move(work)));
}
}
inline void submit(PoolAccess pool, Routes plan, std::vector<std::string> texts,
                   std::optional<std::string> digest, std::size_t dimension,
                   std::unique_ptr<RouteReply> reply) noexcept {
    auto order = plan.candidates(Clock::now());
    if (order.empty())
        return reply->finish(std::move(pool),
                             {std::move(plan), {}, {}, Failure{Error::invalid_configuration}});
    if (texts.empty())
        return reply->finish(std::move(pool), {std::move(plan), {}, {}, Vectors{}});
    routing::dispatch(std::move(pool), {std::move(plan),
                                        std::move(order),
                                        {},
                                        std::move(reply),
                                        std::move(texts),
                                        std::move(digest),
                                        dimension});
}
}
