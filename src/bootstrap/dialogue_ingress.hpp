#pragma once
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <functional>
#include <optional>
#include <string>
#include <unistd.h>
#include <uv.h>
#define SM_DEF "dialogue_ingress_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
enum class InputEnd { eof, invalid };
enum class InputFormat { lines, frames };
struct InputPending {};
using InputLine = std::variant<std::string, InputEnd, InputPending>;

// Resident-affine, bounded local human input. The libuv callbacks can
// append bytes while a Model/Memory receipt is outstanding; they have
// no business owner or command execution capability.
class DialogueIngress final {
    struct Phase final : jacquard::DialogueIngressPhase::Machine<Phase> {
        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase_;
    uv_loop_t* loop_;
    int fd_ = -1, flags_ = -1;
    bool file_ = false, poll_initialized_ = false, poll_joined_ = false, file_pending_ = false,
         stopped_ = false;
    bool close_ok_ = true;
    std::optional<std::function<void()>> close_wake_;
    uv_poll_t poll_{};
    uv_fs_t read_{};
    static constexpr std::size_t chunk_size = 8192;
    static constexpr std::size_t line_limit = 1024 * 1024;
    static constexpr std::size_t frame_limit = line_limit + 4096;
    const InputFormat format_;
    [[nodiscard]] std::size_t byte_limit() const noexcept {
        return (format_ == InputFormat::lines ? line_limit : frame_limit + 4) + chunk_size;
    }
    std::array<char, chunk_size> scratch_{};
    std::string bytes_;
    std::size_t consumed_ = 0, scanned_ = 0;

    template <E Event> void move_phase() noexcept {
        if (!phase_.dispatch<Event>()) {
            std::fputs("native dialogue ingress phase invariant\n", stderr);
            std::terminate();
        }
    }
    [[nodiscard]] std::size_t available() const noexcept {
        return bytes_.size() - consumed_;
    }
    [[nodiscard]] std::size_t room() const noexcept {
        return byte_limit() - available();
    }
    void stop_poll() noexcept {
        if (poll_initialized_ && !stopped_) {
            if (uv_poll_stop(&poll_)) {
                std::fputs("native dialogue ingress poll stop failed\n", stderr);
                std::terminate(); // live handle cannot escape owner lifetime
            }
            stopped_ = true;
        }
    }
    void failed() noexcept {
        if (phase_.state() == S::Failed || phase_.state() == S::Closing)
            return;
        stop_poll();
        move_phase<E::Fail>();
    }
    void eof() noexcept {
        stop_poll();
        move_phase<E::Eof>();
    }
    void pause() noexcept {
        stop_poll();
        move_phase<E::Pause>();
    }
    void received(std::size_t size) {
        if (!size || size > room() || size > scratch_.size()) {
            failed();
            return;
        }
        if (consumed_ && bytes_.size() + size > byte_limit()) {
            bytes_.erase(0, consumed_);
            scanned_ -= consumed_;
            consumed_ = 0;
        }
        bytes_.append(scratch_.data(), size);
        if (!room())
            pause();
    }
    void notify_close() noexcept {
        if (phase_.state() == S::Closing && close_ready() && close_wake_)
            (*close_wake_)();
    }
    void issue_file() noexcept {
        if (file_pending_ || phase_.state() != S::Reading)
            return;
        if (!room()) {
            pause();
            return;
        }
        auto buffer =
            uv_buf_init(scratch_.data(), static_cast<unsigned>(std::min(room(), scratch_.size())));
        uv_req_set_data(interop::uv_request(&read_), this);
        auto result = uv_fs_read(loop_, &read_, fd_, &buffer, 1, -1, [](uv_fs_t* request) {
            auto* self = static_cast<DialogueIngress*>(request->data);
            auto count = request->result;
            uv_fs_req_cleanup(request);
            self->file_pending_ = false;
            if (self->phase_.state() == S::Closing) {
                self->notify_close();
                return;
            }
            if (self->phase_.state() == S::Failed)
                return;
            if (count > 0) {
                self->received(static_cast<std::size_t>(count));
                self->issue_file();
            } else if (!count)
                self->eof();
            else
                self->failed();
        });
        if (result < 0) {
            uv_fs_req_cleanup(&read_);
            failed();
            return;
        }
        file_pending_ = true;
    }
    void arm() noexcept {
        if (file_) {
            issue_file();
            return;
        }
        if (uv_poll_start(&poll_, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                auto* self = static_cast<DialogueIngress*>(handle->data);
                if (status < 0) {
                    self->failed();
                    return;
                }
                if (self->phase_.state() != S::Reading)
                    return;
                if (!self->room()) {
                    self->pause();
                    return;
                }
                auto count = ::read(self->fd_, self->scratch_.data(),
                                    std::min(self->room(), self->scratch_.size()));
                if (count > 0)
                    self->received(static_cast<std::size_t>(count));
                else if (!count)
                    self->eof();
                else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                    self->failed();
            })) {
            failed();
            return;
        }
        stopped_ = false;
    }
    void resume() noexcept {
        if (phase_.state() == S::Paused && room()) {
            move_phase<E::Resume>();
            arm();
        }
    }

  public:
    explicit DialogueIngress(uv_loop_t* loop, InputFormat format) noexcept
        : loop_(loop), format_(format) {}
    explicit DialogueIngress(uv_loop_t* loop) noexcept
        : DialogueIngress(loop, InputFormat::lines) {}

    DialogueIngress(DialogueIngress const&) = delete;
    DialogueIngress& operator=(DialogueIngress const&) = delete;
    ~DialogueIngress() {
        if (!close())
            std::fputs("native dialogue ingress cleanup failed\n", stderr);
    }
    [[nodiscard]] bool start(int source) noexcept {
        if (phase_.state() != S::Fresh || !loop_)
            return false;
        fd_ = posix::duplicate_cloexec(source, 0);
        if (fd_ < 0) {
            failed();
            return false;
        }
        auto kind = uv_guess_handle(fd_);
        file_ = kind == UV_FILE;
        if (!file_) {
            if (kind != UV_NAMED_PIPE && kind != UV_TTY && kind != UV_TCP) {
                failed();
                return false;
            }
            flags_ = posix::file_flags(fd_);
            if (flags_ < 0 || uv_poll_init(loop_, &poll_, fd_)) {
                failed();
                return false;
            }
            poll_initialized_ = true;
            stopped_ = true;
            uv_handle_set_data(interop::uv_handle(&poll_), this);
        }
        move_phase<E::Start>();
        arm();
        return phase_.state() == S::Reading;
    }
    // Local socket protocol: 4-byte unsigned big-endian size and MessagePack body.
    // Reuse the same bounded buffer, read backpressure and physical join.
    // Cold, read-only inspection of complete frames already buffered on
    // this lane. No bytes are consumed, no I/O is issued.
    [[nodiscard]] std::vector<std::string> buffered_frames() const {
        std::vector<std::string> result;
        if (format_ != InputFormat::frames || phase_.state() == S::Failed)
            return result;
        auto offset = consumed_;
        while (bytes_.size() - offset >= 4) {
            std::size_t length = 0;
            for (std::size_t i = 0; i < 4; ++i)
                length = (length << 8) | static_cast<unsigned char>(bytes_[offset + i]);
            if (!length || length > frame_limit || length > bytes_.size() - offset - 4)
                break;
            result.emplace_back(bytes_.substr(offset + 4, length));
            offset += length + 4;
        }
        return result;
    }
    // Select a complete control behind ordinary frames. Leave the other
    // bytes in their original order, including any incomplete final frame.
    template <class Select> bool consume_matching(Select select) {
        if (format_ != InputFormat::frames || phase_.state() == S::Failed ||
            phase_.state() == S::Closing || phase_.state() == S::Closed)
            return false;
        auto offset = consumed_;
        while (bytes_.size() - offset >= 4) {
            std::size_t size = 0;
            for (std::size_t i = 0; i < 4; ++i)
                size = (size << 8) | static_cast<unsigned char>(bytes_[offset + i]);
            if (!size || size > frame_limit || size > bytes_.size() - offset - 4)
                break;
            auto match = select(bytes_.substr(offset + 4, size));
            if (!match)
                break; // Earlier control or invalid frame is a FIFO barrier.
            if (*match) {
                bytes_.erase(offset, size + 4);
                scanned_ = consumed_;
                resume();
                return true;
            }
            offset += 4 + size;
        }
        return false;
    }
    // Owner-side readiness observation. A physical close of another
    // peer can run libuv and populate this buffer between listener scans.
    // Do not block on the loop after a complete frame/terminal is buffered.
    [[nodiscard]] bool frame_ready() const noexcept {
        if (format_ != InputFormat::frames || phase_.state() == S::Fresh ||
            phase_.state() == S::Closing || phase_.state() == S::Closed ||
            phase_.state() == S::Failed || phase_.state() == S::Ended)
            return true;
        if (available() < 4)
            return false;
        std::size_t length = 0;
        for (std::size_t i = 0; i < 4; ++i)
            length = (length << 8) | static_cast<unsigned char>(bytes_[consumed_ + i]);
        return !length || length > frame_limit || available() >= length + 4;
    }
    [[nodiscard]] InputLine take_frame() {
        if (format_ != InputFormat::frames || phase_.state() == S::Fresh ||
            phase_.state() == S::Closing || phase_.state() == S::Closed ||
            phase_.state() == S::Failed)
            return InputEnd::invalid;
        std::size_t length = 0;
        if (available() >= 4) {
            for (std::size_t i = 0; i < 4; ++i)
                length = (length << 8) | static_cast<unsigned char>(bytes_[consumed_ + i]);
            if (!length || length > frame_limit) {
                failed();
                return InputEnd::invalid;
            }
            if (available() >= length + 4) {
                auto value = bytes_.substr(consumed_ + 4, length);
                consumed_ += length + 4;
                if (consumed_ == bytes_.size()) {
                    bytes_.clear();
                    consumed_ = 0;
                }
                scanned_ = consumed_;
                resume();
                return value;
            }
        }
        if (phase_.state() != S::Ended)
            return InputPending{};
        if (!available())
            return InputEnd::eof;
        failed(); // partial frame at EOF
        return InputEnd::invalid;
    }
    [[nodiscard]] InputLine take() {
        if (format_ != InputFormat::lines)
            return InputEnd::invalid;
        if (phase_.state() == S::Fresh || phase_.state() == S::Closing ||
            phase_.state() == S::Closed)
            return InputEnd::invalid;
        auto end = bytes_.find('\n', scanned_);
        if (end == std::string::npos) {
            scanned_ = bytes_.size();
            if (available() > line_limit) {
                failed();
                return InputEnd::invalid;
            }
            if (phase_.state() == S::Failed)
                return InputEnd::invalid;
            if (phase_.state() != S::Ended)
                return InputPending{};
            if (!available())
                return InputEnd::eof;
            end = bytes_.size();
        }
        if (end - consumed_ > line_limit) {
            failed();
            return InputEnd::invalid;
        }
        auto value = bytes_.substr(consumed_, end - consumed_);
        if (!ir::valid_utf8(value) || value.find('\0') != value.npos) {
            failed();
            return InputEnd::invalid;
        }
        consumed_ = end == bytes_.size() ? end : end + 1;
        scanned_ = consumed_;
        if (consumed_ == bytes_.size()) {
            bytes_.clear();
            consumed_ = 0;
            scanned_ = 0;
        }
        if (!value.empty() && value.back() == '\r')
            value.pop_back();
        resume();
        return value;
    }
    // Begin and join are owner-loop operations. The wake callback only
    // schedules observation; it must not destroy the ingress inline.
    void begin_close(std::function<void()> wake) noexcept {
        if (phase_.state() == S::Closed || phase_.state() == S::Closing)
            return;
        if (wake)
            close_wake_.emplace(transfer::move(wake));
        move_phase<E::Close>();
        stop_poll();
        if (poll_initialized_)
            uv_close(interop::uv_handle(&poll_), [](uv_handle_t* handle) {
                auto* self = static_cast<DialogueIngress*>(handle->data);
                self->poll_joined_ = true;
                self->notify_close();
            });
        if (file_pending_)
            (void)uv_cancel(interop::uv_request(&read_));
    }
    [[nodiscard]] bool close_ready() const noexcept {
        return phase_.state() == S::Closed ||
               (phase_.state() == S::Closing && (!poll_initialized_ || poll_joined_) &&
                !file_pending_);
    }
    [[nodiscard]] std::optional<bool> finish_close() noexcept {
        if (phase_.state() == S::Closed)
            return close_ok_;
        if (!close_ready())
            return {};
        if (fd_ >= 0) {
            if (flags_ >= 0 && !posix::set_flags(fd_, flags_))
                close_ok_ = false;
            if (::close(fd_))
                close_ok_ = false;
            fd_ = -1;
        }
        move_phase<E::Joined>();
        close_wake_.reset();
        return close_ok_;
    }
    // Standalone cold adapters may drive their own loop. A Resident's
    // running loop must use the split begin/finish contract above.
    [[nodiscard]] bool close() noexcept {
        begin_close({});
        for (;;) {
            if (auto joined = finish_close())
                return *joined;
            if (!uv_run(loop_, UV_RUN_ONCE) && !close_ready()) {
                std::fputs("native dialogue ingress unjoined close\n", stderr);
                std::terminate();
            }
        }
    }
};
}
