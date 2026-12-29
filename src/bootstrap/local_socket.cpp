#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "pal_native/read_range.hpp"
#include "pal_native/variant_access.hpp"
#include "pal_native/interop/posix/unix_address.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/thread_affinity.hpp"
#include "../include/pal_native/transfer.hpp"
#include <source_location>
#include <set>
#include <deque>
#include "local_socket.hpp"
#include "../history/l3_provider_id.hpp"
#include "dialogue_ingress.hpp"
#include "../control/command_lexer.hpp"
#include "../channel/hub_directory.hpp"
#include "../persistence/values.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "pal_native/utf8_validate.hpp"
#include <array>
#include <filesystem>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#define SM_DEF "socket_outbox_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace {
using Json = ir::Json;
constexpr std::size_t max_peers = 8, max_wire = 16 * 1024 * 1024, max_preview = 64 * 1024;
constexpr std::uint64_t write_timeout_ms = 5000;
bool configure_socket(int fd) noexcept {
    auto flags = posix::file_flags(fd);
    if (flags < 0 || !posix::set_flags(fd, flags | O_NONBLOCK) || !posix::close_on_exec(fd))
        return false;
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)))
        return false;
#endif
    return true;
}
// The resident holds the runtime root lease. Only its two well-known
// sockets may be reclaimed after a crash. Custom bindings stay exclusive.
bool reclaim_refused_socket(sockaddr_un address) noexcept {
    struct stat before{}, after{};
    if (::lstat(address.sun_path, &before) || !S_ISSOCK(before.st_mode) ||
        before.st_uid != ::geteuid() || before.st_nlink != 1 || (before.st_mode & 0777) != 0600)
        return false;
    persistence::Descriptor probe(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!probe.valid() || !configure_socket(probe.get()))
        return false;
    if (interop::connect_unix(probe.get(), &address) == 0 || errno != ECONNREFUSED)
        return false;
    if (::lstat(address.sun_path, &after) || before.st_dev != after.st_dev ||
        before.st_ino != after.st_ino || before.st_mode != after.st_mode ||
        before.st_uid != after.st_uid || after.st_nlink != 1)
        return false;
    return ::unlink(address.sun_path) == 0;
}
// MessagePack/length framing is owned by this adapter, not the
// dialogue owner. The terminal batch is bounded before admission.
using WireBatch = std::vector<std::uint8_t>;
enum class SocketProfile { human, configuration };

static_assert(channel::max_local_endpoints < (std::uint64_t{1} << (64 - human_scope_bits)));
std::variant<WireBatch, LocalDeliveryCode>
encode_batch(SocketProfile profile, std::string request_id, std::vector<Json> frames) {
    constexpr std::size_t limit = max_wire + 64 * 1024;
    WireBatch wire;
    if (frames.empty())
        return LocalDeliveryCode::invalid_frame;
    for (auto frame = frames.begin(); frame != frames.end(); ++frame) {
        if (!frame->is_object())
            return LocalDeliveryCode::invalid_frame;
        wire_json::put(&*frame, profile == SocketProfile::human ? "request_id" : "id", request_id);
        auto packed = Json::to_msgpack(*frame);
        auto count = packed.size();
        if (!count || count > max_wire || wire.size() > limit - (count + 4))
            return LocalDeliveryCode::frame_limit;
        for (int shift = 24; shift >= 0; shift -= 8)
            wire.push_back(static_cast<std::uint8_t>(count >> shift));
        wire.insert(wire.end(), packed.begin(), packed.end());
    }
    return wire;
}
// Stable owner-local handles. Only byte progress and a typed delivery
// receipt cross the uv callbacks; they cannot invoke the business owner.
class SocketReplyOutbox {
    struct Phase final : jacquard::SocketOutboxPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase_;
    uv_loop_t* loop_;
    int fd_;
    uv_poll_t poll_{};
    uv_timer_t timer_{};
    bool poll_init_ = false, timer_init_ = false, polling_ = false, timing_ = false;
    unsigned joined_ = 0;
    bool close_ok_ = true;
    std::function<void()> close_wake_;
    std::size_t offset_ = 0;
    LocalDeliveryKind kind_ = LocalDeliveryKind::terminal;
    std::size_t preview_bytes_ = 0;
    std::optional<LocalDeliveryReceipt> receipt_;
    // Only one physical writer. Once it is busy no new controls are taken,
    // but already admitted main, side and control replies may all finish.
    struct Batch {
        HumanReplyRoute route;
        WireBatch bytes;
    };
    std::optional<Batch> current_;
    std::deque<Batch> terminals_;
    [[nodiscard]] bool full_batches_reserved() const noexcept {
        unsigned large = 0;
        for (auto it = terminals_.begin(); it != terminals_.end(); ++it)
            if (it->bytes.size() > max_preview && ++large >= 3)
                return true;
        return false;
    }

    template <E event> void move() noexcept {
        if (!phase_.dispatch<event>())
            std::terminate();
    }
    int disarm() noexcept {
        int result = 0;
        if (polling_) {
            result = uv_poll_stop(&poll_);
            polling_ = false;
        }
        if (timing_) {
            auto code = uv_timer_stop(&timer_);
            if (!result)
                result = code;
            timing_ = false;
        }
        return result;
    }
    void finish(LocalDeliveryCode code, int system) noexcept {
        if (phase_.state() != S::Writing)
            std::terminate();
        auto cleanup = disarm();
        if (code == LocalDeliveryCode::ok && cleanup)
            code = LocalDeliveryCode::cleanup;
        receipt_.emplace(LocalDeliveryReceipt{code, current_->route, offset_,
                                              current_->bytes.size(), system, cleanup, kind_,
                                              preview_bytes_});
        if (code == LocalDeliveryCode::ok)
            move<E::Deliver>();
        else
            move<E::Fail>();
    }
    void arm() noexcept {
        if (polling_ || phase_.state() != S::Writing)
            return;
        auto result = uv_poll_start(&poll_, UV_WRITABLE, [](uv_poll_t* handle, int status, int) {
            auto* self = static_cast<SocketReplyOutbox*>(handle->data);
            if (status < 0)
                self->finish(LocalDeliveryCode::io, status);
            else
                self->pump();
        });
        if (result) {
            finish(LocalDeliveryCode::setup, result);
            return;
        }
        polling_ = true;
    }
    void pump() noexcept {
        constexpr std::size_t slice = 64 * 1024;
        if (phase_.state() != S::Writing)
            std::terminate();
        // Bound syscall/byte work per callback; let the same loop service
        // other peers, input and FF receipts between write completions.
        for (unsigned budget = 0; budget < 4 && offset_ < current_->bytes.size(); ++budget) {
            auto size = std::min(slice, current_->bytes.size() - offset_);
#ifdef MSG_NOSIGNAL
            auto count = ::send(fd_, current_->bytes.data() + offset_, size, MSG_NOSIGNAL);
#else
            auto count = ::send(fd_, current_->bytes.data() + offset_, size, 0);
#endif
            if (count > 0) {
                offset_ += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0 && errno == EINTR)
                continue;
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            finish(LocalDeliveryCode::io, count < 0 ? errno : EPIPE);
            return;
        }
        if (offset_ == current_->bytes.size())
            finish(LocalDeliveryCode::ok, 0);
        else
            arm();
    }

  public:
    SocketReplyOutbox(uv_loop_t* loop, int fd) : loop_(loop), fd_(fd) {}
    SocketReplyOutbox(SocketReplyOutbox const&) = delete;
    ~SocketReplyOutbox() {
        if (!close())
            std::fputs("native socket outbox cleanup failed\n", stderr);
    }
    bool start() noexcept {
        if (phase_.state() != S::Fresh || !loop_)
            return false;
        if (uv_poll_init(loop_, &poll_, fd_)) {
            move<E::Fail>();
            return false;
        }
        poll_init_ = true;
        uv_handle_set_data(interop::uv_handle(&poll_), this);
        if (uv_timer_init(loop_, &timer_)) {
            move<E::Fail>();
            return false;
        }
        timer_init_ = true;
        uv_handle_set_data(interop::uv_handle(&timer_), this);
        move<E::Start>();
        return true;
    }
    [[nodiscard]] bool available() const noexcept {
        return phase_.state() == S::Idle && !receipt_.has_value() && terminals_.empty();
    }
    [[nodiscard]] bool pending() const noexcept {
        return phase_.state() == S::Writing || receipt_.has_value() || !terminals_.empty();
    }
    LocalDeliveryAdmission begin(HumanReplyRoute route, WireBatch bytes, LocalDeliveryKind kind) {
        if (!terminals_.empty())
            return {LocalDeliveryCode::busy, route, 0, kind};
        return start_write(route, transfer::move(bytes), kind);
    }

  private:
    LocalDeliveryAdmission start_write(HumanReplyRoute route, WireBatch bytes,
                                       LocalDeliveryKind kind) {
        if (phase_.state() != S::Idle || receipt_)
            return {LocalDeliveryCode::busy, route, 0, kind};
        if (!route.scope || !route.request || bytes.empty())
            return {LocalDeliveryCode::invalid_frame, route, 0, kind};
        auto size = bytes.size();
        current_.emplace(Batch{route, transfer::move(bytes)});
        kind_ = kind;
        preview_bytes_ = 0;
        offset_ = 0;
        move<E::Accept>();
        // Even timer/poll failure is a physical failure receipt after local
        // admission, not an instruction to resubmit the human turn.
        auto result = uv_timer_start(
            &timer_,
            [](uv_timer_t* handle) {
                static_cast<SocketReplyOutbox*>(handle->data)
                    ->finish(LocalDeliveryCode::timeout, 0);
            },
            write_timeout_ms, 0);
        if (result)
            finish(LocalDeliveryCode::setup, result);
        else {
            timing_ = true;
            pump();
        }
        return {LocalDeliveryCode::ok, route, size, kind};
    }

  public:
    LocalDeliveryAdmission append_terminal(HumanReplyRoute route, WireBatch bytes) {
        // The current preview is part of the same physical byte sequence.
        // It may be sealed with one terminal batch, never a new request.
        if (phase_.state() != S::Writing || kind_ != LocalDeliveryKind::preview ||
            current_->route != route || !terminals_.empty()) {
            // Reserve bounded room for compact receipts without multiplying the
            // number of full-size terminal batches held for a slow reader.
            if (!pending() || terminals_.size() >= 35 ||
                (bytes.size() > max_preview && full_batches_reserved()) ||
                (current_->route == route && kind_ == LocalDeliveryKind::terminal) ||
                read_range::any(terminals_.begin(), terminals_.end(),
                                [route](auto const* queued) { return queued->route == route; }))
                return {LocalDeliveryCode::busy, route};
            auto size = bytes.size();
            if (!size || size > max_wire + 64 * 1024)
                return {LocalDeliveryCode::frame_limit, route};
            terminals_.push_back({route, transfer::move(bytes)});
            return {LocalDeliveryCode::ok, route, size};
        }
        if (bytes.empty() || current_->bytes.size() > max_preview ||
            bytes.size() > max_wire + 64 * 1024)
            return {LocalDeliveryCode::frame_limit, route};
        auto size = bytes.size();
        preview_bytes_ = current_->bytes.size();
        current_->bytes.insert(current_->bytes.end(), bytes.begin(), bytes.end());
        kind_ = LocalDeliveryKind::terminal;
        pump();
        return {LocalDeliveryCode::ok, route, size};
    }
    bool receipt_ready() const noexcept {
        return receipt_.has_value();
    }
    std::optional<LocalDeliveryReceipt> take() {
        if (!receipt_)
            return {};
        auto receipt = std::exchange(receipt_, {}).value();
        if (phase_.state() == S::Delivered)
            move<E::Take>();
        current_->bytes.clear();
        if (!terminals_.empty()) {
            auto queued = std::exchange(terminals_.front(), {});
            terminals_.pop_front();
            if (receipt.code != LocalDeliveryCode::ok) {
                receipt_.emplace(LocalDeliveryReceipt{receipt.code, queued.route, 0,
                                                      queued.bytes.size(), receipt.system,
                                                      receipt.cleanup});
            } else {
                auto size = queued.bytes.size();
                auto route = queued.route;
                auto admitted =
                    start_write(route, transfer::move(queued).bytes, LocalDeliveryKind::terminal);
                if (!admitted.accepted())
                    receipt_.emplace(LocalDeliveryReceipt{admitted.code, route, 0, size});
            }
        }
        if (!pending())
            current_.reset();
        return receipt;
    }
    void begin_close(std::function<void()> wake) noexcept {
        if (phase_.state() == S::Closed || phase_.state() == S::Closing)
            return;
        lease::access::make_rw(close_wake_).assign(transfer::move(wake));
        close_ok_ = !pending();
        move<E::Close>();
        if (disarm())
            close_ok_ = false;
        auto closed = [](uv_handle_t* handle) {
            auto* self = static_cast<SocketReplyOutbox*>(handle->data);
            ++self->joined_;
            if (self->close_ready() && self->close_wake_)
                self->close_wake_();
        };
        if (poll_init_)
            uv_close(interop::uv_handle(&poll_), closed);
        if (timer_init_)
            uv_close(interop::uv_handle(&timer_), closed);
    }
    [[nodiscard]] bool close_ready() const noexcept {
        return phase_.state() == S::Closed ||
               (phase_.state() == S::Closing &&
                joined_ == unsigned(poll_init_) + unsigned(timer_init_));
    }
    [[nodiscard]] std::optional<bool> finish_close() noexcept {
        if (phase_.state() == S::Closed)
            return close_ok_;
        if (!close_ready())
            return {};
        move<E::Joined>();
        lease::access::make_rw(close_wake_).assign(std::function<void()>{});
        return close_ok_;
    }
    bool close() noexcept {
        begin_close({});
        for (;;) {
            if (auto joined = finish_close())
                return *joined;
            if (!uv_run(loop_, UV_RUN_ONCE) && !close_ready())
                std::terminate();
        }
    }
};
struct Request {
    std::string id, text;
    std::optional<HumanInteractionSelection> interaction{};
    bool control_cards = false;
};
struct ConfigurationRequest {
    std::string id;
    ConfigurationQuery query;
    std::optional<model::cache_configuration::Patch> cache;
    std::optional<memory::index_refresh::Request> refresh{};
    std::optional<memory::l3_inventory::SwapStatusQuery> swap{};
    std::optional<ProviderLifecycleRequest> provider{};
};
struct SessionReady {};
struct Refusal {
    std::string id;
    std::string message{};
};
struct Malformed {};
using Parsed = std::variant<Request, ConfigurationRequest, SessionReady, Refusal, Malformed>;
Parsed parse_human_frame(std::string bytes) {
    auto value = persistence::decode_value(persistence::Bytes(bytes.begin(), bytes.end()));
    if (!value.failure.ok() || !value.value.is_object())
        return Malformed{};
    auto* object = &value.value;
    auto type = object->find("type");
    if (type != object->end() && !type->is_string())
        return Malformed{};
    if (type != object->end() && *type == "session_ready")
        return SessionReady{};
    auto id = object->find("request_id");
    if (id == object->end() || !id->is_string())
        return Malformed{};
    auto request = id->get<std::string>();
    if (request.empty() || request.size() > 256 || request.find('\0') != request.npos ||
        request.starts_with("task-notification:"))
        return Malformed{};
    // Only the interactive client opts into one-shot cards. This hint
    // changes presentation only. The owner verifies scope, generation and token.
    auto cards = object->find("control_cards_v1");
    const bool interactive = cards != object->end() && cards->is_boolean() && cards->get<bool>();
    if (type != object->end() && *type == "interaction_result") {
        auto interaction = object->find("interaction_id"), token = object->find("button_token"),
             inputs = object->find("input_values");
        auto field = [](Json const* value) {
            return value->is_string() && !value->template get_ref<std::string const&>().empty() &&
                   value->template get_ref<std::string const&>().size() <= 256 &&
                   value->template get_ref<std::string const&>().find('\0') == std::string::npos;
        };
        if (interaction == object->end() || token == object->end() || !field(&*interaction) ||
            !field(&*token))
            return Refusal{transfer::move(request),
                           "interaction is unavailable or the selection is invalid"};
        std::optional<std::string> input;
        if (inputs != object->end() && !inputs->is_null()) {
            if (!inputs->is_object() || inputs->size() > 1)
                return Refusal{transfer::move(request),
                               "interaction is unavailable or the selection is invalid"};
            if (!inputs->empty()) {
                auto v = inputs->find("value");
                if (v == inputs->end() || !v->is_string() ||
                    v->get_ref<std::string const&>().size() > 1024 * 1024 ||
                    v->get_ref<std::string const&>().find('\0') != std::string::npos)
                    return Refusal{transfer::move(request),
                                   "interaction is unavailable or the selection is invalid"};
                input.emplace(v->get<std::string>());
            }
        }
        auto kind = HumanInteractionKind::memory_review;
        if (auto tag = object->find("interaction_kind"); tag != object->end()) {
            if (!interactive || input)
                return Refusal{transfer::move(request)};
            if (*tag == "control_panel")
                kind = HumanInteractionKind::control_panel;
            else if (*tag == "model_menu")
                kind = HumanInteractionKind::model_menu;
            else if (*tag == "model_switch_confirmation")
                kind = HumanInteractionKind::model_confirmation;
            else if (*tag == "reset_confirmation")
                kind = HumanInteractionKind::reset_confirmation;
            else
                return Refusal{transfer::move(request)};
        }
        return Request{transfer::move(request),
                       {},
                       HumanInteractionSelection{interaction->get<std::string>(),
                                                 token->get<std::string>(), transfer::move(input),
                                                 kind},
                       interactive};
    }
    auto text = object->find("text");
    auto attachments = object->find("attachments");
    if ((type != object->end() && *type != "user_message" && *type != "slash_command") ||
        (attachments != object->end() && (!attachments->is_array() || !attachments->empty())) ||
        text == object->end() || !text->is_string())
        return Refusal{transfer::move(request)};
    auto line = text->get<std::string>();
    if (line.size() > 1024 * 1024 || line.find('\0') != line.npos)
        return Refusal{transfer::move(request)};
    // The frame's type is transport metadata, never a control authority.
    // The resident classifies the normalized trusted human text.
    auto [start, size] = utf8::trim_extent(line);
    return Request{transfer::move(request), line.substr(start, size), {}, interactive};
}
Parsed parse_configuration_frame(std::string bytes) {
    auto value = persistence::decode_value(persistence::Bytes(bytes.begin(), bytes.end()));
    if (!value.failure.ok() || !value.value.is_object())
        return Malformed{};
    auto* object = &value.value;
    auto id = object->find("id");
    if (id == object->end() || !id->is_string())
        return Malformed{};
    auto request = id->get<std::string>();
    if (request.empty() || request.size() > 256 || request.find('\0') != request.npos)
        return Malformed{};
    auto type = object->find("type"), method = object->find("method"),
         params = object->find("params");
    if (object->size() != 4 || type == object->end() || *type != "request" ||
        method == object->end() || !method->is_string() || params == object->end() ||
        !params->is_object())
        return Refusal{transfer::move(request), "Invalid configuration request"};
    auto query = configuration_query(method->get_ref<std::string const&>());
    if (!query)
        return Refusal{transfer::move(request), "Unknown configuration operation"};
    if (*query == ConfigurationQuery::cache_inspect ||
        *query == ConfigurationQuery::cache_configure) {
        namespace c = model::cache_configuration;
        c::Patch patch;
        if (*query == ConfigurationQuery::cache_inspect && !params->empty())
            return Refusal{transfer::move(request), "inspect takes no arguments"};
        if (*query == ConfigurationQuery::cache_configure) {
            for (auto item = params->begin(); item != params->end(); ++item) {
                if (item.key() == "mode" && item->is_string()) {
                    if (*item == "reminder")
                        patch.mode.emplace(c::Mode::reminder);
                    else if (*item == "keep-alive")
                        patch.mode.emplace(c::Mode::keep_alive);
                    else
                        return Refusal{transfer::move(request), "Invalid cache policy"};
                } else if (item.key() == "enabled" && item->is_boolean())
                    patch.enabled.emplace(item->get<bool>());
                else if ((item.key() == "lead_seconds" || item.key() == "min_prefix_tokens") &&
                         item->is_number_integer())
                    (item.key() == "lead_seconds" ? patch.lead_seconds : patch.min_prefix_tokens)
                        .emplace(item->dump());
                else
                    return Refusal{transfer::move(request), "Invalid cache configuration field"};
            }
            if (patch.empty())
                return Refusal{transfer::move(request), "configure requires at least one setting"};
        }
        return ConfigurationRequest{transfer::move(request), *query, transfer::move(patch)};
    }
    if (memory_provider_query(*query)) {
        auto name = params->find("name");
        if (params->size() != 1 || name == params->end() || !name->is_string() ||
            !memory::valid_provider_id(name->get_ref<std::string const&>()))
            return Refusal{transfer::move(request), "Memory provider name is required"};
        return ConfigurationRequest{
            transfer::move(request),
            *query,
            {},
            {},
            {},
            ProviderLifecycleRequest{name->get<std::string>(),
                                     *query == ConfigurationQuery::memory_attach
                                         ? ProviderLifecycleAction::attach
                                         : ProviderLifecycleAction::detach}};
    }
    if (*query == ConfigurationQuery::memory_swap_start) {
        auto name = params->find("name");
        if (params->size() != 1 || name == params->end() || !name->is_string() ||
            name->get_ptr<const std::string*>()->empty() ||
            name->get_ref<std::string const&>().size() > 255 ||
            name->get_ref<std::string const&>().find('\0') != std::string::npos)
            return Refusal{transfer::move(request), "Memory provider name is required"};
        return ConfigurationRequest{
            transfer::move(request),
            *query,
            {},
            {},
            memory::l3_inventory::SwapStatusQuery{
                {}, memory::l3_inventory::SwapControl::start, {}, name->get<std::string>()}};
    }
    if (memory_swap_query(*query)) {
        auto id = params->find("job_id");
        if (params->size() != 1 || id == params->end() || !id->is_string() ||
            id->get_ptr<const std::string*>()->empty() ||
            id->get_ref<std::string const&>().size() > 255 ||
            id->get_ref<std::string const&>().find('\0') != std::string::npos)
            return Refusal{transfer::move(request), "Migration job_id is required"};
        return ConfigurationRequest{
            transfer::move(request),
            *query,
            {},
            {},
            memory::l3_inventory::SwapStatusQuery{
                id->get<std::string>(), *query == ConfigurationQuery::memory_swap_cancel
                                            ? memory::l3_inventory::SwapControl::pause
                                        : *query == ConfigurationQuery::memory_swap_resume
                                            ? memory::l3_inventory::SwapControl::resume
                                            : memory::l3_inventory::SwapControl::inspect}};
    }
    if (*query == ConfigurationQuery::memory_refresh) {
        memory::index_refresh::Request refresh;
        for (auto item = params->begin(); item != params->end(); ++item) {
            if (item.key() == "name" && item->is_string() &&
                memory::valid_provider_id(item->get_ref<std::string const&>()))
                refresh.provider.emplace(item->get<std::string>());
            else if (item.key() == "limit" && item->is_number_integer() && *item >= 1 &&
                     *item <= 10000)
                refresh.limit = item->get<std::uint32_t>();
            else if (item.key() == "retry_failed" && item->is_boolean())
                refresh.retry_failed = item->get<bool>();
            else
                return Refusal{transfer::move(request), "Invalid index refresh arguments"};
        }
        return ConfigurationRequest{transfer::move(request), *query, {}, transfer::move(refresh)};
    }
    if (*query == ConfigurationQuery::memory_inspect && !params->empty()) {
        // This graph has one admitted passive storage provider, not a plugin
        // dispatch surface. Do not normalize unknown names into that provider.
        auto name = params->find("name");
        if (params->size() != 1 || name == params->end() || !name->is_string() ||
            *name != "sqlite_vec_l3")
            return Refusal{transfer::move(request), "Unknown or invalid memory provider"};
        return ConfigurationRequest{transfer::move(request), *query, {}};
    }
    if (!params->empty())
        return Refusal{transfer::move(request), *query == ConfigurationQuery::identity_refresh
                                                    ? "refresh takes no arguments"
                                                    : "inspect takes no arguments"};
    return ConfigurationRequest{transfer::move(request), *query, {}};
}
using SocketInput = std::variant<LocalSocketMessage, LocalConfigurationMessage, LocalSocketError,
                                 LocalDeliveryAdmission, LocalDeliveryReceipt>;
struct Peer {
    int fd;
    std::uint64_t scope;
    DialogueIngress ingress;
    SocketReplyOutbox outbox;
    bool retire_after_output = false;
    std::string observed_session;
    std::optional<Parsed> deferred;
    std::optional<HumanImmediateControl> deferred_control;
    Peer(uv_loop_t* loop, int source, std::uint64_t id)
        : fd(source), scope(id), ingress(loop, InputFormat::frames), outbox(loop, source) {}
    void begin_close(std::function<void()> wake) noexcept {
        outbox.begin_close(wake);
        ingress.begin_close(transfer::move(wake));
    }
    [[nodiscard]] bool close_ready() const noexcept {
        return outbox.close_ready() && ingress.close_ready();
    }
    [[nodiscard]] std::optional<bool> finish_close() noexcept {
        if (closed_)
            return closed_;
        auto output = outbox.finish_close();
        auto input = ingress.finish_close();
        if (!output || !input)
            return {};
        bool ok = *output && *input;
        if (fd >= 0) {
            if (::close(fd))
                ok = false;
            fd = -1;
        }
        closed_.emplace(ok);
        return closed_;
    }
    [[nodiscard]] bool close() noexcept {
        begin_close({});
        // Only detached/legacy destruction may drive the input loop here.
        bool ok = outbox.close();
        ok = ingress.close() && ok;
        auto joined = finish_close();
        return joined && *joined && ok;
    }
    std::optional<bool> closed_;
    ~Peer() {
        if (!close())
            std::fputs("native socket peer cleanup failed\n", stderr);
    }
};
}
class LocalFramedSocket {
    // Listener readiness is the same Fresh/Reading/Paused/Failed/Closing/
    // Closed topology as local ingress; pause after notification and when
    // all slots occupied. Physical poll state is not a second authority.
    struct Phase final : jacquard::DialogueIngressPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase_;
    uv_loop_t* loop_;
    const SocketProfile profile_;
    int fd_ = -1;
    uv_poll_t poll_{};
    bool initialized_ = false, joined_ = false;
    bool path_owned_ = false, cleanup_ok_ = true;
    std::string path_;
    struct stat bound_{};
    std::array<std::unique_ptr<Peer>, max_peers> peers_{}, retiring_{};
    bool fenced_ = false;
    std::function<void()> close_wake_;
    bool close_ok_ = true;
    std::size_t cursor_ = 0;
    std::uint64_t scope_ = 0, request_ = 0;
    std::optional<HumanReplyRoute> outstanding_;
    WireBatch joined_ack_;
    std::string external_id_;
    bool control_cards_ = false;
    std::optional<HumanReplyRoute> immediate_route_;
    std::string immediate_id_;
    // A compact request may outlive the main request on the same peer.
    // Preserve each independent return address without occupying the
    // interrupt/status slot while waiting for a round boundary.
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::string> compact_routes_;
    std::optional<HumanReplyRoute> side_route_;
    std::string side_id_;
    template <E event> void move() noexcept {
        if (!phase_.dispatch<event>())
            std::terminate();
    }
    void fail(char const* reason, int code, std::source_location site) noexcept {
        if (phase_.state() != S::Failed)
            stdio::line(stderr,
                        {"native socket failure reason=", reason, " code=", std::to_string(code),
                         " line=", std::to_string(static_cast<unsigned>(site.line()))});
        if (phase_.state() == S::Reading && uv_poll_stop(&poll_))
            std::terminate();
        if (phase_.state() != S::Failed)
            move<E::Fail>();
    }
    void fail() noexcept {
        return fail("socket", 0, std::source_location::current());
    }

    void arm() noexcept {
        if (uv_poll_start(&poll_, UV_READABLE, [](uv_poll_t* h, int status, int) {
                auto* self = static_cast<LocalFramedSocket*>(h->data);
                if (status < 0) {
                    self->fail("poll", status, std::source_location::current());
                    return;
                }
                if (uv_poll_stop(h))
                    std::terminate();
                self->move<E::Pause>();
            }))
            fail();
    }
    [[nodiscard]] bool vacant() const noexcept {
        for (std::size_t i = 0; i < peers_.size(); ++i)
            if (!peers_[i] && !retiring_[i])
                return true;
        return false;
    }
    [[nodiscard]] bool retired_ready() const noexcept {
        return read_range::any(retiring_.begin(), retiring_.end(),
                               [](auto const* peer) { return *peer && (*peer)->close_ready(); });
    }
    void notify_close() noexcept {
        if (close_wake_)
            close_wake_();
    }
    void reap() noexcept {
        for (auto peer = retiring_.begin(); peer != retiring_.end(); ++peer) {
            if (!*peer)
                continue;
            auto receipt = (*peer)->finish_close();
            if (!receipt)
                continue;
            if (!*receipt) {
                cleanup_ok_ = false;
                std::fputs("native socket peer cleanup failed\n", stderr);
            }
            peer->reset();
        }
    }
    void accept_ready() {
        if (phase_.state() != S::Paused)
            return;
        reap();
        for (std::size_t i = 0; i < peers_.size(); ++i) {
            auto* slot = &peers_[i];
            if (*slot || retiring_[i])
                continue;
            int fd;
            do {
                fd = ::accept(fd_, nullptr, nullptr);
            } while (fd < 0 && errno == EINTR);
            if (fd < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    fail("accept", errno, std::source_location::current());
                    return;
                }
                move<E::Resume>();
                arm();
                return;
            }
            // Refuse connections while disabled. A request sent during the fence
            // must never be replayed on a later enable.
            if (fenced_) {
                if (::close(fd))
                    cleanup_ok_ = false;
                continue;
            }
            if (!configure_socket(fd)) {
                if (::close(fd))
                    cleanup_ok_ = false;
                std::fputs("native socket peer setup refused\n", stderr);
                continue;
            }
            if ((scope_ & human_scope_mask) == human_scope_mask) {
                if (::close(fd))
                    cleanup_ok_ = false;
                fail();
                return;
            }
            lease::access::make_rw(*slot).assign(std::make_unique<Peer>(loop_, fd, ++scope_));
            if (!(*slot)->ingress.start(fd) || !(*slot)->outbox.start()) {
                std::fputs("native socket peer ingress/outbox refused\n", stderr);
                retire(i);
            }
        }
    }
    Parsed parse(std::string bytes) {
        return profile_ == SocketProfile::human ? parse_human_frame(transfer::move(bytes))
                                                : parse_configuration_frame(transfer::move(bytes));
    }
    void retire(std::size_t index) noexcept {
        if (!peers_[index])
            return;
        if (retiring_[index])
            std::terminate();
        lease::access::make_rw(retiring_[index]).assign(std::exchange(peers_[index], {}));
        retiring_[index]->begin_close([this] { notify_close(); });
        // Immediate refusals may have no initialized handles.
        reap();
    }

  public:
    explicit LocalFramedSocket(uv_loop_t* loop, SocketProfile profile, std::uint64_t slot)
        : loop_(loop), profile_(profile), scope_(slot << human_scope_bits) {}
    LocalFramedSocket(uv_loop_t* loop, SocketProfile profile)
        : LocalFramedSocket(loop, transfer::move(profile), 0) {}

    ~LocalFramedSocket() {
        if (!close())
            std::fputs("native local socket cleanup failed\n", stderr);
    }
    [[nodiscard]] bool fresh() const noexcept {
        return phase_.state() == S::Fresh;
    }
    bool start(std::string root, std::optional<std::string> binding) {
        if (phase_.state() != S::Fresh || !loop_)
            return false;
        std::error_code ec;
        root.assign(std::filesystem::canonical(root, ec).string());
        struct stat directory{};
        // The private, user-owned root is the authorization boundary. No
        // exposure during bind/chmod even if the process has a permissive umask.
        if (ec || ::stat(root.c_str(), &directory) || !S_ISDIR(directory.st_mode) ||
            directory.st_uid != ::geteuid() || (directory.st_mode & 0077)) {
            fail();
            return false;
        }
        if (profile_ == SocketProfile::configuration) {
            persistence::Descriptor base(::pal::native_v1::posix::open_file(
                root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            if (!base.valid()) {
                fail();
                return false;
            }
            auto data = persistence::open_child(base.get(), "data", true);
            if (!data.failure.ok() || !data.value.valid()) {
                fail();
                return false;
            }
            auto control = persistence::open_child(data.value.get(), "control", true);
            if (!control.failure.ok() || !control.value.valid()) {
                fail();
                return false;
            }
            path_.assign(root + "/data/control/config.sock");
        } else {
            path_.assign(binding ? *transfer::move(binding) : root + "/pal.sock");
            if (!channel::local_binding(root, path_)) {
                fail();
                return false;
            }
        }
        sockaddr_un addr{};
        if (path_.size() >= sizeof(addr.sun_path)) {
            fail();
            return false;
        }
        addr.sun_family = AF_UNIX;
        std::copy(path_.begin(), path_.end(), addr.sun_path);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd_ < 0 || !configure_socket(fd_)) {
            fail();
            return false;
        }
        if (interop::bind_unix(fd_, &addr) &&
            (errno != EADDRINUSE ||
             (profile_ != SocketProfile::configuration && path_ != root + "/pal.sock") ||
             !reclaim_refused_socket(addr) || interop::bind_unix(fd_, &addr))) {
            fail();
            return false;
        }
        if (::lstat(path_.c_str(), &bound_) || !S_ISSOCK(bound_.st_mode) ||
            bound_.st_uid != ::geteuid()) {
            fail();
            return false;
        }
        path_owned_ = true;
        if (::chmod(path_.c_str(), 0600) || ::listen(fd_, max_peers) ||
            uv_poll_init(loop_, &poll_, fd_)) {
            fail();
            return false;
        }
        initialized_ = true;
        uv_handle_set_data(interop::uv_handle(&poll_), this);
        move<E::Start>();
        arm();
        return phase_.state() == S::Reading;
    }
    std::optional<LocalDeliveryReceipt> take_delivery() {
        reap();
        for (std::size_t index = 0; index < max_peers; ++index) {
            auto* peer = peers_[index].get();
            if (!peer)
                continue;
            auto receipt = peer->outbox.take();
            if (!receipt)
                continue;
            if (receipt->code != LocalDeliveryCode::ok)
                peer->retire_after_output = true;
            if (peer->retire_after_output && !peer->outbox.pending())
                retire(index);
            return receipt;
        }
        return {};
    }
    bool output_pending() const noexcept {
        return read_range::any(peers_.begin(), peers_.end(),
                               [](auto const* peer) { return *peer && (*peer)->outbox.pending(); });
    }
    IngressFence fence(bool pause) noexcept {
        if (phase_.state() != S::Reading && phase_.state() != S::Paused)
            return IngressFence::failed;
        if (pause && (reserved() || output_pending() ||
                      read_range::any(peers_.begin(), peers_.end(),
                                      [](auto const* peer) { return bool(*peer); })))
            return IngressFence::busy;
        if (!pause && fenced_) {
            if (phase_.state() == S::Reading) {
                if (uv_poll_stop(&poll_))
                    return IngressFence::failed;
                move<E::Pause>();
            }
            accept_ready();
            if (phase_.state() != S::Reading)
                return phase_.state() == S::Paused ? IngressFence::busy : IngressFence::failed;
        }
        fenced_ = pause;
        return IngressFence::ready;
    }
    channel::SocketObservation observe() const {
        auto reading = phase_.state() == S::Reading || phase_.state() == S::Paused;
        channel::SocketObservation value{path_, 0, buffered_messages(), 0,
                                         reading && initialized_ && path_owned_};
        for (auto peer = peers_.cbegin(); peer != peers_.cend(); ++peer)
            if (*peer) {
                ++value.sessions;
                if ((*peer)->outbox.pending())
                    ++value.outbox;
            }
        return value;
    }
    LocalDeliveryAdmission enqueue(Peer* peer, HumanReplyRoute route, std::string id,
                                   std::vector<Json> frames, WireBatch joined) {
        auto packed = encode_batch(profile_, transfer::move(id), transfer::move(frames));
        if (auto* error = std::get_if<LocalDeliveryCode>(&packed))
            return {*error, route};
        auto bytes = std::get<WireBatch>(transfer::move(packed));
        if (!joined.empty()) {
            if (bytes.size() > max_wire + 64 * 1024 - joined.size())
                return {LocalDeliveryCode::frame_limit, route};
            bytes.insert(bytes.begin(), joined.begin(), joined.end());
        }
        if (peer->outbox.available())
            return peer->outbox.begin(route, transfer::move(bytes), LocalDeliveryKind::terminal);
        return peer->outbox.append_terminal(route, transfer::move(bytes));
    }
    LocalDeliveryAdmission enqueue(Peer* peer, HumanReplyRoute route, std::string id,
                                   std::vector<Json> frames) {
        return enqueue(peer, transfer::move(route), transfer::move(id), transfer::move(frames), {});
    }

    bool control_cards() const noexcept {
        return outstanding_ && control_cards_;
    }
    bool remember_session(HumanReplyRoute route, std::string session) noexcept {
        if (outstanding_ != route && immediate_route_ != route && side_route_ != route &&
            !compact_routes_.contains({route.scope, route.request}))
            return false;
        for (auto it = peers_.begin(); it != peers_.end(); ++it) {
            auto* peer = it->get();
            if (!peer || peer->scope != route.scope)
                continue;
            if (!peer->observed_session.empty() && peer->observed_session != session)
                return false;
            peer->observed_session.assign(transfer::move(session));
            return true;
        }
        return false;
    }
    LocalDeliveryAdmission task_notice(channel::UserRoute route, std::string delivery_id,
                                       TaskContent content) noexcept {
        if (profile_ != SocketProfile::human ||
            (phase_.state() != S::Reading && phase_.state() != S::Paused))
            return {LocalDeliveryCode::wrong_route, {}};
        if (reserved())
            return {LocalDeliveryCode::busy, {}};
        auto parsed = ir::parse_json(std::exchange(route.reply_target, {}));
        auto* target = std::get_if<Json>(&parsed);
        if (!target || !target->is_object())
            return {LocalDeliveryCode::wrong_route, {}};
        for (auto it = peers_.begin(); it != peers_.end(); ++it) {
            auto* peer = it->get();
            if (!peer || peer->retire_after_output || peer->observed_session.empty())
                continue;
            auto expected = "socket:" + route.endpoint + ":" + peer->observed_session;
            if (route.scope != expected ||
                target->value("session_id", Json{}) != peer->observed_session ||
                target->value("control_scope_key", Json{}) != expected)
                continue;
            if (!peer->outbox.available() || request_ == std::numeric_limits<std::uint64_t>::max())
                return {LocalDeliveryCode::busy, {}};
            auto request = "task-notification:" + delivery_id;
            if (auto* card = std::get_if<TaskCard>(&content)) {
                auto parsed = ir::parse_json(std::exchange(card->projection, {}));
                auto* projection = std::get_if<Json>(&parsed);
                if (!projection || !projection->is_object())
                    return {LocalDeliveryCode::invalid_frame, {}};
                return enqueue(
                    peer, {peer->scope, ++request_}, transfer::move(request),
                    {{{"type", card->mode == TaskCardMode::resolve ? "interactive_resolve"
                                                                   : "interactive_open"},
                      {"interaction", std::get<Json>(transfer::move(parsed))}}});
            }
            if (auto* file = std::get_if<TaskAttachment>(&content))
                return enqueue(peer, {peer->scope, ++request_}, transfer::move(request),
                               {{{"type", "attachment"},
                                 {"path", std::exchange(file->path, {})},
                                 {"file_name", std::exchange(file->name, {})},
                                 {"mime_type", std::exchange(file->mime, {})},
                                 {"caption", std::exchange(file->caption, {})}}});
            return enqueue(
                peer, {peer->scope, ++request_}, transfer::move(request),
                {{{"type", "text_delta"}, {"text", std::get<std::string>(transfer::move(content))}},
                 {{"type", "done"}, {"finish_reason", "stop"}}});
        }
        return {LocalDeliveryCode::wrong_route, {}};
    }
    LocalDeliveryAdmission present_attachment(HumanReplyRoute route, TaskAttachment file) {
        return present_frame(route, {{"type", "attachment"},
                                     {"path", std::exchange(file.path, {})},
                                     {"file_name", std::exchange(file.name, {})},
                                     {"mime_type", std::exchange(file.mime, {})},
                                     {"caption", transfer::move(file).caption}});
    }
    LocalDeliveryAdmission present_frame(HumanReplyRoute route, Json frame) {
        std::vector<Json> frames;
        frames.emplace_back(transfer::move(frame));
        return present_preview(route, transfer::move(frames));
    }
    LocalDeliveryAdmission present_preview(HumanReplyRoute route, std::vector<Json> frames) {
        constexpr auto kind = LocalDeliveryKind::preview;
        auto* id = outstanding_ && route == *outstanding_ ? &external_id_
                   : side_route_ && route == *side_route_ ? &side_id_
                                                          : nullptr;
        if (!id) {
            auto pending = compact_routes_.find({route.scope, route.request});
            if (pending == compact_routes_.end())
                return {LocalDeliveryCode::wrong_route, route, 0, kind};
            id = &pending->second;
        }
        for (auto it = peers_.begin(); it != peers_.end(); ++it) {
            auto* peer = it->get();
            if (!peer || peer->scope != route.scope)
                continue;
            if (!peer->outbox.available())
                return {LocalDeliveryCode::busy, route, 0, kind};
            auto packed = encode_batch(profile_, *id, transfer::move(frames));
            if (auto* error = std::get_if<LocalDeliveryCode>(&packed))
                return {*error, route, 0, kind};
            auto bytes = std::get<WireBatch>(transfer::move(packed));
            if (bytes.size() > max_preview)
                return {LocalDeliveryCode::frame_limit, route, 0, kind};
            return peer->outbox.begin(route, transfer::move(bytes), kind);
        }
        return {LocalDeliveryCode::wrong_route, route, 0, kind};
    }
    std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed,
                                                        HumanImmediateResolver resolver,
                                                        bool group_busy) {
        if ((!group_busy && !outstanding_ && !side_route_) || immediate_route_)
            return {};
        accept_ready();
        if (phase_.state() == S::Failed)
            return {};
        auto eligible = [interrupt_allowed, side_allowed, this](HumanImmediateControl command) {
            if (command == HumanImmediateControl::interrupt)
                return interrupt_allowed;
            if (command == HumanImmediateControl::side_question)
                return side_allowed && !side_route_;
            return true;
        };
        for (std::size_t i = 0; i < max_peers; ++i) {
            auto index = (cursor_ + i) % max_peers;
            auto* peer = peers_[index].get();
            if (!peer || !peer->outbox.available() || peer->retire_after_output)
                continue;
            const bool main_peer = outstanding_ && peer->scope == outstanding_->scope;
            const bool side_peer = side_route_ && peer->scope == side_route_->scope;
            // This is an eligibility hint only for the fixed immediate command
            // classes. Re-resolve the actual committed route before admission.
            auto classify = [this, scope = peer->scope, main_peer, side_peer, resolver = &resolver](
                                Parsed const* value) -> std::optional<HumanImmediateControl> {
                auto* request = std::get_if<Request>(value);
                if (!request || request->interaction ||
                    (main_peer && request->id == external_id_) ||
                    (side_peer && request->id == side_id_))
                    return {};
                for (auto entry = compact_routes_.begin(); entry != compact_routes_.end(); ++entry)
                    if (entry->first.first == scope && entry->second == request->id)
                        return {};
                return *resolver ? (*resolver)(request->text)
                                 : human_immediate_candidate(request->text);
            };
            for (unsigned budget = 0; budget < 16; ++budget) {
                std::optional<Parsed> next;
                std::optional<HumanImmediateControl> command;
                if (peer->deferred &&
                    (!peer->deferred_control || !eligible(*peer->deferred_control))) {
                    auto* first = std::get_if<Request>(&*peer->deferred);
                    if (!first || first->interaction ||
                        control::slash_candidate(first->text, false) ||
                        !peer->ingress.consume_matching(
                            [this, first, classify, eligible, out = &next,
                             control = &command](std::string bytes) -> std::optional<bool> {
                                auto candidate = parse(transfer::move(bytes));
                                auto* queued = std::get_if<Request>(&candidate);
                                if (!queued || queued->interaction || queued->id == first->id)
                                    return {};
                                if (!control::slash_candidate(queued->text, false))
                                    return false;
                                auto choice = classify(&candidate);
                                if (!choice || !eligible(*choice))
                                    return {};
                                control->emplace(*choice);
                                out->emplace(transfer::move(candidate));
                                return true;
                            }))
                        break;
                } else {
                    if (peer->deferred)
                        next.emplace(std::exchange(peer->deferred, {}).value());
                    peer->deferred_control.reset();
                }
                if (!next) {
                    auto frame = peer->ingress.take_frame();
                    if (std::holds_alternative<InputPending>(frame))
                        break;
                    if (auto* end = std::get_if<InputEnd>(&frame)) {
                        // A client may half-close its write side and still expect the reply.
                        if (main_peer || side_peer)
                            break;
                        if (*end == InputEnd::invalid)
                            std::fputs("native socket malformed frame\n", stderr);
                        retire(index);
                        break;
                    }
                    next.emplace(parse(std::get<std::string>(transfer::move(frame))));
                }
                auto parsed = *transfer::move(next);
                if (std::holds_alternative<SessionReady>(parsed))
                    continue;
                auto* request = std::get_if<Request>(&parsed);
                if (!command) {
                    if (auto choice = classify(&parsed))
                        command.emplace(*choice);
                }
                if (!request || !command || !eligible(*command)) {
                    peer->deferred.emplace(transfer::move(parsed));
                    if (command)
                        peer->deferred_control.emplace(*command);
                    else
                        peer->deferred_control.reset();
                    continue;
                }
                if (++request_ == 0) {
                    fail();
                    return {};
                }
                HumanReplyRoute route{peer->scope, request_};
                if (*command == HumanImmediateControl::compact) {
                    compact_routes_.emplace(std::pair{route.scope, route.request}, request->id);
                } else if (*command == HumanImmediateControl::side_question) {
                    side_route_.emplace(route);
                    side_id_.assign(request->id);
                } else {
                    immediate_route_.emplace(route);
                    immediate_id_.assign(request->id);
                }
                cursor_ = (index + 1) % max_peers;
                return LocalImmediateRequest{
                    {{route, std::exchange(request->text, {})}, std::exchange(request->id, {})},
                    *command};
            }
        }
        return {};
    }
    std::vector<LocalDeliveryAdmission> interject(HumanReplyRoute route, InterjectionAccess port,
                                                  std::size_t credits) {
        // A private local endpoint is one conversation. Peer scopes retain
        // separate reply handles. Inspect only complete, contiguous user frames.
        if (profile_ != SocketProfile::human || outstanding_ != route || immediate_route_ ||
            side_route_)
            return {};
        struct Prefix {
            std::size_t peer, frames = 0;
            WireBatch ack;
            std::vector<std::string> admitted;
        };
        std::vector<Prefix> prefixes;
        std::vector<std::string> texts;
        std::size_t room = history::human_text_limit;
        for (std::size_t i = 0; i < max_peers && texts.size() < 64; ++i) {
            auto index = (cursor_ + i) % max_peers;
            auto* peer = peers_[index].get();
            if (!peer || peer->retire_after_output)
                continue;
            bool original = peer->scope == route.scope;
            if (!original && (!credits || !peer->outbox.available()))
                continue;
            Prefix prefix{index, 0, {}, {}};
            auto collect = [prefix = &prefix, room = &room, texts = &texts, this,
                            original](Parsed const* parsed) {
                auto* value = std::get_if<Request>(parsed);
                if (!value || value->interaction || value->text.empty() ||
                    value->text.size() > *room || texts->size() >= 64 ||
                    value->text.find('\0') != std::string::npos || !utf8::valid_utf8(value->text) ||
                    control::slash_candidate(value->text, false) ||
                    (original && value->id == external_id_))
                    return false;
                std::vector<Json> frames;
                if (!original)
                    frames.push_back({{"type", "text_delta"}, {"text", interjection_ack}});
                frames.push_back({{"type", "done"}, {"finish_reason", "stop"}});
                auto ack = encode_batch(profile_, value->id, transfer::move(frames));
                auto* bytes = std::get_if<WireBatch>(&ack);
                if (!bytes ||
                    (original ? joined_ack_.size() : 0) + prefix->ack.size() + bytes->size() >
                        max_preview)
                    return false;
                prefix->ack.insert(prefix->ack.end(), bytes->begin(), bytes->end());
                *room -= value->text.size();
                prefix->admitted.push_back(value->id);
                texts->push_back(value->text);
                return true;
            };
            if (peer->deferred && !collect(&*peer->deferred))
                continue;
            for (auto bytes : transfer::Drain{peer->ingress.buffered_frames()}) {
                auto parsed = parse_human_frame(transfer::move(bytes));
                if (!std::holds_alternative<SessionReady>(parsed) && !collect(&parsed))
                    break;
                ++prefix.frames;
            }
            if (prefix.ack.empty())
                continue;
            if (!original)
                --credits;
            prefixes.push_back(transfer::move(prefix));
        }
        if (texts.empty() ||
            request_ > std::numeric_limits<std::uint64_t>::max() - prefixes.size() ||
            !port->publish(transfer::move(texts)))
            return {};
        // Publication and consumption are synchronous on this lane. A failed
        // physical receipt cannot undo the append or submit the input again.
        std::vector<LocalDeliveryAdmission> results;
        for (auto prefix = prefixes.begin(); prefix != prefixes.end(); ++prefix) {
            auto* peer = peers_[prefix->peer].get();
            peer->deferred.reset();
            peer->deferred_control.reset();
            for (std::size_t n = 0; n < prefix->frames; ++n)
                if (!std::holds_alternative<std::string>(peer->ingress.take_frame())) {
                    fail();
                    return results;
                }
            for (auto id : transfer::Drain{std::exchange(prefix->admitted, {})})
                port->admitted(transfer::move(id));
            if (peer->scope == route.scope) {
                // The original peer can have an in-flight preview. Its acknowledgements
                // share its terminal write and physical receipt, with distinct IDs.
                joined_ack_.insert(joined_ack_.end(), prefix->ack.begin(), prefix->ack.end());
            } else
                results.push_back(peer->outbox.begin({peer->scope, ++request_},
                                                     std::exchange(prefix->ack, {}),
                                                     LocalDeliveryKind::terminal));
        }
        return results;
    }
    std::size_t buffered_messages() const {
        auto ordinary = [](Parsed const* parsed) {
            auto* request = std::get_if<Request>(parsed);
            return request && !request->text.empty() &&
                   !control::slash_candidate(request->text, false);
        };
        std::size_t result = 0;
        for (auto it = peers_.cbegin(); it != peers_.cend(); ++it) {
            auto* peer = it->get();
            if (!peer)
                continue;
            if (peer->deferred && std::holds_alternative<Malformed>(*peer->deferred))
                continue;
            if (peer->deferred && ordinary(&*peer->deferred))
                ++result;
            for (auto bytes : transfer::Drain{peer->ingress.buffered_frames()}) {
                auto parsed = parse_human_frame(transfer::move(bytes));
                if (std::holds_alternative<Malformed>(parsed))
                    break;
                if (ordinary(&parsed))
                    ++result;
            }
        }
        return result;
    }
    LocalDeliveryAdmission deliver_immediate(HumanReplyRoute route, std::string id,
                                             std::vector<Json> frames) {
        auto pending = compact_routes_.find({route.scope, route.request});
        if (pending != compact_routes_.end() && pending->second == id) {
            compact_routes_.erase(pending);
        } else if (immediate_route_ && route == *immediate_route_ && id == immediate_id_) {
            immediate_route_.reset();
            immediate_id_.clear();
        } else if (side_route_ && route == *side_route_ && id == side_id_) {
            side_route_.reset();
            side_id_.clear();
        } else
            return {LocalDeliveryCode::wrong_route, route};
        for (std::size_t index = 0; index < max_peers; ++index) {
            auto* peer = peers_[index].get();
            if (!peer || peer->scope != route.scope)
                continue;
            auto admitted = enqueue(peer, route, transfer::move(id), transfer::move(frames));
            if (!admitted.accepted()) {
                if (peer->outbox.pending())
                    peer->retire_after_output = true;
                else
                    retire(index);
            }
            return admitted;
        }
        return {LocalDeliveryCode::wrong_route, route};
    }
    bool ready() const noexcept {
        if (phase_.state() != S::Reading && phase_.state() != S::Paused)
            return true;
        if (retired_ready() || (phase_.state() == S::Paused && vacant()))
            return true;
        return read_range::any(peers_.begin(), peers_.end(), [](auto const* peer) {
            return *peer && ((*peer)->outbox.receipt_ready() ||
                             ((*peer)->outbox.available() &&
                              ((*peer)->deferred || (*peer)->ingress.frame_ready())));
        });
    }
    [[nodiscard]] bool reserved() const noexcept {
        return outstanding_ || immediate_route_ || side_route_ || !compact_routes_.empty();
    }
    SocketInput take() {
        reap();
        if (auto receipt = take_delivery())
            return *transfer::move(receipt);
        if (phase_.state() != S::Reading && phase_.state() != S::Paused)
            return LocalSocketError::listener_failed;
        if (outstanding_ || immediate_route_ || side_route_)
            return LocalSocketError::listener_failed;
        accept_ready();
        if (phase_.state() == S::Failed)
            return LocalSocketError::listener_failed;
        bool again = false;
        for (std::size_t i = 0; i < max_peers; ++i) {
            auto index = (cursor_ + i) % max_peers;
            auto* peer = peers_[index].get();
            if (!peer || !peer->outbox.available())
                continue;
            // Bound administrative frames per peer per scan.
            for (unsigned budget = 0; budget < 16; ++budget) {
                auto next = std::exchange(peer->deferred, {});
                peer->deferred_control.reset();
                if (!next) {
                    auto frame = peer->ingress.take_frame();
                    if (std::holds_alternative<InputPending>(frame))
                        break;
                    if (auto* end = std::get_if<InputEnd>(&frame)) {
                        if (*end == InputEnd::invalid)
                            std::fputs("native socket malformed frame\n", stderr);
                        retire(index);
                        break;
                    }
                    if (budget == 15)
                        again = true;
                    next.emplace(parse(std::get<std::string>(transfer::move(frame))));
                }
                auto parsed = *transfer::move(next);
                if (std::holds_alternative<SessionReady>(parsed))
                    continue;
                if (std::holds_alternative<Malformed>(parsed)) {
                    std::fputs("native socket malformed request\n", stderr);
                    retire(index);
                    break;
                }
                if (auto* refused = std::get_if<Refusal>(&parsed)) {
                    if (++request_ == 0) {
                        fail();
                        return LocalSocketError::listener_failed;
                    }
                    HumanReplyRoute route{peer->scope, request_};
                    std::vector<Json> frames;
                    if (profile_ == SocketProfile::configuration)
                        frames.push_back({{"type", "response"},
                                          {"ok", false},
                                          {"error",
                                           {{"kind", "sidecar"},
                                            {"message", std::exchange(refused->message, {})}}}});
                    else
                        frames.push_back({{"type", "error"},
                                          {"error_text", "unsupported local human request"},
                                          {"finish_reason", "error"}});
                    auto admitted = enqueue(peer, route, std::exchange(refused->id, {}),
                                            transfer::move(frames));
                    if (!admitted.accepted())
                        retire(index);
                    // A parser-level refusal still consumes one exact physical
                    // outbox credit. Publish its admission just like a domain reply.
                    return admitted;
                }
                if (std::holds_alternative<ConfigurationRequest>(parsed)) {
                    auto configuration = std::get<ConfigurationRequest>(transfer::move(parsed));
                    if (++request_ == 0) {
                        fail();
                        return LocalSocketError::listener_failed;
                    }
                    HumanReplyRoute route{peer->scope, request_};
                    outstanding_.emplace(route);
                    external_id_.assign(configuration.id);
                    cursor_ = (index + 1) % max_peers;
                    return LocalConfigurationMessage{route,
                                                     std::exchange(configuration.id, {}),
                                                     configuration.query,
                                                     std::exchange(configuration.cache, {}),
                                                     std::exchange(configuration.refresh, {}),
                                                     std::exchange(configuration.swap, {}),
                                                     transfer::move(configuration).provider};
                }
                auto request = std::get<Request>(transfer::move(parsed));
                if (++request_ == 0) {
                    fail();
                    return LocalSocketError::listener_failed;
                }
                HumanReplyRoute route{peer->scope, request_};
                outstanding_.emplace(route);
                external_id_.assign(request.id);
                control_cards_ = request.control_cards;
                cursor_ = (index + 1) % max_peers;
                return LocalSocketMessage{{route, std::exchange(request.text, {})},
                                          std::exchange(request.id, {}),
                                          std::exchange(request.interaction, {})};
            }
        }
        // A peer may have retired, leaving a slot. Accept/rearm before waiting.
        accept_ready();
        if (auto receipt = take_delivery())
            return *transfer::move(receipt);
        if (phase_.state() == S::Failed)
            return LocalSocketError::listener_failed;
        if (phase_.state() == S::Paused && vacant())
            again = true;
        return again || ready() ? LocalSocketError::again : LocalSocketError::pending;
    }
    LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string id,
                                   std::vector<Json> frames) {
        if (!outstanding_ || route != *outstanding_ || id != external_id_)
            return {LocalDeliveryCode::wrong_route, route};
        outstanding_.reset();
        external_id_.clear();
        auto joined = std::exchange(joined_ack_, {});
        for (std::size_t index = 0; index < max_peers; ++index) {
            auto* peer = peers_[index].get();
            if (!peer || peer->scope != route.scope)
                continue;
            auto admitted = enqueue(peer, route, transfer::move(id), transfer::move(frames),
                                    transfer::move(joined));
            if (!admitted.accepted()) {
                // A previously accepted preview still owns its exact receipt.
                // Retire after that output settles rather than dropping it.
                if (peer->outbox.pending())
                    peer->retire_after_output = true;
                else
                    retire(index);
            }
            return admitted;
        }
        return {LocalDeliveryCode::wrong_route, route};
    }
    void close_wakeup(std::function<void()> wake) {
        lease::access::make_rw(close_wake_).assign(transfer::move(wake));
    }
    [[nodiscard]] bool close_started() const noexcept {
        return phase_.state() == S::Closing || phase_.state() == S::Closed;
    }
    void begin_close() noexcept {
        if (phase_.state() == S::Closed || phase_.state() == S::Closing)
            return;
        move<E::Close>();
        if (initialized_) {
            if (uv_poll_stop(&poll_))
                cleanup_ok_ = false;
            uv_close(interop::uv_handle(&poll_), [](uv_handle_t* handle) {
                auto* self = static_cast<LocalFramedSocket*>(handle->data);
                self->joined_ = true;
                self->notify_close();
            });
        }
        for (std::size_t index = 0; index < peers_.size(); ++index)
            retire(index);
    }
    [[nodiscard]] bool close_ready() const noexcept {
        return phase_.state() == S::Closed ||
               (phase_.state() == S::Closing && (!initialized_ || joined_) &&
                read_range::all(retiring_.begin(), retiring_.end(),
                                [](auto const* peer) { return !*peer || (*peer)->close_ready(); }));
    }
    [[nodiscard]] std::optional<bool> finish_close() noexcept {
        if (phase_.state() == S::Closed)
            return close_ok_;
        if (phase_.state() != S::Closing)
            return {};
        reap();
        if (!close_ready())
            return {};
        close_ok_ = !reserved() && cleanup_ok_;
        if (fd_ >= 0) {
            if (::close(fd_))
                close_ok_ = false;
            fd_ = -1;
        }
        if (path_owned_) {
            struct stat current{};
            if (::lstat(path_.c_str(), &current)) {
                if (errno != ENOENT)
                    close_ok_ = false;
            } else if (current.st_dev != bound_.st_dev || current.st_ino != bound_.st_ino ||
                       !S_ISSOCK(current.st_mode))
                close_ok_ = false;
            else if (::unlink(path_.c_str()))
                close_ok_ = false;
            path_owned_ = false;
        }
        move<E::Joined>();
        lease::access::make_rw(close_wake_).assign(std::function<void()>{});
        return close_ok_;
    }
    bool close() noexcept {
        begin_close();
        for (;;) {
            if (auto receipt = finish_close())
                return *receipt;
            if (!uv_run(loop_, UV_RUN_ONCE) && !close_ready())
                std::terminate();
        }
    }
};
namespace {
std::vector<Json> socket_frames(channel::HumanFrames frames) {
    std::vector<Json> wire;
    wire.reserve(frames.size());
    for (auto frame : transfer::Drain{transfer::move(frames)}) {
        wire.push_back(std::visit(
            [](auto value) -> Json {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, channel::TextDelta>)
                    return {{"type", "text_delta"}, {"text", transfer::move(value).text}};
                else if constexpr (std::is_same_v<T, channel::ControlText>) {
                    // Preserve the structured Socket transcript for scripts. Only
                    // owner-authored controls can supply a separate display body.
                    Json control{{"type", "text_delta"},
                                 {"text", std::exchange(value.diagnostic, {})}};
                    if (!value.human.empty())
                        wire_json::put(&control, "text_display", transfer::move(value).human);
                    return control;
                } else if constexpr (std::is_same_v<T, channel::Completed>)
                    return {{"type", value.kind == channel::CompletionKind::generation ? "llm_done"
                                                                                       : "done"},
                            {"finish_reason", value.reason == channel::FinishReason::interrupted
                                                  ? "interrupted"
                                                  : "stop"}};
                else if constexpr (std::is_same_v<T, channel::PresentationFailure>) {
                    if (value.kind == channel::FailureKind::generation)
                        return {{"type", "llm_error"},
                                {"error_text", std::exchange(value.diagnostic, {})}};
                    Json error{{"type", "error"},
                               {"finish_reason", "error"},
                               {"error_text", std::exchange(value.diagnostic, {})}};
                    if (!value.human.empty())
                        wire_json::put(&error, "error_display", transfer::move(value).human);
                    return error;
                } else if constexpr (std::is_same_v<T, channel::InteractiveCard>) {
                    auto parsed = ir::parse_json(std::exchange(value.projection, {}));
                    auto* projection = std::get_if<Json>(&parsed);
                    if (!projection || !projection->is_object())
                        return {{"type", "error"},
                                {"finish_reason", "error"},
                                {"error_text", "Invalid native interaction projection."}};
                    auto type = value.mode == channel::InteractionMode::open ? "interactive_open"
                                : value.mode == channel::InteractionMode::update
                                    ? "interactive_update"
                                    : "interactive_resolve";
                    return {{"type", type},
                            {"interaction", std::get<Json>(transfer::move(parsed))}};
                } else
                    return {{"type", "llm_done"}, {"finish_reason", "tool_calls"}};
            },
            transfer::move(frame)));
    }
    return wire;
}
}
namespace {
class SocketHumanTransport final {
    using Slot = port::Member<HumanPhysicalTransport, SocketHumanTransport>;
    Slot slot_{this};
    LocalFramedSocket transport_;

  public:
    static port::Owner<HumanPhysicalTransport>
    publish(std::unique_ptr<SocketHumanTransport> socket) noexcept {
        return Slot::take<&SocketHumanTransport::slot_>(transfer::move(socket));
    }
    std::string auth_fields() noexcept {
        return {};
    }
    bool tool_activity() const noexcept {
        return false;
    }
    std::optional<HumanRouteFacts> task_default() const noexcept {
        return {};
    }
    LocalDeliveryCode maintenance_notice(channel::UserRoute, MaintenanceNoticeDone) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    LocalDeliveryCode cache_notice(channel::UserRoute, CacheNoticeProjection,
                                   CacheNoticeDone) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    channel::SocketObservation observe() const {
        return transport_.observe();
    }
    SocketHumanTransport(uv_loop_t* loop, std::size_t index)
        : transport_(loop, SocketProfile::human, index) {}
    bool start(std::string root, std::optional<std::string> binding) noexcept {
        return transport_.start(transfer::move(root), transfer::move(binding));
    }
    ChannelCapabilities capabilities() const noexcept {
        return transport_.control_cards() ? ChannelCapabilities::interaction | control_cards
                                          : ChannelCapabilities::interaction;
    }
    bool ready() const noexcept {
        return transport_.ready();
    }
    IngressFence fence(bool pause) noexcept {
        return transport_.fence(pause);
    }
    bool reserved() const noexcept {
        return transport_.reserved();
    }
    std::size_t buffered_messages() const noexcept {
        return transport_.buffered_messages();
    }
    std::vector<LocalDeliveryAdmission> interject(HumanReplyRoute route, InterjectionAccess port,
                                                  std::size_t credits) noexcept {
        return transport_.interject(route, transfer::move(port), credits);
    }
    LocalSocketInput take() noexcept {
        return std::visit(
            [](auto value) -> LocalSocketInput {
                if constexpr (std::is_same_v<decltype(value), LocalConfigurationMessage>)
                    return LocalSocketError::listener_failed;
                else
                    return value;
            },
            transport_.take());
    }
    std::optional<LocalImmediateRequest> take_immediate(bool interrupt, bool side,
                                                        HumanImmediateResolver resolver) noexcept {
        return transport_.take_immediate(interrupt, side, transfer::move(resolver), true);
    }
    LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string request,
                                   channel::HumanFrames frames) noexcept {
        return transport_.deliver(route, transfer::move(request),
                                  socket_frames(transfer::move(frames)));
    }
    LocalDeliveryAdmission deliver_immediate(HumanReplyRoute route, std::string request,
                                             channel::HumanFrames frames) noexcept {
        return transport_.deliver_immediate(route, transfer::move(request),
                                            socket_frames(transfer::move(frames)));
    }
    LocalDeliveryAdmission present_attachment(HumanReplyRoute route, TaskAttachment file) noexcept {
        return transport_.present_attachment(route, transfer::move(file));
    }
    bool accepts_echo() const noexcept {
        return true;
    }
    LocalDeliveryAdmission post_echo(HumanReplyRoute route, Json frame) noexcept {
        return transport_.present_frame(route, transfer::move(frame));
    }
    LocalDeliveryAdmission present_preview(HumanReplyRoute route,
                                           channel::HumanFrames frames) noexcept {
        return transport_.present_preview(route, socket_frames(transfer::move(frames)));
    }
    std::optional<LocalDeliveryReceipt> take_delivery() noexcept {
        return transport_.take_delivery();
    }
    bool output_pending() const noexcept {
        return transport_.output_pending();
    }
    LocalDeliveryAdmission task_notice(channel::UserRoute route, std::string id,
                                       TaskContent content) noexcept {
        return transport_.task_notice(transfer::move(route), transfer::move(id),
                                      transfer::move(content));
    }
    std::optional<HumanRouteFacts> route_facts(HumanReplyRoute route, std::string endpoint,
                                               std::string request, std::string session,
                                               bool remember) noexcept {
        session += "-" + std::to_string(route.scope);
        if (remember && !transport_.remember_session(route, session))
            return {};
        auto scope = "socket:" + endpoint + ":" + session;
        return HumanRouteFacts{Json{{"session_id", transfer::move(session)},
                                    {"request_id", transfer::move(request)},
                                    {"control_scope_key", scope}}
                                   .dump(),
                               transfer::move(scope)};
    }
    void close_wakeup(std::function<void()> wake) noexcept {
        transport_.close_wakeup(transfer::move(wake));
    }
    bool close_started() const noexcept {
        return transport_.close_started();
    }
    void begin_close() noexcept {
        transport_.begin_close();
    }
    std::optional<bool> finish_close() noexcept {
        return transport_.finish_close();
    }
    bool close() noexcept {
        return transport_.close();
    }
};
}
// Logical endpoint membership and transport readiness are distinct.
// The same HubDirectory used by the resident's channel contract owns the
// actual local-human listener generation. The framed transport owns only
// OS handles, peer ingress, and physical delivery receipts.
class LocalHumanSocket::Impl {
    friend class LocalHumanSocket;
    using C = channel::HubCode;
    using Directory = channel::HubDirectoryAccess;
    struct Slot {
        channel::PhysicalHubMount hub;
        port::Owner<HumanPhysicalTransport> transport;
        std::optional<lease::access::shared_access<SocketHumanTransport const>> socket_reader;
        struct OutputCredit {
            std::size_t preview = 0, terminal = 0;
        };
        std::map<std::pair<std::uint64_t, std::uint64_t>, OutputCredit> credits;
        [[nodiscard]] bool record(LocalDeliveryAdmission value) {
            if (!value.accepted())
                return true;
            if (!value.total || (value.kind != LocalDeliveryKind::preview &&
                                 value.kind != LocalDeliveryKind::terminal))
                return false;
            auto key = std::pair{value.route.scope, value.route.request};
            auto found = credits.find(key);
            if (found == credits.end() && credits.size() == 64)
                return false;
            auto* credit =
                &(found == credits.end() ? credits.try_emplace(key).first : found)->second;
            if (value.kind == LocalDeliveryKind::preview) {
                if (credit->preview || credit->terminal)
                    return false;
                credit->preview = value.total;
            } else {
                if (credit->terminal ||
                    value.total > std::numeric_limits<std::size_t>::max() - credit->preview)
                    return false;
                credit->terminal = value.total;
            }
            return true;
        }
        [[nodiscard]] bool settle(LocalDeliveryReceipt value) {
            if (value.kind != LocalDeliveryKind::preview &&
                value.kind != LocalDeliveryKind::terminal)
                return false;
            auto found = credits.find({value.route.scope, value.route.request});
            if (found == credits.end() || value.written > value.total ||
                (value.code == LocalDeliveryCode::ok && value.written != value.total))
                return false;
            auto* credit = &found->second;
            if (value.kind == LocalDeliveryKind::preview) {
                if (!credit->preview || value.preview_bytes || value.total != credit->preview)
                    return false;
                credit->preview = 0;
            } else {
                if (!credit->terminal || value.preview_bytes != credit->preview ||
                    value.total != credit->terminal + credit->preview)
                    return false;
                credits.erase(found);
                return true;
            }
            if (!credit->preview && !credit->terminal)
                credits.erase(found);
            return true;
        }
        std::string kind;
        struct Binding {
            std::string endpoint, provider;
            bool accepts, detached;
            std::variant<channel::ExternalChannelDeclaration, channel::LocalSocketDeclaration>
                source;
            explicit Binding(channel::ExternalChannelDeclaration value)
                : endpoint(value.endpoint), provider(value.provider), accepts(value.accepts),
                  detached(value.detached), source(transfer::move(value)) {}
            explicit Binding(channel::LocalSocketDeclaration value)
                : endpoint(value.endpoint), provider("socket"), accepts(value.accepts),
                  detached(value.detached), source(transfer::move(value)) {}
        };
        std::optional<Binding> declaration;
        std::uint64_t route_slot = 0;
        bool isolated = false; // physical generation remains attached for explicit reload
        Slot(port::Owner<HumanPhysicalTransport> value, std::string channel_kind)
            : transport(transfer::move(value)), kind(transfer::move(channel_kind)) {}
        [[nodiscard]] channel::HubReceipt lifecycle(Directory::ro_type directory) const noexcept {
            return hub.lifecycle(transfer::move(directory));
        }
        [[nodiscard]] bool admitted(Directory::ro_type directory) const noexcept {
            return hub.admitted(transfer::move(directory));
        }
        [[nodiscard]] std::optional<LocalHubFailure> start(Directory* directory,
                                                           channel::HubIdentity identity,
                                                           std::string root,
                                                           std::optional<std::string> binding) {
            if (auto fault =
                    hub.begin(directory, transfer::move(identity), !transport->output_pending()))
                return fault;
            if (!transport->start(transfer::move(root), transfer::move(binding)))
                return hub.setup_failed(directory, !transport->output_pending());
            return hub.publish(directory, !transport->output_pending());
        }
        void begin_cleanup(Directory* directory) {
            if (hub.closed() || (transport && transport->close_started()))
                return;
            if (!transport)
                return hub.begin_close(directory, true);
            hub.begin_close(directory, !transport->output_pending());
            // Always join the physical listener, including after a logical refusal.
            transport->begin_close();
        }
        [[nodiscard]] LocalHubCloseReceipt poll_cleanup(Directory* directory) {
            if (!transport)
                return hub.finish_close(directory, credits.empty(), credits.empty());
            if (!transport->close_started())
                return {true, LocalHubFailure{LocalHubStage::withdraw, C::stale}};
            auto joined = transport->finish_close();
            if (!joined)
                return {};
            if (!*joined || !credits.empty())
                stdio::line(stderr,
                            {"native channel cleanup kind=", kind.c_str(),
                             " joined=", std::to_string(int(*joined)),
                             " credits=", std::to_string(credits.size()),
                             " output_pending=", std::to_string(int(transport->output_pending()))});
            return hub.finish_close(directory, *joined && credits.empty(),
                                    !transport->output_pending() && credits.empty());
        }
    };
    // A discard provider has no listener, input route, file or network
    // handle. Its immediate physical receipts use the same mount contract.
    struct NullSlot {
        channel::PhysicalHubMount hub;
        bool manageable = false, loaded = false, accepts = true, detached = false;
        [[nodiscard]] bool settled(Directory::ro_type directory) const noexcept {
            if (hub.admitted(directory))
                return true;
            auto facts = hub.lifecycle(transfer::move(directory));
            return manageable && facts.code == C::ok && !facts.ticket &&
                   facts.value.state == channel::HubState::Detached && !facts.value.published &&
                   !facts.value.transport;
        }
        [[nodiscard]] std::optional<LocalHubFailure>
        start(Directory* directory, channel::NullSinkDeclaration declaration) {
            manageable = !declaration.installed_version.empty();
            loaded = declaration.enabled;
            accepts = declaration.accepts;
            detached = declaration.detached;
            if (auto fault = hub.begin(directory,
                                       {std::exchange(declaration.endpoint, {}),
                                        std::string(declaration.provider), "null", "/dev/null"},
                                       true))
                return fault;
            if (!declaration.opens())
                return hub.detach(directory, true);
            return hub.publish(directory, true);
        }
        [[nodiscard]] LocalHubCloseReceipt close(Directory* directory) {
            hub.begin_close(directory, true);
            return hub.finish_close(directory, true, true);
        }
    };
    const ThreadAffinity owner_{};
    uv_loop_t* loop_;
    // One unique root-loan/HubDirectory writer. Slot operations use local
    // synchronous borrows; no slot owns or shares that directory.
    std::optional<channel::HubDirectory> standalone_directory_;
    Directory directory_;
    // Keep the factory's language/image owner alive until every adapter is destroyed.
    std::optional<ExternalChannelFactory> external_factory_;
    std::optional<LocalHubCloseReceipt> factory_retired_;
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<std::unique_ptr<NullSlot>> sinks_;
    std::string provider_root_;
    std::uint64_t next_route_slot_ = 0;
    struct ProviderChange {
        std::string id;
        std::vector<std::size_t> members;
        PluginChangeDone finish;
        bool reconnect, unloaded;
        bool single = false, enabling = false;
        std::string failure{};
    };
    std::optional<ProviderChange> changing_;
    std::map<std::string, std::uint64_t> revisions_;
    std::set<std::string> cleanup_failed_, inactive_providers_;
    std::function<void()> close_wake_;
    std::size_t cursor_ = 0, delivery_cursor_ = 0;
    bool transport_fault_ = false;
    void transport_fault(Slot const* slot, char const* reason) noexcept {
        if (!transport_fault_)
            stdio::line(stderr, {"native channel fault kind=", slot->kind.c_str(), " reason=",
                                 reason, " credits=", std::to_string(slot->credits.size())});
        transport_fault_ = true;
    }
    bool on_owner() const noexcept {
        return owner_.here();
    }
    bool belongs(std::size_t index, HumanReplyRoute route) const noexcept {
        return route.request && index < slots_.size() &&
               (route.scope >> human_scope_bits) == slots_[index]->route_slot &&
               (route.scope & human_scope_mask);
    }
    [[nodiscard]] bool admitted() const noexcept {
        return on_owner() && !factory_retired_ && !transport_fault_ && !slots_.empty() &&
               read_range::all(slots_.begin(), slots_.end(),
                               [this](auto const* slot) {
                                   return !(*slot)->transport ||
                                          (*slot)->admitted(directory_.borrow_ro());
                               }) &&
               read_range::all(sinks_.begin(), sinks_.end(), [this](auto const* sink) {
                   return (*sink)->settled(directory_.borrow_ro());
               });
    }
    [[nodiscard]] Slot* select(HumanReplyRoute route) const noexcept {
        auto index = route.scope >> human_scope_bits;
        if (!on_owner() || factory_retired_ || transport_fault_)
            return nullptr;
        if (index >= slots_.size()) {
            auto match = read_range::first(slots_.begin(), slots_.end(), [index](auto const* slot) {
                return (*slot)->route_slot == index;
            });
            if (match == slots_.end())
                return nullptr;
            index = static_cast<std::size_t>(match - slots_.begin());
        }
        if (!belongs(index, route))
            return nullptr;
        auto* slot = slots_[index].get();
        return slot->admitted(directory_.borrow_ro()) ? slot : nullptr;
    }
    [[nodiscard]] bool reserved() const noexcept {
        return !factory_retired_ &&
               read_range::any(slots_.begin(), slots_.end(), [](auto const* slot) {
                   return (*slot)->transport && (*slot)->transport->reserved();
               });
    }
    [[nodiscard]] std::optional<LocalHubFailure>
    add(std::string root, channel::HubIdentity identity, std::optional<std::string> binding,
        port::Owner<HumanPhysicalTransport> transport) {
        if (!transport)
            return LocalHubFailure{LocalHubStage::transport_setup, C::unavailable};
        auto slot = std::make_unique<Slot>(transfer::move(transport), identity.kind);
        slot->route_slot = slots_.size();
        slot->transport->close_wakeup(close_wake_);
        slots_.push_back(transfer::move(slot));
        return slots_.back()->start(&directory_, transfer::move(identity), transfer::move(root),
                                    transfer::move(binding));
    }
    [[nodiscard]] std::optional<LocalHubFailure>
    add_socket(std::string root, std::optional<channel::LocalSocketDeclaration> configured) {
        auto binding = configured ? std::optional<std::string>(configured->binding) : std::nullopt;
        auto identity = configured ? channel::HubIdentity{configured->endpoint, "socket", "socket",
                                                          configured->binding}
                                   : channel::HubIdentity{"pal:local-human", "local-socket",
                                                          "local", "pal.sock"};
        if (configured && !configured->opens()) {
            auto slot = std::make_unique<Slot>(nullptr, identity.kind);
            slot->route_slot = slots_.size();
            slot->declaration.emplace(transfer::move(configured).value());
            slots_.push_back(transfer::move(slot));
            auto* hub = &slots_.back()->hub;
            if (auto fault = hub->begin(&directory_, transfer::move(identity), true))
                return fault;
            return hub->detach(&directory_, true);
        }
        auto socket = std::make_unique<SocketHumanTransport>(loop_, slots_.size());
        auto reader = lease::access::make_ro(std::as_const(*socket));
        if (auto error =
                add(transfer::move(root), transfer::move(identity), transfer::move(binding),
                    SocketHumanTransport::publish(transfer::move(socket))))
            return error;
        slots_.back()->socket_reader.emplace(transfer::move(reader));
        if (configured)
            slots_.back()->declaration.emplace(*transfer::move(configured));
        return {};
    }

  public:
    explicit Impl(uv_loop_t* loop)
        : loop_(loop), standalone_directory_(std::in_place),
          directory_(lease::access::make_rw(*standalone_directory_)) {}
    Impl(uv_loop_t* loop, Directory access) : loop_(loop), directory_(transfer::move(access)) {}
    ~Impl() {
        if (auto fault = close())
            stdio::line(stderr, {"native local channel cleanup refused at stage ",
                                 std::to_string(static_cast<unsigned>(fault->stage))});
    }
    [[nodiscard]] std::optional<LocalHubFailure>
    start(std::string root, std::optional<channel::LocalSocketDeclaration> configured) {
        if (configured)
            return start_group(transfer::move(root), {*transfer::move(configured)});
        if (!on_owner())
            return LocalHubFailure{LocalHubStage::discover, C::foreign_owner};
        if (!slots_.empty())
            return LocalHubFailure{LocalHubStage::discover, C::busy};
        return add_socket(transfer::move(root), {});
    }
    [[nodiscard]] std::optional<LocalHubFailure>
    start_group(std::string root, channel::LocalSocketPlan declarations) {
        return start_provider_group(transfer::move(root), {transfer::move(declarations), {}, 0},
                                    {});
    }
    [[nodiscard]] std::optional<LocalHubFailure>
    start_provider_group(std::string root, channel::ConfiguredChannelPlan declarations,
                         ExternalChannelFactory factory) {
        if (!on_owner())
            return LocalHubFailure{LocalHubStage::discover, C::foreign_owner};
        if (!slots_.empty() || !sinks_.empty())
            return LocalHubFailure{LocalHubStage::discover, C::busy};
        if ((declarations.sockets.empty() && declarations.external.empty()) ||
            declarations.sinks.size() > 1 ||
            declarations.sockets.size() + declarations.sinks.size() + declarations.external.size() >
                channel::max_local_endpoints)
            return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
        std::set<std::string> identities, bindings;
        for (auto value = declarations.sockets.cbegin(); value != declarations.sockets.cend();
             ++value)
            if (value->root != root || !channel::local_binding(root, value->binding) ||
                value->endpoint.empty() || !identities.insert(value->endpoint).second ||
                !bindings.insert(value->binding).second)
                return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
        for (auto sink = declarations.sinks.cbegin(); sink != declarations.sinks.cend(); ++sink)
            if (sink->endpoint.empty() || !identities.insert(sink->endpoint).second)
                return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
        std::set<std::string> registered;
        for (auto kind = factory.kinds.cbegin(); kind != factory.kinds.cend(); ++kind)
            if (kind->kind.empty() || kind->provider.empty() || kind->kind == "socket" ||
                kind->kind == "null" || !registered.insert(kind->kind).second)
                return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
        for (auto item = declarations.external.cbegin(); item != declarations.external.cend();
             ++item) {
            if (!factory.port || item->endpoint.empty() ||
                !identities.insert(item->endpoint).second ||
                !read_range::any(
                    factory.kinds.begin(), factory.kinds.end(), [item](auto const* entry) {
                        return entry->kind == item->kind && entry->provider == item->provider &&
                               entry->version == item->version;
                    }))
                return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
        }
        // Mount the passive provider before opening any listener; a later
        // physical startup refusal must retire every attempted provider.
        auto sockets = std::exchange(declarations.sockets, {});
        auto external = std::exchange(declarations.external, {});
        sinks_.reserve(declarations.sinks.size());
        for (auto sink : transfer::Drain{transfer::move(declarations).sinks}) {
            sinks_.push_back(std::make_unique<NullSlot>());
            if (auto failure = sinks_.back()->start(&directory_, transfer::move(sink)))
                return failure;
        }
        provider_root_.assign(root);
        external_factory_.emplace(transfer::move(factory));
        slots_.reserve(sockets.size() + external.size());
        for (auto value : transfer::Drain{transfer::move(sockets)})
            if (auto failure = add_socket(root, transfer::move(value)))
                return failure;
        for (auto value : transfer::Drain{transfer::move(external)}) {
            channel::HubIdentity identity{value.endpoint, value.provider, value.kind, {}};
            if (!value.enabled)
                inactive_providers_.insert(value.provider);
            if (!value.opens()) {
                // Retain the configured hub identity without constructing a physical provider.
                auto slot = std::make_unique<Slot>(nullptr, identity.kind);
                slot->route_slot = slots_.size();
                slot->declaration.emplace(transfer::move(value));
                slots_.push_back(transfer::move(slot));
                auto* hub = &slots_.back()->hub;
                if (auto fault = hub->begin(&directory_, transfer::move(identity), true))
                    return fault;
                if (auto fault = hub->detach(&directory_, true))
                    return fault;
                continue;
            }
            auto transport = external_factory_->port->create(
                loop_, value, std::uint64_t(slots_.size()) << human_scope_bits);
            if (auto failure = add(root, transfer::move(identity), {}, transfer::move(transport)))
                return failure;
            slots_.back()->declaration.emplace(transfer::move(value));
        }
        next_route_slot_ = slots_.size();
        return {};
    }
    [[nodiscard]] channel::HubReceipt lifecycle() const noexcept {
        if (!on_owner())
            return {C::foreign_owner};
        return slots_.empty() ? channel::HubReceipt{}
                              : slots_.front()->lifecycle(directory_.borrow_ro());
    }
    [[nodiscard]] bool ready() const noexcept {
        return !admitted() ||
               (!reserved() && read_range::any(slots_.begin(), slots_.end(), [](auto const* slot) {
                   return (*slot)->transport && (*slot)->transport->ready();
               }));
    }
    [[nodiscard]] LocalSocketInput take() {
        if (!admitted()) {
            if (!transport_fault_)
                std::fputs("native channel admission unavailable\n", stderr);
            return LocalSocketError::listener_failed;
        }
        // A physically admitted terminal can still be in flight after its
        // business route settles. Another ready provider must wait, not stop
        // the entire resident as though a listener had failed.
        if (reserved())
            return LocalSocketError::pending;
        bool again = false;
        for (std::size_t n = 0; n < slots_.size(); ++n) {
            auto index = (cursor_ + n) % slots_.size();
            auto* slot = slots_[index].get();
            if (!slot->transport || !slot->transport->ready())
                continue;
            auto value = slot->transport->take();
            if (auto* error = std::get_if<LocalSocketError>(&value)) {
                if (*error == LocalSocketError::pending)
                    continue;
                if (*error == LocalSocketError::again) {
                    again = true;
                    continue;
                }
                if (*error == LocalSocketError::receipt_failed) {
                    bool recovery =
                        read_range::any(slots_.begin(), slots_.end(), [this](auto const* peer) {
                            return (*peer)->socket_reader && (*peer)->transport &&
                                   (*peer)->admitted(directory_.borrow_ro()) &&
                                   (!(*peer)->declaration || (*peer)->declaration->accepts);
                        });
                    if (recovery && slot->transport->fence(true) == IngressFence::ready) {
                        slot->isolated = true;
                        stdio::line(stderr, {"native channel isolated kind=", slot->kind.c_str(),
                                             " reason=receipt_failure; reload provider"});
                        continue;
                    }
                    return LocalSocketError::listener_failed;
                }
                stdio::line(stderr, {"native channel take failed kind=", slot->kind.c_str(),
                                     " error=", std::to_string(static_cast<unsigned>(*error)),
                                     " credits=", std::to_string(slot->credits.size())});
                return *error;
            }
            cursor_ = (index + 1) % slots_.size();
            auto exact = transfer::inspect(&value, [this, index](auto const* item) {
                using T = std::remove_cvref_t<decltype(*item)>;
                if constexpr (std::is_same_v<T, LocalSocketMessage>)
                    return belongs(index, item->envelope.route) && !item->request_id.empty();
                else if constexpr (std::is_same_v<T, LocalSocketError>)
                    return true;
                else
                    return belongs(index, item->route);
            });
            if (exact) {
                if (auto* accepted = std::get_if<LocalDeliveryAdmission>(&value))
                    exact = slot->record(*accepted);
                else if (auto* receipt = std::get_if<LocalDeliveryReceipt>(&value))
                    exact = slot->settle(*receipt);
            }
            if (!exact) {
                transport_fault(slot, "input_route_or_credit");
                return LocalSocketError::listener_failed;
            }
            return value;
        }
        return again || ready() ? LocalSocketError::again : LocalSocketError::pending;
    }
    [[nodiscard]] std::optional<LocalImmediateRequest>
    take_immediate(bool interrupt_allowed, bool side_allowed, HumanImmediateResolver resolver) {
        if (!admitted() || !reserved())
            return {};
        for (std::size_t n = 0; n < slots_.size(); ++n) {
            auto index = (cursor_ + n) % slots_.size();
            if (!slots_[index]->transport)
                continue;
            if (auto request = slots_[index]->transport->take_immediate(interrupt_allowed,
                                                                        side_allowed, resolver)) {
                auto* plain = std::get_if<std::string>(&request->message.envelope.input);
                auto classified =
                    plain ? (resolver ? resolver(*plain) : human_immediate_candidate(*plain))
                          : std::nullopt;
                if (!belongs(index, request->message.envelope.route) ||
                    request->message.request_id.empty() || !classified ||
                    *classified != request->command ||
                    (request->command == HumanImmediateControl::side_question && !side_allowed) ||
                    (request->command == HumanImmediateControl::interrupt && !interrupt_allowed)) {
                    transport_fault(slots_[index].get(), "immediate_route");
                    return {};
                }
                cursor_ = (index + 1) % slots_.size();
                return request;
            }
        }
        return {};
    }
    [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery() {
        if (!on_owner() || factory_retired_)
            return {};
        for (std::size_t n = 0; n < slots_.size(); ++n) {
            auto index = (delivery_cursor_ + n) % slots_.size();
            auto* slot = slots_[index].get();
            if (!slot->transport)
                continue;
            if (auto receipt = slot->transport->take_delivery()) {
                if (!belongs(index, receipt->route) || !slot->settle(*receipt)) {
                    transport_fault(slot, "delivery_receipt");
                    return {};
                }
                delivery_cursor_ = (index + 1) % slots_.size();
                return receipt;
            }
            if (!slot->credits.empty() && !slot->transport->output_pending()) {
                transport_fault(slot, "missing_delivery");
                return {};
            }
        }
        return {};
    }
    void complete_provider(bool attached, std::string error) {
        auto change = std::exchange(changing_, {}).value();
        auto* revision = &revisions_.find(change.id)->second;
        bool changed = change.unloaded || attached;
        if (change.single) {
            auto* selected = &*slots_[change.members.front()]->declaration;
            if (error.empty()) {
                selected->detached = !attached;
                if (change.enabling)
                    selected->accepts = true;
            }
            return change.finish({error.empty(), changed, change.unloaded, attached, *revision,
                                  transfer::move(error), selected->accepts});
        }
        if (attached)
            inactive_providers_.erase(change.id);
        else
            inactive_providers_.insert(change.id);
        if (changed)
            ++(*revision);
        change.finish(
            {error.empty(), changed, change.unloaded, attached, *revision, transfer::move(error)});
    }
    // Hub Jacquard transitions own publication. A physical close only wakes
    // the loop. The loop observes all joins before releasing the code lease.
    void withdraw_provider() {
        for (auto index : changing_->members) {
            auto* slot = slots_[index].get();
            if (!slot->transport)
                continue;
            slot->hub.begin_close(&directory_, !slot->transport->output_pending());
            slot->transport->begin_close();
        }
    }
    // The prepared reader is retired before its transport on admission failure.
    struct PreparedTransport {
        port::Owner<HumanPhysicalTransport> transport;
        decltype(Slot::socket_reader) reader;
        std::optional<std::string> binding;
    };
    PreparedTransport prepare_transport(Slot const* slot, std::uint64_t prefix, bool enabling) {
        if (auto* listener =
                std::get_if<channel::LocalSocketDeclaration>(&slot->declaration->source)) {
            auto socket = std::make_unique<SocketHumanTransport>(loop_, prefix);
            auto reader = lease::access::make_ro(std::as_const(*socket));
            return {SocketHumanTransport::publish(transfer::move(socket)), transfer::move(reader),
                    listener->binding};
        }
        auto external = std::get<channel::ExternalChannelDeclaration>(slot->declaration->source);
        external.enabled = true;
        external.accepts = enabling || slot->declaration->accepts;
        external.detached = false;
        return {external_factory_->port->create(loop_, transfer::move(external),
                                                prefix << human_scope_bits),
                {},
                {}};
    }
    void mount_provider() {
        auto* change = &*changing_;
        for (auto index : change->members) {
            auto* slot = slots_[index].get();
            if (!change->single && (slot->declaration->detached || !slot->declaration->accepts))
                continue;
            auto prefix = next_route_slot_++;
            auto candidate = prepare_transport(slot, prefix, change->enabling);
            if (!candidate.transport || slot->hub.reconnect(&directory_)) {
                change->failure.assign("Channel provider mount refused");
                break;
            }
            slot->route_slot = prefix;
            auto binding = std::exchange(candidate.binding, {});
            lease::access::make_rw(slot->transport).assign(std::exchange(candidate.transport, {}));
            if (candidate.reader)
                slot->socket_reader.emplace(transfer::move(candidate).reader.value());
            slot->isolated = false;
            slot->transport->close_wakeup(close_wake_);
            if (!slot->transport->start(provider_root_, transfer::move(binding))) {
                (void)slot->hub.setup_failed(&directory_, true);
                change->failure.assign("Channel provider startup failed");
                break;
            }
            if (!change->enabling && !slot->declaration->accepts &&
                slot->transport->fence(true) != IngressFence::ready) {
                (void)slot->hub.setup_failed(&directory_, true);
                change->failure.assign("Channel ingress could not be paused");
                break;
            }
            if (slot->hub.publish(&directory_, !slot->transport->output_pending())) {
                change->failure.assign("Channel provider publication failed");
                break;
            }
        }
        if (change->failure.empty())
            return complete_provider(true, {});
        withdraw_provider();
        // Allocation or setup may fail before a single libuv handle exists.
        if (close_wake_)
            close_wake_();
    }
    bool poll_provider_change() {
        if (!changing_)
            return true;
        auto* change = &*changing_;
        for (auto index : change->members) {
            auto* slot = slots_[index].get();
            if (!slot->transport)
                continue;
            auto result = slot->transport->finish_close();
            if (!result)
                return false;
            if (slot->hub.detach(&directory_, *result && slot->credits.empty()))
                cleanup_failed_.insert(change->id);
            slot->socket_reader.reset();
            slot->transport.reset();
        }
        auto* factory = &external_factory_->port;
        // A single transport never owns the provider generation, even if it was the last one.
        auto generation = change->single ? std::optional<ChannelGeneration>{}
                                         : (*factory)->generation(change->id);
        if (!cleanup_failed_.contains(change->id) && generation &&
            (*factory)->release(change->id, *generation) != ChannelRelease::released)
            cleanup_failed_.insert(change->id);
        if (cleanup_failed_.contains(change->id))
            complete_provider(false, "Channel cleanup failed; reconciliation required");
        else if (!change->failure.empty())
            complete_provider(false, std::exchange(change->failure, {}));
        else if (change->reconnect)
            mount_provider();
        else
            complete_provider(false, {});
        return !changing_;
    }
    bool refresh_menu(channel::CommandMenu menu) noexcept {
        if (!on_owner() || changing_)
            return false;
        return !external_factory_ || !external_factory_->port ||
               external_factory_->port->refresh_menu(transfer::move(menu));
    }
    void change_provider(std::string id, ToolPluginAction action, PluginChangeDone done) {
        if (!done)
            return;
        if (!on_owner())
            return done(
                {false, false, false, false, 0, "Channel provider requires its owner loop"});
        if (id == channel::NullSinkDeclaration::provider && !sinks_.empty() &&
            sinks_.front()->manageable) {
            auto* sink = &*sinks_.front();
            auto* hub = &sink->hub;
            auto* revision = &revisions_.try_emplace(id, 1).first->second;
            const bool active = sink->loaded;
            if (changing_ || !admitted() || cleanup_failed_.contains(id) ||
                action == ToolPluginAction::enable || action == ToolPluginAction::disable)
                return done(
                    {false, false, false, active, *revision, "Passive channel unavailable"});
            if ((active && action == ToolPluginAction::attach) ||
                (!active && action == ToolPluginAction::detach))
                return done({true, false, false, active, *revision, {}});
            // No listener, routes or outstanding deliveries. Only the Hub owns publication.
            if (hub->admitted(directory_.borrow_ro())) {
                hub->begin_close(&directory_, true);
                if (hub->detach(&directory_, true)) {
                    cleanup_failed_.insert(id);
                    const bool attached = hub->admitted(directory_.borrow_ro());
                    if (!attached)
                        ++(*revision);
                    return done({false, !attached, !attached, attached, *revision,
                                 "Passive channel withdrawal failed"});
                }
            }
            bool attach = action != ToolPluginAction::detach;
            if (attach && !sink->detached && sink->accepts &&
                (hub->reconnect(&directory_) || hub->publish(&directory_, true))) {
                cleanup_failed_.insert(id);
                if (active)
                    ++(*revision);
                return done({false, active, active, false, *revision,
                             "Passive channel publication failed"});
            }
            sink->loaded = attach;
            return done({true, true, active, attach, ++(*revision), {}});
        }
        std::vector<std::size_t> members;
        for (std::size_t i = 0; i < slots_.size(); ++i)
            if (slots_[i]->declaration && slots_[i]->kind != "socket" &&
                slots_[i]->declaration->provider == id)
                members.push_back(i);
        if (changing_ || !admitted() || members.empty() || !external_factory_ ||
            !external_factory_->port)
            return done({false, false, false, false, 0, "Channel provider unavailable"});
        auto revision = revisions_.try_emplace(id, 1).first->second;
        bool active = !inactive_providers_.contains(id);
        change_members(transfer::move(id), action, transfer::move(done), transfer::move(members),
                       revision, active, false);
    }
    void change_endpoint(std::string name, ToolPluginAction action, PluginChangeDone done) {
        using A = ToolPluginAction;
        if (!on_owner() || changing_ || !admitted())
            return done({false, false, false, false, 0, "Channel endpoint unavailable"});
        if (!sinks_.empty() && sinks_.front()->hub.endpoint() == name) {
            auto* sink = &*sinks_.front();
            auto* hub = &sink->hub;
            const bool active = hub->admitted(directory_.borrow_ro());
            if (!sink->loaded || cleanup_failed_.contains("null_channel") ||
                (!active && action == A::reload))
                return done({false, false, false, active, 0, "Passive endpoint unavailable"});
            bool changed = false;
            if (action == A::enable || action == A::disable) {
                bool enable = action == A::enable;
                changed = sink->accepts != enable;
                if (!enable || active || sink->detached) {
                    sink->accepts = enable;
                    return done({true, changed, false, active, 0, {}, enable});
                }
            }
            bool attach = action != A::detach;
            if (active && action == A::attach)
                return done({true, false, false, true, 0, {}, sink->accepts});
            if (active) {
                hub->begin_close(&directory_, true);
                if (hub->detach(&directory_, true)) {
                    cleanup_failed_.insert("null_channel");
                    return done(
                        {false, true, true, false, 0, "Passive endpoint withdrawal failed"});
                }
            }
            if (attach && (hub->reconnect(&directory_) || hub->publish(&directory_, true))) {
                cleanup_failed_.insert("null_channel");
                return done({false, true, active, false, 0, "Passive endpoint publication failed"});
            }
            if (action == A::enable)
                sink->accepts = true;
            changed = changed || active || sink->detached == attach;
            sink->detached = !attach;
            return done({true, changed, active, attach, 0, {}, sink->accepts});
        }
        auto it = read_range::first(
            slots_.begin(), slots_.end(), [name = std::string_view(name)](auto const* slot) {
                return (*slot)->declaration && (*slot)->declaration->endpoint == name;
            });
        if (it == slots_.end())
            return done({false, false, false, false, 0, "Unknown physical endpoint"});
        auto* slot = it->get();
        auto* declaration = &*slot->declaration;
        if (auto* listener = std::get_if<channel::LocalSocketDeclaration>(&declaration->source)) {
            if (listener->recovery())
                return done(
                    {false, false, false, bool(slot->transport), 0, "Recovery socket protected"});
        } else if (!external_factory_ || !external_factory_->port)
            return done({false, false, false, false, 0, "Channel provider unavailable"});
        auto id = declaration->provider;
        auto revision = revisions_.try_emplace(id, 1).first->second;
        bool active = bool(slot->transport);
        auto refuse = [done = &done, active, revision,
                       accepts = declaration->accepts](std::string why) {
            (*done)({false, false, false, active, revision, transfer::move(why), accepts});
        };
        if (inactive_providers_.contains(id) || cleanup_failed_.contains(id))
            return refuse("Channel provider unavailable");
        const auto index = std::size_t(it - slots_.begin());
        if (action == A::enable || action == A::disable) {
            bool enable = action == A::enable;
            bool changed = enable != declaration->accepts;
            if (changed && active) {
                if (!enable &&
                    !read_range::any(slots_.begin(), slots_.end(), [it](auto const* other) {
                        return other->get() != it->get() && (*other)->transport &&
                               (!(*other)->declaration || (*other)->declaration->accepts);
                    }))
                    return refuse("Cannot disable the last human channel");
                if (!slot->credits.empty() ||
                    slot->transport->fence(!enable) != IngressFence::ready)
                    return refuse("Channel endpoint could not change ingress acceptance");
            }
            if (!active && enable && !declaration->detached)
                return change_members(transfer::move(id), A::enable, transfer::move(done), {index},
                                      revision, false, true);
            declaration->accepts = enable;
            return done({true, changed, false, active, revision, {}, enable});
        }
        if (!active && action == A::reload)
            return refuse("Restart requires an attached endpoint");
        if (!active && action == A::detach) {
            bool changed = !declaration->detached;
            declaration->detached = true;
            return done({true, changed, false, false, revision, {}, declaration->accepts});
        }
        if (active && action == A::attach)
            return done({true, false, false, true, revision, {}, declaration->accepts});
        change_members(transfer::move(id), action, transfer::move(done), {index}, revision, active,
                       true);
    }
    void change_members(std::string id, ToolPluginAction action, PluginChangeDone done,
                        std::vector<std::size_t> members, std::uint64_t revision, bool active,
                        bool single) {
        auto refuse = [done = &done, active, revision](std::string why) {
            (*done)({false, false, false, active, revision, transfer::move(why)});
        };
        if (cleanup_failed_.contains(id))
            return refuse("Channel cleanup requires reconciliation");
        if (!single && (action == ToolPluginAction::disable || action == ToolPluginAction::enable))
            return refuse(
                "Channel startup preferences require a separate configuration transaction");
        if ((active && action == ToolPluginAction::attach) ||
            (!active && action == ToolPluginAction::detach))
            return done({true, false, false, active, revision, {}});
        bool reconnect = action != ToolPluginAction::detach;
        if (reconnect &&
            next_route_slot_ + members.size() > (std::uint64_t{1} << (64 - human_scope_bits)))
            return refuse("Channel route namespace exhausted");
        if (active) {
            if (!read_range::any(
                    slots_.begin(), slots_.end(),
                    [id = std::string_view(id), single,
                     target = single && !members.empty() ? slots_[members.front()].get()
                                                         : nullptr](auto const* slot) {
                        return (*slot)->transport && !(*slot)->isolated &&
                               (!(*slot)->declaration || ((*slot)->declaration->accepts &&
                                                          ((*slot)->declaration->provider != id ||
                                                           (single && slot->get() != target))));
                    }))
                return refuse("Cannot withdraw the last human channel");
            for (std::size_t n = 0; n < members.size(); ++n) {
                auto* slot = slots_[members[n]].get();
                if (!slot->transport || !slot->declaration->accepts)
                    continue;
                auto fence =
                    slot->credits.empty() ? slot->transport->fence(true) : IngressFence::busy;
                if (fence == IngressFence::ready)
                    continue;
                bool resumed = true;
                while (n) {
                    auto* prior = slots_[members[--n]].get();
                    if (prior->transport && prior->declaration->accepts &&
                        prior->transport->fence(false) != IngressFence::ready)
                        resumed = false;
                }
                if (!resumed) {
                    cleanup_failed_.insert(id);
                    return refuse("Channel ingress resume failed");
                }
                return refuse(fence == IngressFence::busy
                                  ? "Channel provider busy with an active route or pending receipt"
                              : fence == IngressFence::unsupported
                                  ? "Channel provider cannot fence ingress"
                                  : "Channel ingress fence failed");
            }
        }
        changing_.emplace(ProviderChange{transfer::move(id), transfer::move(members),
                                         transfer::move(done), reconnect, active, single,
                                         action == ToolPluginAction::enable});
        if (active) {
            withdraw_provider();
            if (close_wake_)
                close_wake_();
        } else
            mount_provider();
    }
    [[nodiscard]] LocalHubCloseReceipt begin_cleanup() {
        if (!on_owner())
            return {true, LocalHubFailure{LocalHubStage::withdraw, C::foreign_owner}};
        if (factory_retired_)
            return *factory_retired_;
        for (auto slot = slots_.begin(); slot != slots_.end(); ++slot)
            (*slot)->begin_cleanup(&directory_);
        for (auto sink = sinks_.begin(); sink != sinks_.end(); ++sink)
            (void)(*sink)->close(&directory_);
        return poll_cleanup();
    }
    [[nodiscard]] LocalHubCloseReceipt poll_cleanup() {
        if (!on_owner())
            return {true, LocalHubFailure{LocalHubStage::withdraw, C::foreign_owner}};
        if (factory_retired_)
            return *factory_retired_;
        LocalHubCloseReceipt result{
            true, transport_fault_ ? std::optional<LocalHubFailure>{LocalHubFailure{
                                         LocalHubStage::transport_cleanup, C::invalid_snapshot}}
                                   : std::nullopt};
        for (auto sink = sinks_.begin(); sink != sinks_.end(); ++sink) {
            auto receipt = (*sink)->close(&directory_);
            if (receipt.failure && !result.failure)
                result.failure.emplace(transfer::move(receipt).failure.value());
        }
        for (auto slot = slots_.begin(); slot != slots_.end(); ++slot) {
            auto receipt = (*slot)->poll_cleanup(&directory_);
            if (!receipt.ready)
                result.ready = false;
            if (receipt.failure && !result.failure)
                result.failure.emplace(transfer::move(receipt).failure.value());
        }
        if (result.ready && external_factory_ && external_factory_->port) {
            // Keep the logical HubMount receipts for inspection, but all
            // physical vtables and language references must be destroyed
            // before the factory is permitted to retire/unload its image.
            for (auto slot = slots_.begin(); slot != slots_.end(); ++slot) {
                (*slot)->socket_reader.reset();
                (*slot)->transport.reset();
            }
            if (!external_factory_->port->retire(!result.failure) && !result.failure)
                result.failure.emplace(LocalHubFailure{LocalHubStage::transport_cleanup});
            factory_retired_.emplace(result);
        }
        return result;
    }
    [[nodiscard]] std::optional<LocalHubFailure> close() noexcept {
        auto begun = begin_cleanup();
        if (begun.ready)
            return begun.failure;
        // Standalone only. The common Resident joins through the close wake
        // and never starts a nested libuv loop.
        for (auto slot = slots_.begin(); slot != slots_.end(); ++slot)
            if ((*slot)->transport && !(*slot)->hub.closed())
                (void)(*slot)->transport->close();
        return poll_cleanup().failure;
    }
};
LocalHumanSocket::LocalHumanSocket(uv_loop_t* loop) : impl_(std::make_unique<Impl>(loop)) {}
LocalHumanSocket::LocalHumanSocket(uv_loop_t* loop, channel::HubDirectoryAccess access)
    : impl_(std::make_unique<Impl>(loop, transfer::move(access))) {}
LocalHumanSocket::~LocalHumanSocket() = default;
std::optional<LocalHubFailure>
LocalHumanSocket::start(std::string root,
                        std::optional<channel::LocalSocketDeclaration> configured) {
    return impl_->start(transfer::move(root), transfer::move(configured));
}
std::optional<LocalHubFailure>
LocalHumanSocket::start_group(std::string root, channel::LocalSocketPlan declarations) {
    return impl_->start_group(transfer::move(root), transfer::move(declarations));
}
std::optional<LocalHubFailure> LocalHumanSocket::start_provider_group(
    std::string root, channel::ConfiguredChannelPlan declarations, ExternalChannelFactory factory) {
    return impl_->start_provider_group(transfer::move(root), transfer::move(declarations),
                                       transfer::move(factory));
}
std::optional<std::string> LocalHumanSocket::endpoint(HumanReplyRoute route) const {
    auto* slot = impl_->select(route);
    if (!slot)
        return {};
    return slot->hub.endpoint();
}
ChannelCapabilities LocalHumanSocket::capabilities(HumanReplyRoute route) const noexcept {
    auto* slot = impl_->select(route);
    return slot ? slot->transport->capabilities() : ChannelCapabilities::none;
}
std::optional<channel::UserRoute> LocalHumanSocket::user_route(HumanReplyRoute route,
                                                               std::string request,
                                                               std::string session, bool remember) {
    auto* slot = impl_->select(route);
    if (!slot)
        return {};
    auto endpoint = slot->hub.endpoint();
    if (!endpoint)
        return {};
    auto facts =
        slot->transport->route_facts(route, *endpoint, request, transfer::move(session), remember);
    if (!facts || facts->scope.empty() || facts->reply_target.empty())
        return {};
    return channel::UserRoute{*transfer::move(endpoint), slot->kind,
                              std::exchange(facts->reply_target, {}),
                              std::exchange(facts->scope, {}), transfer::move(request)};
}
channel::HubReceipt LocalHumanSocket::lifecycle() const noexcept {
    return impl_->lifecycle();
}
channel::HubDirectoryView LocalHumanSocket::hub_view() const {
    if (!impl_->on_owner())
        return {channel::HubCode::foreign_owner};
    return impl_->directory_.borrow_ro()->list(true);
}
channel::HubObservation LocalHumanSocket::channel_inventory(std::string detail) const {
    using C = channel::HubCode;
    if (!impl_->on_owner())
        return {C::foreign_owner};
    if (impl_->factory_retired_ || impl_->transport_fault_)
        return {C::unavailable};
    auto view = impl_->directory_.borrow_ro()->list(false);
    if (view.code != C::ok)
        return {view.code};
    channel::HubObservation result{C::ok};
    for (auto row = view.rows.begin(); row != view.rows.end(); ++row) {
        const auto state = row->lifecycle.value;
        auto* id = &row->identity;
        if (!detail.empty() && (id->endpoint != detail || !state.published))
            continue;
        if (row->lifecycle.code != C::ok)
            return {row->lifecycle.code};
        if (row->lifecycle.ticket)
            return {C::busy};
        bool attached = state.transport && state.state == channel::HubState::Attached;
        channel::EndpointObservation item{id->endpoint, id->provider, id->kind, attached,
                                          state.published};

        auto slot = read_range::first(
            impl_->slots_.begin(), impl_->slots_.end(),
            [id](auto const* candidate) { return (*candidate)->hub.endpoint() == id->endpoint; });
        if (id->kind == "socket") {
            item.recovery = id->binding == impl_->provider_root_ + "/pal.sock";

            if (slot == impl_->slots_.end() || !(*slot)->declaration)
                return {C::stale};
            item.accepts = (*slot)->declaration->accepts;
        }
        if (id->kind == "socket" || id->kind == "null") {
            item.paired.emplace(attached);
            if (id->kind == "null" && !impl_->sinks_.empty())
                item.accepts = impl_->sinks_.front()->accepts;
            item.has_destination = attached && item.accepts && id->kind == "null";
        } else if (attached) {

            if (slot == impl_->slots_.end() || !(*slot)->transport)
                return {C::stale};
            item.accepts =
                !(*slot)->isolated && (!(*slot)->declaration || (*slot)->declaration->accepts);
            item.has_destination = item.accepts && (*slot)->transport->task_default().has_value();
        }
        if (!detail.empty()) {
            item.details.emplace(channel::EndpointDetails{
                state, row->lifecycle.epoch, {}, !row->diagnostic.empty()});
            if (id->kind == "socket") {

                if (slot == impl_->slots_.end() || !(*slot)->socket_reader || !(*slot)->transport)
                    return {C::stale};
                item.details->socket.emplace((*(*slot)->socket_reader)->observe());
            }
        }
        result.rows.push_back(transfer::move(item));
    }
    return result;
}
bool LocalHumanSocket::ready() const noexcept {
    return impl_->ready();
}
LocalSocketInput LocalHumanSocket::take() {
    return impl_->take();
}
std::size_t LocalHumanSocket::buffered_messages() const {
    if (!impl_->on_owner() || impl_->factory_retired_)
        return 0;
    std::size_t result = 0;
    for (auto slot = impl_->slots_.cbegin(); slot != impl_->slots_.cend(); ++slot)
        if ((*slot)->admitted(impl_->directory_.borrow_ro()))
            result += (*slot)->transport->buffered_messages();
    return result;
}
std::vector<LocalDeliveryAdmission> LocalHumanSocket::interject(HumanReplyRoute route,
                                                                InterjectionAccess port) {
    auto* slot = impl_->select(route);
    if (!slot || !slot->transport || slot->credits.size() >= 63)
        return {};
    auto results =
        slot->transport->interject(route, transfer::move(port), 63 - slot->credits.size());
    for (auto result = results.begin(); result != results.end(); ++result) {
        if (impl_->select(result->route) != slot || result->kind != LocalDeliveryKind::terminal ||
            !slot->record(*result)) {
            impl_->transport_fault(slot, "interject_admission");
            result->code = LocalDeliveryCode::wrong_route;
        }
    }
    return results;
}
std::optional<LocalImmediateRequest>
LocalHumanSocket::take_immediate(bool interrupt_allowed, bool side_allowed,
                                 HumanImmediateResolver resolver) {
    return impl_->take_immediate(interrupt_allowed, side_allowed, transfer::move(resolver));
}
LocalDeliveryAdmission LocalHumanSocket::deliver_immediate(HumanReplyRoute route, std::string id,
                                                           channel::HumanFrames frames) {
    auto* slot = impl_->select(route);
    if (!slot)
        return {LocalDeliveryCode::wrong_route, route};
    auto admitted =
        slot->transport->deliver_immediate(route, transfer::move(id), transfer::move(frames));
    if (admitted.route != route || admitted.kind != LocalDeliveryKind::terminal ||
        !slot->record(admitted)) {
        impl_->transport_fault(slot, "immediate_admission");
        return {LocalDeliveryCode::wrong_route, route};
    }
    return admitted;
}
LocalDeliveryAdmission LocalHumanSocket::present_attachment(HumanReplyRoute route,
                                                            TaskAttachment file) {
    auto* slot = impl_->select(route);
    if (!slot || !slot->admitted(impl_->directory_.borrow_ro()))
        return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
    auto admitted = slot->transport->present_attachment(route, transfer::move(file));
    if (admitted.route != route || admitted.kind != LocalDeliveryKind::preview ||
        !slot->record(admitted)) {
        impl_->transport_fault(slot, "attachment_admission");
        return {LocalDeliveryCode::cleanup, route, 0, LocalDeliveryKind::preview};
    }
    return admitted;
}
LocalDeliveryAdmission LocalHumanSocket::present_delta(HumanReplyRoute route, std::string text) {
    if (text.empty() || text.size() > max_preview)
        return {LocalDeliveryCode::frame_limit, route, 0, LocalDeliveryKind::preview};
    return present_preview(route, {channel::TextDelta{transfer::move(text)}});
}
bool LocalHumanSocket::tool_activity(HumanReplyRoute route) const noexcept {
    auto* slot = impl_->select(route);
    return slot && slot->admitted(impl_->directory_.borrow_ro()) &&
           slot->transport->tool_activity();
}
std::optional<LocalDeliveryAdmission> LocalHumanSocket::post_echo(HumanReplyRoute route,
                                                                  channel::ToolEcho echo) {
    auto* slot = impl_->select(route);
    if (!slot || !slot->admitted(impl_->directory_.borrow_ro()))
        return LocalDeliveryAdmission{LocalDeliveryCode::wrong_route, route};
    if (echo.code != channel::EchoCode::ready)
        return LocalDeliveryAdmission{LocalDeliveryCode::invalid_frame, route};
    if (!slot->transport->accepts_echo())
        return std::nullopt;
    if (echo.tool_name.empty() || echo.tool_name.size() > 256)
        return LocalDeliveryAdmission{LocalDeliveryCode::invalid_frame, route};
    if (!echo.activity.is_null() && !slot->transport->tool_activity())
        return LocalDeliveryAdmission{LocalDeliveryCode::wrong_route, route};
    auto receipt = slot->transport->post_echo(route, transfer::move(echo).frame());
    if (!receipt.accepted())
        return receipt;
    if (receipt.route != route || receipt.kind != LocalDeliveryKind::preview ||
        (receipt.total && !slot->record(receipt))) {
        impl_->transport_fault(slot, "echo_admission");
        return LocalDeliveryAdmission{LocalDeliveryCode::cleanup, route};
    }
    return receipt;
}
LocalDeliveryAdmission LocalHumanSocket::present_preview(HumanReplyRoute route,
                                                         channel::HumanFrames frames) {
    if (frames.empty() || !read_range::all(frames.begin(), frames.end(), [](auto const* frame) {
            return std::holds_alternative<channel::TextDelta>(*frame) ||
                   std::holds_alternative<channel::MessageEnd>(*frame);
        }))
        return {LocalDeliveryCode::invalid_frame, route, 0, LocalDeliveryKind::preview};
    auto* slot = impl_->select(route);
    if (!slot)
        return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
    auto admitted = slot->transport->present_preview(route, transfer::move(frames));
    if (admitted.route != route || admitted.kind != LocalDeliveryKind::preview ||
        !slot->record(admitted)) {
        impl_->transport_fault(slot, "preview_admission");
        return {LocalDeliveryCode::wrong_route, route};
    }
    return admitted;
}
LocalDeliveryAdmission LocalHumanSocket::deliver(HumanReplyRoute route, std::string id,
                                                 channel::HumanFrames frames) {
    auto* slot = impl_->select(route);
    if (!slot)
        return {LocalDeliveryCode::wrong_route, route};
    auto admitted = slot->transport->deliver(route, transfer::move(id), transfer::move(frames));
    if (admitted.route != route || admitted.kind != LocalDeliveryKind::terminal ||
        !slot->record(admitted)) {
        impl_->transport_fault(slot, "terminal_admission");
        return {LocalDeliveryCode::wrong_route, route};
    }
    return admitted;
}
std::optional<LocalDeliveryReceipt> LocalHumanSocket::take_delivery() {
    return impl_->take_delivery();
}
channel::TaskDestinations LocalHumanSocket::task_destinations(bool include_unbound) const noexcept {
    channel::TaskDestinations result;
    if (!impl_->on_owner() || impl_->factory_retired_ || impl_->transport_fault_)
        return result;
    for (auto slot = impl_->slots_.cbegin(); slot != impl_->slots_.cend(); ++slot) {
        if (!(*slot)->admitted(impl_->directory_.borrow_ro()) ||
            ((*slot)->declaration && !(*slot)->declaration->accepts))
            continue;
        auto endpoint = (*slot)->hub.endpoint();
        auto facts = (*slot)->transport->task_default();
        if (endpoint && facts)
            result.routes.push_back({std::exchange(*endpoint, {}),
                                     (*slot)->kind,
                                     std::exchange(facts->reply_target, {}),
                                     std::exchange(facts->scope, {}),
                                     {}});
        else if (endpoint && include_unbound)
            result.routes.push_back({*transfer::move(endpoint), (*slot)->kind, "{}", {}, {}});
    }
    // Passive destinations have no control scope or interactive authority.
    if (include_unbound) {
        for (auto sink = impl_->sinks_.cbegin(); sink != impl_->sinks_.cend(); ++sink) {
            if (!(*sink)->accepts || !(*sink)->hub.admitted(impl_->directory_.borrow_ro()))
                continue;
            if (auto endpoint = (*sink)->hub.endpoint())
                result.routes.push_back(
                    {*transfer::move(endpoint), "null", R"({"sink":"null"})", {}, {}});
        }
    }
    return result;
}
LocalDeliveryAdmission LocalHumanSocket::task_notice(channel::UserRoute route, std::string id,
                                                     TaskContent content) noexcept {
    if (!impl_->on_owner() || impl_->factory_retired_ || impl_->transport_fault_)
        return {LocalDeliveryCode::wrong_route, {}};
    if (id.empty() || id.size() > 256 || id.find('\0') != id.npos || !utf8::valid_utf8(id))
        return {LocalDeliveryCode::invalid_frame, {}};
    auto valid = [](std::string_view field) {
        return field.find('\0') == field.npos && utf8::valid_utf8(field);
    };
    if (auto* text = std::get_if<std::string>(&content)) {
        if (text->empty() || !valid(*text))
            return {LocalDeliveryCode::invalid_frame, {}};
        if (text->size() > max_wire)
            return {LocalDeliveryCode::frame_limit, {}};
    } else if (auto* card = std::get_if<TaskCard>(&content)) {
        if (card->projection.empty() || !valid(card->projection))
            return {LocalDeliveryCode::invalid_frame, {}};
        if (card->projection.size() > max_wire)
            return {LocalDeliveryCode::frame_limit, {}};
    } else {
        auto* file = std::get_if<TaskAttachment>(&content);
        if (!file || file->path.empty() || file->name.empty() || file->sha256.size() != 64 ||
            !valid(file->path) || !valid(file->name) || !valid(file->mime) ||
            !valid(file->caption) || !valid(file->sha256))
            return {LocalDeliveryCode::invalid_frame, {}};
    }
    for (std::size_t index = 0; index < impl_->slots_.size(); ++index) {
        auto* slot = &*impl_->slots_[index];
        if ((slot->declaration && !slot->declaration->accepts) || slot->kind != route.channel ||
            !slot->admitted(impl_->directory_.borrow_ro()) ||
            slot->hub.endpoint() != std::optional<std::string>{route.endpoint})
            continue;
        if (slot->credits.size() >= 64)
            return {LocalDeliveryCode::busy, {}};
        auto value = slot->transport->task_notice(transfer::move(route), transfer::move(id),
                                                  transfer::move(content));
        if (!value.accepted())
            return value;
        if (!impl_->belongs(index, value.route) || value.kind != LocalDeliveryKind::terminal ||
            slot->credits.contains({value.route.scope, value.route.request}) ||
            !slot->record(value)) {
            impl_->transport_fault(slot, "task_notice_admission");
            return {LocalDeliveryCode::cleanup, {}};
        }
        return value;
    }
    return {LocalDeliveryCode::wrong_route, {}};
}
LocalDeliveryCode LocalHumanSocket::maintenance_notice(channel::UserRoute route,
                                                       MaintenanceNoticeDone done) noexcept {
    if (!impl_->on_owner() || impl_->factory_retired_ || impl_->transport_fault_ || !done)
        return LocalDeliveryCode::wrong_route;
    for (auto slot = impl_->slots_.cbegin(); slot != impl_->slots_.cend(); ++slot) {
        if ((*slot)->kind == route.channel && (*slot)->admitted(impl_->directory_.borrow_ro()) &&
            (*slot)->hub.endpoint() == std::optional<std::string>{route.endpoint})
            return (*slot)->transport->maintenance_notice(transfer::move(route),
                                                          transfer::move(done));
    }
    return LocalDeliveryCode::wrong_route;
}
LocalDeliveryCode LocalHumanSocket::cache_notice(channel::UserRoute route,
                                                 CacheNoticeProjection value,
                                                 CacheNoticeDone done) noexcept {
    if (!impl_->on_owner() || impl_->factory_retired_ || impl_->transport_fault_ || !done)
        return LocalDeliveryCode::wrong_route;
    for (auto slot = impl_->slots_.cbegin(); slot != impl_->slots_.cend(); ++slot) {
        if ((*slot)->kind == route.channel && (*slot)->admitted(impl_->directory_.borrow_ro()) &&
            (*slot)->hub.endpoint() == std::optional<std::string>{route.endpoint})
            return (*slot)->transport->cache_notice(transfer::move(route), transfer::move(value),
                                                    transfer::move(done));
    }
    return LocalDeliveryCode::wrong_route;
}
bool LocalHumanSocket::output_pending() const noexcept {
    return impl_->on_owner() && !impl_->factory_retired_ &&
           read_range::any(impl_->slots_.begin(), impl_->slots_.end(), [](auto const* slot) {
               return (*slot)->transport && (*slot)->transport->output_pending();
           });
}
bool LocalHumanSocket::close_wakeup(std::function<void()> wake) noexcept {
    if (!impl_->on_owner() || impl_->factory_retired_)
        return false;
    lease::access::make_rw(impl_->close_wake_).assign(transfer::move(wake));
    for (auto slot = impl_->slots_.begin(); slot != impl_->slots_.end(); ++slot)
        if ((*slot)->transport)
            (*slot)->transport->close_wakeup(impl_->close_wake_);
    return true;
}
bool LocalHumanSocket::refresh_menu(channel::CommandMenu menu) noexcept {
    return impl_->refresh_menu(transfer::move(menu));
}
std::string LocalHumanSocket::auth_fields(std::string name) const {
    if (!impl_->on_owner() || impl_->changing_ || !impl_->admitted())
        return {};
    for (auto slot = impl_->slots_.cbegin(); slot != impl_->slots_.cend(); ++slot) {
        if (!(*slot)->declaration || (*slot)->declaration->endpoint != name)
            continue;
        if (!(*slot)->transport || !(*slot)->credits.empty() || !(*slot)->declaration->accepts ||
            (*slot)->declaration->detached)
            return {};
        return (*slot)->transport->auth_fields();
    }
    return {};
}
void LocalHumanSocket::change_endpoint(std::string name, ToolPluginAction action,
                                       PluginChangeDone done) {
    impl_->change_endpoint(transfer::move(name), action, transfer::move(done));
}
void LocalHumanSocket::change_provider(std::string id, ToolPluginAction action,
                                       PluginChangeDone done) {
    impl_->change_provider(transfer::move(id), action, transfer::move(done));
}
bool LocalHumanSocket::poll_provider_change() {
    return impl_->poll_provider_change();
}
LocalHubCloseReceipt LocalHumanSocket::begin_close() noexcept {
    return impl_->begin_cleanup();
}
LocalHubCloseReceipt LocalHumanSocket::poll_close() noexcept {
    return impl_->poll_cleanup();
}
std::optional<LocalHubFailure> LocalHumanSocket::close() noexcept {
    return impl_->close();
}
LocalConfigurationSocket::LocalConfigurationSocket(uv_loop_t* loop)
    : impl_(std::make_unique<LocalFramedSocket>(loop, SocketProfile::configuration)) {}
LocalConfigurationSocket::~LocalConfigurationSocket() = default;
bool LocalConfigurationSocket::start(std::string root) {
    return impl_->start(transfer::move(root), {});
}
bool LocalConfigurationSocket::ready() const noexcept {
    return impl_->ready();
}
LocalConfigurationInput LocalConfigurationSocket::take() {
    return std::visit(
        [](auto value) -> LocalConfigurationInput {
            if constexpr (std::is_same_v<decltype(value), LocalSocketMessage>)
                return LocalSocketError::listener_failed;
            else
                return value;
        },
        impl_->take());
}
LocalDeliveryAdmission LocalConfigurationSocket::deliver(HumanReplyRoute route, std::string id,
                                                         ir::Json response) {
    return impl_->deliver(route, transfer::move(id), {transfer::move(response)});
}
std::optional<LocalDeliveryReceipt> LocalConfigurationSocket::take_delivery() {
    return impl_->take_delivery();
}
bool LocalConfigurationSocket::output_pending() const noexcept {
    return impl_->output_pending();
}
void LocalConfigurationSocket::close_wakeup(std::function<void()> wake) {
    impl_->close_wakeup(transfer::move(wake));
}
void LocalConfigurationSocket::begin_close() noexcept {
    impl_->begin_close();
}
std::optional<bool> LocalConfigurationSocket::poll_close() noexcept {
    return impl_->finish_close();
}
bool LocalConfigurationSocket::close() noexcept {
    return impl_->close();
}
}
