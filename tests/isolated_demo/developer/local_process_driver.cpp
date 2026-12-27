#include "local_process.hpp"
#include <poll.h>
#include <cstdio>
#include <cstdlib>
#include <source_location>

namespace lp = pal::native_v1::execution::local_process;
using pal::native_v1::execution::file_buffer::view;
void check(bool ok, std::source_location at = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "local process test failed at %u\n", at.line());
        std::abort();
    }
}
lp::Input request(std::string script, unsigned timeout = 5000) {
    return {{"/bin/sh", "-c", std::move(script)}, "", "", timeout, std::nullopt};
}
lp::Result run(std::string root, lp::Input input, bool stop = false) {
    lp::LocalProcess process(root);
    check(process.start(std::move(input)) == 0);
    check(process.start(request("false")) == EALREADY);
    auto deadline = lp::Clock::now() + std::chrono::seconds(15);
    bool cancel = false;
    for (;;) {
        auto row = process.poll(cancel);
        if (row.result) {
            check(process.poll(1).result->error == EINVAL);
            return std::move(*row.result);
        }
        check(lp::Clock::now() < deadline);
        if (stop && row.delay_ms >= 0 && !cancel) {
            cancel = true;
            continue;
        }
        pollfd descriptor{row.descriptor, POLLIN, 0};
        auto delay = row.delay_ms < 0 ? 20 : std::min(20, row.delay_ms);
        if (::poll(&descriptor, 1, delay) < 0)
            check(errno == EINTR);
    }
}
int main() {
    char directory[] = "/tmp/pal-local-XXXXXX";
    check(::mkdtemp(directory) != nullptr);
    auto echo = request("cat; printf error >&2; exit 8");
    echo.input = std::string("A\0B", 3);
    auto result = run(directory, std::move(echo));
    check(result.started && !result.error && result.status == 8 && !result.signalled);
    check(view(&result.out.data) == std::string_view("A\0B", 3) &&
          view(&result.err.data) == "error");
    auto missing = request("false");
    missing.cwd = std::string(directory) + "/missing";
    auto refused = run(directory, std::move(missing));
    check(!refused.started && refused.error == ENOENT && !refused.status);
    auto exited = run(directory, request("exit 127"));
    check(exited.started && !exited.error && exited.status == 127);
    auto expired = run(directory, request("printf partial; exec sleep 15", 300));
    check(expired.signalled && expired.expired && !expired.cancelled &&
          expired.status == -SIGKILL && view(&expired.out.data) == "partial");
    auto cancelled = run(directory, request("exec sleep 15"), true);
    check(cancelled.signalled && cancelled.cancelled && !cancelled.expired &&
          cancelled.status == -SIGKILL);
    for (int i = 0; i < 5; ++i) {
        lp::LocalProcess abandoned(directory);
        check(abandoned.start(request("exec sleep 15")) == 0);
    }
    check(::rmdir(directory) == 0);
    check(::waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD);
}
