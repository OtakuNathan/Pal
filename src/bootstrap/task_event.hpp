#pragma once
#include "../execution/output_limit.hpp"
#include "../persistence/background_inbox.hpp"
#include "../channel/user_route.hpp"
#include "pal_native/port.hpp"
#include <functional>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1::bootstrap {
// Only an attached producer can transfer a notification. Each accepted
// packet carries a private, single-use settlement key distinct from the
// delivery's stable, public correlation.
struct TaskAttachment {
  std::string path, name, mime, caption, sha256;
};
enum class TaskCardMode { open, resolve, memory };
struct TaskCard {
  TaskCardMode mode;
  std::string projection;
};
struct TaskProposal {
  std::string batch, candidates, source;
};
struct TaskSelection {
  std::string id, token;
  std::optional<std::string> input;
  channel::UserRoute route;
};
enum class TaskDecision : unsigned { accepted = 1, refused, uncertain };
using TaskContent = std::variant<std::string, TaskAttachment, TaskCard>;
struct TaskObservation {
  std::string text;
};
struct TaskNotice {
  std::string claim, id;
  std::variant<TaskContent, TaskProposal, TaskObservation, std::vector<execution::ObservationItem>> content;
  channel::UserRoute route;
  std::optional<background::Confirmed> receipt{};
};
inline std::string notice_scope(channel::UserRoute const* route) {
  return ir::Json::array({route->endpoint, route->channel, route->scope}).dump();
}
enum class TaskPoll : unsigned { empty, advanced, retry, failed, retained, deferred };
enum class TaskDisposition : unsigned { accepted = 1, refused, uncertain };
using TaskRead = std::variant<TaskPoll, TaskNotice>;
struct TaskQuery {
  std::string claim;
  TaskDisposition disposition;
  std::optional<TaskSelection> selection;
  bool background{};
};
struct TaskResponse {
  TaskRead read = TaskPoll::failed;
  std::optional<TaskDecision> decision;
};
using TaskResponsePort = std::function<void(TaskResponse)>;
// Resident owns the two drains of one Hub inbox. A producer never binds
// a descriptor or a callback directly into the resident.
class TaskEventSource {
  using Self = TaskEventSource;
  struct Operations {
    int (*descriptor)(Self const*) noexcept;
    bool (*begin)(Self*, TaskQuery, TaskResponsePort) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  friend struct port::Release<Self>;
  explicit TaskEventSource(Operations const* ops) noexcept : ops_(ops) {}
  ~TaskEventSource() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {Box::template method<&Impl::descriptor>(),Box::template method<&Impl::begin>(),Box::destroy};
  }
public:
  TaskEventSource(TaskEventSource const&) = delete;
  TaskEventSource& operator=(TaskEventSource const&) = delete;
  int descriptor() const noexcept { return ops_->descriptor(this); }
  bool begin(TaskQuery query, TaskResponsePort reply) noexcept {
    return ops_->begin(this, transfer::move(query), transfer::move(reply));
  }
};
struct DeviceInputs {
  port::Owner<TaskEventSource> deliveries{}, model{};
};
}
