#pragma once
#include "protocol.hpp"
#include <variant>

namespace softusb {
// One owner loop per attachment. A full duplex stream has independent
// monotonically increasing serial spaces in the two directions.
struct TransferId {
    Id attachment;
    Id serial;
    constexpr bool matches(TransferId peer) const noexcept {
        return attachment && serial && attachment == peer.attachment && serial == peer.serial;
    }
};
// Decode only methods exported in this direction. Do not advance the
// caller's watermark until the entire frame and its grant have passed.
template <class... Methods>
wire::result<Request> incoming(wire::view bytes, Id attachment, Id watermark) noexcept {
    static_assert(sizeof...(Methods) > 0);
    rpc::envelope frame;
    auto code = rpc::read_envelope(bytes, rpc::request_magic, frame, limits);
    if (code != wire::errc::ok)
        return {code, {}};
    constexpr auto table = Interface<Methods...>::entries;
    for (auto it = table.begin(); it != table.end(); ++it) {
        if (frame.method_id != it->descriptor.method)
            continue;
        auto decoded = it->unpack(frame);
        if (!decoded)
            return decoded;
        if (decoded.value.attachment != attachment || decoded.value.serial <= watermark)
            return {wire::errc::invalid_value, {}};
        return decoded;
    }
    return {wire::errc::incompatible_schema, {}};
}
struct Failure {
    int system;
    wire::errc protocol;
    bool submitted; // At least one byte may have reached the peer.
};
using Response = std::variant<Receipt, Failure>;

enum class Credit { ordinary, reserved };
inline constexpr std::size_t capacity = 32;
inline constexpr std::size_t ordinary_limit = capacity - 4;
constexpr bool can_submit(std::size_t pending, Credit credit) noexcept {
    return pending < (credit == Credit::reserved ? capacity : ordinary_limit);
}

// The caller's continuation is consumed on the first timeout. A partially
// written frame must finish on this stream. A bounded correlation remains
// until the late reply or the forced retirement of this connection.
enum class Expiry { withdraw, await_late_reply, disconnect };
constexpr Expiry expire(bool has_waiter, bool submitted) noexcept {
    if (!has_waiter)
        return Expiry::disconnect;
    return submitted ? Expiry::await_late_reply : Expiry::withdraw;
}
constexpr Id retire_by(Id now, Id grace) noexcept {
    constexpr auto max = std::numeric_limits<Id>::max();
    return grace > max - now ? max : now + grace;
}

// Blindly releasing an unrelated generation can unblock a different
// device. Bind the terminal cleanup to the original live attachment.
template <class Port> class Reservation final {
    Port port_;
    struct Right {
        Id attachment;
        explicit Right(Id id) noexcept : attachment(id) {}
        Right(Right &&other) noexcept : attachment(other.take()) {}
        [[nodiscard]] Id take() noexcept { return std::exchange(attachment, 0); }
    };
    Right right_;
    std::string token_;

  public:
    Reservation(Port port, std::string token) noexcept
        : port_(detail::move(port)), right_(port_->attachment()), token_(detail::move(token)) {}
    Reservation(Reservation const &) = delete;
    Reservation &operator=(Reservation const &) = delete;
    Reservation(Reservation &&) noexcept = default;
    Reservation &operator=(Reservation &&) = delete;
    void release() noexcept {
        auto id = right_.take();
        if (id && port_->attachment() == id)
            port_->settle(std::exchange(token_, {}));
    }
    ~Reservation() { release(); }
};
} // namespace softusb
