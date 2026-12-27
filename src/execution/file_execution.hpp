#pragma once
#include <utility>
#include "file_retained_slots.hpp"
#include "file_registry.hpp"
#include "file_read_service.hpp"
#include "file_helper_intents.hpp"
#include <variant>
#include <sys/socket.h>
#include <unistd.h>
#define SM_DEF "file_execution_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "file_notify_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "file_execution_owner_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::execution::file_execution {
using file_commit::require;
#define PAL_FILE_FLOW(Name, Definition)                                                            \
    struct Name final : jacquard::Definition::Machine<Name> {                                      \
        struct Rules {                                                                             \
            template <State F, Event E, State T>                                                   \
            constexpr bool operator()(trans_t<F, E, T>, Name&) const noexcept {                    \
                return true;                                                                       \
            }                                                                                      \
        };                                                                                         \
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;    \
    };                                                                                             \
    static_assert(Name::validate_rulebook())
PAL_FILE_FLOW(Flow, FileExecutionPhase);
PAL_FILE_FLOW(Notify, FileNotifyPhase);
PAL_FILE_FLOW(Lifetime, FileExecutionOwnerPhase);
#undef PAL_FILE_FLOW
// Transport admission is distinct from scoped business admission. The Begin
// and typed payload enter as owning Portal values, before any filesystem work.
struct Request {
    std::uint64_t kind = 0; // registry execute, synchronize, drain/close, local store execute
    file_registry::Begin begin;
    std::optional<file_read::Request> read;
    std::optional<file_mutation::Request> mutation;
    std::optional<file_registry::Sync> sync;
    bool helper = false;
    std::uint64_t notice_fd = 0;
};
enum class FeedbackKind : std::uint64_t { delivery, helper_claim, helper_finish };
struct Feedback {
    Ticket task;
    std::uint64_t kind = 0;
    std::optional<logical::Delivery> delivery;
    std::uint64_t helper_kind = 0;
    bool directory_synced = false;
};
struct Output {
    logical::Code code = logical::Code::ok;
    file_registry::Error policy = file_registry::Error::none;
    // monostate is an admitted input-validation result supplied by the host
    // presentation layer; it has performed no filesystem work.
    using Value = std::variant<std::monostate, file_read::Result, file_mutation::Result,
                               file_mutation::Prepared, file_mutation::Claimed,
                               std::optional<file_registry::Effect>>;
    Value value;
};
inline constexpr std::size_t work_capacity = 32;
// Drain admission has a dedicated credit even when every work credit is held.
using Slots = RetainedSlots<Output, Feedback, work_capacity + 1>;
struct Submission {
    logical::Code code = logical::Code::ok;
    Ticket task{};
};
struct Work {
    Ticket task;
    file_cancellation::Control control;
    std::variant<file_read::Request, file_mutation::Request> request;
    bool helper = false;
};
struct Host {
    void* route = nullptr; // Stable lane ABI route, pinned until poll/work join.
    void (*progress)(void*, Ticket) noexcept = nullptr;
    void (*release)(void*) noexcept = nullptr;
};
class Dispatcher final {
  public:
    static constexpr std::size_t capacity = work_capacity + 1;
    enum class Wake : unsigned char { ready = 1, refused = 2, closed = 3 };
    struct Node {
        Request request;
        Ticket task;
        file_cancellation::Control control;
        Host host;
        Flow phase;
        Notify notice;
        uv_poll_t poll{};
        int fd = -1, notice_error = 0;
        std::uint64_t order = 0, ticket = 0, helper = 0;
        logical::StoreNumber store{};
        std::optional<file_registry::Effect> effect;
        std::size_t round = 0;
        bool claimed = false;
        explicit Node(Request value, Ticket number, file_cancellation::Control cancellation,
                      Host route, int descriptor) noexcept
            : request(std::move(value)), task(number), control(std::move(cancellation)),
              host(route), fd(descriptor) {}
        ~Node() {
            if (phase.state() == Flow::State::Queued && notice.state() == Notify::State::Unopened) {
                require(phase.dispatch<Flow::Event::Drop>());
                require(notice.dispatch<Notify::Event::Refuse>());
            }
            require(phase.state() == Flow::State::Done && notice.state() == Notify::State::Closed);
            if (fd >= 0)
                ::close(fd);
        }
        std::string_view scope() const noexcept {
            return request.kind == 1 && request.sync ? request.sync->scope : request.begin.scope;
        }
    };

  private:
    Slots* slots_; // Stable resource inventory, owned by the joined lane.
    std::array<std::unique_ptr<Node>, capacity> nodes_{};
    Lifetime lifetime_;
    std::uint64_t next_ = 1;
    static bool send(Node& node, Wake value) noexcept {
        auto byte = static_cast<unsigned char>(value);
        int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        return ::send(node.fd, &byte, 1, flags) == 1;
    }
    static bool peer_gone(Node const& node) noexcept {
        char byte;
        auto result = ::recv(node.fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        return result >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
    }
    static void changed(uv_poll_t* poll, int status, int events) noexcept {
        auto* node = static_cast<Node*>(poll->data);
        // The descriptor is a wake channel only. EOF, not an arbitrary timeout,
        // withdraws a caller's interest. Physical work still joins on FF.
        if (status)
            node->notice_error = status;
        if (status || peer_gone(*node))
            node->host.progress(node->host.route, node->task);
        (void)events;
    }
    static void closed(uv_handle_t* handle) noexcept {
        auto* node = static_cast<Node*>(handle->data);
        require(node->notice.dispatch<Notify::Event::Join>());
        if (node->fd >= 0)
            ::close(std::exchange(node->fd, -1));
        node->host.progress(node->host.route, node->task);
    }
    void close_notice(Node& node) noexcept {
        if (node.notice.state() != Notify::State::Opened)
            return;
        require(node.notice.dispatch<Notify::Event::Close>());
        uv_poll_stop(&node.poll);
        uv_close(reinterpret_cast<uv_handle_t*>(&node.poll), closed);
    }
    template <class Call> static auto legacy(Call call) noexcept -> decltype(call()) {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        try {
            return call();
        } catch (...) {
            return {logical::Code::allocation_failed};
        }
#else
        return call();
#endif
    }
    void publish(Node& node, Output output, bool again = false) noexcept {
        node.round = output.value.index();
        require(slots_->publish(node.task, std::move(output), again));
        require(node.phase.dispatch<Flow::Event::Complete>());
        if (!send(node, Wake::ready))
            close_notice(node);
    }
    void finish_scope(Node& node, file_registry::Registry& registry,
                      std::optional<logical::Delivery> delivery = {}) noexcept {
        if (!node.ticket)
            return;
        auto result = legacy([&] {
            return registry.finish_inplace(node.request.begin.scope, node.ticket,
                                           std::move(delivery));
        });
        if (result.code != logical::Code::ok || result.value != file_registry::Error::none)
            (void)registry.finish_inplace(node.request.begin.scope, node.ticket, {});
        node.ticket = 0;
    }

  public:
    explicit Dispatcher(Slots* slots) noexcept : slots_(slots) {
        require(slots_ != nullptr);
    }
    Dispatcher(Dispatcher const&) = delete;
    ~Dispatcher() {
        for (auto const& node : nodes_)
            require(!node);
    }
    Node* find(Ticket ticket) noexcept {
        if (ticket.slot >= capacity)
            return nullptr;
        auto* node = nodes_[ticket.slot].get();
        return node && node->task == ticket ? node : nullptr;
    }
    file_cancellation::Control control(Ticket task) noexcept {
        auto* node = find(task);
        return node ? node->control : file_cancellation::Control{};
    }
    bool accepting() const noexcept {
        return lifetime_.state() == Lifetime::State::Open;
    }
    void enqueue(uv_loop_t* loop, std::unique_ptr<Node> node) noexcept {
        require(node && !nodes_[node->task.slot]);
        auto refuse = [&](Wake wake) noexcept {
            send(*node, wake);
            require(node->phase.dispatch<Flow::Event::Drop>());
            require(node->notice.dispatch<Notify::Event::Refuse>());
            require(slots_->refuse(node->task));
            auto host = node->host;
            node.reset();
            host.release(host.route);
        };
        if (node->request.kind > 3 || lifetime_.state() == Lifetime::State::Stopping ||
            lifetime_.state() == Lifetime::State::Closed ||
            (!accepting() && node->request.kind != 2)) {
            refuse(Wake::closed);
            return;
        }
        if (!next_) {
            refuse(Wake::refused);
            return;
        }
        if (uv_poll_init_socket(loop, &node->poll, node->fd) != 0) {
            refuse(Wake::refused);
            return;
        }
        require(node->notice.dispatch<Notify::Event::Open>());
        node->poll.data = node.get();
        auto* live = node.get();
        if (live->request.kind == 3) {
            if (live->request.read)
                live->store = live->request.read->store;
            else if (live->request.mutation)
                live->store = live->request.mutation->store;
        }
        live->order = next_++;
        nodes_[live->task.slot] = std::move(node);
        if (live->request.kind == 2 && accepting())
            require(lifetime_.dispatch<Lifetime::Event::Close>());
        if (auto status = uv_poll_start(&live->poll, UV_READABLE, changed)) {
            live->notice_error = status;
            close_notice(*live);
        }
    }
    // Owner loans end before Work is started: inline FF refusal/completion may
    // re-enter the lane and must never re-enter a mutable Dispatcher Lease.
    std::optional<Work> next(file_registry::Registry& registry,
                             logical::StorePool& stores) noexcept {
        std::array<bool, capacity> seen{};
        for (std::size_t attempt = 0; attempt < capacity; ++attempt) {
            Node* chosen = nullptr;
            for (std::size_t i = 0; i < capacity; ++i)
                if (!seen[i] && nodes_[i] && nodes_[i]->phase.state() == Flow::State::Queued &&
                    (!chosen || nodes_[i]->order < chosen->order))
                    chosen = nodes_[i].get();
            if (!chosen)
                return {};
            auto& node = *chosen;
            seen[node.task.slot] = true;
            bool older = false;
            for (auto const& other : nodes_) {
                if (!other || other.get() == &node)
                    continue;
                if (node.request.kind == 2)
                    older |= other->request.kind != 2;
                else {
                    bool same = other->scope() == node.scope();
                    if (node.request.kind == 3 || other->request.kind == 3)
                        same = node.request.kind == 3 && other->request.kind == 3 && same &&
                               node.store == other->store;
                    const bool held = other->phase.state() != Flow::State::Ack &&
                                      other->phase.state() != Flow::State::Done;
                    older |= other->order < node.order && same &&
                             (other->phase.state() == Flow::State::Queued ||
                              (node.request.kind == 3 && held));
                }
            }
            if (older)
                continue;
            if (node.request.kind == 2) {
                auto result = legacy([&] { return registry.close(stores); });
                if (result.code == logical::Code::ok && result.value == file_registry::Error::busy)
                    continue;
                if (result.code == logical::Code::ok &&
                    result.value == file_registry::Error::none &&
                    lifetime_.state() == Lifetime::State::Draining)
                    require(lifetime_.dispatch<Lifetime::Event::Join>());
                publish(node, {result.code, result.value, {}});
                continue;
            }
            if (node.request.kind == 1) {
                if (!node.request.sync) {
                    publish(node, {logical::Code::invalid});
                    continue;
                }
                auto result =
                    legacy([&] { return registry.sync(stores, std::move(*node.request.sync)); });
                if (result.code == logical::Code::ok && result.value == file_registry::Error::busy)
                    continue;
                publish(node, {result.code, result.value, {}});
                continue;
            }
            auto cancellation = file_cancellation::kind(&node.control);
            if (cancellation != file_cancellation::Kind::none) {
                Output output;
                if (node.request.begin.action == "read")
                    output.value = file_read::RenderOperation::cancelled_result(cancellation);
                else
                    output.value = file_mutation::Result{{}, cancellation};
                publish(node, std::move(output));
                continue;
            }
            if (node.request.kind == 3) {
                if (!node.request.begin.args_valid ||
                    (node.request.begin.action != "read" && node.request.begin.action != "write" &&
                     node.request.begin.action != "edit")) {
                    publish(node, {logical::Code::invalid});
                    continue;
                }
                if (node.request.read && node.request.begin.action == "read" &&
                    node.request.read->session == node.scope()) {
                    require(node.phase.dispatch<Flow::Event::Start>());
                    return Work{node.task, node.control, std::move(*node.request.read), false};
                }
                if (node.request.mutation && node.request.begin.action != "read" &&
                    node.request.mutation->authority.file.session == node.scope()) {
                    require(node.phase.dispatch<Flow::Event::Start>());
                    return Work{node.task, node.control, std::move(*node.request.mutation),
                                node.request.helper};
                }
                if (node.request.read || node.request.mutation)
                    publish(node, {logical::Code::invalid});
                else
                    publish(node, {}); // Host-only input diagnostic; no filesystem work.
                continue;
            }
            auto result = legacy([&] {
                return registry.begin(stores, std::move(node.request.begin), node.control);
            });
            if (result.code == logical::Code::ok &&
                result.value.error == file_registry::Error::busy)
                continue;
            if (result.code != logical::Code::ok ||
                result.value.error != file_registry::Error::none) {
                publish(node, {result.code, result.value.error, {}});
                continue;
            }
            node.ticket = result.value.ticket;
            node.store = result.value.store;
            if (node.request.begin.action == "read" && node.request.read) {
                auto request = std::move(*node.request.read);
                request.store = node.store;
                request.display_visible = std::move(result.value.visible);
                request.cache_is_display = true;
                request.defer = true;
                if (request.session != node.request.begin.scope) {
                    publish(node, {logical::Code::invalid});
                    continue;
                }
                require(node.phase.dispatch<Flow::Event::Start>());
                return Work{node.task, node.control, std::move(request), false};
            }
            if (node.request.begin.action != "read" && node.request.mutation) {
                auto request = std::move(*node.request.mutation);
                request.store = node.store;
                request.authority.visible = std::move(result.value.visible);
                request.text.mode = node.request.begin.action == "edit" ? 1 : 0;
                if (request.authority.file.session != node.request.begin.scope) {
                    publish(node, {logical::Code::invalid});
                    continue;
                }
                require(node.phase.dispatch<Flow::Event::Start>());
                return Work{node.task, node.control, std::move(request), node.request.helper};
            }
            publish(node, {}); // Shared host input validation, after native scope policy.
        }
        return {};
    }
    void complete(Ticket task, Output output) noexcept {
        auto* node = find(task);
        if (!node)
            return;
        if (node->phase.state() == Flow::State::Detached) {
            require(node->phase.dispatch<Flow::Event::Complete>());
            return;
        }
        require(node->phase.state() == Flow::State::Running);
        if (auto* mutation = std::get_if<file_mutation::Result>(&output.value);
            mutation && mutation->context)
            retain(task, *mutation->context);
        publish(*node, std::move(output));
    }
    void offer_helper(Ticket task, logical::Receipt<file_mutation::Prepared> prepared) noexcept {
        auto* node = find(task);
        if (!node)
            return;
        if (prepared.code != logical::Code::ok) {
            complete(task, {prepared.code});
            return;
        }
        node->helper = prepared.value.intent;
        if (!node->helper && prepared.value.refusal) {
            complete(task, {logical::Code::ok, file_registry::Error::none,
                            std::move(*prepared.value.refusal)});
            return;
        }
        complete(task, {prepared.code, file_registry::Error::none, std::move(prepared.value)});
    }
    void retain(Ticket task, file_mutation::Context const& value) noexcept {
        auto* node = find(task);
        if (node)
            node->effect.emplace(
                file_registry::Effect{value.effect, static_cast<std::uint64_t>(value.failure),
                                      value.owner_code, value.plan.after_digest, value.plan.total});
    }
    bool uses_store(logical::StoreNumber store) const noexcept {
        for (auto const& node : nodes_) {
            if (!node || node->request.kind != 3 || node->store != store)
                continue;
            if (node->phase.state() == Flow::State::Queued ||
                node->phase.state() == Flow::State::Running ||
                node->phase.state() == Flow::State::Detached || node->helper)
                return true;
        }
        return false;
    }
    bool cancel(file_registry::Cancel const& request) noexcept {
        for (auto const& node : nodes_) {
            if (!node || (node->request.kind != 0 && node->request.kind != 3) ||
                (node->request.kind == 0 && node->phase.state() != Flow::State::Queued) ||
                node->request.begin.scope != request.scope ||
                node->request.begin.operation != request.operation ||
                file_cancellation::kind(&node->control) != file_cancellation::Kind::none)
                continue;
            node->control->cancel();
            return true;
        }
        return false;
    }
    // The EOF route calls this even when a user abandoned a ready response.
    // Running work is detached and cancelled on FF, then physically joined.
    void progress(Ticket task, file_registry::Registry& registry,
                  file_mutation::Intents& helpers) noexcept {
        auto* node = find(task);
        if (!node)
            return;
        bool lost = (lifetime_.state() == Lifetime::State::Stopping && !node->claimed) ||
                    node->notice_error || node->notice.state() != Notify::State::Opened ||
                    peer_gone(*node);
        if (lost && node->phase.state() != Flow::State::Done &&
            node->phase.state() != Flow::State::Detached) {
            if (!slots_->withdraw(task))
                return;
            if (node->control)
                node->control->cancel();
            require(node->phase.dispatch<Flow::Event::Drop>());
            close_notice(*node);
        }
        if (node->phase.state() != Flow::State::Done ||
            node->notice.state() != Notify::State::Closed)
            return;
        if (!slots_->discard(task))
            return;
        finish_scope(*node, registry);
        (void)helpers.release(&node->control, [](file_mutation::Context*) noexcept {});
        auto host = node->host;
        nodes_[task.slot].reset();
        join_stop();
        host.release(host.route);
    }
    void join_stop() noexcept {
        if (lifetime_.state() != Lifetime::State::Stopping)
            return;
        for (auto const& node : nodes_)
            if (node)
                return;
        require(lifetime_.dispatch<Lifetime::Event::Join>());
    }
    void stop(file_registry::Registry& registry, file_mutation::Intents& helpers) noexcept {
        if (lifetime_.state() == Lifetime::State::Open ||
            lifetime_.state() == Lifetime::State::Draining)
            require(lifetime_.dispatch<Lifetime::Event::Stop>());
        for (std::size_t i = 0; i < capacity; ++i)
            if (nodes_[i])
                progress(nodes_[i]->task, registry, helpers);
        join_stop();
    }
    template <class Claim, class Finish>
    void feedback(Ticket task, file_registry::Registry& registry, Claim claim,
                  Finish finish) noexcept {
        auto* node = find(task);
        if (!node)
            return;
        auto message = slots_->input(task);
        if (!message)
            return;
        if (message->kind == 3 && node->round != 3 && node->round != 4 &&
            (node->phase.state() == Flow::State::Ready ||
             node->phase.state() == Flow::State::Ack)) {
            const bool ready = node->phase.state() == Flow::State::Ready;
            if (ready)
                require(node->phase.dispatch<Flow::Event::Continue>());
            require(slots_->publish(
                task, Output{logical::Code::ok, file_registry::Error::none, node->effect}, true));
            node->round = 5;
            if (ready)
                require(node->phase.dispatch<Flow::Event::Complete>());
            if (!send(*node, Wake::ready))
                close_notice(*node);
            return;
        }
        if (node->phase.state() == Flow::State::Ack) {
            require(slots_->publish(task, Output{logical::Code::stale}, true));
            if (!send(*node, Wake::ready))
                close_notice(*node);
            return;
        }
        if (node->phase.state() != Flow::State::Ready)
            return;
        auto kind = static_cast<FeedbackKind>(message->kind);
        Output output;
        if (kind == FeedbackKind::helper_claim && node->round == 3 && node->helper) {
            require(node->phase.dispatch<Flow::Event::Continue>());
            auto result = claim(node->helper, node->control);
            node->claimed = result.code == logical::Code::ok && result.value.accepted;
            if (!node->claimed)
                node->helper = 0;
            if (result.code == logical::Code::ok && !result.value.accepted && result.value.refusal)
                output = {logical::Code::ok, file_registry::Error::none,
                          std::move(*result.value.refusal)};
            else if (result.code != logical::Code::ok)
                output = {result.code};
            else
                output = {result.code, file_registry::Error::none, std::move(result.value)};
        } else if (kind == FeedbackKind::helper_finish && node->round == 4 && node->claimed &&
                   node->helper) {
            require(node->phase.dispatch<Flow::Event::Continue>());
            auto result = finish(file_mutation::HelperCompletion{node->helper, message->helper_kind,
                                                                 message->directory_synced},
                                 node->control);
            node->helper = 0;
            node->claimed = false;
            output = {result.code, file_registry::Error::none, std::move(result.value)};
        } else if (kind == FeedbackKind::delivery && node->round != 3 && node->round != 4) {
            auto result = node->ticket ? legacy([&] {
                return registry.finish_inplace(node->request.begin.scope, node->ticket,
                                               std::move(message->delivery));
            })
                                       : logical::Receipt<file_registry::Error>{
                                             logical::Code::ok, file_registry::Error::none};
            if (result.code != logical::Code::ok || result.value != file_registry::Error::none)
                finish_scope(*node, registry);
            node->ticket = 0;
            require(node->phase.dispatch<Flow::Event::Finish>());
            node->round = 0;
            require(slots_->publish(task, Output{result.code, result.value, {}}, true));
            if (!send(*node, Wake::ready))
                close_notice(*node);
            return;
        } else {
            finish_scope(*node, registry);
            require(node->phase.dispatch<Flow::Event::Finish>());
            require(slots_->publish(task, Output{logical::Code::invalid}, true));
            if (!send(*node, Wake::ready))
                close_notice(*node);
            return;
        }
        node->round = output.value.index();
        require(slots_->publish(task, std::move(output), true));
        require(node->phase.dispatch<Flow::Event::Complete>());
        if (!send(*node, Wake::ready))
            close_notice(*node);
    }
};
}
