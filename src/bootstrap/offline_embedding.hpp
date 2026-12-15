#pragma once
#include "mounted_review.hpp"
#include "../history/embedding_facet.hpp"
#include <uv.h>

namespace pal::native_v1::bootstrap::offline_embedding {
namespace o = memory::ollama;
namespace m = memory::embedding_resume;
using Image = mounted_review::ImageBinding;
// Only the standalone maintenance command owns this loop. HTTP callbacks
// never enter a resident loop recursively or borrow a live database.
struct Delivery {
    std::optional<o::Outcome> result;
    std::optional<o::Routes> routes;
};
struct Receiver final : o::Completion, o::RouteReply {
    lease::access::exclusive_access<Delivery> delivery;
    explicit Receiver(decltype(delivery) value) : delivery(std::move(value)) {}
    void finish(o::PoolAccess pool, o::Outcome outcome) noexcept override {
        delivery->result.emplace(std::move(outcome));
        pool->shutdown();
    }
    void finish(o::PoolAccess pool, o::Delivery outcome) noexcept override {
        delivery->routes.emplace(std::move(outcome.routes));
        finish(std::move(pool), std::move(outcome.result));
    }
};
template <class Start> inline Delivery drive(Start start) noexcept {
    Delivery delivery;
    uv_loop_t loop{};
    if (uv_loop_init(&loop))
        return {};
    auto owner = http::Pool::create(loop, 1, {}, http::ProxyPolicy::direct);
    if (owner) {
        start(lease::access::make_rw(*owner.pool),
              std::make_unique<Receiver>(lease::access::make_rw(delivery)));
        uv_run(&loop, UV_RUN_DEFAULT);
        owner.pool.reset();
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    if (uv_loop_close(&loop))
        return {};
    return delivery;
}
struct Candidate {
    std::unique_ptr<Image> image;
    o::Routes routes;
    std::string digest;
    std::optional<o::Outcome> embed(std::vector<std::string> inputs) noexcept {
        auto delivery = drive([&](o::PoolAccess pool, std::unique_ptr<Receiver> reply) {
            o::submit(std::move(pool), std::move(routes), std::move(inputs), digest, 0,
                      std::move(reply));
        });
        if (!delivery.routes)
            return {};
        routes = std::move(*delivery.routes);
        return std::move(delivery.result);
    }
    m::Reply refresh(std::uint64_t count) noexcept {
        if (!count || count > 10000)
            return {false, "Invalid embedding batch size"};
        auto batch = image->private_collect(static_cast<std::uint32_t>(count));
        if (!batch)
            return {false, "Embedding candidate queue unavailable"};
        std::vector<std::string> inputs;
        for (auto& row : batch->rows)
            inputs.push_back(std::move(row.text));
        auto response = embed(std::move(inputs));
        if (!response)
            return {false, "Embedding transport receipt unavailable"};
        auto* rows = std::get_if<RefreshVectors>(&*response);
        auto error = ollama_query::reason(*response);
        if (!rows && error.empty())
            return {false, "Invalid embedding response"};
        auto written = image->private_publish(
            std::move(*batch), rows ? std::move(*rows) : RefreshVectors{}, std::move(error));
        if (written.code != refresh::Code::completed)
            return {false, written.diagnostic};
        auto summary = ir::Json::parse(written.state, nullptr, false);
        if (!summary.is_object() || !summary.contains("last_embedding_error") ||
            !summary["last_embedding_error"].is_string() || !summary.contains("refreshed") ||
            !summary["refreshed"].is_number_unsigned())
            return {false, "Invalid index refresh receipt"};
        return {true,
                summary["last_embedding_error"].get<std::string>(),
                {},
                {},
                summary["refreshed"].get<std::uint64_t>()};
    }
};
class Provider final : public m::Facet {
    std::string root_;
    ArchiveTokenizer tokenize_;
    std::optional<Candidate> candidate_;
    m::Reply open(m::Request input) noexcept {
        if (candidate_ || !input.configuration)
            return {false, "Embedding candidate configuration unavailable"};
        auto& cfg = *input.configuration;
        auto routes = o::routes(cfg, input.remote_only);
        auto* plan = std::get_if<o::Routes>(&routes);
        if (!plan || plan->targets.empty())
            return {false, "Embedding route configuration unavailable"};
        ReviewProviderSelection selection{
            root_,
            "sqlite_vec_l3",
            input.generation,
            {cfg.embedding_ollama_model_name, cfg.embedding_model_revision,
             cfg.embedding_text_processing_version, cfg.embedding_ollama_keep_alive,
             cfg.embedding_ollama_local_base_url, cfg.embedding_ollama_remote_base_urls,
             cfg.embedding_ollama_local_timeout_seconds,
             cfg.embedding_ollama_remote_timeout_seconds,
             cfg.embedding_ollama_fallback_cooldown_seconds}};
        auto location = native_bundle_directory();
        auto* directory = std::get_if<std::string>(&location);
        if (!directory)
            return {false, "Embedding bundle unavailable"};
        auto image = Image::load(*directory + "/sqlite_vec_l3.so", std::move(selection));
        if (!image)
            return {false, "Native physical embedding image unavailable"};
        auto identity = image->private_identity();
        if (!identity)
            return {false, "Native embedding candidate storage is unavailable"};
        if (input.action == m::Action::describe)
            return {true, {}, std::move(*identity)};
        if (input.generation.empty())
            return {false, "Missing embedding candidate"};
        if (input.digest.empty()) {
            auto result = drive([&](o::PoolAccess pool, std::unique_ptr<Receiver> reply) {
                o::health(std::move(pool), plan->targets.front().endpoint, std::move(reply));
            });
            if (!result.result)
                return {false, "Embedding digest observation unavailable"};
            auto* inventory = std::get_if<o::Inventory>(&*result.result);
            if (!inventory)
                return {false, ollama_query::reason(*result.result)};
            if (!inventory->available || inventory->digest.empty())
                return {false, "Pinned embedding model unavailable"};
            input.digest = std::move(inventory->digest);
        }
        candidate_.emplace(Candidate{std::move(image), std::move(*plan), input.digest});
        return {true, {}, std::move(*identity), std::move(input.digest)};
    }

  public:
    Provider(std::string root, ArchiveTokenizer tokenize)
        : root_(std::move(root)), tokenize_(std::move(tokenize)) {}
    m::Reply invoke(m::Request request) noexcept override {
        using Action = m::Action;
        if (request.action == Action::close) {
            candidate_.reset();
            return {true};
        }
        if (request.action == Action::describe || request.action == Action::open)
            return open(std::move(request));
        if (!candidate_)
            return {false, "Embedding facet has no candidate"};
        if (request.action == Action::prepare) {
            if (!candidate_->image->private_prepare(request.rebuild, tokenize_))
                return {false, "Embedding candidate preparation refused"};
            return {true};
        }
        if (request.action == Action::refresh)
            return candidate_->refresh(request.batch);
        if (request.action != Action::retrieval)
            return {false, "Unsupported embedding action"};
        auto result = candidate_->embed({std::move(request.text)});
        if (!result)
            return {false, "Embedding retrieval receipt unavailable"};
        auto* rows = std::get_if<RefreshVectors>(&*result);
        if (!rows)
            return {false, ollama_query::reason(*result)};
        if (!candidate_->image->private_search(std::move(request.document), request.batch,
                                               std::move(*rows)))
            return {false, "Representative vector retrieval failed"};
        return {true};
    }
};
}
