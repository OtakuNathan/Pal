#pragma once
#include "sidecar_catalogue.hpp"
#include <fcntl.h>
#include <charconv>

namespace pal::native_v1::bootstrap::sidecar_host {
using ReadEvent = Once<TaskResponse>;
using EventRequest = std::function<bool(TaskQuery, TaskResponsePort)>;
class EventSource final : public TaskEventSource {
  transport::Socket pulse_;
  EventRequest post_;

public:
  EventSource(transport::Socket pulse, EventRequest post) : pulse_(std::move(pulse)), post_(std::move(post)) {}
  int descriptor() const noexcept override { return *pulse_; }
  bool asynchronous() const noexcept override { return true; }
  bool begin(TaskQuery job, TaskResponsePort done) noexcept override {
    if(job.claim.empty() && !job.selection) {
      char marker;
      ssize_t n;
      do { n = ::recv(*pulse_, &marker, 1, 0); } while(n < 0 && errno == EINTR);
      if((n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) || n == 0 || (n > 0 && marker != '1')) return false;
    }
    return post_(std::move(job), std::move(done));
  }
  TaskDecision select(TaskSelection) noexcept override { return TaskDecision::uncertain; }
  TaskRead take() noexcept override { return TaskPoll::failed; }
  TaskRead settle(std::string, TaskDisposition) noexcept override { return TaskPoll::failed; }
};
struct Origins {
  std::map<Id, channel::UserRoute> values;
  void release(Json const& detail) {
    if(!detail.is_object() || !detail.contains("released_origins")) return;
    auto const& returns = detail["released_origins"];
    if(!returns.is_array()) return;
    for(auto const& ticket : returns)
      if(ticket.is_number_unsigned()) values.erase(ticket.get<Id>());
  }
  std::optional<channel::UserRoute> lookup(std::string const& ticket) const {
    Id id{};
    auto result = std::from_chars(ticket.data(), ticket.data() + ticket.size(), id);
    if(result.ec != std::errc{} || result.ptr != ticket.data() + ticket.size()) return {};
    auto at = values.find(id);
    if(at == values.end()) return {};
    return at->second;
  }
};
inline TaskResponse read_event(Json value, bool selection, Origins const* origins, bool background = false) {
  if(value.is_number_unsigned()) {
    auto code = value.get<Id>();
    if(selection) return {TaskPoll::advanced, code > 0 && code <= 3 ? static_cast<TaskDecision>(code) : TaskDecision::uncertain};
    return {code <= (origins ? 4u : 5u) ? static_cast<TaskPoll>(code) : TaskPoll::failed, {}};
  }
  auto text = [](Json const& v) {
    if(!v.is_string()) return false;
    auto& line = v.get_ref<std::string const&>();
    return line.size() <= 16 * 1024 * 1024 && line.find('\0') == line.npos;
  };
  if(selection || !value.is_array() || value.size() != 7) return {};
  auto& body = value[2];
  if(background && !origins && body.is_array() && body.size() == 2 && body[0] == "observation") {
    if(!text(body[1]) || body[1] == "" || body[1].get_ref<std::string const&>().size() > 16384) return {};
    for(unsigned i : {0u, 1u})
      if(!text(value[i]) || value[i] == "" || value[i].get_ref<std::string const&>().size() > 256) return {};
    TaskNotice task{value[0], value[1], TaskObservation{body[1]}, {}};
    // A missing reply binding never defaults to the last active user.
    if(value[3] != "" || value[4] != "" || value[5] != "" || value[6] != "") {
      for(unsigned i : {3u, 4u, 5u, 6u})
        if(!text(value[i]) || value[i] == "") return {};
      task.route = {value[3], value[4], value[5], value[6], {}};
    }
    return {std::move(task), {}};
  }
  std::array<std::string, 7> fields;
  for(unsigned i : {0u, 1u, 3u, 4u, 5u, 6u}) {
    if(!text(value[i]) || value[i].get_ref<std::string const&>().empty()) return {};
    fields[i] = std::move(value[i].get_ref<std::string&>());
  }
  TaskNotice notice;
  notice.claim = std::move(fields[0]);
  notice.id = std::move(fields[1]);
  if(origins) {
    auto route = origins->lookup(fields[3]);
    if(!route) return {};
    notice.route = std::move(*route);
  } else notice.route = {std::move(fields[3]), std::move(fields[4]), std::move(fields[5]), std::move(fields[6]), {}};
  auto& content = value[2];
  if(text(content) && !content.get_ref<std::string const&>().empty()) notice.content = TaskContent{std::move(content.get_ref<std::string&>())};
  else {
    if(origins || !content.is_array() || !std::ranges::all_of(content, text)) return {};
    if(content.size() == 2 && (content[0] == "open" || content[0] == "resolve"))
      notice.content = TaskContent{TaskCard{content[0] == "open" ? TaskCardMode::open : TaskCardMode::resolve, content[1].get<std::string>()}};
    else if(content.size() == 3 && content[0].get_ref<std::string const&>().starts_with("bunshin:"))
      notice.content = TaskProposal{content[0], content[1], content[2]};
    else if(content.size() == 5) notice.content = TaskContent{TaskAttachment{content[0], content[1], content[2], content[3], content[4]}};
    else return {};
  }
  return {std::move(notice), {}};
}
struct EventTransfer {
  Endpoint port;
  Id attachment;
  bool selection;
  std::string buffer{};
  Once<Json> done;
  void pull(Json message) && noexcept {
    if(!port->active() || attachment != port->attachment()) return done(Json());
    auto endpoint = port;
    endpoint->request<sidecar::Task>(message.dump(), 30000, transport::ResponsePort{[request = std::move(*this)](transport::Response result) mutable {
                                       auto* receipt = std::get_if<sidecar::Receipt>(&result);
                                       if(!receipt || !receipt->accepted || receipt->body.empty() || (receipt->body[0] != 0 && receipt->body[0] != 1) ||
                                          (receipt->body[0] == 0 && receipt->body.size() != 524289) || receipt->body.size() > 524289 ||
                                          request.buffer.size() + receipt->body.size() > 32 * 1024 * 1024 + 1)
                                         return request.done(Json());
                                       request.buffer.append(receipt->body.data() + 1, receipt->body.size() - 1);
                                       if(!receipt->body[0]) return std::move(request).pull(Json{{"op", "next"}});
                                       request.done(Json::parse(request.buffer, nullptr, false));
                                     }});
  }
};
inline Json event_query(TaskQuery job) {
  if(job.selection) {
    auto& row = *job.selection;
    return {
        {"op", "select"},
        {"selection", Json::array({row.id, row.token, row.input ? Json(*row.input) : Json(nullptr), row.route.endpoint, row.route.channel, row.route.scope})}};
  }
  if(!job.claim.empty()) return {{"op", "settle"}, {"claim", job.claim}, {"disposition", static_cast<unsigned>(job.disposition)}};
  return {{"op", "take"}, {"background", job.background}};
}
}
