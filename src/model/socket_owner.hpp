#pragma once
#include "pal_native/model_types.hpp"
#include "../execution/owner_cell.hpp"
#include <map>
#include <new>
#include <utility>
#include <thread>
#include <uv.h>

namespace pal::native_v1::model {
// Owner-loop socket storage. A generation holds a unique socket capability,
// never a borrowed Connection. The resident retains the independent ability
// to detach every lower connection if a quarantined image cannot join.
class HostSocketPool final {
    using Sockets = std::map<std::uint64_t, std::unique_ptr<ws::Connection>>;
    struct Table {
        uv_loop_t* loop;
        std::size_t capacity;
        std::uint64_t next = 1;
        Sockets sockets;
    };
    execution::OwnerCell<Table> table_;
    std::thread::id const owner_ = std::this_thread::get_id();

    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }

  public:
    using Stage = std::variant<std::uint64_t, ws::InitFailure>;
    HostSocketPool(uv_loop_t* loop, std::size_t capacity) noexcept
        : table_(Table{loop, capacity, 1, {}}) {}
    ~HostSocketPool() {
        if (!table_.read([](auto const& table) { return table.sockets.empty(); }))
            std::terminate();
    }
    Stage stage(ws::Connect config) noexcept {
        if (!on_owner())
            return ws::InitFailure{ws::InitCode::wrong_owner};
        return table_.write([config = std::move(config)](auto& table) mutable -> Stage {
            if (!table.loop)
                return ws::InitFailure{ws::InitCode::closed};
            if (!table.next || table.sockets.size() >= table.capacity)
                return ws::InitFailure{ws::InitCode::capacity};
            auto created = ws::Connection::create(*table.loop, std::move(config));
            if (auto* error = std::get_if<ws::InitFailure>(&created))
                return *error;
            auto id = table.next++;
            if (!table.sockets.emplace(id, std::move(std::get<0>(created))).second)
                std::terminate();
            return id;
        });
    }
    ws::Admission submit(std::uint64_t id, ws::Action action, ws::ReceiverPin receiver) noexcept {
        if (!on_owner())
            return ws::Admission::closed;
        return table_.write(
            [id, action = std::move(action), receiver = std::move(receiver)](auto& table) mutable {
                auto found = table.sockets.find(id);
                if (found == table.sockets.end())
                    return ws::Admission::closed;
                return found->second->submit(std::move(action), std::move(receiver));
            });
    }
    void drop(std::uint64_t id) noexcept {
        if (!on_owner())
            std::terminate();
        // Unpublish before lower shutdown. Libuv retains its own pending
        // callback storage until the FF/Portal receiver physically joins.
        auto socket = table_.write([id](auto& table) -> std::unique_ptr<ws::Connection> {
            auto found = table.sockets.find(id);
            if (found == table.sockets.end())
                return {};
            auto owned = std::move(found->second);
            table.sockets.erase(found);
            return owned;
        });
        if (socket)
            socket->shutdown();
    }
    void shutdown() noexcept {
        if (!on_owner())
            std::terminate();
        auto detached = table_.write([](auto& table) {
            table.loop = nullptr;
            return std::exchange(table.sockets, {});
        });
        for (auto const& [id, socket] : detached)
            socket->shutdown();
    }
};
class HostSocket final : public SocketIo {
    std::shared_ptr<HostSocketPool> owner_;
    std::uint64_t id_;

  public:
    HostSocket(std::shared_ptr<HostSocketPool> owner, std::uint64_t id) noexcept
        : owner_(std::move(owner)), id_(id) {}
    ~HostSocket() override {
        shutdown();
    }
    ws::Admission submit(ws::Action action, ws::ReceiverPin receiver) noexcept override {
        return owner_->submit(id_, std::move(action), std::move(receiver));
    }
    void shutdown() noexcept override {
        owner_->drop(id_);
    }
};
class HostWebSocket final : public WebSocketIo {
    std::shared_ptr<HostSocketPool> owner_;
    http::ProxyPolicy proxy_;
    std::optional<std::string> ca_;

  public:
    HostWebSocket(std::shared_ptr<HostSocketPool> owner, http::ProxyPolicy proxy,
                  std::optional<std::string> ca) noexcept
        : owner_(std::move(owner)), proxy_(proxy), ca_(std::move(ca)) {}
    SocketCreation stage(ws::Connect config) noexcept override {
        // Connection policy is selected by the resident's transport scope,
        // never by a provider message or endpoint codec.
        config.proxy = proxy_;
        config.ca_bundle = ca_;
        auto stage = owner_->stage(std::move(config));
        if (auto* error = std::get_if<ws::InitFailure>(&stage))
            return *error;
        auto id = std::get<0>(stage);
        std::unique_ptr<SocketIo> socket(new (std::nothrow) HostSocket(owner_, id));
        if (!socket) {
            owner_->drop(id);
            return ws::InitFailure{ws::InitCode::allocation};
        }
        return socket;
    }
};
}
