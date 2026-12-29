#include "history/ollama_routes.hpp"
#include <uv.h>
#include <cstdio>
using namespace pal::native_v1::memory::ollama;
namespace port = pal::native_v1::port;
namespace transfer = pal::native_v1::transfer;
namespace h = pal::native_v1::http;
struct Reply final {
    void finish(PoolAccess pool, Outcome result) noexcept {
        if (auto rows = std::get_if<Vectors>(&result)) {
            if (rows->empty())
                std::puts("empty");
            else if (*rows == Vectors{{1, 2}, {3, -4}})
                std::puts("vectors");
            else
                std::puts("unexpected");
        } else if (auto failure = std::get_if<Failure>(&result)) {
            if (failure->code == Error::digest_mismatch)
                std::puts("digest");
            else if (failure->code == Error::http_status && failure->status == 503)
                std::puts("status");
            else
                std::puts("decode");
        } else if (std::holds_alternative<h::Failure>(result))
            std::puts("transport");
        else if (std::holds_alternative<Cancelled>(result))
            std::puts("cancelled");
        else
            std::puts("refused");
        pool->shutdown();
    }
};
struct Routed final {
    void finish(PoolAccess pool, Delivery value) noexcept {
        auto candidates = value.routes.candidates(Clock::now());
        if (value.failures.size() != 1 || value.failures.front().index != 0 ||
            value.routes.targets.size() != 2)
            std::puts("attempts");
        else if (value.routes.remote_only && !value.selected &&
                 candidates == std::vector<std::size_t>{0} &&
                 std::holds_alternative<Failure>(value.result))
            std::puts("remote_only");
        else if (value.selected == 1 && candidates == std::vector<std::size_t>{1} &&
                 std::holds_alternative<Vectors>(value.result))
            std::puts("fallback");
        else
            std::puts("route");
        pool->shutdown();
    }
};
int main(int argc, char** argv) {
    if (argc != 3)
        return 1;
    uv_loop_t loop{};
    if (uv_loop_init(&loop))
        return 2;
    auto initialized = h::Pool::create(&loop, 1, {}, h::ProxyPolicy::direct);
    if (!initialized)
        return 3;
    std::string mode = argv[2];
    Batch batch{{argv[1], "bge-m3", "5m", 3000}, "pin", {"中文", "two"}, 2};
    if (mode == "empty")
        batch.texts.clear();
    if (mode == "plain")
        batch.digest.reset();
    if (mode == "remote_only" || mode == "fallback") {
        pal::native_v1::config::RuntimeConfig config;
        config.embedding_ollama_remote_base_urls.assign(
            {batch.endpoint.base_url + "/stale", batch.endpoint.base_url + "/stale/"});
        config.embedding_ollama_local_base_url.assign(batch.endpoint.base_url + "/good");
        auto plan = routes(transfer::move(config), mode == "remote_only");
        if (!std::holds_alternative<Routes>(plan))
            return 5;
        submit(lease::access::make_rw(*initialized.pool), std::get<Routes>(transfer::move(plan)),
               std::exchange(batch.texts, {}), batch.digest, 2, port::make<RouteReply, Routed>());
    } else
        submit(lease::access::make_rw(*initialized.pool), transfer::move(batch),
               port::make<Completion, Reply>());
    if (mode == "shutdown")
        initialized.pool->shutdown();
    uv_run(&loop, UV_RUN_DEFAULT);
    initialized.pool.reset();
    uv_run(&loop, UV_RUN_DEFAULT);
    return uv_loop_close(&loop) == 0 ? 0 : 4;
}
