#include <pal_native/transfer.hpp>
#include <utility>
#include "resident_bootstrap.hpp"
#include "queued_human_transport.hpp"
#include <unistd.h>
#include <uv.h>
#include <cstdio>
#include <deque>
#include <string_view>
#include <cstdlib>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Independent Native composition must be exception-disabled
#endif

namespace n = pal::native_v1;
namespace b = n::bootstrap;
namespace c = n::channel;
namespace h = n::history;
namespace {
bool output(b::presentation::Json value) {
    auto text = value.dump(-1, ' ', false, b::presentation::Json::error_handler_t::replace);
    return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF &&
           std::fflush(stdout) == 0;
}
std::variant<std::string, h::HumanBody> fixture_message(unsigned index) {
    // A rich normalized body cannot acquire control authority merely by
    // containing text that resembles a slash command.
    if (index == 0)
        return h::HumanBody{{h::HumanText{"/status as ordinary user text"},
                             h::HumanText{" external fixture question"}}};
    return std::string(index == 1 ? "/status" : "/quit");
}
// A local, in-memory physical provider fixture. It has no network, tools,
// command dispatcher, model API, or access to the Resident. The actual
// common Native owner handles the normalized input and typed presentation.
class FixtureTransport final {
    std::uint64_t prefix_;
    enum class Fault { none, route, wrong_receipt, lost_receipt };
    Fault fault_;
    bool started_ = false, closing_ = false;
    unsigned next_ = 0;
    std::optional<b::HumanReplyRoute> active_;
    std::string request_, text_;
    std::deque<b::LocalDeliveryReceipt> receipts_;
    std::optional<std::function<void()>> wake_;
    bool exact(b::HumanReplyRoute route, std::string_view request) const {
        return active_ == route && request_ == request;
    }
    b::LocalDeliveryAdmission wrong(b::HumanReplyRoute route, b::LocalDeliveryKind kind) {
        return {b::LocalDeliveryCode::wrong_route, route, 0, kind};
    }

  public:
    b::ChannelCapabilities capabilities() const noexcept {
        return b::ChannelCapabilities::none;
    }
    std::string auth_fields() noexcept {
        return {};
    }
    b::IngressFence fence(bool) noexcept {
        return b::IngressFence::unsupported;
    }
    std::vector<b::LocalDeliveryAdmission> interject(b::HumanReplyRoute, b::InterjectionAccess,
                                                     std::size_t) noexcept {
        return {};
    }
    b::LocalDeliveryAdmission present_attachment(b::HumanReplyRoute route,
                                                 b::TaskAttachment) noexcept {
        return {b::LocalDeliveryCode::wrong_route, route, 0, b::LocalDeliveryKind::preview};
    }
    bool tool_activity() const noexcept {
        return false;
    }
    bool accepts_echo() const noexcept {
        return false;
    }
    b::LocalDeliveryAdmission post_echo(b::HumanReplyRoute route, n::ir::Json) noexcept {
        return {b::LocalDeliveryCode::wrong_route, route, 0, b::LocalDeliveryKind::preview};
    }
    std::optional<b::HumanRouteFacts> task_default() const noexcept {
        return {};
    }
    b::LocalDeliveryAdmission task_notice(c::UserRoute, std::string, b::TaskContent) noexcept {
        return {b::LocalDeliveryCode::wrong_route, {}};
    }
    b::LocalDeliveryCode maintenance_notice(c::UserRoute, b::MaintenanceNoticeDone) noexcept {
        return b::LocalDeliveryCode::wrong_route;
    }
    b::LocalDeliveryCode cache_notice(c::UserRoute, b::CacheNoticeProjection,
                                      b::CacheNoticeDone) noexcept {
        return b::LocalDeliveryCode::wrong_route;
    }
    FixtureTransport(std::uint64_t prefix, std::string_view command)
        : prefix_(prefix),
          fault_(command == "dialogue-external-invalid-route"     ? Fault::route
                 : command == "dialogue-external-invalid-receipt" ? Fault::wrong_receipt
                 : command == "dialogue-external-lost-receipt"    ? Fault::lost_receipt
                                                                  : Fault::none) {}
    bool start(std::string root, std::optional<std::string> binding) noexcept {
        if (started_ || closing_ || root.empty() || binding)
            return false;
        started_ = true;
        if (wake_)
            (*wake_)();
        return true;
    }
    bool ready() const noexcept {
        return started_ && !closing_ && (!receipts_.empty() || (!active_ && next_ < 3));
    }
    bool reserved() const noexcept {
        return bool(active_);
    }
    std::size_t buffered_messages() const noexcept {
        return next_ ? 0 : 1;
    }
    b::LocalSocketInput take() noexcept {
        if (!started_ || closing_)
            return b::LocalSocketError::stopped;
        if (active_ || next_ >= 3)
            return b::LocalSocketError::pending;
        b::HumanReplyRoute route{fault_ == Fault::route
                                     ? prefix_ + (std::uint64_t{1} << b::human_scope_bits) + 1
                                     : prefix_ + 1,
                                 next_ + 1};
        auto input = fixture_message(next_);
        request_.assign("fixture-private-").append(std::to_string(next_));
        ++next_;
        active_.emplace(route);
        text_.clear();
        return b::LocalSocketMessage{{route, n::transfer::move(input)}, request_};
    }
    std::optional<b::LocalImmediateRequest> take_immediate(bool, bool,
                                                           b::HumanImmediateResolver) noexcept {
        return {};
    }
    b::LocalDeliveryAdmission deliver(b::HumanReplyRoute route, std::string request,
                                      c::HumanFrames frames) noexcept {
        if (!exact(route, request) || frames.empty())
            return wrong(route, b::LocalDeliveryKind::terminal);
        bool generated = false, complete = false, failed = false;
        for (auto frame = frames.cbegin(); frame != frames.cend(); ++frame) {
            if (auto* part = std::get_if<c::TextDelta>(&*frame))
                text_ += part->text;
            else if (auto* part = std::get_if<c::ControlText>(&*frame))
                text_ += part->human;
            else if (auto* done = std::get_if<c::Completed>(&*frame)) {
                generated = done->kind == c::CompletionKind::generation;
                complete = true;
            } else if (auto* error = std::get_if<c::PresentationFailure>(&*frame)) {
                text_ += error->diagnostic;
                failed = true;
                complete = error->kind == c::FailureKind::terminal;
            }
        }
        if (!complete || !output({{"event", "external_reply"},
                                  {"request", request},
                                  {"text", std::exchange(text_, {})},
                                  {"generation", generated},
                                  {"failed", failed}}))
            return {b::LocalDeliveryCode::io, route};
        active_.reset();
        auto size = frames.size();
        if (fault_ != Fault::lost_receipt) {
            auto observed = route;
            if (fault_ == Fault::wrong_receipt)
                ++observed.request;
            receipts_.push_back({b::LocalDeliveryCode::ok, observed, size, size});
        }
        if (wake_)
            (*wake_)();
        return {b::LocalDeliveryCode::ok, route, size};
    }
    b::LocalDeliveryAdmission deliver_immediate(b::HumanReplyRoute route, std::string,
                                                c::HumanFrames) noexcept {
        return wrong(route, b::LocalDeliveryKind::terminal);
    }
    b::LocalDeliveryAdmission present_preview(b::HumanReplyRoute route,
                                              c::HumanFrames frames) noexcept {
        if (active_ != route)
            return wrong(route, b::LocalDeliveryKind::preview);
        auto count = frames.size();
        for (auto frame = frames.cbegin(); frame != frames.cend(); ++frame)
            if (auto* text = std::get_if<c::TextDelta>(&*frame))
                text_ += text->text;
        receipts_.push_back(
            {b::LocalDeliveryCode::ok, route, count, count, 0, 0, b::LocalDeliveryKind::preview});
        if (wake_)
            (*wake_)();
        return {b::LocalDeliveryCode::ok, route, count, b::LocalDeliveryKind::preview};
    }
    std::optional<b::LocalDeliveryReceipt> take_delivery() noexcept {
        if (receipts_.empty())
            return {};
        auto result = receipts_.front();
        receipts_.pop_front();
        return result;
    }
    bool output_pending() const noexcept {
        return !receipts_.empty();
    }
    std::optional<b::HumanRouteFacts> route_facts(b::HumanReplyRoute route, std::string endpoint,
                                                  std::string request, std::string, bool) noexcept {
        if (!exact(route, request))
            return {};
        return b::HumanRouteFacts{b::presentation::Json{{"opaque_peer", "private-fixture-peer"},
                                                        {"private_request", request}}
                                      .dump(),
                                  "fixture:" + endpoint + ":actor"};
    }
    void close_wakeup(std::function<void()> wake) noexcept {
        if (wake)
            wake_.emplace(n::transfer::move(wake));
        else
            wake_.reset();
    }
    bool close_started() const noexcept {
        return closing_;
    }
    void begin_close() noexcept {
        closing_ = true;
        active_.reset();
    }
    std::optional<bool> finish_close() noexcept {
        if (!closing_)
            return {};
        auto clean = receipts_.empty();
        wake_.reset();
        return clean;
    }
    bool close() noexcept {
        begin_close();
        return finish_close().value_or(false);
    }
};
// The same queued native transport used by the Python edge, with a pure
// native local provider to distinguish native resource ownership from the
// Python interpreter's independently reproducible import allocations.
class NativeQueueFixture final {
    int read_ = -1, write_ = -1;
    unsigned next_ = 0;
    std::deque<b::QueuedHumanReceipt> receipts_;
    std::string partial_;

  public:
    std::string auth_fields() noexcept {
        return {};
    }
    b::IngressFence fence(bool) noexcept {
        return b::IngressFence::unsupported;
    }
    b::ChannelCapabilities capabilities() const noexcept {
        return b::ChannelCapabilities::none;
    }
    b::LocalDeliveryCode submit_cache_notice(b::QueuedCacheNotice) noexcept {
        return b::LocalDeliveryCode::wrong_route;
    }
    std::optional<b::HumanRouteFacts> task_default() const noexcept {
        return {};
    }
    b::LocalDeliveryCode submit_sleep_notice(b::QueuedSleepNotice) noexcept {
        return b::LocalDeliveryCode::wrong_route;
    }
    bool tool_activity() const noexcept {
        return false;
    }
    int echo_fd() const noexcept {
        return -1;
    }
    bool framed_ingress() const noexcept {
        return false;
    }
    bool receive_ready() noexcept {
        return false;
    }
    b::LocalDeliveryCode submit_task_notice(b::QueuedTaskNotice) noexcept {
        return b::LocalDeliveryCode::wrong_route;
    }
    ~NativeQueueFixture() {
        if (read_ >= 0 || write_ >= 0)
            std::terminate();
    }
    bool open(std::string root, c::ExternalChannelDeclaration) noexcept {
        if (root.empty())
            return false;
        int fds[2];
        if (uv_pipe(fds, UV_NONBLOCK_PIPE, UV_NONBLOCK_PIPE))
            return false;
        read_ = fds[0];
        write_ = fds[1];
        return true;
    }
    int wake_fd() noexcept {
        return read_;
    }
    b::QueuedHumanIngress take_input() noexcept {
        if (next_ >= 3)
            return b::QueueRead::empty;
        auto request = "fixture-private-" + std::to_string(next_);
        auto input = fixture_message(next_);
        ++next_;
        return b::QueuedHumanInput{"fixture-actor", n::transfer::move(request), next_,
                                   n::transfer::move(input)};
    }
    b::QueueRouteSnapshot route_snapshot(b::QueueRouteKey key) noexcept {
        if (!key.token || key.token > next_ ||
            key.request != "fixture-private-" + std::to_string(key.token - 1))
            return {};
        return {b::presentation::Json{{"opaque_peer", "private-fixture-peer"},
                                      {"private_request", n::transfer::move(key).request}}
                    .dump()};
    }
    b::LocalDeliveryCode submit(b::QueuedHumanPresentation value) noexcept {
        if (!value.route_token || value.route_token > next_ ||
            value.request != "fixture-private-" + std::to_string(value.route_token - 1))
            return b::LocalDeliveryCode::wrong_route;
        bool generated = false, failed = false;
        for (auto frame = value.frames.cbegin(); frame != value.frames.cend(); ++frame) {
            if (auto* part = std::get_if<c::TextDelta>(&*frame))
                partial_ += part->text;
            else if (auto* part = std::get_if<c::ControlText>(&*frame))
                partial_ += part->human;
            else if (auto* done = std::get_if<c::Completed>(&*frame))
                generated = done->kind == c::CompletionKind::generation;
            else if (auto* error = std::get_if<c::PresentationFailure>(&*frame)) {
                partial_ += error->diagnostic;
                failed = true;
            }
        }
        if (value.kind == b::LocalDeliveryKind::terminal) {
            if (!output({{"event", "external_reply"},
                         {"request", value.request},
                         {"text", std::exchange(partial_, {})},
                         {"generation", generated},
                         {"failed", failed}}))
                return b::LocalDeliveryCode::io;
        }
        receipts_.push_back({value.ticket, b::LocalDeliveryCode::ok, value.extent});
        constexpr char wake = 1;
        if (::write(write_, &wake, 1) != 1)
            return b::LocalDeliveryCode::io;
        return b::LocalDeliveryCode::ok;
    }
    b::QueuedHumanDelivery take_receipt() noexcept {
        if (receipts_.empty())
            return b::QueueRead::empty;
        auto value = receipts_.front();
        receipts_.pop_front();
        return value;
    }
    bool close() noexcept {
        auto clean = receipts_.empty();
        if (read_ >= 0 && ::close(std::exchange(read_, -1)))
            clean = false;
        if (write_ >= 0 && ::close(std::exchange(write_, -1)))
            clean = false;
        return clean;
    }
};
class FixtureFactory final {
    std::string command_;

  public:
    std::optional<b::ChannelGeneration> generation(std::string) const noexcept {
        return {};
    }
    bool refresh_menu(c::CommandMenu) noexcept {
        return false;
    }
    b::ChannelRelease release(std::string, b::ChannelGeneration) noexcept {
        return b::ChannelRelease::unsupported;
    }
    bool retire(bool joined) noexcept {
        return joined;
    }
    explicit FixtureFactory(std::string command) : command_(n::transfer::move(command)) {}
    pal::native_v1::port::Owner<b::HumanPhysicalTransport>
    create(uv_loop_s* loop, c::ExternalChannelDeclaration declaration,
           std::uint64_t prefix) noexcept {
        if (command_ == "dialogue-external-refused" || declaration.provider != "fixture-provider" ||
            declaration.kind != "fixture_provider")
            return {};
        if (command_ == "dialogue-queued-fixture")
            return b::make_queued_human_transport(
                loop, n::transfer::move(declaration), prefix,
                pal::native_v1::port::make<b::HumanQueuePort, NativeQueueFixture>());
        return n::port::make<b::HumanPhysicalTransport, FixtureTransport>(prefix, command_);
    }
};

}
int main(int argc, char** argv) {
    if (argc != 4 || std::string_view(argv[2]) != "--runtime-root" || !argv[3][0])
        return 2;
    auto command = std::string_view(argv[1]);
    if (command == "dialogue-resident-socket")
        return b::run_common_resident(argv[3], {}, output, c::LocalMountMode::recovery,
                                      b::ExternalChannelFactory{},
                                      false) == b::ResidentBootstrapCode::clean
                   ? 0
                   : 1;
    if (command == "dialogue-installed-native")
        return b::run_common_resident(argv[3], {}, output, c::LocalMountMode::configured,
                                      b::InstalledComposition{},
                                      false) == b::ResidentBootstrapCode::clean
                   ? 0
                   : 1;
    if (command != "dialogue-external-fixture" && command != "dialogue-external-invalid-route" &&
        command != "dialogue-external-refused" && command != "dialogue-external-invalid-receipt" &&
        command != "dialogue-external-lost-receipt" && command != "dialogue-queued-fixture")
        return 2;
    b::ExternalChannelFactory factory{
        {{"fixture_provider", "fixture-provider", {}}},
        pal::native_v1::port::make<b::ExternalChannelFactoryPort, FixtureFactory>(
            std::string(command)),
        c::ExternalProviderSource::injected_fixture};
    return b::run_common_resident(argv[3], {}, output, c::LocalMountMode::configured,
                                  n::transfer::move(factory),
                                  false) == b::ResidentBootstrapCode::clean
               ? 0
               : 1;
}
