#include "user_route.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Native channel route driver requires exception-disabled compilation
#endif

int main() {
    namespace fs = std::filesystem;
    using namespace pal::native_v1::channel;
    using pal::native_v1::persistence::Extent;
    char pattern[] = "/tmp/pal-channel-route-XXXXXX";
    auto root = ::mkdtemp(pattern);
    assert(root);
    std::error_code error;
    auto directory = fs::path(root) / "channel";
    UserRouteOwner owner(root);
    auto absent = owner.read();
    assert(absent.failure.ok() && !absent.value);
    assert(!fs::exists(directory, error) && !error);
    UserRoute route{"endpoint", "fixture",
                    "{\"wide\":1234567890123456789012345678901234567890,\"nan\":NaN}", "scope",
                    "corr"};
    auto saved = owner.save(route);
    assert(saved.failure.ok() && saved.failure.extent == Extent::committed);
    UserRouteOwner fresh(root);
    auto loaded = fresh.read();
    assert(loaded.failure.ok() && loaded.value == route);
    auto invalid = route;
    invalid.reply_target = "[]";
    assert(!owner.save(invalid).failure.ok());
    assert(owner.read().value == route);
    bool refused = false;
    std::thread foreign([&] { refused = !owner.read().failure.ok(); });
    foreign.join();
    assert(refused);
    auto backup = fs::path(root) / "channel-old";
    fs::rename(directory, backup, error);
    assert(!error);
    {
        std::ofstream output(directory);
        output << "not a directory";
        assert(output.good());
    }
    auto rejected = owner.save(UserRoute{"other", "fixture", "{}", "", std::nullopt});
    assert(!rejected.failure.ok() && rejected.failure.extent == Extent::not_applied);
    assert(owner.read().value == route);
    fs::remove_all(root, error);
    assert(!error);
}
