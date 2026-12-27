#include <utility>
#include "../../../src/bootstrap/queued_human_transport.hpp"
#include <fcntl.h>
#include <deque>
#include "../../../src/bootstrap/local_socket.hpp"
#include "../../../src/channel/hub_lifecycle.hpp"
#include "../../../src/bootstrap/task_event_watch.hpp"
#ifdef PAL_TEST_RESIDENT_CHANNEL
#include "../../../src/bootstrap/local_resident_text.hpp"
#include "../../../src/bootstrap/attachment_file.hpp"
#include <fcntl.h>
#endif
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Local hub driver requires exception-disabled compilation
#endif

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace ir = pal::native_v1::ir;
namespace {
class Root {
    char path_[32] = "/tmp/pal-local-hub-XXXXXX";

  public:
    Root() {
        assert(::mkdtemp(path_));
    }
    ~Root() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
        assert(!error);
    }
    std::string path() const {
        return path_;
    }
    std::string socket() const {
        return path() + "/pal.sock";
    }
};
class Loop {
  public:
    uv_loop_t loop{};
    Loop() {
        assert(!uv_loop_init(&loop));
    }
    ~Loop() {
        assert(!uv_loop_close(&loop));
    }
};
void event_watcher_retirement() {
    Loop loop;
    b::TaskEventWatch watch;
    int pair[2]{};
    assert(!::socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    unsigned calls = 0;
    auto readable = [](uv_poll_t* poll, int rc, int flags) {
        assert(!rc && (flags & UV_READABLE));
        ++*static_cast<unsigned*>(poll->data);
        assert(!uv_poll_stop(poll));
    };
    auto retry = [](uv_timer_t*) { assert(false); };
    assert(watch.attach(&loop.loop, -1, &calls, readable) == UV_EINVAL && !watch);
    assert(!watch.attach(&loop.loop, pair[0], &calls, readable));
    assert(watch.listening() && watch.attach(&loop.loop, pair[0], &calls, readable) == UV_EBUSY);
    assert(::write(pair[1], "!", 1) == 1);
    uv_run(&loop.loop, UV_RUN_ONCE);
    assert(calls == 1 && watch.withdraw() == UV_EBUSY);
    assert(!watch.retry(retry) && watch.withdraw() == UV_EBUSY);
    assert(!watch.pause() && watch.withdraw() == UV_EBUSY);
    assert(!watch.watch() && !watch.withdraw());
    // Reuse the same descriptor before libuv has run the old close callbacks.
    unsigned replacement = 0;
    assert(!watch.attach(&loop.loop, pair[0], &replacement, readable));
    uv_run(&loop.loop, UV_RUN_NOWAIT);
    assert(calls == 1 && replacement == 1);
    assert(!watch.watch() && !watch.withdraw());
    assert(!::close(pair[0]) && !::close(pair[1]));
    assert(!uv_run(&loop.loop, UV_RUN_DEFAULT));
    assert(calls == 1 && replacement == 1 && !watch);
}

int send_human(std::string path) {
    auto fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    assert(path.size() < sizeof(address.sun_path));
    std::copy(path.begin(), path.end(), address.sun_path);
    assert(!::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)));
    auto message = ir::Json::to_msgpack(
        ir::Json{{"type", "user_message"}, {"request_id", "fixture"}, {"text", "hello"}});
    std::vector<std::uint8_t> wire;
    for (int shift = 24; shift >= 0; shift -= 8)
        wire.push_back(static_cast<std::uint8_t>(message.size() >> shift));
    wire.insert(wire.end(), message.begin(), message.end());
    std::size_t offset = 0;
    while (offset < wire.size()) {
        auto count = ::write(fd, wire.data() + offset, wire.size() - offset);
        assert(count > 0);
        offset += static_cast<std::size_t>(count);
    }
    return fd;
}
b::LocalSocketMessage opening(uv_loop_t* loop, b::LocalHumanSocket& owner) {
    for (unsigned trial = 0; trial < 1000; ++trial) {
        uv_run(loop, UV_RUN_NOWAIT);
        auto next = owner.take();
        if (auto* message = std::get_if<b::LocalSocketMessage>(&next))
            return std::move(*message);
        auto* error = std::get_if<b::LocalSocketError>(&next);
        assert(error &&
               (*error == b::LocalSocketError::again || *error == b::LocalSocketError::pending));
        ::usleep(1000);
    }
    std::abort();
}
void attached_and_retired() {
    Root root;
    Loop loop;
    b::LocalHumanSocket owner(&loop.loop);
    assert(owner.lifecycle().value == c::HubSnapshot{});
    assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::listener_failed);
    std::thread foreign([&] {
        assert(owner.lifecycle().code == c::HubCode::foreign_owner);
        assert(owner.start(root.path())->hub == c::HubCode::foreign_owner);
        assert(owner.close()->hub == c::HubCode::foreign_owner);
    });
    foreign.join();
    assert(!owner.start(root.path()));
    auto attached = owner.lifecycle();
    assert(attached.code == c::HubCode::ok && !attached.ticket && attached.epoch == 1);
    assert((attached.value == c::HubSnapshot{c::HubState::Attached, true, true, true, true}));
    assert(owner.start(root.path())->hub == c::HubCode::busy);
    {
        b::LocalHumanSocket contender(&loop.loop);
        auto refused = contender.start(root.path());
        assert(refused && refused->stage == b::LocalHubStage::transport_setup);
        assert(!contender.close() && std::filesystem::is_socket(root.socket()));
    }
    auto fd = send_human(root.socket());
    auto request = opening(&loop.loop, owner);
    assert(std::get<std::string>(request.envelope.input) == "hello" &&
           request.request_id == "fixture");
    auto route = request.envelope.route;
    assert(owner.deliver({route.scope, route.request + 1}, "fixture", {c::MessageEnd{}}).code ==
           b::LocalDeliveryCode::wrong_route);
    auto accepted = owner.deliver(route, "fixture", {c::MessageEnd{}});
    assert(accepted.accepted() && owner.output_pending());
    bool received = false;
    for (unsigned trial = 0; owner.output_pending() && trial < 1000; ++trial) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        if (auto receipt = owner.take_delivery()) {
            assert(receipt->code == b::LocalDeliveryCode::ok && receipt->route == route &&
                   receipt->written == accepted.total);
            assert(!received);
            received = true;
        }
    }
    assert(received && !owner.output_pending());
    assert(!owner.close());
    assert(owner.lifecycle().value == c::HubSnapshot{} && !std::filesystem::exists(root.socket()));
    assert(!owner.close());
    assert(owner.start(root.path())->hub == c::HubCode::busy);
    assert(owner.deliver(route, "fixture", {c::MessageEnd{}}).code ==
           b::LocalDeliveryCode::wrong_route);
    assert(!::close(fd));
}
#ifdef PAL_TEST_RESIDENT_CHANNEL
void attachment_receipts() {
    Root root;
    using b::TaskAttachment;
    using b::AttachmentFailure;
    using b::attachment_file::prepare;
    const auto file = root.path() + "/readme.MD";
    const auto link = root.path() + "/file";
    assert(std::get<AttachmentFailure>(prepare({file})) == AttachmentFailure::missing);
    assert(std::get<AttachmentFailure>(prepare({root.path()})) == AttachmentFailure::missing);
    auto fd = ::open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0);
    assert(::write(fd, "abc", 3) == 3 && !::close(fd));
    assert(::symlink(file.c_str(), link.c_str()) == 0);
    const auto delivered = std::get<TaskAttachment>(prepare({link}));
    assert(std::filesystem::equivalent(delivered.path, file));
    assert(delivered.name == "readme.MD" && delivered.mime == "text/markdown");
    assert(delivered.sha256 == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const auto explicit_fields =
        std::get<TaskAttachment>(prepare({file, "manual.txt", "text/plain", "caption"}));
    assert(explicit_fields.name == "manual.txt" && explicit_fields.mime == "text/plain" &&
           explicit_fields.caption == "caption");
    assert(explicit_fields.sha256 == delivered.sha256);
    assert(!::unlink(file.c_str()));
    assert(std::get<AttachmentFailure>(prepare({link})) == AttachmentFailure::missing);
}

void observation_routing() {
    namespace n = pal::native_v1;
    Root root;
    Loop loop;
    c::HubDirectory directory;
    b::LocalResidentTextChannel channel;
    n::View view{};
    std::optional<n::UserInput> user;
    n::HumanLoopIngress ingress{[&](n::UserInput input) {
                                    user.emplace(std::move(input));
                                    return n::Enqueue::queued;
                                },
                                [] { return std::optional<n::Lease>{}; },
                                [](auto) { return n::Enqueue::closed; }, [&] { return view; },
                                [] { std::abort(); }};
    auto refuse = [](auto...) { return n::Enqueue::closed; };
    auto frames = [](auto...) { return c::HumanFrames{}; };
    assert(channel.start(
        &loop.loop, root.path(), {{{root.path(), "first", root.socket()}}},
        lease::access::make_rw(directory), std::move(ingress), refuse, refuse,
        [](auto) { return b::HumanControlPlan{}; }, [](auto) { return true; }, frames,
        {refuse, [](auto...) { return false; }}, refuse, frames));
    auto until = [&](auto ready) {
        for (unsigned i = 0; i < 3000 && !ready(); ++i) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            ::usleep(1000);
        }
        assert(ready());
    };
    // A completion can dispatch another write before the old receiver dies.
    unsigned writes = 0;
    channel.save_endpoint("first", "socket", b::ToolPluginAction::attach, [&](auto result) {
        assert(result.system != UV_EBUSY);
        ++writes;
        channel.save_endpoint("first", "socket", b::ToolPluginAction::detach, [&](auto nested) {
            assert(nested.system != UV_EBUSY);
            ++writes;
        });
    });
    until([&] { return writes == 2; });
    auto connect_user = [&] {
        int fd = send_human(root.socket());
        until([&] { return bool(user); });
        auto context = channel.take_opening_context(user->binding, user->message_id);
        assert(context.route);
        unsigned completed = 0;
        auto finish = [&](b::PreparedAttachment result) {
            auto failure = std::get<b::AttachmentFailure>(result);
            assert(failure != b::AttachmentFailure::inactive &&
                   failure != b::AttachmentFailure::worker);
            ++completed;
        };
        channel.prepare_attachment(user->message_id, {}, [&](auto result) {
            finish(std::move(result));
            channel.prepare_attachment(user->message_id, {}, finish);
        });
        channel.prepare_attachment(user->message_id, {}, finish);
        assert(!completed);
        until([&] { return completed == 3; });
        auto before = channel.report().delivered;
        assert(std::holds_alternative<n::OutboxAccepted>(
            channel.enqueue({user->binding, user->message_id, "hello"})));
        channel.settled({user->binding, user->message_id, n::ExitKind::completed,
                         n::MemoryStatus::closed, n::ClosePoint::saved});
        user.reset();
        until([&] { return channel.report().delivered > before; });
        char data[4096];
        assert(::recv(fd, data, sizeof(data), MSG_DONTWAIT) > 0);
        return std::pair{fd, std::move(*context.route)};
    };
    auto first = connect_user();
    auto other = connect_user();
    unsigned claims = 0;
    std::optional<n::BackgroundOffer> offer;
    view.pending_users = 1;
    channel.bind_observations(
        [&](n::BackgroundOffer value) {
            assert(!offer);
            offer.emplace(std::move(value));
            return n::Enqueue::queued;
        },
        [&]() -> b::ObservationClaim {
            if (claims)
                return {};
            return [&] {
                ++claims;
                return b::ObservationOpening{"binding", "observation", first.second};
            };
        });
    uv_run(&loop.loop, UV_RUN_NOWAIT);
    assert(!offer);
    view.pending_users = 0;
    until([&] { return bool(offer); });
    auto stale = offer->input;
    assert(!channel.take_observation(stale));
    assert(offer->receive(n::BackgroundRefused{n::Admission::user_priority}) ==
           n::ReceiptDelivery::delivered);
    auto retained_receiver = offer->receive;
    offer.reset();
    until([&] { return bool(offer); });
    n::Lease owner{offer->input.turn_id, n::TurnKind::background, 3};
    assert(offer->receive(n::BackgroundAdmitted{owner}) == n::ReceiptDelivery::delivered);
    assert(!channel.take_observation(stale) && !claims);
    auto opening = channel.take_observation(offer->input);
    assert(opening && claims == 1 && !channel.take_observation(offer->input));
    assert(std::holds_alternative<n::DeliveryRejected>(
        channel.enqueue({"wrong", owner.turn_id, "wrong"})));
    assert(std::holds_alternative<n::OutboxAccepted>(
        channel.enqueue({"binding", owner.turn_id, "only-first"})));
    assert(std::holds_alternative<n::DeliveryRejected>(
        channel.enqueue({"binding", owner.turn_id, "duplicate"})));
    assert(offer->receive(n::BackgroundEnded{
               owner, n::ExitKind::completed,
               n::CloseCode{n::MemoryStatus::closed, n::ClosePoint::saved, {}}}) ==
           n::ReceiptDelivery::delivered);
    offer.reset();
    until([&] {
        return channel.report().delivered == 3 && channel.report().observation_completed == 1;
    });
    char data[4096];
    auto size = ::recv(first.first, data, sizeof(data), MSG_DONTWAIT);
    assert(size > 0 && std::string_view(data, size).find("only-first") != std::string_view::npos);
    assert(::recv(other.first, data, sizeof(data), MSG_DONTWAIT) == -1 &&
           (errno == EAGAIN || errno == EWOULDBLOCK));
    assert(!::close(first.first) && !::close(other.first));
    channel.begin_shutdown();
    until([&] { return channel.report().closed; });
    assert(!channel.report().system && !channel.report().observation_failed && claims == 1);
    assert(!uv_run(&loop.loop, UV_RUN_DEFAULT));
}
#endif
void task_notices() {
    Root root;
    Loop loop;
    b::LocalHumanSocket owner(&loop.loop);
    assert(!owner.start(root.path()));
    auto fd = send_human(root.socket());
    auto message = opening(&loop.loop, owner);
    auto route = message.envelope.route;
    auto target = owner.user_route(route, "fixture", "resident", true);
    assert(target);
    assert(owner.task_notice(*target, "d1", "wait").code == b::LocalDeliveryCode::busy);
    auto drain = [&](b::LocalDeliveryAdmission sent) {
        assert(sent.accepted());
        for (unsigned i = 0; i < 1000; ++i) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            if (auto receipt = owner.take_delivery()) {
                assert(receipt->route == sent.route && receipt->code == b::LocalDeliveryCode::ok &&
                       receipt->written == sent.total);
                std::vector<std::uint8_t> data(sent.total);
                assert(::recv(fd, data.data(), data.size(), MSG_WAITALL) ==
                       static_cast<ssize_t>(data.size()));
                return data;
            }
        }
        std::abort();
    };
    drain(owner.deliver(route, "fixture", {c::MessageEnd{}}));
    auto wrong = *target;
    wrong.scope += "other";
    assert(owner.task_notice(wrong, "d1", "secret").code == b::LocalDeliveryCode::wrong_route);
    wrong = *target;
    wrong.reply_target = "{}";
    assert(owner.task_notice(wrong, "d1", "secret").code == b::LocalDeliveryCode::wrong_route);
    assert(owner.task_notice(*target, "", "hello").code == b::LocalDeliveryCode::invalid_frame);
    auto sent = owner.task_notice(*target, "d1", "task done");
    assert(sent.route.scope == route.scope && sent.route.request != route.request);
    assert(owner.task_notice(*target, "d2", "next").code == b::LocalDeliveryCode::busy);
    auto bytes = drain(sent);
    std::size_t pos = 0;
    for (auto kind : {"text_delta", "done"}) {
        assert(bytes.size() - pos >= 4);
        std::size_t size = 0;
        for (int n = 0; n < 4; ++n)
            size = size * 256 + bytes[pos++];
        assert(size <= bytes.size() - pos);
        auto packet =
            ir::Json::from_msgpack(bytes.begin() + pos, bytes.begin() + pos + size, true, false);
        assert(packet.is_object() && packet["type"] == kind &&
               packet["request_id"] == "task-notification:d1");
        if (packet["type"] == "text_delta")
            assert(packet["text"] == "task done");
        pos += size;
    }
    assert(pos == bytes.size() && !owner.output_pending());
    assert(!::close(fd));
    auto other = send_human(root.socket());
    auto next = opening(&loop.loop, owner);
    assert(next.envelope.route.scope != route.scope);
    fd = other;
    drain(owner.deliver(next.envelope.route, "fixture", {c::MessageEnd{}}));
    for (unsigned i = 0; i < 20; ++i) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        (void)owner.take();
    }
    assert(owner.task_notice(*target, "d3", "secret").code == b::LocalDeliveryCode::wrong_route);
    assert(!owner.close() && !::close(other));
}
void asynchronous_close_and_reuse() {
    Root root;
    Loop loop;
    b::LocalHumanSocket owner(&loop.loop);
    assert(!owner.start(root.path()));
    unsigned wakes = 0;
    assert(owner.close_wakeup([&] { ++wakes; }));
    auto first = send_human(root.socket());
    auto request = opening(&loop.loop, owner);
    auto route = request.envelope.route;
    assert(owner.deliver(route, "fixture", {c::MessageEnd{}}).accepted());
    for (unsigned i = 0; i < 1000 && owner.output_pending(); ++i) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        if (auto receipt = owner.take_delivery())
            assert(receipt->code == b::LocalDeliveryCode::ok);
    }
    assert(!owner.output_pending());
    assert(!::close(first));
    // Exercise peer EOF retirement from an actual libuv callback. A nested
    // uv_run would re-enter the same check while it owns the socket.
    struct Pump {
        b::LocalHumanSocket* owner;
        bool active = false;
        unsigned scans = 0;
    } pump{&owner};
    uv_check_t check{};
    assert(!uv_check_init(&loop.loop, &check));
    check.data = &pump;
    assert(!uv_check_start(&check, [](uv_check_t* handle) {
        auto* state = static_cast<Pump*>(handle->data);
        assert(!state->active);
        state->active = true;
        if (state->owner->ready()) {
            auto result = state->owner->take();
            assert(!std::holds_alternative<b::LocalSocketMessage>(result));
            ++state->scans;
        }
        state->active = false;
    }));
    for (unsigned i = 0; i < 1000 && (!wakes || !pump.scans); ++i)
        uv_run(&loop.loop, UV_RUN_NOWAIT);
    assert(wakes && pump.scans);
    assert(!uv_check_stop(&check));
    bool check_joined = false;
    check.data = &check_joined;
    uv_close(reinterpret_cast<uv_handle_t*>(&check),
             [](uv_handle_t* handle) { *static_cast<bool*>(handle->data) = true; });
    while (!check_joined)
        uv_run(&loop.loop, UV_RUN_NOWAIT);
    auto second = send_human(root.socket());
    auto successor = opening(&loop.loop, owner);
    assert(successor.envelope.route.scope != route.scope);
    assert(owner.deliver(successor.envelope.route, "fixture", {c::MessageEnd{}}).accepted());
    for (unsigned i = 0; i < 1000 && owner.output_pending(); ++i) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        if (auto receipt = owner.take_delivery())
            assert(receipt->code == b::LocalDeliveryCode::ok);
    }
    assert(!owner.output_pending());
    struct Closing {
        b::LocalHumanSocket* owner;
        bool called = false, joined = false;
    } closing{&owner};
    uv_async_t initiate{};
    assert(!uv_async_init(&loop.loop, &initiate, [](uv_async_t* handle) {
        auto* state = static_cast<Closing*>(handle->data);
        auto begun = state->owner->begin_close();
        assert(!begun.ready && !begun.failure);
        auto facts = state->owner->lifecycle();
        assert(facts.value.state == c::HubState::Transitioning && !facts.value.published &&
               facts.value.transport);
        auto early = state->owner->poll_close();
        assert(!early.ready && !early.failure);
        state->called = true;
        uv_close(reinterpret_cast<uv_handle_t*>(handle),
                 [](uv_handle_t* closed) { static_cast<Closing*>(closed->data)->joined = true; });
    }));
    initiate.data = &closing;
    assert(!uv_async_send(&initiate));
    auto before = wakes;
    b::LocalHubCloseReceipt receipt;
    for (unsigned i = 0; i < 1000 && (!receipt.ready || !closing.joined); ++i) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        if (closing.called)
            receipt = owner.poll_close();
    }
    assert(closing.called && closing.joined && receipt.ready && !receipt.failure && wakes > before);
    assert(owner.lifecycle().value == c::HubSnapshot{} && !std::filesystem::exists(root.socket()));
    assert(owner.poll_close().ready && !owner.poll_close().failure && !owner.close());
    assert(!::close(second));
}
void refused_bind() {
    Root root;
    Loop loop;
    auto* file = std::fopen(root.socket().c_str(), "w");
    assert(file);
    assert(std::fputs("private fixture", file) >= 0 && !std::fclose(file));
    b::LocalHumanSocket owner(&loop.loop);
    auto refused = owner.start(root.path());
    assert(refused && refused->stage == b::LocalHubStage::transport_setup);
    auto facts = owner.lifecycle();
    assert(facts.code == c::HubCode::ok && facts.value.state == c::HubState::Degraded &&
           !facts.value.transport && !facts.value.published);
    assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::listener_failed);
    assert(!owner.close() && owner.lifecycle().value == c::HubSnapshot{});
    assert(std::filesystem::is_regular_file(root.socket()));
}
// The physical adapter receives a bounded bare writer, not ownership of
// the directory. A second actual listener lifetime must reuse that owner.
void stable_resident_directory() {
    Root root;
    Loop loop;
    c::HubDirectory directory;
    auto retained = directory.ensure({"unmounted-fixture", "fixture", "local", "fixture"});
    assert(retained.code == c::HubCode::ok && retained.created && retained.row);
    auto pin = retained.row->pin;
    for (unsigned iteration = 0; iteration < 2; ++iteration) {
        {
            b::LocalHumanSocket adapter(&loop.loop, lease::access::make_rw(directory));
            assert(!adapter.start(root.path()));
            assert(adapter.lifecycle().value.published);
            assert(!adapter.close());
            assert(adapter.lifecycle().value == c::HubSnapshot{});
        }
        // The previous writer has joined; the owner did not lose unrelated
        // discovered identity or manufacture a live transport for it.
        auto view = lease::access::make_ro(std::as_const(directory))->list(false);
        assert(view.code == c::HubCode::ok && view.rows.size() == 1 &&
               view.rows.front().pin == pin);
        assert(!view.rows.front().lifecycle.value.published);
    }
    auto next = directory.ensure({"after-fixture", "fixture", "local", "next"});
    assert(next.code == c::HubCode::ok && next.created && next.row);
    assert(next.row->pin.mount == pin.mount + 3);
}
enum class AckCase { reorder, duplicate, unknown, extent, held_duplicate };
class AckPort final : public b::HumanQueuePort {
    int fd_[2]{-1, -1};
    bool initial_ = true;
    AckCase mode_;
    std::deque<b::QueuedHumanReceipt> replies_;
    b::QueuedHumanReceipt preview_{};

  public:
    explicit AckPort(AckCase mode) : mode_(mode) {}
    bool open(std::string, c::ExternalChannelDeclaration) noexcept override {
        return ::pipe(fd_) == 0 && !::fcntl(fd_[0], F_SETFL, O_NONBLOCK);
    }
    int wake_fd() noexcept override {
        return fd_[0];
    }
    b::QueuedHumanIngress take_input() noexcept override {
        if (!std::exchange(initial_, false))
            return b::QueueRead::empty;
        return b::QueuedHumanInput{"actor", "human", 1, std::string("hello")};
    }
    b::QueueRouteSnapshot route_snapshot(b::QueueRouteKey) noexcept override {
        return {};
    }
    b::LocalDeliveryCode submit_task_notice(b::QueuedTaskNotice notice) noexcept override {
        assert(notice.ticket == 1);
        return b::LocalDeliveryCode::ok;
    }
    b::LocalDeliveryCode submit(b::QueuedHumanPresentation p) noexcept override {
        using Code = b::LocalDeliveryCode;
        if (p.kind == b::LocalDeliveryKind::preview) {
            assert(p.ticket == 2);
            preview_ = {p.ticket, Code::ok, p.extent};
        } else {
            assert(p.ticket == 3);
            replies_.push_back({p.ticket, Code::ok, p.extent});
            replies_.push_back({1, Code::ok, 1});
            if (mode_ == AckCase::held_duplicate)
                replies_.push_back({p.ticket, Code::ok, p.extent});
            else if (mode_ == AckCase::unknown)
                replies_.push_back({999, Code::ok, 1});
            else if (mode_ == AckCase::duplicate)
                replies_.push_back({1, Code::ok, 1});
            else if (mode_ == AckCase::extent)
                replies_.push_back({2, Code::ok, preview_.written + 1});
            else
                replies_.push_back(preview_);
            assert(::write(fd_[1], "x", 1) == 1);
        }
        return Code::ok;
    }
    b::QueuedHumanDelivery take_receipt() noexcept override {
        if (replies_.empty())
            return b::QueueRead::empty;
        auto item = replies_.front();
        replies_.pop_front();
        return item;
    }
    bool close() noexcept override {
        assert(replies_.empty());
        return !::close(fd_[0]) && !::close(fd_[1]);
    }
};
class AckFactory final : public b::ExternalChannelFactoryPort {
    AckCase mode_;

  public:
    explicit AckFactory(AckCase mode) : mode_(mode) {}
    std::unique_ptr<b::HumanPhysicalTransport> create(uv_loop_s* loop,
                                                      c::ExternalChannelDeclaration d,
                                                      std::uint64_t prefix) noexcept override {
        return b::make_queued_human_transport(loop, std::move(d), prefix,
                                              std::make_unique<AckPort>(mode_));
    }
};
void receipt_order(AckCase mode) {
    Root root;
    Loop loop;
    b::LocalHumanSocket owner(&loop.loop);
    c::ConfiguredChannelPlan plan;
    plan.sockets.push_back({root.path(), "recovery", root.socket()});
    plan.external.push_back({"external", "fixture", "provider", "1"});
    assert(!owner.start_provider_group(
        root.path(), std::move(plan),
        {{{"fixture", "provider", "1"}}, std::make_unique<AckFactory>(mode)}));
    auto request = opening(&loop.loop, owner);
    auto route = request.envelope.route;
    auto task = owner.task_notice({"external", "fixture", "{}", "actor"}, "task", "hello");
    assert(task.accepted());
    assert(owner.present_delta(route, "partial").accepted());
    assert(owner.deliver(route, request.request_id, {c::MessageEnd{}}).accepted());
    uv_run(&loop.loop, UV_RUN_NOWAIT);
    auto first = owner.take_delivery();
    assert(first && first->route == task.route && first->code == b::LocalDeliveryCode::ok);
    auto second = owner.take_delivery();
    assert(second && second->route == route && second->kind == b::LocalDeliveryKind::preview);
    assert(second->code ==
           (mode == AckCase::reorder ? b::LocalDeliveryCode::ok : b::LocalDeliveryCode::cleanup));
    auto last = owner.take_delivery();
    assert(last && last->route == route && last->kind == b::LocalDeliveryKind::terminal &&
           last->code == b::LocalDeliveryCode::ok);
    assert(!owner.take_delivery() && !owner.output_pending());
    assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::pending);
    assert(!owner.ready());
    auto fd = send_human(root.socket());
    auto local = opening(&loop.loop, owner);
    assert(owner.endpoint(local.envelope.route) == "recovery");
    assert(owner.deliver(local.envelope.route, local.request_id, {c::MessageEnd{}}).accepted());
    for (unsigned i = 0; i < 1000 && owner.output_pending(); ++i) {
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        if (auto r = owner.take_delivery())
            assert(r->code == b::LocalDeliveryCode::ok);
    }
    assert(!owner.output_pending() && !::close(fd));
    if (mode != AckCase::reorder) {
        std::optional<b::ToolPluginReceipt> changed;
        owner.change_provider("provider", b::ToolPluginAction::reload,
                              [&](auto result) { changed.emplace(std::move(result)); });
        for (unsigned i = 0; i < 1000 && !owner.poll_provider_change(); ++i)
            uv_run(&loop.loop, UV_RUN_NOWAIT);
        assert(changed && changed->ok && changed->attached && changed->changed);
        auto replacement = opening(&loop.loop, owner);
        assert(replacement.envelope.route != route &&
               owner.endpoint(replacement.envelope.route) == "external");
        assert(!owner.endpoint(route));
    }
    assert(!owner.close());
}

void unresolved_delivery() {
    Root root;
    Loop loop;
    c::HubDirectory directory;
    {
        b::LocalHumanSocket owner(&loop.loop, lease::access::make_rw(directory));
        assert(!owner.start(root.path()));
        auto fd = send_human(root.socket());
        auto request = opening(&loop.loop, owner);
        auto route = request.envelope.route;
        // A second peer must wait while the first request owns the route.
        auto waiting = send_human(root.socket());
        uv_run(&loop.loop, UV_RUN_NOWAIT);
        assert(!owner.ready());
        assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::pending);
        assert(::close(waiting) == 0);
        assert(owner.deliver(route, "fixture", {c::MessageEnd{}}).accepted());
        // The accepted batch still owns a physical delivery receipt. Losing it
        // cannot produce a successful retirement, even if handles are joined.
        assert(owner.output_pending());
        auto closing = owner.begin_close();
        assert(!closing.ready && !closing.failure);
        for (unsigned trial = 0; !closing.ready && trial < 1000; ++trial) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            closing = owner.poll_close();
        }
        assert(closing.ready && closing.failure &&
               closing.failure->stage == b::LocalHubStage::transport_cleanup);
        auto refused = closing.failure;
        auto facts = owner.lifecycle();
        assert(facts.code == c::HubCode::ok && facts.value.state == c::HubState::Degraded &&
               !facts.value.published && !facts.value.intent);
        assert(owner.close()->stage == refused->stage);
        assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::listener_failed);
        assert(!std::filesystem::exists(root.socket()));
        assert(!::close(fd));
    }
    // Failed physical retirement must not disappear with the adapter.
    auto retained = lease::access::make_ro(std::as_const(directory))->lookup("pal:local-human");
    assert(retained.code == c::HubCode::ok && retained.row);
    assert(retained.row->lifecycle.value.state == c::HubState::Degraded);
    assert(!retained.row->lifecycle.value.published && !retained.row->lifecycle.value.intent);
}
void multiple_hubs() {
    Root root;
    Loop loop;
    c::HubDirectory directory;
    auto second = root.path() + "/second.sock";
    {
        b::LocalHumanSocket owner(&loop.loop, lease::access::make_rw(directory));
        assert(!owner.start_provider_group(
            root.path(), {{{root.path(), "first", root.socket()}, {root.path(), "second", second}},
                          {{"discard", "1.0.0"}}}));
        auto published = owner.hub_view();
        assert(published.code == c::HubCode::ok && published.rows.size() == 3);
        auto sink = std::ranges::find_if(
            published.rows, [](auto const& row) { return row.identity.endpoint == "discard"; });
        assert(sink != published.rows.end() && sink->identity.provider == "null_channel" &&
               sink->identity.kind == "null");
        assert(sink->lifecycle.value.published && sink->lifecycle.value.transport);
        auto fd1 = send_human(root.socket());
        auto one = opening(&loop.loop, owner);
        assert(owner.endpoint(one.envelope.route) == "first");
        auto check_sink = [&](b::ToolPluginAction action, bool attached, bool changed,
                              std::uint64_t revision) {
            std::optional<b::ToolPluginReceipt> receipt;
            owner.change_provider("null_channel", action, [&](b::ToolPluginReceipt result) {
                assert(!receipt);
                receipt.emplace(std::move(result));
            });
            assert(receipt && receipt->ok && receipt->attached == attached &&
                   receipt->changed == changed && receipt->generation == revision);
            auto view = owner.hub_view();
            assert(view.code == c::HubCode::ok && view.rows.size() == (attached ? 3u : 2u));
            assert((std::ranges::find(view.rows, sink->pin, &c::HubDirectoryRow::pin) !=
                    view.rows.end()) == attached);
            for (auto const& row : view.rows) {
                auto prior = std::ranges::find(published.rows, row.pin, &c::HubDirectoryRow::pin);
                assert(prior != published.rows.end());
                assert(row.lifecycle.value.published && row.lifecycle.value.transport);
                assert(row.lifecycle.value.state == c::HubState::Attached);
            }
            assert(owner.endpoint(one.envelope.route) == "first");
        };
        check_sink(b::ToolPluginAction::detach, false, true, 2);
        check_sink(b::ToolPluginAction::detach, false, false, 2);
        check_sink(b::ToolPluginAction::attach, true, true, 3);
        check_sink(b::ToolPluginAction::reload, true, true, 4);
        auto invalid = one.envelope.route;
        invalid.scope = std::numeric_limits<std::uint64_t>::max();
        assert(!owner.endpoint(invalid));
        assert(owner.deliver(invalid, one.request_id, {c::MessageEnd{}}).code ==
               b::LocalDeliveryCode::wrong_route);
        assert(owner.deliver(one.envelope.route, one.request_id, {c::MessageEnd{}}).accepted());
        for (unsigned trial = 0; trial < 1000 && owner.output_pending(); ++trial) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            if (auto receipt = owner.take_delivery())
                assert(receipt->route == one.envelope.route &&
                       receipt->code == b::LocalDeliveryCode::ok);
        }
        auto fd2 = send_human(second);
        auto two = opening(&loop.loop, owner);
        assert(owner.endpoint(two.envelope.route) == "second");
        assert(one.request_id == two.request_id &&
               one.envelope.route.request == two.envelope.route.request);
        assert(one.envelope.route.scope != two.envelope.route.scope);
        assert(owner.deliver(one.envelope.route, two.request_id, {c::MessageEnd{}}).code ==
               b::LocalDeliveryCode::wrong_route);
        assert(owner.deliver(two.envelope.route, two.request_id, {c::MessageEnd{}}).accepted());
        for (unsigned trial = 0; trial < 1000 && owner.output_pending(); ++trial) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            if (auto receipt = owner.take_delivery())
                assert(receipt->route == two.envelope.route &&
                       receipt->code == b::LocalDeliveryCode::ok);
        }
        assert(!owner.output_pending());
        auto closed = owner.begin_close();
        for (unsigned trial = 0; trial < 1000 && !closed.ready; ++trial) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            closed = owner.poll_close();
        }
        assert(closed.ready && !closed.failure && !std::filesystem::exists(root.socket()) &&
               !std::filesystem::exists(second));
        assert(!::close(fd1) && !::close(fd2));
    }
    auto observed = lease::access::make_ro(std::as_const(directory))->list(false);
    assert(observed.rows.empty());
}
void partial_group_setup_unwinds() {
    Root root;
    Loop loop;
    c::HubDirectory directory;
    auto second = root.path() + "/second.sock";
    auto* file = std::fopen(second.c_str(), "w");
    assert(file && std::fputs("not a socket", file) >= 0 && !std::fclose(file));
    {
        b::LocalHumanSocket owner(&loop.loop, lease::access::make_rw(directory));
        auto fault = owner.start_provider_group(
            root.path(), {{{root.path(), "first", root.socket()}, {root.path(), "second", second}},
                          {{"discard"}}});
        assert(fault && fault->stage == b::LocalHubStage::transport_setup);
        assert(std::get<b::LocalSocketError>(owner.take()) == b::LocalSocketError::listener_failed);
        auto closed = owner.begin_close();
        for (unsigned trial = 0; trial < 1000 && !closed.ready; ++trial) {
            uv_run(&loop.loop, UV_RUN_NOWAIT);
            closed = owner.poll_close();
        }
        assert(closed.ready && !closed.failure);
        assert(!std::filesystem::exists(root.socket()) && std::filesystem::is_regular_file(second));
    }
    assert(lease::access::make_ro(std::as_const(directory))->list(false).rows.empty());
}

void existing_hub_is_not_rebound() {
    Root root;
    Loop loop;
    c::HubDirectory directory;
    auto existing = directory.ensure({"discard", "other", "private", "fixture"});
    assert(existing.created && existing.row);
    {
        b::LocalHumanSocket owner(&loop.loop, lease::access::make_rw(directory));
        auto fault = owner.start_provider_group(
            root.path(), {{{root.path(), "first", root.socket()}}, {{"discard"}}});
        assert(fault && fault->stage == b::LocalHubStage::discover &&
               fault->hub == c::HubCode::busy);
        assert(!owner.close() && !std::filesystem::exists(root.socket()));
    }
    auto retained = lease::access::make_ro(std::as_const(directory))->lookup("discard");
    assert(retained.row && retained.row->pin == existing.row->pin &&
           retained.row->identity.kind == "private");
}

}
int main() {
    event_watcher_retirement();
    attached_and_retired();
    task_notices();
#ifdef PAL_TEST_RESIDENT_CHANNEL
    attachment_receipts();
    observation_routing();
#endif
    asynchronous_close_and_reuse();
    refused_bind();
    stable_resident_directory();
    for (auto mode : {AckCase::reorder, AckCase::duplicate, AckCase::unknown, AckCase::extent,
                      AckCase::held_duplicate})
        receipt_order(mode);
    unresolved_delivery();
    multiple_hubs();
    partial_group_setup_unwinds();
    existing_hub_is_not_rebound();
}
