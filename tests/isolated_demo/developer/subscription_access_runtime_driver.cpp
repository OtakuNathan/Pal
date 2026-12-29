#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/interop/uv/handle.hpp>
#include <pal_native/json_write.hpp>
#include "loop_receipt.hpp"
#include "access_runtime.hpp"
#include "secret_file_lane.hpp"
#include <iostream>
#include <iterator>
#include <map>
#include <deque>
namespace transfer = pal::native_v1::transfer;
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
class FakeHttp final {
    uv_loop_t* loop_;
    ir::Json response_;
    unsigned status_;
    bool network_;
    std::uint64_t next_ = 1;
    std::map<std::uint64_t, std::deque<http::Observation>> replies_;
    struct Delivery {
        http::ReceiverPin receiver;
        http::Observation observation;
    };
    struct Pending {
        uv_timer_t timer{};
        flux_foundry::inplace_t<Delivery> queued;
        explicit Pending(Delivery delivery) noexcept : queued(transfer::move(delivery)) {}
        static void closed(uv_handle_t* handle) noexcept {
            // Retire the physical handle before resuming its continuation.
            auto delivery =
                std::unique_ptr<Pending>(static_cast<Pending*>(uv_handle_get_data(handle)))
                    ->queued.steal();
            auto observation = std::exchange(delivery.observation, http::End{});
            transfer::move(delivery).receiver.resume(transfer::move(observation));
        }
    };

  public:
    ir::Json requests = ir::Json::array();
    FakeHttp(uv_loop_t* loop, ir::Json response, unsigned status, bool network)
        : loop_(loop), response_(transfer::move(response)), status_(status), network_(network) {}
    http::Admission submit(http::Request request) noexcept {
        check(request.url == s::refresh_url && request.method == "POST" && request.body &&
              request.framing == http::Framing::bytes);
        requests.push_back(
            {{"url", request.url}, {"method", request.method}, {"body", *request.body}});
        auto id = next_++;
        auto inserted = replies_.try_emplace(id);
        check(inserted.second);
        auto parts = inserted.first;
        if (network_)
            parts->second.emplace_back(
                http::Failure{http::FailureKind::network, http::SubmissionExtent::unknown});
        else {
            parts->second.emplace_back(http::Head{
                status_, {{"x-request-id", "req_fixture"}}, http::ReceivedFraming::bytes});
            auto body = response_.dump();
            auto midpoint = body.size() / 2;
            parts->second.emplace_back(http::Chunk{body.substr(0, midpoint)});
            parts->second.emplace_back(http::Chunk{body.substr(midpoint)});
            parts->second.emplace_back(http::End{});
        }
        return http::RequestId{id};
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept {
        auto found = replies_.find(id.value);
        if (found == replies_.end() || found->second.empty())
            return http::NextAdmission::unknown;
        auto observation = std::exchange(found->second.front(), http::End{});
        found->second.pop_front();
        if (found->second.empty())
            replies_.erase(found);
        auto pending =
            std::make_unique<Pending>(Delivery{transfer::move(pin), transfer::move(observation)});
        check(uv_timer_init(loop_, &pending->timer) == 0);
        check(uv_timer_start(
                  &pending->timer,
                  [](uv_timer_t* timer) noexcept {
                      check(uv_timer_stop(timer) == 0);
                      uv_close(pal::native_v1::interop::uv_handle(timer), Pending::closed);
                  },
                  0, 0) == 0);
        auto* owner = pending.release();
        uv_handle_set_data(pal::native_v1::interop::uv_handle(&owner->timer), owner);
        return http::NextAdmission::queued;
    }
    bool cancel(http::RequestId) noexcept {
        return false;
    }
};
struct Receipt final {
    fixture::LoopReceipt<s::AccessReply> reply;
    void issue(pal::native_v1::lane::Invocation<s::AccessReply> call) {
        transfer::move(call).start(
            [done = reply.callback()](portal::async_result<s::AccessReply> result) noexcept {
                check(result.has_value());
                done(*transfer::move(result).value);
            });
    }
};
static ir::Json result_json(s::AccessReply result) {
    if (auto* granted = std::get_if<m::AccessAuthorization>(&result))
        return {{"token", granted->headers.at(0).value}, {"binding", granted->binding}};
    if (auto* changed = std::get_if<s::AccessChanged>(&result))
        return {{"changed", changed->changed}};
    auto failure = std::get<m::Failure>(transfer::move(result));
    check(bool(failure.access));
    auto evidence = std::exchange(failure.access, {}).value();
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
    auto config = std::get<ir::Json>(transfer::move(parsed));
    auto keys = sec::SecretKeys::derive({argv[1], config.at("username").get<std::string>(),
                                         config.at("hostname").get<std::string>()});
    check(std::holds_alternative<sec::SecretKeys>(keys));
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json outcomes = ir::Json::array(), requests;
    {
        auto store = flux_foundry::make_lite_ptr<sec::HostSecretPort>(
            &loop, argv[1], std::get<sec::SecretKeys>(transfer::move(keys)), 4);
        auto http = flux_foundry::make_lite_ptr<FakeHttp>(
            &loop, config.value("response", ir::Json::object()), config.value("status", 200u),
            config.value("network", false));
        s::SubscriptionAccess access(m::IoPort<sec::SecretIo>(store), m::IoPort<m::HttpIo>(http),
                                     config.value("account", std::string("client")));
        auto mode = config.value("mode", std::string("authorize"));
        auto intent = mode == "pause"    ? s::AccessIntent::pause
                      : mode == "resume" ? s::AccessIntent::resume
                                         : s::AccessIntent::authorize;
        Receipt first, second;
        first.issue(access.exchange(intent));
        if (mode == "concurrent")
            second.issue(access.exchange(intent));
        outcomes.push_back(result_json(first.reply.join(&loop)));
        if (mode == "concurrent")
            outcomes.push_back(result_json(second.reply.join(&loop)));
        check(store->quiescent());
        pal::native_v1::wire_json::replace(&requests, std::exchange(http->requests, {}));
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << ir::Json{{"outcomes", transfer::move(outcomes)},
                          {"requests", transfer::move(requests)}}
                     .dump()
              << '\n';
}
