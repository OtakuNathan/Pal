#include "access_runtime.hpp"
#include "secret_file_lane.hpp"
#include <iostream>
#include <iterator>
#include <map>
#include <deque>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error Native access runtime fixture must compile without exceptions
#endif
namespace m = pal::native_v1::model;
namespace s = m::subscription;
namespace sec = pal::native_v1::security;
namespace http = pal::native_v1::http;
namespace ir = pal::native_v1::ir;
static void check(bool value) {
    if (!value) {
        std::fputs("subscription access runtime fixture failed\n", stderr);
        std::abort();
    }
}
class FakeHttp final : public m::HttpIo {
    uv_loop_t* loop_;
    ir::Json response_;
    unsigned status_;
    bool network_;
    std::uint64_t next_ = 1;
    std::map<std::uint64_t, std::deque<http::Observation>> replies_;
    struct Pending {
        uv_timer_t timer{};
        http::ReceiverPin receiver;
        explicit Pending(http::ReceiverPin pin) noexcept : receiver(std::move(pin)) {}
        http::Observation observation;
    };

  public:
    ir::Json requests = ir::Json::array();
    FakeHttp(uv_loop_t* loop, ir::Json response, unsigned status, bool network)
        : loop_(loop), response_(std::move(response)), status_(status), network_(network) {}
    http::Admission submit(http::Request request) noexcept override {
        check(request.url == s::refresh_url && request.method == "POST" && request.body &&
              request.framing == http::Framing::bytes);
        requests.push_back(
            {{"url", request.url}, {"method", request.method}, {"body", *request.body}});
        auto id = next_++;
        std::deque<http::Observation> parts;
        if (network_)
            parts.emplace_back(
                http::Failure{http::FailureKind::network, http::SubmissionExtent::unknown});
        else {
            parts.emplace_back(http::Head{
                status_, {{"x-request-id", "req_fixture"}}, http::ReceivedFraming::bytes});
            auto body = response_.dump();
            auto midpoint = body.size() / 2;
            parts.emplace_back(http::Chunk{body.substr(0, midpoint)});
            parts.emplace_back(http::Chunk{body.substr(midpoint)});
            parts.emplace_back(http::End{});
        }
        replies_.emplace(id, std::move(parts));
        return http::RequestId{id};
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept override {
        auto found = replies_.find(id.value);
        if (found == replies_.end() || found->second.empty())
            return http::NextAdmission::unknown;
        auto observation = std::move(found->second.front());
        found->second.pop_front();
        if (found->second.empty())
            replies_.erase(found);
        auto pending = std::make_unique<Pending>(std::move(pin));
        pending->observation = std::move(observation);
        check(uv_timer_init(loop_, &pending->timer) == 0);
        pending->timer.data = pending.get();
        check(uv_timer_start(
                  &pending->timer,
                  [](uv_timer_t* timer) noexcept {
                      uv_timer_stop(timer);
                      uv_close(
                          reinterpret_cast<uv_handle_t*>(timer), [](uv_handle_t* handle) noexcept {
                              auto owner =
                                  std::unique_ptr<Pending>(static_cast<Pending*>(handle->data));
                              auto receiver = std::move(owner->receiver);
                              auto observation = std::move(owner->observation);
                              owner.reset();
                              std::move(receiver).resume(std::move(observation));
                          });
                  },
                  0, 0) == 0);
        (void)pending.release();
        return http::NextAdmission::queued;
    }
    bool cancel(http::RequestId) noexcept override {
        return false;
    }
};
struct Receipt {
    std::optional<s::AccessReply> value;
};
static std::shared_ptr<Receipt> issue(std::shared_ptr<s::SubscriptionAccess> access,
                                      s::AccessIntent intent) {
    auto receipt = std::make_shared<Receipt>();
    std::move(access->exchange(intent))
        .start([receipt](portal::async_result<s::AccessReply> result) noexcept {
            check(result.has_value() && !receipt->value);
            receipt->value.emplace(std::move(*result.value));
        });
    return receipt;
}
static ir::Json result_json(s::AccessReply result) {
    if (auto* granted = std::get_if<m::AccessAuthorization>(&result))
        return {{"token", granted->headers.at(0).value}, {"binding", granted->binding}};
    if (auto* changed = std::get_if<s::AccessChanged>(&result))
        return {{"changed", changed->changed}};
    auto failure = std::get<m::Failure>(std::move(result));
    check(bool(failure.access));
    auto evidence = std::move(*failure.access);
    return {{"error", evidence.code},
            {"status", evidence.status ? ir::Json(*evidence.status) : ir::Json(nullptr)},
            {"request_id", evidence.request_id},
            {"param", evidence.parameter},
            {"retryable", evidence.retryable},
            {"extent", static_cast<int>(failure.extent)}};
}
int main(int argc, char** argv) {
    check(argc == 2);
    std::string input(std::istreambuf_iterator<char>{std::cin}, {});
    auto parsed = ir::parse_json(input);
    check(std::holds_alternative<ir::Json>(parsed));
    auto config = std::move(std::get<ir::Json>(parsed));
    auto keys = sec::SecretKeys::derive({argv[1], config.at("username").get<std::string>(),
                                         config.at("hostname").get<std::string>()});
    check(std::holds_alternative<sec::SecretKeys>(keys));
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    auto store = flux_foundry::make_lite_ptr<sec::HostSecretPort>(
        &loop, argv[1], std::move(std::get<sec::SecretKeys>(keys)), 4);
    auto http = flux_foundry::make_lite_ptr<FakeHttp>(
        &loop, config.value("response", ir::Json::object()), config.value("status", 200u),
        config.value("network", false));
    auto access = std::make_shared<s::SubscriptionAccess>(
        m::IoPort<sec::SecretIo>(store), m::IoPort<m::HttpIo>(http),
        config.value("account", std::string("client")));
    auto mode = config.value("mode", std::string("authorize"));
    auto intent = mode == "pause"    ? s::AccessIntent::pause
                  : mode == "resume" ? s::AccessIntent::resume
                                     : s::AccessIntent::authorize;
    auto a = issue(access, intent);
    auto b = mode == "concurrent" ? issue(access, intent) : nullptr;
    auto join = [&](std::shared_ptr<Receipt> receipt) {
        while (!receipt->value)
            check(uv_run(&loop, UV_RUN_ONCE) != 0 || receipt->value.has_value());
        return result_json(std::move(*receipt->value));
    };
    ir::Json outcomes = ir::Json::array();
    outcomes.push_back(join(a));
    if (b)
        outcomes.push_back(join(b));
    check(store->quiescent());
    auto requests = std::move(http->requests);
    access.reset();
    store = {};
    http = {};
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout
        << ir::Json{{"outcomes", std::move(outcomes)}, {"requests", std::move(requests)}}.dump()
        << '\n';
}
