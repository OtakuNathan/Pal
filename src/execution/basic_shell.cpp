#include "basic_tools.hpp"
#include "local_process.hpp"
#include "snapshot_stream_io.hpp"
#include <filesystem>
#include <cstring>
namespace pal::native_v1::bootstrap::basic_tools {
namespace {
namespace local = execution::local_process;
std::string decode(local::Stream const& stream) {
    // UTF-8 loss is local to display. Keep the digest of the original bytes.
    return execution::snapshots::files::replace_utf8(
               std::string(execution::file_buffer::view(stream.data)), true)
        .text;
}
ToolFacetInvokeReply finish(Json request, local::Result result) {
    using enum Effect;
    if (result.error && !result.started)
        return reject("command_start_failed",
                      "Shell was not started: " + std::string(std::strerror(result.error)),
                      "Check cwd and the local shell installation before retrying.");
    auto out = decode(result.out), err = decode(result.err);
    auto stdout_text = text::strip(out), stderr_text = text::strip(err);
    auto status = result.status ? std::to_string(*result.status) : "unavailable";
    std::string code, display;
    if (result.error || result.out.error || result.err.error) {
        code = "output_read_failed";
        display = "Output collection failed: " +
                  std::string(std::strerror(result.error       ? result.error
                                            : result.out.error ? result.out.error
                                                               : result.err.error));
    } else if (result.expired) {
        code = "command_timed_out";
        display = "command timed out after " +
                  std::to_string(request["timeout_ms"].get<unsigned>()) + " ms";
    } else if (result.cancelled) {
        code = "command_cancelled";
        display = "command was cancelled";
    } else {
        if (result.status != 0)
            code = "command_failed";
        display = code.empty() || stderr_text.empty() ? stdout_text : stderr_text;
        if (display.empty())
            display = "command exited with code " + status;
    }
    std::string body = "exit_code: " + status;
    if (display != stdout_text && display != stderr_text)
        body += "\n" + display;
    if (!stdout_text.empty())
        body += "\nstdout:\n" + stdout_text;
    if (!stderr_text.empty())
        body += "\nstderr:\n" + stderr_text;
    Json facts = {{"target", 0},
                  {"cmd", request["cmd"]},
                  {"cwd", request["cwd"]},
                  {"display_text", std::move(display)},
                  {"returncode", result.status ? Json(*result.status) : Json(nullptr)},
                  {"stdout", std::move(out)},
                  {"stderr", std::move(err)},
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
        return receipt(std::move(body), std::move(facts), applied);
    auto failed = reject(
        code, std::move(body),
        "Inspect the exit status, stdout, stderr and affected state before repeating any operation.",
        result.started ? unknown : not_started,
        result.started ? Retry::reconcile_first : Retry::safe, std::move(facts));
    auto meta = Json::parse(failed.model_metadata_json, nullptr, false);
    if (result.status)
        meta["returncode"] = *result.status;
    failed.model_metadata_json = meta.dump();
    return failed;
}
// The libuv timer owns this operation until its close callback. LocalProcess
// supplies the generated lifecycle and runs launch/collection on FF.
class Child final : public ProcessHandle {
    struct Ready : uv_poll_t {
        static void dispose(uv_handle_t* handle) noexcept {
            delete static_cast<Ready*>(reinterpret_cast<uv_poll_t*>(handle));
        }
    };
    struct Close {
        void operator()(Ready* watcher) const noexcept {
            uv_poll_stop(watcher);
            uv_close(reinterpret_cast<uv_handle_t*>(static_cast<uv_poll_t*>(watcher)),
                     Ready::dispose);
        }
    };
    mutable uv_timer_t timer_{};
    std::unique_ptr<Ready, Close> watcher_;
    mutable bool cancelled_{};
    Json args_;
    Done done_;
    local::LocalProcess process_;
    CancelPort handle_ = lease::access::make_ro(std::as_const(static_cast<ProcessHandle&>(*this)));
    static void dispose(uv_handle_t* timer) noexcept {
        delete static_cast<Child*>(timer->data);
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
            uv_close(reinterpret_cast<uv_handle_t*>(&timer_), dispose);
            done_(finish(std::move(args_), std::move(*pending.result)));
            return;
        }
        if (pending.descriptor >= 0) {
            auto fd = std::make_unique<Ready>();
            if (!uv_poll_init(timer_.loop, fd.get(), pending.descriptor)) {
                fd->data = this;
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
        : args_(std::move(args)), done_(std::move(done)), process_(std::move(temp)) {}
    void cancel() const noexcept override {
        cancelled_ = true;
        auto* timer = &timer_;
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(timer)) &&
            uv_timer_start(timer, expired, 0, 0))
            std::fputs("Local shell cancellation timer refused\n", stderr);
    }
    static std::optional<CancelPort> launch(Loop owner, Json args, Done done, local::Input input,
                                            std::string temp) noexcept {
        auto child = std::make_unique<Child>(std::move(args), std::move(done), std::move(temp));
        if (uv_timer_init(&owner->loop, &child->timer_)) {
            child->done_(reject("command_not_started", "Local shell timer unavailable.",
                                "Inspect the host before retrying.", Effect::not_started,
                                Retry::safe));
            return {};
        }
        auto* job = child.release();
        job->timer_.data = job;
        if (auto code = job->process_.start(std::move(input))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&job->timer_), dispose);
            local::Result result;
            result.error = code;
            job->done_(finish(std::move(job->args_), std::move(result)));
            return {};
        }
        auto port = job->handle_;
        job->resume();
        return port;
    }
};
}
std::optional<CancelPort> run_shell(Loop loop, Json args, Done done) noexcept {
    auto refuse = [&](std::string text) -> std::optional<CancelPort> {
        done(invalid(std::move(text)));
        return {};
    };
    auto extra =
        unexpected(args, {"cmd", "target", "stdin", "cwd", "tty", "wait_ms", "timeout_ms", "sudo"});
    if (!extra.empty())
        return refuse(std::move(extra));
    if (!args.contains("cmd") || !args["cmd"].is_string())
        return refuse("cmd is required and must be a string.");
    auto cmd = text::strip(args["cmd"].get<std::string>());
    if (cmd.empty() || cmd.find('\0') != cmd.npos)
        return refuse("cmd must be nonempty text without NUL.");
    if (args.contains("target") && args["target"] != 0)
        return refuse(
            "The built-in shell supports only target=0. Attach pal-shell-native to select another target.");
    for (auto key : {"sudo", "tty"})
        if (args.contains(key) && args[key] != false)
            return refuse("The built-in shell only supports " + std::string(key) +
                          "=false. Use the enhanced provider for this capability.");
    if (args.contains("timeout_ms") && args["timeout_ms"].is_null())
        args.erase("timeout_ms");
    if (!number(args, "timeout_ms", 1, 600000))
        return refuse("timeout_ms must be an integer between 1 and 600000.");
    if (args.contains("wait_ms") && !args["wait_ms"].is_null() &&
        !number(args, "wait_ms", 0, 300000))
        return refuse("wait_ms must be an integer between 0 and 300000.");
    for (auto key : {"stdin", "cwd"})
        if (args.contains(key) && !args[key].is_string() && !args[key].is_null())
            return refuse(std::string(key) + " must be text or null.");
    auto timeout = args.value("timeout_ms", 120000u);
    auto cwd =
        args["cwd"].is_string() ? text::strip(args["cwd"].get<std::string>()) : std::string{};
    if (cwd.find('\0') != cwd.npos)
        return refuse("cwd must not contain NUL.");
    std::error_code ec;
    auto temp = std::filesystem::temp_directory_path(ec);
    if (ec)
        return refuse("Local temporary directory is unavailable.");
    if (cwd.empty())
        cwd = std::filesystem::current_path(ec).string();
    if (ec)
        return refuse("Local working directory is unavailable.");
    args["cwd"] = cwd;
    args["cmd"] = cmd;
    args["timeout_ms"] = timeout;
    auto shell = ::access("/bin/zsh", X_OK) == 0    ? "/bin/zsh"
                 : ::access("/bin/bash", X_OK) == 0 ? "/bin/bash"
                                                    : "/bin/sh";
    local::Input input{{shell, "-lc", std::move(cmd)}, std::move(cwd), {}, timeout, {}};
    if (args["stdin"].is_string())
        input.input = std::move(args["stdin"].get_ref<std::string&>());
    return Child::launch(std::move(loop), std::move(args), std::move(done), std::move(input),
                         temp.string());
}
}
