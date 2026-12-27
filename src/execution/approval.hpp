#pragma once
#include "../control/pending_control.hpp"
#include "pal_native/text_trim.hpp"
#include "pal_native/transfer.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace pal::native_v1::execution {
enum class Consent : unsigned { unavailable, approved, denied, expired, cancelled };
class Approval final {
    using Clock = std::chrono::steady_clock;
    using Seconds = std::chrono::duration<double>;
    using State = control::PendingMachine::State;
    using Event = control::PendingMachine::Event;
    control::PendingMachine machine_;
    std::string operation_, binding_, id_;
    double expires_{};

    std::optional<std::chrono::time_point<Clock, Seconds>> stop_;
    static double wall() noexcept {
        return Seconds(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    template <std::size_t N> static std::string hex(std::array<unsigned char, N> bytes) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result;
        result.reserve(2 * N);
        for (auto byte : bytes) {
            result += digits[byte >> 4];
            result += digits[byte & 15];
        }
        return result;
    }
    static std::string digest(std::string operation, std::string prompt) {
        // Length framing keeps the displayed operation unambiguous even with
        // arbitrary Unicode or delimiters inside the normalized arguments.
        auto bytes = std::to_string(operation.size()) + ":" + operation + prompt;
        std::array<unsigned char, 32> sum{};
        unsigned length{};
        if (EVP_Digest(bytes.data(), bytes.size(), sum.data(), &length, EVP_sha256(), nullptr) !=
                1 ||
            length != sum.size())
            return {};
        return hex(sum);
    }

  public:
    enum class Issue : unsigned { ready, cancelled, unavailable, expired };
    explicit Approval(std::string operation) noexcept : operation_(transfer::move(operation)) {}
    Approval(Approval const&) = delete;
    Approval& operator=(Approval const&) = delete;

    [[nodiscard]] bool retired() const noexcept {
        return machine_.state() == State::Retired;
    }
    [[nodiscard]] bool close() noexcept {
        if (!retired() && !machine_.dispatch<Event::Remove>())
            return false;
        operation_.clear();
        binding_.clear();
        id_.clear();
        return true;
    }
    [[nodiscard]] Issue issue(std::string prompt, std::optional<double> requested) noexcept {
        // An invalid second request must not disturb the first outstanding card.
        if (machine_.state() != State::Prepared)
            return Issue::cancelled;
        auto refuse = [this](Issue reason) { return close() ? reason : Issue::unavailable; };
        // Keep absolute dates within the range representable by channel datetime APIs.
        if ((requested && (!std::isfinite(*requested) || *requested > 253402300799.0)) ||
            operation_.empty() || text::strip(prompt).empty())
            return refuse(Issue::unavailable);
        auto start = Clock::now();
        double epoch = wall();
        auto duration = requested ? *requested - epoch : std::numeric_limits<double>::infinity();
        if (duration <= 0)
            return refuse(Issue::expired);
        auto binding = digest(std::exchange(operation_, {}), transfer::move(prompt));
        std::array<unsigned char, 16> nonce{};
        if (binding.empty() || RAND_bytes(nonce.data(), nonce.size()) != 1)
            return refuse(Issue::unavailable);
        auto id = hex(nonce);
        if (!machine_.dispatch<Event::PublishWaiting>())
            return refuse(Issue::unavailable);
        expires_ = requested.value_or(std::numeric_limits<double>::infinity());
        stop_.emplace(start + Seconds(duration));
        binding_.assign(transfer::move(binding));
        id_.assign(transfer::move(id));
        return Issue::ready;
    }
    std::string identity() const {
        return id_;
    }
    double expires_at() const noexcept {
        return expires_;
    }
    double remaining() const noexcept {
        if (machine_.state() != State::Waiting)
            return -1;
        return std::max(0.0, std::min(expires_ - wall(), (*stop_ - Clock::now()).count()));
    }
    [[nodiscard]] Consent settle(std::string id, std::string operation, std::string prompt,
                                 Consent decision) noexcept {
        if (machine_.state() != State::Waiting)
            return Consent::unavailable;
        if (id != id_ || digest(transfer::move(operation), transfer::move(prompt)) != binding_)
            decision = Consent::cancelled;
        if (remaining() <= 0) {
            if (!machine_.dispatch<Event::Expire>())
                return Consent::unavailable;
            decision = Consent::expired;
        } else if (decision == Consent::approved && !machine_.dispatch<Event::BeginGeneric>())
            decision = Consent::unavailable;
        return close() ? decision : Consent::unavailable;
    }
};
}
