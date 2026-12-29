#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../history/turn_table.hpp"
#include "../persistence/io.hpp"
#include "../persistence/runtime_key.hpp"
#include "../security/fernet.hpp"
#include <uv.h>
#include <cstdio>
#include <ctime>

namespace pal::native_v1::bootstrap::debug_dump {
namespace fern = security::fernet;
struct Result {
    char const* stage;
    int code = 0;
    int cleanup = 0;
};
inline void report(Result result, std::size_t turns) {
    stdio::line(stderr, {"pal-diag {\"event\":\"resident_debug_dump\",\"stage\":\"", result.stage,
                         "\",\"code\":", std::to_string(result.code),
                         ",\"cleanup\":", std::to_string(result.cleanup),
                         ",\"turns\":", std::to_string(turns), "}"});
}
inline void report(Result result) {
    return report(transfer::move(result), 0);
}

inline Result publish(std::string root, std::string token) {
    using persistence::Descriptor;
    Descriptor parent(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                           O_NOFOLLOW | O_CLOEXEC));
    if (!parent.valid())
        return {"root", errno};
    auto data = persistence::open_child(parent.get(), "data", false);
    if (!data.value.valid())
        return {"data", data.failure.system ? data.failure.system : ENOENT};
    auto dir = persistence::open_child(data.value.get(), "diagnostics", true);
    if (!dir.value.valid())
        return {"directory", dir.failure.system};
    auto fd = dir.value.get();
    auto name = ".resident-l1." + std::to_string(::getpid()) + "." + std::to_string(uv_hrtime());
    Descriptor file(::pal::native_v1::posix::open_at(
        fd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file.valid())
        return {"open", errno};
    int error = 0;
    if (!persistence::write_bytes(file.get(), std::as_bytes(std::span(token)), 0) ||
        ::fsync(file.get()))
        error = errno ? errno : EIO;
    auto closed = file.close();
    if (!error)
        error = closed;
    if (!error && ::renameat(fd, name.c_str(), fd, "resident-l1.fernet"))
        error = errno;
    if (error)
        return {"publish", error, ::unlinkat(fd, name.c_str(), 0) ? errno : 0};
    if (::fsync(fd))
        return {"published_sync_failed", errno};
    return {"published"};
}
struct Capture {
    std::string root;
    ir::Json info;
    history::FrozenSpanPin pin;
    Result save() {
        auto master = persistence::runtime_key::resolve(
            root, persistence::runtime_key::Policy::require_existing);
        if (!master.failure.ok() || !master.key)
            return {"runtime_key", static_cast<int>(master.failure.code)};
        auto derived = master.key->derive(persistence::prefix("pal-resident-debug-v1"));
        if (!derived.failure.ok())
            return {"derive", static_cast<int>(derived.failure.code)};
        fern::Bytes bytes(derived.value.begin(), derived.value.end());
        OPENSSL_cleanse(derived.value.data(), derived.value.size());
        auto key = fern::Key::from_bytes(transfer::move(bytes));
        if (auto* e = std::get_if<fern::Failure>(&key))
            return {"key", static_cast<int>(*e)};
        std::string json =
            R"({"format":"pal-resident-debug-v1","scene":)" + info.dump() + R"(,"l1_turns":[)";
        for (std::size_t i = 0; i < pin.value->turns.size(); ++i) {
            auto turn = history::read_frozen_turn(pin, {i});
            if (!turn.outcome)
                return {"encode", static_cast<int>(turn.outcome.code)};
            if (i)
                json += ',';
            json += turn.payload;
        }
        json += "]}";
        const auto now = std::time(nullptr);
        if (now < 0)
            return {"clock", EIO};
        auto sealed = std::get<fern::Key>(key).seal(
            transfer::move(json), static_cast<std::uint64_t>(now), fern::max_wire_plaintext);
        if (auto* e = std::get_if<fern::Failure>(&sealed))
            return {"seal", static_cast<int>(*e)};
        return publish(std::exchange(root, {}), std::get<std::string>(transfer::move(sealed)));
    }
};
// The loop service outlives uv_run's work drain. Only the owner touches
// admission, and only the worker accesses the detached capture until join.
class Writer {
    uv_work_t request_{};
    std::optional<Capture> capture_;
    std::optional<Result> result_;

  public:
    bool busy() const noexcept {
        return capture_.has_value();
    }
    void submit(uv_loop_t* loop, Capture capture) {
        capture_.emplace(transfer::move(capture));
        uv_req_set_data(interop::uv_request(&request_), this);
        auto code = uv_queue_work(
            loop, &request_,
            [](uv_work_t* req) {
                auto* self = static_cast<Writer*>(req->data);
                self->result_.emplace(self->capture_->save());
                OPENSSL_thread_stop();
            },
            [](uv_work_t* req, int status) {
                auto* self = static_cast<Writer*>(req->data);
                report(status ? Result{"worker", status}
                              : self->result_.value_or(Result{"worker", UV_EIO}),
                       self->capture_->pin.value->turns.size());
                self->result_.reset();
                self->capture_.reset();
            });
        if (code) {
            capture_.reset();
            report({"queue", code});
        }
    }
};
}
