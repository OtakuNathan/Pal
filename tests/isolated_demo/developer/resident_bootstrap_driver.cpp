#include <pal_native/transfer.hpp>
#include <utility>
#include "resident_bootstrap.hpp"
#include "queued_human_transport.hpp"
#include <unistd.h>
#include <fcntl.h>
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
class FixtureTransport final : public b::HumanPhysicalTransport {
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
    b::LocalDeliveryAdmission wrong(b::HumanReplyRoute route,
                                    b::LocalDeliveryKind kind = b::LocalDeliveryKind::terminal) {
        return {b::LocalDeliveryCode::wrong_route, route, 0, kind};
    }

  public:
    FixtureTransport(std::uint64_t prefix, std::string_view command)
        : prefix_(prefix),
          fault_(command == "dialogue-external-invalid-route"     ? Fault::route
                 : command == "dialogue-external-invalid-receipt" ? Fault::wrong_receipt
                 : command == "dialogue-external-lost-receipt"    ? Fault::lost_receipt
                                                                  : Fault::none) {}
    bool start(std::string root, std::optional<std::string> binding) noexcept override {
        if (started_ || closing_ || root.empty() || binding)
            return false;
        started_ = true;
        if (wake_)
            (*wake_)();
        return true;
    }
    bool ready() const noexcept override {
        return started_ && !closing_ && (!receipts_.empty() || (!active_ && next_ < 3));
    }
    bool reserved() const noexcept override {
        return bool(active_);
    }
    std::size_t buffered_messages() const noexcept override {
        return next_ ? 0 : 1;
    }
    b::LocalSocketInput take() noexcept override {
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
    std::optional<b::LocalImmediateRequest>
    take_immediate(bool, bool, b::HumanImmediateResolver) noexcept override {
        return {};
    }
    b::LocalDeliveryAdmission deliver(b::HumanReplyRoute route, std::string request,
                                      c::HumanFrames frames) noexcept override {
        if (!exact(route, request) || frames.empty())
            return wrong(route);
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
                                                c::HumanFrames) noexcept override {
        return wrong(route);
    }
    b::LocalDeliveryAdmission present_preview(b::HumanReplyRoute route,
                                              c::HumanFrames frames) noexcept override {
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
    std::optional<b::LocalDeliveryReceipt> take_delivery() noexcept override {
        if (receipts_.empty())
            return {};
        auto result = receipts_.front();
        receipts_.pop_front();
        return result;
    }
    bool output_pending() const noexcept override {
        return !receipts_.empty();
    }
    std::optional<b::HumanRouteFacts> route_facts(b::HumanReplyRoute route, std::string endpoint,
                                                  std::string request, std::string,
                                                  bool) noexcept override {
        if (!exact(route, request))
            return {};
        return b::HumanRouteFacts{b::presentation::Json{{"opaque_peer", "private-fixture-peer"},
                                                        {"private_request", request}}
                                      .dump(),
                                  "fixture:" + endpoint + ":actor"};
    }
    void close_wakeup(std::function<void()> wake) noexcept override {
        if (wake)
            wake_.emplace(n::transfer::move(wake));
        else
            wake_.reset();
    }
    bool close_started() const noexcept override {
        return closing_;
    }
    void begin_close() noexcept override {
        closing_ = true;
        active_.reset();
    }
    std::optional<bool> finish_close() noexcept override {
        if (!closing_)
            return {};
        auto clean = receipts_.empty();
        wake_.reset();
        return clean;
    }
    bool close() noexcept override {
        begin_close();
        return finish_close().value_or(false);
    }
};
// The same queued native transport used by the Python edge, with a pure
// native local provider to distinguish native resource ownership from the
// Python interpreter's independently reproducible import allocations.
class NativeQueueFixture final : public b::HumanQueuePort {
    int read_ = -1, write_ = -1;
    unsigned next_ = 0;
    std::deque<b::QueuedHumanReceipt> receipts_;
    std::string partial_;

  public:
    ~NativeQueueFixture() override {
        if (read_ >= 0 || write_ >= 0)
            std::terminate();
    }
    bool open(std::string root, c::ExternalChannelDeclaration) noexcept override {
        if (root.empty())
            return false;
        int fds[2];
        if (::pipe(fds))
            return false;
        read_ = fds[0];
        write_ = fds[1];
        for (auto fd : fds)
            if (::fcntl(fd, F_SETFL, O_NONBLOCK) || ::fcntl(fd, F_SETFD, FD_CLOEXEC))
                return false;
        return true;
    }
    int wake_fd() noexcept override {
        return read_;
    }
    b::QueuedHumanIngress take_input() noexcept override {
        if (next_ >= 3)
            return b::QueueRead::empty;
        auto request = "fixture-private-" + std::to_string(next_);
        auto input = fixture_message(next_);
        ++next_;
        return b::QueuedHumanInput{"fixture-actor", n::transfer::move(request), next_,
                                   n::transfer::move(input)};
    }
    b::QueueRouteSnapshot route_snapshot(b::QueueRouteKey key) noexcept override {
        if (!key.token || key.token > next_ ||
            key.request != "fixture-private-" + std::to_string(key.token - 1))
            return {};
        return {b::presentation::Json{{"opaque_peer", "private-fixture-peer"},
                                      {"private_request", n::transfer::move(key).request}}
                    .dump()};
    }
    b::LocalDeliveryCode submit(b::QueuedHumanPresentation value) noexcept override {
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
    b::QueuedHumanDelivery take_receipt() noexcept override {
        if (receipts_.empty())
            return b::QueueRead::empty;
        auto value = receipts_.front();
        receipts_.pop_front();
        return value;
    }
    bool close() noexcept override {
        auto clean = receipts_.empty();
        if (read_ >= 0 && ::close(std::exchange(read_, -1)))
            clean = false;
        if (write_ >= 0 && ::close(std::exchange(write_, -1)))
            clean = false;
        return clean;
    }
};
class FixtureFactory final : public b::ExternalChannelFactoryPort {
    std::string command_;

  public:
    explicit FixtureFactory(std::string command) : command_(n::transfer::move(command)) {}
    std::unique_ptr<b::HumanPhysicalTransport> create(uv_loop_s* loop,
                                                      c::ExternalChannelDeclaration declaration,
                                                      std::uint64_t prefix) noexcept override {
        if (command_ == "dialogue-external-refused" || declaration.provider != "fixture-provider" ||
            declaration.kind != "fixture_provider")
            return {};
        if (command_ == "dialogue-queued-fixture")
            return b::make_queued_human_transport(loop, n::transfer::move(declaration), prefix,
                                                  std::make_unique<NativeQueueFixture>());
        return std::make_unique<FixtureTransport>(prefix, command_);
    }
};

}
int main(int argc, char** argv) {
    if (argc != 4 || std::string_view(argv[2]) != "--runtime-root" || !argv[3][0])
        return 2;
    auto command = std::string_view(argv[1]);
    if (command == "dialogue-resident-socket")
        return b::run_common_resident(argv[3], {}, output) == b::ResidentBootstrapCode::clean ? 0
                                                                                              : 1;
    if (command == "dialogue-installed-native")
        return b::run_common_resident(argv[3], {}, output, c::LocalMountMode::configured, {}, {},
                                      b::InstalledComposition{}) == b::ResidentBootstrapCode::clean
                   ? 0
                   : 1;
    if (command != "dialogue-external-fixture" && command != "dialogue-external-invalid-route" &&
        command != "dialogue-external-refused" && command != "dialogue-external-invalid-receipt" &&
        command != "dialogue-external-lost-receipt" && command != "dialogue-queued-fixture")
        return 2;
    b::ExternalChannelFactory factory{{{"fixture_provider", "fixture-provider"}},
                                      std::make_unique<FixtureFactory>(std::string(command)),
                                      c::ExternalProviderSource::injected_fixture};
    return b::run_common_resident(argv[3], {}, output, c::LocalMountMode::configured,
                                  n::transfer::move(factory)) == b::ResidentBootstrapCode::clean
               ? 0
               : 1;
}
