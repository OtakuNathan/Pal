#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "ollama_query.hpp"
#include "review_binding.hpp"
namespace pal::native_v1::bootstrap {
namespace refresh = memory::index_refresh;
struct IndexDispatch final {
    std::unique_ptr<mounted_review::ImageBinding> image;
    static std::string status_name(unsigned status) noexcept {
        switch (status) {
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 402:
            return "Payment Required";
        case 403:
            return "Forbidden";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 406:
            return "Not Acceptable";
        case 407:
            return "Proxy Authentication Required";
        case 408:
            return "Request Timeout";
        case 409:
            return "Conflict";
        case 410:
            return "Gone";
        case 411:
            return "Length Required";
        case 412:
            return "Precondition Failed";
        case 413:
            return "Content Too Large";
        case 414:
            return "URI Too Long";
        case 415:
            return "Unsupported Media Type";
        case 416:
            return "Range Not Satisfiable";
        case 417:
            return "Expectation Failed";
        case 418:
            return "I'm a Teapot";
        case 421:
            return "Misdirected Request";
        case 422:
            return "Unprocessable Content";
        case 423:
            return "Locked";
        case 424:
            return "Failed Dependency";
        case 425:
            return "Too Early";
        case 426:
            return "Upgrade Required";
        case 428:
            return "Precondition Required";
        case 429:
            return "Too Many Requests";
        case 431:
            return "Request Header Fields Too Large";
        case 451:
            return "Unavailable For Legal Reasons";
        case 500:
            return "Internal Server Error";
        case 501:
            return "Not Implemented";
        case 502:
            return "Bad Gateway";
        case 503:
            return "Service Unavailable";
        case 504:
            return "Gateway Timeout";
        case 505:
            return "HTTP Version Not Supported";
        case 506:
            return "Variant Also Negotiates";
        case 507:
            return "Insufficient Storage";
        case 508:
            return "Loop Detected";
        case 510:
            return "Not Extended";
        case 511:
            return "Network Authentication Required";
        default:
            return "Unknown Status";
        }
    }
    struct Publication final {
        std::unique_ptr<mounted_review::ImageBinding> image;
        RefreshBatch batch;
        bool migration;
        std::optional<RefreshVectors> vectors;
        std::string error;
        Publication(std::unique_ptr<mounted_review::ImageBinding> source, RefreshBatch prepared,
                    bool swap)
            : image(transfer::move(source)), batch(transfer::move(prepared)), migration(swap) {}
        refresh::Receipt invoke() noexcept {
            return image->apply(std::exchange(batch, {}),
                                vectors ? *std::exchange(vectors, {}) : RefreshVectors{},
                                std::exchange(error, {}), migration);
        }
    };
    struct Resume final {
        flux_foundry::inplace_t<Publication> pending;
        port::Owner<refresh::Reply> reply;
        std::unique_ptr<http::Pool> pool;
        Resume(Publication value, port::Owner<refresh::Reply> sink,
               std::unique_ptr<http::Pool> owner)
            : pending(transfer::move(value)), reply(transfer::move(sink)),
              pool(transfer::move(owner)) {}
        void finish(memory::ollama::PoolAccess access, memory::ollama::Delivery response) noexcept {
            access->shutdown();
            auto error = ollama_query::reason(&response.result);
            if (auto* f = std::get_if<memory::ollama::Failure>(&response.result)) {
                if (f->code == memory::ollama::Error::http_status) {
                    auto phrase = status_name(f->status);
                    error.assign("HTTPError: HTTP Error " + std::to_string(f->status) + ": " +
                                 phrase);
                }
            }
            auto* rows = std::get_if<RefreshVectors>(&response.result);
            if (!rows && error.empty())
                error.assign("Invalid index embedding receipt");
            auto effect = pending.steal();
            if (rows)
                effect.vectors.emplace(std::exchange(*rows, {}));
            effect.error.assign(transfer::move(error));
            reply->finish(port::make<refresh::Publication, Publication>(transfer::move(effect)));
        }
    };
    RefreshPlan prepared;
    bool migration;
    IndexDispatch(std::unique_ptr<mounted_review::ImageBinding> source, refresh::Request request,
                  bool swap)
        : image(transfer::move(source)),
          prepared(image ? image->prepare(transfer::move(request))
                         : RefreshPlan{refresh::Receipt{
                               refresh::Code::refused, {}, {}, "Index image retired"}}),
          migration(swap) {}
    void start(uv_loop_s* loop, port::Owner<refresh::Reply> reply) noexcept {
        auto finish = [this, sink = reply.get()](refresh::Receipt receipt) {
            image.reset();
            sink->finish(transfer::move(receipt));
        };
        if (auto* terminal = std::get_if<refresh::Receipt>(&prepared))
            return finish(std::exchange(*terminal, {}));
        auto batch = std::exchange(std::get<RefreshBatch>(prepared), {});
        if (batch.rows.empty())
            return reply->finish(port::make<refresh::Publication, Publication>(
                std::exchange(image, {}), transfer::move(batch), migration));
        auto plan = ollama_query::plan_for(image->settings());
        auto* routes = std::get_if<memory::ollama::Routes>(&plan);
        if (!routes)
            return finish({refresh::Code::refused,
                           {},
                           {},
                           "Memory index refresh embedding configuration unavailable."});
        auto initialized = http::Pool::create(loop, 1, {}, http::ProxyPolicy::direct);
        if (!initialized)
            return finish({refresh::Code::refused, {}, {}, "Memory index transport unavailable."});
        std::vector<std::string> texts;
        texts.reserve(batch.rows.size());
        for (auto row = batch.rows.begin(); row != batch.rows.end(); ++row)
            texts.push_back(std::exchange(row->text, {}));
        Publication effect(std::exchange(image, {}), transfer::move(batch), migration);
        auto access = lease::access::make_rw(*initialized.pool);
        auto resume = port::make<memory::ollama::RouteReply, Resume>(
            transfer::move(effect), transfer::move(reply), std::exchange(initialized.pool, {}));
        memory::ollama::submit(transfer::move(access),
                               std::get<memory::ollama::Routes>(transfer::move(plan)),
                               transfer::move(texts), {}, 0, std::exchange(resume, {}));
    }
};
struct MountedIndex final {
    refresh::Binding target;
    std::unique_ptr<mounted_review::ImageBinding> image;
    std::string path;
    MountedIndex(refresh::Binding value, std::unique_ptr<mounted_review::ImageBinding> source,
                 std::string location)
        : target(transfer::move(value)), image(transfer::move(source)),
          path(transfer::move(location)) {}
    MountedIndex(refresh::Binding value, std::unique_ptr<mounted_review::ImageBinding> source)
        : MountedIndex(transfer::move(value), transfer::move(source), {}) {}

    refresh::Binding binding() const noexcept {
        return target;
    }
    port::Owner<refresh::Dispatch> detach(refresh::Request request) noexcept {
        if (path.empty())
            return port::make<refresh::Dispatch, IndexDispatch>(std::exchange(image, {}),
                                                                transfer::move(request), false);
        return port::make<refresh::Dispatch, IndexDispatch>(image->operation(path),
                                                            transfer::move(request), true);
    }
    refresh::Receipt invoke(refresh::Request request) noexcept {
        if (!path.empty() && request.provider == target.provider && !request.limit &&
            request.retry_failed)
            return image->describe();
        return {refresh::Code::refused,
                target.provider,
                {},
                "Native index refresh requires its storage lane."};
    }
};
}
