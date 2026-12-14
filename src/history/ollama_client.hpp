#pragma once
#include "ollama_codec.hpp"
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
    void finish(Outcome value) && noexcept {
        reply->finish(std::move(pool), std::move(value));
    }
};
struct Response {
    unsigned status = 0;
    std::string body;
};
struct Embed;
template <class Decode> struct Transfer {
    Job job;
    http::RequestId id;
    Response response;
    void pull() && noexcept {
        // next() only queues on this loop. Install the job after admission,
        // before yielding, so a refusal retains the exact reason and reply.
        struct Next final : http::Receiver {
            std::optional<Transfer> pending;
            ~Next() override {
                if (pending)
                    std::move(pending->job).finish(PullRefusal{http::NextAdmission::closed});
            }
            void resume(http::Observation&& value) noexcept override {
                auto transfer = std::move(*pending);
                pending.reset();
                std::move(transfer).accept(std::move(value));
            }
        };
        auto next = std::unique_ptr<Next>(new (std::nothrow) Next);
        if (!next) {
            job.pool->cancel(id);
            return std::move(job).finish(
                http::Failure{http::FailureKind::internal, http::SubmissionExtent::unknown});
        }
        auto* slot = next.get();
        auto admission = job.pool->next(id, http::ReceiverPin::own(std::move(next)));
        if (admission != http::NextAdmission::queued) {
            job.pool->cancel(id);
            return std::move(job).finish(PullRefusal{admission});
        }
        slot->pending.emplace(std::move(*this));
    }
    void accept(http::Observation value) && noexcept {
        if (auto fail = std::get_if<http::Failure>(&value))
            return std::move(job).finish(*fail);
        if (std::holds_alternative<http::Cancelled>(value))
            return std::move(job).finish(Cancelled{});
        if (auto head = std::get_if<http::Head>(&value))
            response.status = head->status;
        else if (auto chunk = std::get_if<http::Chunk>(&value))
            response.body += chunk->bytes;
        else if (std::holds_alternative<http::End>(value))
            return Decode{}(std::move(job), std::move(response));
        return std::move(*this).pull();
    }
};
template <class Decode> inline void send(Job job, Result<http::Request> wire) noexcept {
    if (auto failure = std::get_if<Failure>(&wire))
        return std::move(job).finish(*failure);
    auto result = job.pool->submit(std::get<http::Request>(std::move(wire)));
    if (auto error = std::get_if<http::Failure>(&result))
        return std::move(job).finish(*error);
    Transfer<Decode>{std::move(job), std::get<http::RequestId>(result), {}}.pull();
}
struct Embed {
    void operator()(Job job, Response response) noexcept {
        auto result =
            vectors(response.status, std::move(response.body), job.count, job.batch.dimension);
        if (auto error = std::get_if<Failure>(&result))
            return std::move(job).finish(*error);
        std::move(job).finish(std::get<Vectors>(std::move(result)));
    }
};
inline void embed(Job job) noexcept {
    auto wire = request(std::move(job.batch.endpoint), std::move(job.batch.texts));
    send<Embed>(std::move(job), std::move(wire));
}
struct Health {
    void operator()(Job job, Response response) noexcept {
        auto result =
            inventory(response.status, std::move(response.body), job.batch.endpoint.model);
        if (auto error = std::get_if<Failure>(&result))
            return std::move(job).finish(*error);
        std::move(job).finish(std::get<Inventory>(std::move(result)));
    }
};
struct CheckDigest {
    void operator()(Job job, Response response) noexcept {
        auto result = inventory(response.status, std::move(response.body), job.batch.endpoint.model,
                                std::move(job.batch.digest));
        if (auto error = std::get_if<Failure>(&result))
            return std::move(job).finish(*error);
        embed(std::move(job));
    }
};
}
inline void health(PoolAccess pool, Endpoint endpoint, std::unique_ptr<Completion> reply) noexcept {
    auto wire = request(endpoint, {});
    client::send<client::Health>(
        {std::move(pool), std::move(reply), {std::move(endpoint), {}, {}, 0}, 0}, std::move(wire));
}
inline void submit(PoolAccess pool, Batch batch, std::unique_ptr<Completion> reply) noexcept {
    auto count = batch.texts.size();
    if (!count)
        return reply->finish(std::move(pool), Vectors{});
    client::Job job{std::move(pool), std::move(reply), std::move(batch), count};
    if (!job.batch.digest)
        return client::embed(std::move(job));
    auto wire = request(job.batch.endpoint, {});
    client::send<client::CheckDigest>(std::move(job), std::move(wire));
}
}
