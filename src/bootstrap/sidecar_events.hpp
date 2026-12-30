#pragma once
#include "../include/pal_native/transfer.hpp"
#include "sidecar_session.hpp"
#include "task_event.hpp"
#include <fcntl.h>
#include "pal_native/read_range.hpp"
#include <charconv>

namespace pal::native_v1::bootstrap::sidecar_host {
using ReadEvent = Once<TaskResponse>;
using EventRequest = std::function<bool(TaskQuery, TaskResponsePort)>;
class EventSource final {
    transport::Socket pulse_;
    EventRequest post_;

  public:
    EventSource(transport::Socket pulse, EventRequest post)
        : pulse_(transfer::move(pulse)), post_(transfer::move(post)) {}
    int descriptor() const noexcept {
        return *pulse_;
    }
    bool begin(TaskQuery job, TaskResponsePort done) noexcept {
        if (job.claim.empty() && !job.selection) {
            char marker;
            ssize_t n;
            do {
                n = ::recv(*pulse_, &marker, 1, 0);
            } while (n < 0 && errno == EINTR);
            if ((n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) || n == 0 ||
                (n > 0 && marker != '1'))
                return false;
        }
        return post_(transfer::move(job), transfer::move(done));
    }
};
struct Origins {
    std::map<Id, channel::UserRoute> values;
    void release(Json const* detail) {
        if (!detail->is_object())
            return;
        auto returned = detail->find("released_origins");
        if (returned == detail->end() || !returned->is_array())
            return;
        for (auto ticket = returned->cbegin(); ticket != returned->cend(); ++ticket)
            if (ticket->is_number_unsigned())
                values.erase(ticket->get<Id>());
    }
    std::optional<channel::UserRoute> lookup(std::string_view ticket) const {
        Id id{};
        auto result = std::from_chars(ticket.data(), ticket.data() + ticket.size(), id);
        if (result.ec != std::errc{} || result.ptr != ticket.data() + ticket.size())
            return {};
        auto at = values.find(id);
        if (at == values.end())
            return {};
        return at->second;
    }
};
inline TaskResponse read_event(Json value, bool selection, Origins const* origins,
                               bool background) {
    if (value.is_number_unsigned()) {
        auto code = value.get<Id>();
        if (selection)
            return {TaskPoll::advanced, code > 0 && code <= 3 ? static_cast<TaskDecision>(code)
                                                              : TaskDecision::uncertain};
        return {code <= (origins ? 4u : 5u) ? static_cast<TaskPoll>(code) : TaskPoll::failed, {}};
    }
    if (selection || !value.is_array() || value.size() != 7)
        return {};
    auto text = [](Json const* input) {
        auto* line = input->get_ptr<std::string const*>();
        return line && line->size() <= 16 * 1024 * 1024 && line->find('\0') == line->npos;
    };
    auto take = [](Json* input) { return std::exchange(*input->get_ptr<std::string*>(), {}); };
    auto* content = &value[2];
    bool observation = background && !origins && content->is_array() && content->size() == 2 &&
                       (*content)[0] == "observation";
    for (unsigned i : {0u, 1u}) {
        if (!text(&value[i]) || value[i] == "")
            return {};
        if (observation && value[i].get_ptr<std::string const*>()->size() > 256)
            return {};
    }
    // Only a background observation may omit the full reply binding.
    bool unbound =
        observation && value[3] == "" && value[4] == "" && value[5] == "" && value[6] == "";
    if (!unbound)
        for (unsigned i : {3u, 4u, 5u, 6u})
            if (!text(&value[i]) || value[i] == "")
                return {};
    std::optional<channel::UserRoute> route;
    if (origins) {
        auto existing = origins->lookup(*value[3].get_ptr<const std::string*>());
        if (!existing)
            return {};
        route.emplace(*transfer::move(existing));
    } else if (unbound)
        route.emplace();
    else
        route.emplace(channel::UserRoute{
            take(&value[3]), take(&value[4]), take(&value[5]), take(&value[6]), {}});
    TaskNotice notice{take(&value[0]), take(&value[1]), {}, *transfer::move(route)};
    if (observation) {
        if (!text(&(*content)[1]) || (*content)[1] == "" ||
            (*content)[1].get_ptr<const std::string*>()->size() > 16384)
            return {};
        notice.content.emplace<TaskObservation>(TaskObservation{take(&(*content)[1])});
    } else if (origins && content->is_array()) {
        if (content->empty() || content->size() > 64)
            return {};
        std::vector<execution::ObservationItem> items;
        std::size_t remaining = 16 * 1024 * 1024;
        for (auto it = content->begin(); it != content->end(); ++it) {
            execution::ObservationItem item;
            if (it->is_array()) {
                if (it->size() != 3 || !text(&(*it)[0]) || !(*it)[1].is_number_unsigned() ||
                    !text(&(*it)[2]))
                    return {};
                auto limit = (*it)[1].get<std::uint64_t>();
                if (!limit || (*it)[2].get_ptr<const std::string*>()->size() > 16 * 1024)
                    return {};
                item.text.assign(take(&(*it)[0]));
                item.max_output_chars = execution::output_limit(limit);
                item.prefix.assign(take(&(*it)[2]));
            } else {
                if (!text(&*it))
                    return {};
                item.text.assign(take(&*it));
            }
            auto size = item.text.size() + item.prefix.size();
            if (!size || size > remaining)
                return {};
            remaining -= size;
            items.push_back(transfer::move(item));
        }
        notice.content.emplace<std::vector<execution::ObservationItem>>(transfer::move(items));
    } else if (text(content) && *content != "")
        notice.content.emplace<TaskContent>(take(content));
    else {
        if (origins || !content->is_array() ||
            !read_range::all(content->cbegin(), content->cend(), text))
            return {};
        if (content->size() == 2 && ((*content)[0] == "open" || (*content)[0] == "resolve"))
            notice.content.emplace<TaskContent>(
                TaskCard{(*content)[0] == "open" ? TaskCardMode::open : TaskCardMode::resolve,
                         take(&(*content)[1])});
        else if (content->size() == 3 &&
                 (*content)[0].get_ptr<const std::string*>()->starts_with("bunshin:"))
            notice.content.emplace<TaskProposal>(
                TaskProposal{take(&(*content)[0]), take(&(*content)[1]), take(&(*content)[2])});
        else if (content->size() == 5)
            notice.content.emplace<TaskContent>(
                TaskAttachment{take(&(*content)[0]), take(&(*content)[1]), take(&(*content)[2]),
                               take(&(*content)[3]), take(&(*content)[4])});
        else
            return {};
    }
    return {transfer::move(notice), {}};
}
inline TaskResponse read_event(Json value, bool selection, Origins const* origins) {
    return read_event(transfer::move(value), selection, origins, false);
}

struct EventTransfer {
    Endpoint port;
    Id attachment;
    std::string buffer{};
    Once<Json> done;
    void pull(Json message) noexcept {
        if (!port->active() || attachment != port->attachment())
            return done(Json());
        port->request<sidecar::Task>(
            message.dump(), 30000,
            transport::ResponsePort{
                EventTransfer{port, attachment, std::exchange(buffer, {}), done.take()}});
    }
    void operator()(transport::Response result) noexcept {
        auto* receipt = std::get_if<sidecar::Receipt>(&result);
        if (!receipt || !receipt->accepted || receipt->body.empty() ||
            (receipt->body[0] != 0 && receipt->body[0] != 1) ||
            (receipt->body[0] == 0 && receipt->body.size() != 524289) ||
            receipt->body.size() > 524289 ||
            buffer.size() + receipt->body.size() > 32 * 1024 * 1024 + 1)
            return done(Json());
        buffer.append(receipt->body.data() + 1, receipt->body.size() - 1);
        if (!receipt->body[0])
            return pull(Json{{"op", "next"}});
        done(Json::parse(buffer, nullptr, false));
    }
};
inline Json event_query(TaskQuery job) {
    if (job.selection) {
        auto row = *transfer::move(job).selection;
        return {{"op", "select"},
                {"selection",
                 Json::array({row.id, row.token, row.input ? Json(*row.input) : Json(nullptr),
                              row.route.endpoint, row.route.channel, row.route.scope})}};
    }
    if (!job.claim.empty())
        return {{"op", "settle"},
                {"claim", job.claim},
                {"disposition", static_cast<unsigned>(job.disposition)}};
    return {{"op", "take"}, {"background", job.background}};
}
}
