#pragma once
#include <pal_native/loop_commands.hpp>
#include <memory>
#include <variant>

namespace fixture {
// The probe outlives the owner loop. Only the callback owns the ticket.
// This distinguishes rejected admission from accepted cancellation and
// also checks when each receiver is released.
class CancellationProbe final {
    using Commands = pal::native_v1::LoopCommands<CancellationProbe>;
    Commands loop_{lease::access::make_rw(*this)};
    unsigned calls_{}, drops_{};
    bool cancelled_{};
    void received(bool cancelled) noexcept {
        ++calls_;
        cancelled_ = cancelled;
    }
    void retired() noexcept {
        ++drops_;
    }
    class Ticket final {
        Commands::Route route_;

      public:
        explicit Ticket(Commands::Route route) noexcept
            : route_(pal::native_v1::transfer::move(route)) {}
        Ticket(Ticket const&) = delete;
        void record(bool cancelled) noexcept {
            route_->call<&CancellationProbe::received>(cancelled);
        }
        ~Ticket() {
            route_->call<&CancellationProbe::retired>();
        }
    };

  public:
    template <class Pin, class Cancelled> Pin receiver() {
        return Pin::callback(
            [ticket = std::make_unique<Ticket>(loop_.port())](auto value) noexcept {
                ticket->record(std::holds_alternative<Cancelled>(value));
            });
    }
    bool waiting() const noexcept {
        return !calls_ && !drops_;
    }
    bool refused() const noexcept {
        return !calls_ && drops_ == 1;
    }
    bool cancelled() const noexcept {
        return calls_ == 1 && cancelled_ && drops_ == 1;
    }
};
}
