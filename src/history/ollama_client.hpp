#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "ollama_codec.hpp"
#include "pal_native/http.hpp"
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif
#include <lease/lease.hpp>

namespace pal::native_v1::memory::ollama {
// The calling lane owns the direct HTTP pool until the last completion.
// Exclusive access travels with one batch, including its digest probe.
using PoolAccess = lease::access::exclusive_access<http::Pool>;
struct Cancelled {};
struct PullRefusal {
    http::NextAdmission reason;
};
using Outcome = std::variant<Vectors, Inventory, Failure, http::Failure, Cancelled, PullRefusal>;
struct Completion {
    virtual void finish(PoolAccess, Outcome) noexcept = 0;
    virtual ~Completion() = default;
};
struct Batch {
    Endpoint endpoint;
    std::optional<std::string> digest;
    std::vector<std::string> texts;
    std::size_t dimension = 0;
};
namespace client {
struct Job {
    PoolAccess pool;
    std::unique_ptr<Completion> reply;
    Batch batch;
    std::size_t count;
};
inline void finish(Job job, Outcome value) noexcept {
    auto reply = std::exchange(job.reply, nullptr);
    reply->finish(transfer::move(job).pool, transfer::move(value));
}
struct Response {
    unsigned status = 0;
    std::string body;
};
struct Embed;
template <class Decode> struct Transfer {
    Job job;
    http::RequestId id;
    Response response;
    static void pull(Transfer current) noexcept {
        // Keep the job until the pool accepts this pull. Rejection returns
        // the exact admission reason without borrowing a transferred receiver.
        struct Next final : http::Receiver {
            flux_foundry::inplace_t<Transfer> pending;
            ~Next() override {
                if (pending)
                    finish(pending.steal().job, PullRefusal{http::NextAdmission::closed});
            }
            void resume(http::Observation value) noexcept override {
                Transfer::accept(pending.steal(), transfer::move(value));
            }
        };
        auto next = storage::try_owner<Next>();
        if (!next) {
            current.job.pool->cancel(current.id);
            return finish(
                transfer::move(current).job,
                http::Failure{http::FailureKind::internal, http::SubmissionExtent::unknown});
        }
        auto id = current.id;
        next->pending.emplace(transfer::move(current));
        auto admission = next->pending.get().job.pool->try_next(id, &next);
        if (admission == http::NextAdmission::queued)
            return;
        auto refused = next->pending.steal();
        refused.job.pool->cancel(id);
        finish(transfer::move(refused).job, PullRefusal{admission});
    }
    static void accept(Transfer current, http::Observation value) noexcept {
        if (auto fail = std::get_if<http::Failure>(&value))
            return finish(transfer::move(current).job, *fail);
        if (std::holds_alternative<http::Cancelled>(value))
            return finish(transfer::move(current).job, Cancelled{});
        if (auto head = std::get_if<http::Head>(&value))
            current.response.status = head->status;
        else if (auto chunk = std::get_if<http::Chunk>(&value))
            current.response.body += chunk->bytes;
        else if (std::holds_alternative<http::End>(value)) {
            auto reply = std::exchange(current.response, {});
            return Decode{}(transfer::move(current).job, transfer::move(reply));
        }
        return pull(transfer::move(current));
    }
};
template <class Decode> inline void send(Job job, Result<WireRequest> wire) noexcept {
    if (auto failure = std::get_if<Failure>(&wire))
        return finish(transfer::move(job), *failure);
    auto req = std::get<WireRequest>(transfer::move(wire));
    auto result = job.pool->submit(http::Request{
        std::exchange(req.method, {}), std::exchange(req.url, {}), std::exchange(req.headers, {}),
        std::exchange(req.body, {}), http::Framing::bytes, req.timeout_ms});
    if (auto error = std::get_if<http::Failure>(&result))
        return finish(transfer::move(job), *error);
    Transfer<Decode>::pull({transfer::move(job), std::get<http::RequestId>(result), {}});
}
struct Embed {
    void operator()(Job job, Response response) noexcept {
        auto result = vectors(response.status, std::exchange(response.body, {}), job.count,
                              job.batch.dimension);
        if (auto error = std::get_if<Failure>(&result))
            return finish(transfer::move(job), *error);
        finish(transfer::move(job), std::get<Vectors>(transfer::move(result)));
    }
};
inline void embed(Job job) noexcept {
    auto wire = request(std::exchange(job.batch.endpoint, {}), std::exchange(job.batch.texts, {}));
    send<Embed>(transfer::move(job), transfer::move(wire));
}
struct Health {
    void operator()(Job job, Response response) noexcept {
        auto result =
            inventory(response.status, std::exchange(response.body, {}), job.batch.endpoint.model);
        if (auto error = std::get_if<Failure>(&result))
            return finish(transfer::move(job), *error);
        finish(transfer::move(job), std::get<Inventory>(transfer::move(result)));
    }
};
struct CheckDigest {
    void operator()(Job job, Response response) noexcept {
        auto result = inventory(response.status, std::exchange(response.body, {}),
                                job.batch.endpoint.model, std::exchange(job.batch.digest, {}));
        if (auto error = std::get_if<Failure>(&result))
            return finish(transfer::move(job), *error);
        embed(transfer::move(job));
    }
};
}
inline void health(PoolAccess pool, Endpoint endpoint, std::unique_ptr<Completion> reply) noexcept {
    auto wire = request(endpoint, {});
    client::send<client::Health>(
        {transfer::move(pool), transfer::move(reply), {transfer::move(endpoint), {}, {}, 0}, 0},
        transfer::move(wire));
}
inline void submit(PoolAccess pool, Batch batch, std::unique_ptr<Completion> reply) noexcept {
    auto count = batch.texts.size();
    if (!count)
        return reply->finish(transfer::move(pool), Vectors{});
    client::Job job{transfer::move(pool), transfer::move(reply), transfer::move(batch), count};
    if (!job.batch.digest)
        return client::embed(transfer::move(job));
    auto wire = request(job.batch.endpoint, {});
    client::send<client::CheckDigest>(transfer::move(job), transfer::move(wire));
}
}
