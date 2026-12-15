#include "secret_file_lane.hpp"
#include <iostream>
#include <cstdlib>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error Secret file lane fixture requires exception-free compilation
#endif
namespace s = pal::native_v1::security;
constexpr auto fixture_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
static void check(bool condition) {
    if (!condition) {
        std::fputs("secret file lane check failed\n", stderr);
        std::abort();
    }
}
static s::SecretKeys keys() {
    auto result = s::SecretKeys::build(fixture_key);
    check(std::holds_alternative<s::SecretKeys>(result));
    return std::move(std::get<s::SecretKeys>(result));
}
struct Receipt {
    std::optional<s::SecretReply> result;
};
static std::shared_ptr<Receipt> issue(std::shared_ptr<s::HostSecretPort> port,
                                      s::SecretCommand command) {
    auto receipt = std::make_shared<Receipt>();
    std::move(port->exchange(std::move(command)))
        .start([receipt](portal::async_result<s::SecretReply> result) noexcept {
            check(result.has_value());
            check(!receipt->result);
            receipt->result.emplace(std::move(*result.value));
        });
    return receipt;
}
static s::SecretReply join(uv_loop_t* loop, std::shared_ptr<Receipt> receipt) {
    while (!receipt->result)
        check(uv_run(loop, UV_RUN_ONCE) != 0 || receipt->result.has_value());
    return std::move(*receipt->result);
}
int main() {
    char root[] = "/tmp/pal-native-secret-lane.XXXXXX";
    check(::mkdtemp(root) != nullptr);
    {
        auto key = keys();
        auto access = lease::access::make_ro(static_cast<s::SecretKeys const&>(key));
        auto begun = s::SecretFileTransaction::begin(root, access, 1234);
        check(std::holds_alternative<s::SecretFileTransaction>(begun));
        check(!s::SecretFileTransaction::set(std::move(std::get<s::SecretFileTransaction>(begun)),
                                             {"fixture", "record"}, "initial", access, 1234));
    }
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    {
        auto port = std::make_shared<s::HostSecretPort>(&loop, root, keys(), 1);
        auto a = issue(port, s::AcquireSecret{{"fixture", "record"}});
        auto b = issue(port, s::AcquireSecret{{"fixture", "record"}});
        auto overflow = issue(port, s::AcquireSecret{{"fixture", "record"}});
        check(std::get<s::StoreFailure>(join(&loop, overflow)).code == s::StoreCode::busy);
        auto first = std::get<s::SecretAcquired>(join(&loop, a));
        check(first.value == "initial" && !b->result);
        check(std::get<s::StoreFailure>(
                  join(&loop, issue(port, s::ReleaseSecret{{first.id.value + 1}})))
                  .code == s::StoreCode::invalid);
        check(!b->result);
        auto commit = issue(port, s::CommitSecret{first.id, "rotated"});
        check(std::get<s::SecretCommitted>(join(&loop, commit)).id.value == first.id.value);
        auto second = std::get<s::SecretAcquired>(join(&loop, b));
        check(second.id.value != first.id.value && second.value == "rotated");
        check(
            std::get<s::StoreFailure>(join(&loop, issue(port, s::ReleaseSecret{first.id}))).code ==
            s::StoreCode::invalid);
        check(std::get<s::SecretReleased>(join(&loop, issue(port, s::ReleaseSecret{second.id})))
                  .id.value == second.id.value);
        check(port->quiescent());
        check(std::get<s::StoreFailure>(
                  join(&loop, issue(port, s::AcquireSecret{{"missing", "record"}})))
                  .code == s::StoreCode::missing);
        {
            auto path = std::string(root) + "/secrets.json.lock";
            pal::native_v1::persistence::Descriptor locked(
                ::open(path.c_str(), O_RDWR | O_CLOEXEC));
            check(locked.valid() && ::flock(locked.get(), LOCK_EX | LOCK_NB) == 0);
            check(std::get<s::StoreFailure>(
                      join(&loop, issue(port, s::AcquireSecret{{"fixture", "record"}})))
                      .code == s::StoreCode::busy);
            check(std::get<s::StoreFailure>(
                      join(&loop, issue(port, s::AcquireSecret{{"fixture", "record"}, 30})))
                      .code == s::StoreCode::busy);
            uv_timer_t release{};
            check(uv_timer_init(&loop, &release) == 0);
            release.data = &locked;
            check(uv_timer_start(
                      &release,
                      [](uv_timer_t* timer) noexcept {
                          auto* fd =
                              static_cast<pal::native_v1::persistence::Descriptor*>(timer->data);
                          check(::flock(fd->get(), LOCK_UN) == 0);
                          uv_close(reinterpret_cast<uv_handle_t*>(timer), nullptr);
                      },
                      50, 0) == 0);
            auto waited = std::get<s::SecretAcquired>(
                join(&loop, issue(port, s::AcquireSecret{{"fixture", "record"}, 500})));
            check(waited.value == "rotated");
            check(std::holds_alternative<s::SecretReleased>(
                join(&loop, issue(port, s::ReleaseSecret{waited.id}))));
        }
        auto final = std::get<s::SecretAcquired>(
            join(&loop, issue(port, s::AcquireSecret{{"fixture", "record"}})));
        check(final.value == "rotated");
        check(std::holds_alternative<s::SecretReleased>(
            join(&loop, issue(port, s::ReleaseSecret{final.id}))));
        check(port->quiescent());
    }
    {
        auto refused = std::make_shared<s::HostSecretPort>(nullptr, root, keys(), 1);
        check(std::get<s::StoreFailure>(
                  join(&loop, issue(refused, s::AcquireSecret{{"fixture", "record"}})))
                  .code == s::StoreCode::unavailable);
        check(refused->quiescent());
    }
    check(uv_loop_close(&loop) == 0);
    check(::unlink((std::string(root) + "/secrets.json").c_str()) == 0);
    check(::unlink((std::string(root) + "/secrets.json.lock").c_str()) == 0);
    check(::rmdir(root) == 0);
    std::cout << "passed\n";
}
