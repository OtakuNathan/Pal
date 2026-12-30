#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "basic_tools.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "local_process.hpp"
#include "snapshot_stream_io.hpp"
#include <filesystem>
#include <cstring>
namespace pal::native_v1::bootstrap::basic_tools {
namespace {
namespace local = execution::local_process;
std::string decode(local::Stream const* stream) {
    // UTF-8 loss is local to display. Keep the digest of the original bytes.
    return execution::snapshots::files::replace_utf8(
               std::string(execution::file_buffer::view(&stream->data)), true)
        .text;
}
ToolFacetInvokeReply finish(Json request, local::Result result) {
    using enum Effect;
    if (result.error && !result.started)
        return reject("command_start_failed",
                      "Shell was not started: " + std::string(std::strerror(result.error)),
                      "Check cwd and the local shell installation before retrying.");
    auto out = decode(&result.out), err = decode(&result.err);
    auto stdout_text = text::strip(out), stderr_text = text::strip(err);
    auto status = result.status ? std::to_string(*result.status) : "unavailable";
    std::string code, display;
    if (result.error || result.out.error || result.err.error) {
        code.assign("output_read_failed");
        display.assign("Output collection failed: " +
                       std::string(std::strerror(result.error       ? result.error
                                                 : result.out.error ? result.out.error
                                                                    : result.err.error)));
    } else if (result.expired) {
        code.assign("command_timed_out");
        display.assign("command timed out after " +
                       std::to_string(request["timeout_ms"].get<unsigned>()) + " ms");
    } else if (result.cancelled) {
        code.assign("command_cancelled");
        display.assign("command was cancelled");
    } else {
        if (result.status != 0)
            code.assign("command_failed");
        display.assign(code.empty() || stderr_text.empty() ? stdout_text : stderr_text);
        if (display.empty())
            display.assign("command exited with code " + status);
    }
    std::string body, summary;
    if (!code.empty()) {
        summary.assign("[Shell status] Exit code: " + status);
        if (result.signalled)
            summary += ". Signal: SIGKILL";
        if (result.error || result.out.error || result.err.error || result.expired ||
            result.cancelled)
            summary += "\n" + display;
    }
    if (!stdout_text.empty())
        body += (body.empty() ? "stdout:\n" : "\nstdout:\n") + stdout_text;
    if (!stderr_text.empty())
        body += (body.empty() ? "stderr:\n" : "\nstderr:\n") + stderr_text;
    if (body.empty() && code.empty())
        body.assign("Done");
    Json facts = {{"target", 0},
                  {"cmd", request["cmd"]},
                  {"cwd", request["cwd"]},
                  {"display_text", transfer::move(display)},
                  {"returncode", result.status ? Json(*result.status) : Json(nullptr)},
                  {"stdout", transfer::move(out)},
                  {"stderr", transfer::move(err)},
                  {"stdout_sha256", result.out.sha256},
                  {"stderr_sha256", result.err.sha256},
                  {"stdout_truncated", false},
                  {"stderr_truncated", false},
                  {"timeout_ms", request["timeout_ms"]},
                  {"timed_out", result.expired},
                  {"cancelled", result.cancelled},
                  {"termination_signal", result.signalled ? "SIGKILL" : ""},
                  {"descendants_terminated", result.signalled}};
    if (code.empty())
        return receipt(transfer::move(body), transfer::move(facts), applied);
    auto failed = reject(
        code, transfer::move(summary),
        "Inspect the exit status, stdout, stderr and affected state before repeating any operation.",
        result.started ? unknown : not_started,
        result.started ? Retry::reconcile_first : Retry::safe, transfer::move(facts));
    failed.meta.assign(std::exchange(failed.content, {}));
    failed.content.assign(transfer::move(body));
    return failed;
}
// The libuv timer owns this operation until its close callback. LocalProcess
// supplies the generated lifecycle and runs launch/collection on FF.
}
class Child final {
    struct Close {
        static void dispose(uv_handle_t* handle) noexcept {
            std::unique_ptr<uv_poll_t> retired(static_cast<uv_poll_t*>(handle->data));
        }
        void operator()(uv_poll_t* watcher) const noexcept {
            uv_poll_stop(watcher);
            uv_handle_set_data(interop::uv_handle(watcher), watcher);
            uv_close(interop::uv_handle(watcher), dispose);
        }
    };
    uv_timer_t timer_{};
    std::unique_ptr<uv_poll_t, Close> watcher_;
    bool cancelled_{};
    Json args_;
    Done done_;
    local::LocalProcess process_;
    ProcessHandle const cancellation_{this};
    CancelPort handle_ = lease::access::make_ro(cancellation_);
    static void dispose(uv_handle_t* timer) noexcept {
        std::unique_ptr<Child> retired(static_cast<Child*>(timer->data));
    }
    static void expired(uv_timer_t* timer) noexcept {
        static_cast<Child*>(timer->data)->resume();
    }
    static void poll(uv_poll_t* ready, int error, int) noexcept {
        auto* job = static_cast<Child*>(ready->data);
        if (error)
            job->cancelled_ = true;
        job->resume();
    }
    void resume() noexcept {
        watcher_.reset();
        uv_timer_stop(&timer_);
        auto pending = process_.poll(cancelled_ ? 1 : 0);
        if (pending.result) {
            uv_close(interop::uv_handle(&timer_), dispose);
            done_(finish(std::exchange(args_, {}), *transfer::move(pending).result));
            return;
        }
        if (pending.descriptor >= 0) {
            auto fd = storage::try_owner<uv_poll_t>();
            if (fd && !uv_poll_init(timer_.loop, fd.get(), pending.descriptor)) {
                uv_handle_set_data(interop::uv_handle(fd.get()), this);
                watcher_.reset(fd.release());
                if (uv_poll_start(watcher_.get(), UV_READABLE, poll))
                    watcher_.reset();
            }
            if (!watcher_) {
                std::fputs("Local shell descriptor watch unavailable; polling the same operation\n",
                           stderr);
                pending.delay_ms = 5;
            }
        }
        if (pending.delay_ms >= 0 &&
            uv_timer_start(&timer_, expired, static_cast<unsigned>(pending.delay_ms), 0)) {
            std::fputs("Local shell timer refused\n", stderr);
            cancelled_ = true;
            resume();
        }
    }

  public:
    Child(Json args, Done done, std::string temp)
        : args_(transfer::move(args)), done_(transfer::move(done)), process_(transfer::move(temp)) {
    }
    void cancel() noexcept {
        cancelled_ = true;
        auto* timer = &timer_;
        if (!uv_is_closing(interop::uv_handle(timer)) && uv_timer_start(timer, expired, 0, 0))
            std::fputs("Local shell cancellation timer refused\n", stderr);
    }
    static std::optional<CancelPort> launch(Loop owner, Json args, Done done, local::Input input,
                                            std::string temp) noexcept {
        auto child = std::make_unique<Child>(transfer::move(args), transfer::move(done),
                                             transfer::move(temp));
        if (owner->init_timer(&child->timer_)) {
            child->done_(reject("command_not_started", "Local shell timer unavailable.",
                                "Inspect the host before retrying.", Effect::not_started,
                                Retry::safe));
            return {};
        }
        auto* job = child.release();
        uv_handle_set_data(interop::uv_handle(&job->timer_), job);
        if (auto code = job->process_.start(transfer::move(input))) {
            uv_close(interop::uv_handle(&job->timer_), dispose);
            local::Result result;
            result.error = static_cast<int>(code);
            job->done_(finish(std::exchange(job->args_, {}), transfer::move(result)));
            return {};
        }
        auto port = job->handle_;
        job->resume();
        return port;
    }
};
void ProcessHandle::cancel() const noexcept {
    child_->cancel();
}
std::optional<CancelPort> run_shell(Loop loop, Json args, Done done) noexcept {
    auto refuse = [](Done complete, std::string text) -> std::optional<CancelPort> {
        complete(invalid(transfer::move(text)));
        return {};
    };
    auto extra = unexpected(&args, {"cmd", "target", "stdin", "cwd", "tty", "wait_ms", "timeout_ms",
                                    "sudo", "max_output_chars"});
    if (!extra.empty())
        return refuse(transfer::move(done), transfer::move(extra));
    if (!args.contains("cmd") || !args["cmd"].is_string())
        return refuse(transfer::move(done), "cmd is required and must be a string.");
    auto cmd = text::strip(args["cmd"].get<std::string>());
    if (cmd.empty() || cmd.find('\0') != cmd.npos)
        return refuse(transfer::move(done), "cmd must be nonempty text without NUL.");
    if (args.contains("target") && args["target"] != 0)
        return refuse(
            transfer::move(done),
            "The built-in shell supports only target=0. Attach pal-shell-native to select another target.");
    for (auto key : {"sudo", "tty"})
        if (args.contains(key) && args[key] != false)
            return refuse(transfer::move(done),
                          "The built-in shell only supports " + std::string(key) +
                              "=false. Use the enhanced provider for this capability.");
    if (!number(&args, "max_output_chars", 1, std::numeric_limits<Id>::max()))
        return refuse(transfer::move(done),
                      "max_output_chars must be a positive integer. Omit it for 8192 characters.");
    if (args.contains("timeout_ms") && args["timeout_ms"].is_null())
        args.erase("timeout_ms");
    if (!number(&args, "timeout_ms", 1, 600000))
        return refuse(transfer::move(done), "timeout_ms must be an integer between 1 and 600000.");
    if (args.contains("wait_ms") && !args["wait_ms"].is_null() &&
        !number(&args, "wait_ms", 0, 300000))
        return refuse(transfer::move(done), "wait_ms must be an integer between 0 and 300000.");
    for (auto key : {"stdin", "cwd"})
        if (args.contains(key) && !args[key].is_string() && !args[key].is_null())
            return refuse(transfer::move(done), std::string(key) + " must be text or null.");
    auto timeout = args.value("timeout_ms", 120000u);
    auto cwd =
        args["cwd"].is_string() ? text::strip(args["cwd"].get<std::string>()) : std::string{};
    if (cwd.find('\0') != cwd.npos)
        return refuse(transfer::move(done), "cwd must not contain NUL.");
    std::error_code ec;
    auto temp = std::filesystem::temp_directory_path(ec);
    if (ec)
        return refuse(transfer::move(done), "Local temporary directory is unavailable.");
    if (cwd.empty())
        cwd.assign(std::filesystem::current_path(ec).string());
    if (ec)
        return refuse(transfer::move(done), "Local working directory is unavailable.");
    wire_json::put(&args, "cwd", cwd);
    wire_json::put(&args, "cmd", cmd);
    wire_json::put(&args, "timeout_ms", timeout);
    auto shell = ::access("/bin/zsh", X_OK) == 0    ? "/bin/zsh"
                 : ::access("/bin/bash", X_OK) == 0 ? "/bin/bash"
                                                    : "/bin/sh";
    local::Input input{{shell, "-lc", transfer::move(cmd)}, transfer::move(cwd), {}, timeout, {}};
    if (args["stdin"].is_string())
        input.input.emplace(std::exchange(*args["stdin"].get_ptr<std::string*>(), {}));
    return Child::launch(transfer::move(loop), transfer::move(args), transfer::move(done),
                         transfer::move(input), temp.string());
}
}
