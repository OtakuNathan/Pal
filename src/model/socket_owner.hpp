#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_types.hpp"
#include <lease/lease.hpp>
#include <map>
#include <new>
#include <utility>
#include "pal_native/thread_affinity.hpp"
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
        ws::Admission submit(std::uint64_t id, ws::Action action,
                             ws::ReceiverPin receiver) noexcept {
            auto found = sockets.find(id);
            if (found == sockets.end())
                return ws::Admission::closed;
            return found->second->submit(transfer::move(action), transfer::move(receiver));
        }
        Sockets detach() noexcept {
            loop = nullptr;
            return std::exchange(sockets, {});
        }
    };
    Table storage_;
    lease::access::exclusive_access<Table> table_ = lease::access::make_rw(storage_);
    ThreadAffinity owner_;

    bool on_owner() const noexcept {
        return owner_.here();
    }

  public:
    using Stage = std::variant<std::uint64_t, ws::InitFailure>;
    HostSocketPool(uv_loop_t* loop, std::size_t capacity) noexcept
        : storage_{loop, capacity, 1, {}} {}
    ~HostSocketPool() {
        if (!table_.borrow_ro()->sockets.empty())
            std::terminate();
    }
    Stage stage(ws::Connect config) noexcept {
        if (!on_owner())
            return ws::InitFailure{ws::InitCode::wrong_owner};
        if (!table_->loop)
            return ws::InitFailure{ws::InitCode::closed};
        if (!table_->next || table_->sockets.size() >= table_->capacity)
            return ws::InitFailure{ws::InitCode::capacity};
        auto created = ws::Connection::create(table_->loop, transfer::move(config));
        if (std::holds_alternative<ws::InitFailure>(created))
            return std::get<ws::InitFailure>(transfer::move(created));
        auto id = table_->next++;
        if (!table_->sockets.emplace(id, std::get<0>(transfer::move(created))).second)
            std::terminate();
        return id;
    }
    ws::Admission submit(std::uint64_t id, ws::Action action, ws::ReceiverPin receiver) noexcept {
        if (!on_owner())
            return ws::Admission::closed;
        return table_->submit(id, transfer::move(action), transfer::move(receiver));
    }
    void drop(std::uint64_t id) noexcept {
        if (!on_owner())
            std::terminate();
        // Unpublish before lower shutdown. Libuv retains its own pending
        // callback storage until the FF/Portal receiver physically joins.
        auto socket = table_->sockets.extract(id);
        if (socket)
            socket.mapped()->shutdown();
    }
    void shutdown() noexcept {
        if (!on_owner())
            std::terminate();
        auto detached = table_->detach();
        for (auto item = detached.begin(); item != detached.end(); ++item)
            item->second->shutdown();
    }
};
class HostSocket final : public SocketIo {
    flux_foundry::lite_ptr<HostSocketPool> owner_;
    std::uint64_t id_;

  public:
    HostSocket(flux_foundry::lite_ptr<HostSocketPool> owner, std::uint64_t id) noexcept
        : owner_(transfer::move(owner)), id_(id) {}
    ~HostSocket() override {
        shutdown();
    }
    ws::Admission submit(ws::Action action, ws::ReceiverPin receiver) noexcept override {
        return owner_->submit(id_, transfer::move(action), transfer::move(receiver));
    }
    void shutdown() noexcept override {
        owner_->drop(id_);
    }
};
class HostWebSocket final : public WebSocketIo {
    flux_foundry::lite_ptr<HostSocketPool> owner_;
    http::ProxyPolicy proxy_;
    std::optional<std::string> ca_;

  public:
    HostWebSocket(flux_foundry::lite_ptr<HostSocketPool> owner, http::ProxyPolicy proxy,
                  std::optional<std::string> ca) noexcept
        : owner_(transfer::move(owner)), proxy_(proxy), ca_(transfer::move(ca)) {}
    SocketCreation stage(ws::Connect config) noexcept override {
        // Connection policy is selected by the resident's transport scope,
        // never by a provider message or endpoint codec.
        config.proxy = proxy_;
        if (ca_)
            config.ca_bundle.emplace(*ca_);
        else
            config.ca_bundle.reset();
        auto stage = owner_->stage(transfer::move(config));
        if (auto* error = std::get_if<ws::InitFailure>(&stage))
            return *error;
        auto id = std::get<0>(stage);
        std::unique_ptr<SocketIo> socket = storage::try_owner<HostSocket>(owner_, id);
        if (!socket) {
            owner_->drop(id);
            return ws::InitFailure{ws::InitCode::allocation};
        }
        return socket;
    }
};
}
