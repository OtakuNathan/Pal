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
    lane::Port<Scan::Result> scan_port_ = lease::access::make_ro(std::as_const(slot_));
    std::string job_;
    struct Access {
        mutable lease::access::exclusive_access<Binding> owner;
        void scanned(flow::Change request, flow::ChangedDone done, Scan::Result result) const;
    };
    Access access_{lease::access::make_rw(*this)};
    lease::access::shared_access<Access const> callback_ =
        lease::access::make_ro(std::as_const(access_));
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
