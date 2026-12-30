#pragma once
#include "../execution/output_limit.hpp"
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
    std::variant<TaskContent, TaskProposal, TaskObservation,
                 std::vector<execution::ObservationItem>>
        content;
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
// Asynchronous producers surrender the request to their own loop. A
// synchronous producer instead joins on the physical work lane. Bind
// exactly one protocol when the attachment is created.
class TaskEventSource {
    using Self = TaskEventSource;
    struct Sync {
        TaskDecision (*select)(Self*, TaskSelection) noexcept;
        TaskRead (*take)(Self*) noexcept;
        TaskRead (*settle)(Self*, std::string, TaskDisposition) noexcept;
    };
    using Begin = bool (*)(Self*, TaskQuery, TaskResponsePort) noexcept;
    struct Operations {
        int (*descriptor)(Self const*) noexcept;
        std::variant<Sync, Begin> delivery;
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Self>;
    explicit TaskEventSource(Operations const* ops) noexcept : ops_(ops) {}
    ~TaskEventSource() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        constexpr bool async = requires { &Impl::begin; };
        constexpr bool sync = requires {
            &Impl::select;
            &Impl::take;
            &Impl::settle;
        };
        static_assert(async != sync, "task event source must supply exactly one delivery protocol");
        if constexpr (async)
            return {Box::template method<&Impl::descriptor>(),
                    Begin{Box::template method<&Impl::begin>()}, Box::destroy};
        else
            return {Box::template method<&Impl::descriptor>(),
                    Sync{.select = Box::template method<&Impl::select>(),
                         .take = Box::template method<&Impl::take>(),
                         .settle = Box::template method<&Impl::settle>()},
                    Box::destroy};
    }

  public:
    TaskEventSource(TaskEventSource const&) = delete;
    TaskEventSource& operator=(TaskEventSource const&) = delete;
    int descriptor() const noexcept {
        return ops_->descriptor(this);
    }
    bool asynchronous() const noexcept {
        return std::holds_alternative<Begin>(ops_->delivery);
    }
    bool begin(TaskQuery query, TaskResponsePort reply) noexcept {
        auto* start = std::get_if<Begin>(&ops_->delivery);
        return start && (*start)(this, transfer::move(query), transfer::move(reply));
    }
    TaskDecision select(TaskSelection input) noexcept {
        auto* sync = std::get_if<Sync>(&ops_->delivery);
        return sync ? sync->select(this, transfer::move(input)) : TaskDecision::uncertain;
    }
    TaskRead take() noexcept {
        auto* sync = std::get_if<Sync>(&ops_->delivery);
        if (!sync)
            return TaskPoll::failed;
        return sync->take(this);
    }
    TaskRead settle(std::string claim, TaskDisposition disposition) noexcept {
        auto* sync = std::get_if<Sync>(&ops_->delivery);
        if (!sync)
            return TaskPoll::failed;
        return sync->settle(this, transfer::move(claim), disposition);
    }
};
}
