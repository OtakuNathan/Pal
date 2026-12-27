#pragma once
#include "../channel/user_route.hpp"
#include <memory>
#include <functional>
#include <string>
#include <variant>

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
    std::variant<TaskContent, TaskProposal, TaskObservation> content;
    channel::UserRoute route;
};
enum class TaskPoll : unsigned { empty, advanced, retry, failed, retained, deferred };
enum class TaskDisposition : unsigned { accepted = 1, refused, uncertain };
using TaskRead = std::variant<TaskPoll, TaskNotice>;
// A descriptor can be reused immediately after retirement. Bind every
// callback to the producer registration, independent of route changes.
struct TaskEventBinding {
    int descriptor = -2;
    std::string registration;
};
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
class TaskEventSource {
  public:
    virtual ~TaskEventSource() = default;
    virtual int descriptor() const noexcept = 0;
    virtual bool asynchronous() const noexcept {
        return false;
    }
    virtual bool begin(TaskQuery, TaskResponsePort) noexcept {
        return false;
    }
    virtual TaskDecision select(TaskSelection) noexcept = 0;
    virtual TaskRead take() noexcept = 0;
    virtual TaskRead settle(std::string claim, TaskDisposition disposition) noexcept = 0;
};
}
