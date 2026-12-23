#pragma once
#include "poll_owner.hpp"
#include "transport.hpp"
#include <deque>
namespace tg {
inline bool stale_edit(long status, const Json& row) {
    if (status != 400)
        return false;
    auto d = text(row, "description");
    for (auto& ch : d)
        if (ch >= 'A' && ch <= 'Z')
            ch = char(ch - 'A' + 'a');
    return d.ends_with("message to edit not found") || d.ends_with("message can not be edited") ||
           d.ends_with("message can't be edited");
}
inline bool unchanged(long status, const Json& row) {
    return status == 400 &&
           text(row, "description").find("message is not modified") != std::string::npos;
}
// Only repeat an idempotent removal on a retired approval. Never replay
// a decision, callback, new message or edit of a reusable panel.
struct Cleanup {
    struct Work {
        Json payload;
        unsigned attempts{};
        Clock::time_point due{};
    };
    Request request;
    std::deque<Work> jobs;
    bool empty() const {
        return jobs.empty();
    }
    void retire(Json chat, uint64_t id, std::string reason = {}) {
        if (jobs.size() >= 64) {
            std::fprintf(stderr, "telegram keyboard cleanup queue full\n");
            return;
        }
        Json payload = {{"chat_id", std::move(chat)},
                        {"message_id", id},
                        {"reply_markup", {{"inline_keyboard", Json::array()}}}};
        if (reason == "expired" || reason == "cancelled")
            payload["text"] =
                std::string(reason == "expired" ? "Approval expired." : "Approval cancelled.") +
                " No authorization was granted.";
        jobs.push_back({std::move(payload)});
    }
    int timeout() const {
        if (request.active() || empty())
            return 1000;
        auto delta = jobs.front().due - Clock::now();
        return int(std::clamp<int64_t>(std::chrono::ceil<std::chrono::milliseconds>(delta).count(),
                                       0, 1000));
    }
    void pump(Http& io, const std::string& url) {
        if (empty() || request.active() || timeout())
            return;
        auto& job = jobs.front();
        ++job.attempts;
        if (!request.start(
                io,
                url + (job.payload.contains("text") ? "editMessageText" : "editMessageReplyMarkup"),
                job.payload, 3)) {
            std::fprintf(stderr, "telegram keyboard cleanup unavailable\n");
            jobs.pop_front();
        }
    }
    void finish(CURLcode code) {
        auto status = request.status_code();
        auto row = request.result(code);
        auto job = std::move(jobs.front());
        jobs.pop_front();
        if ((row.is_object() && row["ok"] == true) || unchanged(status, row) ||
            stale_edit(status, row))
            return;
        uint64_t seconds = 0;
        if (row.is_object() && row["parameters"].is_object())
            seconds = number(row["parameters"]["retry_after"]);
        if (job.attempts >= 3 || seconds > 10 ||
            (code == CURLE_OK && status < 500 && status != 429 && status != 408)) {
            std::fprintf(stderr, "telegram approval cleanup unconfirmed after %u attempt(s)\n",
                         job.attempts);
            return;
        }
        job.due = Clock::now() + std::chrono::milliseconds(std::max<uint64_t>(
                                     250u << (job.attempts - 1), 1000 * seconds));
        auto it = std::find_if(jobs.begin(), jobs.end(),
                               [&](auto& other) { return other.due > job.due; });
        jobs.insert(it, std::move(job));
    }
};
} // namespace tg
