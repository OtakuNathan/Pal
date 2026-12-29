#pragma once
#include "../include/pal_native/transfer.hpp"
#include "package_removal_flow.hpp"
#include "package_publication.hpp"
#include "native_tool_execution.hpp"
#include "../config/channel_provider_roster.hpp"

namespace pal::native_v1::bootstrap::package_activation {
namespace flow = package_publication;
namespace pkg = config::packages;
namespace pub = pkg::publication;
namespace p = config::plugins;
namespace lane = plugin_inventory_work;
struct Scan {
    using Result = std::variant<p::Roster, p::RuntimeChannelRoster, pkg::Failure>;
    std::string root;
    pkg::Kind kind;
    Result apply();
};
using Scanned = std::function<void(Scan::Result)>;
Enqueue submit(lane::QueuePort, lane::Port<Scan::Result>, Scan, Scanned);
struct Ports {
    NativeToolExecutionHost::Replacement gate;
    NativeToolExecutionHost::MembershipView members;
    std::function<Enqueue(lane::Port<Scan::Result>, pkg::Kind, Scanned)> scan;
    std::function<void(p::Roster)> publish;
    std::function<void(pkg::Failure)> report;
};
class Binding final {
    Ports ports_;
    lane::Slot<Scan::Result> slot_;
    lane::Port<Scan::Result> scan_port_ = slot_.port();
    std::string job_;
    // Receivers borrow the endpoint. The nonmovable loop owner retains
    // its only writer and joins callbacks before releasing that writer.
    using CallbackWriter = lease::access::exclusive_access<Binding>;
    class Access final {
        CallbackWriter* const writer_;

      public:
        explicit Access(CallbackWriter* writer) noexcept : writer_(writer) {}
        Access(Access const&) = delete;

        void forgot(pkg::removal::Ticket ticket, std::string id, package_removal::Done done,
                    Scan::Result result) const;
        void scanned(flow::Change request, flow::ChangedDone done, Scan::Result result) const;
    };
    CallbackWriter callback_writer_{lease::access::make_rw(*this)};
    Access const access_{&callback_writer_};
    lease::access::shared_access<Access const> callback_ = lease::access::make_ro(access_);
    void scanned(flow::Change, flow::ChangedDone, Scan::Result);
    void mount(flow::Change, bool attach, flow::Changed result, flow::ChangedDone);

  public:
    explicit Binding(Ports ports) : ports_(transfer::move(ports)) {}
    [[nodiscard]] bool reserved() const {
        return !job_.empty();
    }
    [[nodiscard]] Enqueue change(flow::Change, flow::ChangedDone);
    [[nodiscard]] Enqueue remove(pkg::removal::Ticket, std::string, package_removal::Done);
    void release(std::string job);
};
}
