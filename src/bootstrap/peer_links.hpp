#pragma once
#include <pal_native/loop_commands.hpp>
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sidecar_session.hpp"
#include <tuple>

namespace pal::native_v1::bootstrap::sidecar_host {
struct Grant {
    std::string consumer, provider, service;
    using Key = std::tuple<std::string, std::string, std::string>;
    using Lookup = std::tuple<std::string_view, std::string_view, std::string_view>;
    Lookup lookup() const noexcept {
        return {consumer, provider, service};
    }
    Key key() const {
        return {consumer, provider, service};
    }
};
using Members = std::map<std::string, Id>;
using Services = std::map<std::string, std::unique_ptr<Session>>;

// Custody stays on the single Hub loop. The host retains shutdown authority
// on a socketpair. It never registers a read callback for that socketpair.
class Connections final {
    struct Circuit {
        Id id{}, consumer{}, provider{};
        transport::Pair channel;
        std::vector<Notify> waiters;
        std::optional<Endpoint> client, server;
        ~Circuit() {
            if (channel.host && ::shutdown(*channel.host, SHUT_RDWR) < 0 && errno != ENOTCONN)
                stdio::line(stderr, {"peer shutdown failed (", std::to_string(errno), ")"});
        }
    };
    Loop owner_;
    std::map<Grant::Key, Circuit, std::less<>> links_;
    LoopCommands<Connections> commands_{lease::access::make_rw(*this)};
    static bool mentions(Grant::Key const* key, std::string_view name) noexcept {
        return std::get<0>(*key) == name || std::get<1>(*key) == name;
    }
    void settle(Grant::Lookup key, Id link, int rc) noexcept {
        auto it = links_.find(key);
        if (it == links_.end() || it->second.id != link)
            return;
        auto ready = std::exchange(it->second.waiters, {});
        if (rc)
            links_.erase(it);
        else
            it->second.channel.child.reset();
        for (auto cb = ready.begin(); cb != ready.end(); ++cb)
            (*cb)(rc);
    }
    static void send(Endpoint endpoint, Id link, int descriptor, std::string message,
                     Notify result) noexcept {
        if (!endpoint->transfer(descriptor, link))
            return result(UV_EPIPE);
        endpoint->request<sidecar::Links>(
            transfer::move(message), 5000,
            transport::ResponsePort{ff_static::bind_once(
                [](Notify result, transport::Response response) noexcept {
                    auto* rc = std::get_if<sidecar::Receipt>(&response);
                    result(rc && rc->accepted ? 0 : UV_EPROTO);
                },
                transfer::move(result))});
    }

  public:
    void pair(Grant key, Endpoint client, Endpoint server, Notify result, bool fresh) noexcept {
        if (!client->active() || !server->active())
            return result(UV_ECANCELED);
        auto prev = links_.find(key.lookup());
        if (prev != links_.end() && ((fresh && prev->second.waiters.empty()) ||
                                     prev->second.consumer != client->attachment() ||
                                     prev->second.provider != server->attachment())) {
            settle(key.lookup(), prev->second.id, UV_ECANCELED);
            return pair(transfer::move(key), client, server, transfer::move(result), false);
        }
        auto [entry, created] = links_.try_emplace(key.key());
        auto* current = &entry->second;
        if (!created && current->waiters.empty())
            return result(0);
        if (current->waiters.size() >= 28)
            return result(UV_EBUSY);
        current->waiters.push_back(transfer::move(result));
        if (!created)
            return;
        current->id = owner_->issue();
        auto link = current->id;
        if (!link)
            return settle(key.lookup(), link, UV_EOVERFLOW);
        current->consumer = client->attachment();
        current->client.emplace(client);
        current->server.emplace(server);
        current->provider = server->attachment();
        auto pair = transport::open_pair();
        if (auto* rc = std::get_if<int>(&pair))
            return settle(key.lookup(), link, *rc);
        auto link_pair = std::get<transport::Pair>(transfer::move(pair));
        current->channel.host.reset(link_pair.host.take());
        current->channel.child.reset(link_pair.child.take());
        auto description = describe(key, link, client, server).dump();
        auto copy = description;
        send(server, link, *current->channel.child, transfer::move(copy),
             Notify{ff_static::bind_once(
                 [self = commands_.port(), link](Grant grant, std::string description, int rc) {
                     self->call<&Connections::linked>(transfer::move(grant), link,
                                                      transfer::move(description), rc);
                 },
                 transfer::move(key), transfer::move(description))});
    }

  private:
    static Json describe(Grant key, Id link, Endpoint client, Endpoint server) {
        return {{"service", key.service},
                {"consumer", client->identity()},
                {"provider", server->identity()},
                {"id", link},
                {"consumer_generation", client->attachment()},
                {"provider_generation", server->attachment()}};
    }
    void linked(Grant key, Id link, std::string description, int rc) noexcept {
        auto item = links_.find(key.lookup());
        if (item == links_.end() || item->second.id != link)
            return;
        auto client = *item->second.client;
        item->second.client.reset();
        auto server = *item->second.server;
        item->second.server.reset();
        if (rc || !server->active() || !client->active() ||
            item->second.consumer != client->attachment() ||
            item->second.provider != server->attachment())
            return settle(key.lookup(), link, rc ? rc : UV_ECANCELED);
        send(client, link, *item->second.channel.host, transfer::move(description),
             Notify{[self = commands_.port(), key, link](int code) {
                 self->call<&Connections::settle>(key.lookup(), link, code);
             }});
    }

  public:
    explicit Connections(Loop owner) : owner_(transfer::move(owner)) {}
    void revoke(std::string_view plugin) noexcept {
        std::vector<std::pair<Grant::Key, Id>> withdrawn;
        for (auto it = links_.cbegin(); it != links_.cend(); ++it)
            if (mentions(&it->first, plugin))
                withdrawn.emplace_back(it->first, it->second.id);
        for (auto it = withdrawn.cbegin(); it != withdrawn.cend(); ++it)
            settle(Grant::Lookup(it->first), it->second, UV_ECANCELED);
    }
    void clear() noexcept {
        while (!links_.empty()) {
            auto key = links_.begin()->first;
            settle(Grant::Lookup(key), links_.begin()->second.id, UV_ECANCELED);
        }
    }
    // The capability is revocable. Only an unfinished handoff pins both peers.
    bool pairing(std::string_view id) const noexcept {
        for (auto e = links_.cbegin(); e != links_.cend(); ++e)
            if (!e->second.waiters.empty() && mentions(&e->first, id))
                return true;
        return false;
    }
    void prepare(std::string consumer, std::vector<Grant> const* grants, Members const* members,
                 Services const* sessions, Notify done) noexcept {
        Targets needed;
        for (auto key = grants->cbegin(); key != grants->cend(); ++key)
            if (key->consumer == consumer && members->contains(key->provider))
                needed.emplace_back(*key, sessions->find(key->provider)->second->port());
        if (needed.empty())
            return done(0);
        next(sessions->find(consumer)->second->port(), transfer::move(needed),
             transfer::move(done));
    }

  private:
    using Targets = std::vector<std::pair<Grant, Endpoint>>;
    void next(Endpoint client, Targets todo, Notify done) noexcept {
        if (todo.empty())
            return done(0);
        auto key = std::exchange(todo.back().first, {});
        auto server = todo.back().second;
        todo.pop_back();
        server->activate(Notify{ff_static::bind_once(
            [self = commands_.port(), client, server](Grant key, Targets todo, Notify done,
                                                      int rc) {
                if (rc)
                    return done(rc);
                Notify resume{ff_static::bind_once(
                    [self, client](Targets rest, Notify finish, int error) {
                        if (error)
                            return finish(error);
                        self->call<&Connections::next>(client, transfer::move(rest), finish.take());
                    },
                    transfer::move(todo), done.take())};
                self->call<&Connections::pair>(transfer::move(key), client, server, resume.take(),
                                               false);
            },
            transfer::move(key), transfer::move(todo), done.take())});
    }
};
}
