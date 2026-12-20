#pragma once
#include "sidecar_session.hpp"
#include <tuple>

namespace pal::native_v1::bootstrap::sidecar_host {
struct Grant {
    std::string consumer, provider, service;
    auto operator<=>(Grant const&) const = default;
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
                std::fprintf(stderr, "peer shutdown failed (%d)\n", errno);
        }
    };
    Loop owner_;
    mutable std::map<Grant, Circuit> links_;
    lease::access::shared_access<Connections const> self_ =
        lease::access::make_ro(std::as_const(*this));
    using View = decltype(self_);
    void settle(Grant const& key, Id link, int rc) const noexcept {
        auto it = links_.find(key);
        if (it == links_.end() || it->second.id != link)
            return;
        auto ready = std::exchange(it->second.waiters, {});
        if (rc)
            links_.erase(it);
        else
            it->second.channel.child.reset();
        for (auto& cb : ready)
            cb(rc);
    }
    static void send(Endpoint endpoint, Id link, int descriptor, Json message,
                     Notify result) noexcept {
        if (!endpoint->transfer(descriptor, link))
            return result(UV_EPIPE);
        endpoint->request<sidecar::Links>(
            message.dump(), 5000,
            [result = std::move(result)](transport::Response response) mutable {
                auto* rc = std::get_if<sidecar::Receipt>(&response);
                result(rc && rc->accepted ? 0 : UV_EPROTO);
            });
    }

  public:
    void pair(Grant key, Endpoint client, Endpoint server, Notify result,
              bool fresh = false) const noexcept {
        if (!client->active() || !server->active())
            return result(UV_ECANCELED);
        auto prev = links_.find(key);
        if (prev != links_.end() && ((fresh && prev->second.waiters.empty()) ||
                                     prev->second.consumer != client->attachment() ||
                                     prev->second.provider != server->attachment())) {
            settle(key, prev->second.id, UV_ECANCELED);
            return pair(std::move(key), client, server, std::move(result));
        }
        auto [entry, created] = links_.try_emplace(key);
        auto& current = entry->second;
        if (!created && current.waiters.empty())
            return result(0);
        if (current.waiters.size() >= 28)
            return result(UV_EBUSY);
        current.waiters.push_back(std::move(result));
        if (!created)
            return;
        auto link = current.id = owner_->issue();
        if (!link)
            return settle(key, link, UV_EOVERFLOW);
        current.consumer = client->attachment();
        current.client.emplace(client);
        current.server.emplace(server);
        current.provider = server->attachment();
        auto pair = transport::open_pair();
        if (auto* rc = std::get_if<int>(&pair))
            return settle(key, link, *rc);
        current.channel = std::get<transport::Pair>(std::move(pair));
        Json description = {{"service", key.service},
                            {"consumer", client->identity()},
                            {"provider", server->identity()},
                            {"id", link},
                            {"consumer_generation", current.consumer},
                            {"provider_generation", current.provider}};
        send(server, link, *current.channel.child, description,
             [self = self_, key, link, body = description](int rc) mutable {
                 auto item = self->links_.find(key);
                 if (item == self->links_.end() || item->second.id != link)
                     return;
                 auto client = std::move(*item->second.client);
                 item->second.client.reset();
                 auto server = std::move(*item->second.server);
                 item->second.server.reset();
                 if (rc || !server->active() || !client->active() ||
                     item->second.consumer != client->attachment() ||
                     item->second.provider != server->attachment())
                     return self->settle(key, link, rc ? rc : UV_ECANCELED);
                 send(client, link, *item->second.channel.host, std::move(body),
                      [self, key, link](int code) { self->settle(key, link, code); });
             });
    }

  public:
    explicit Connections(Loop owner) : owner_(std::move(owner)) {}
    void revoke(std::string const& plugin) const noexcept {
        std::vector<std::pair<Grant, Id>> withdrawn;
        for (auto const& [grant, link] : links_)
            if (grant.consumer == plugin || grant.provider == plugin)
                withdrawn.emplace_back(grant, link.id);
        for (auto const& [grant, id] : withdrawn)
            settle(grant, id, UV_ECANCELED);
    }
    void clear() const noexcept {
        while (!links_.empty()) {
            auto key = links_.begin()->first;
            settle(key, links_.begin()->second.id, UV_ECANCELED);
        }
    }
    // The capability is revocable. Only an unfinished handoff pins both peers.
    bool pairing(std::string const& id) const noexcept {
        return std::ranges::any_of(links_, [&](auto const& e) {
            return !e.second.waiters.empty() && (e.first.provider == id || e.first.consumer == id);
        });
    }
    void prepare(std::string const& consumer, std::vector<Grant> const& grants,
                 Members const& members, Services const& sessions, Notify done) const noexcept {
        using Targets = std::vector<std::pair<Grant, Endpoint>>;
        Targets needed;
        for (auto const& key : grants)
            if (key.consumer == consumer && members.contains(key.provider))
                needed.emplace_back(key, sessions.find(key.provider)->second->port());
        if (needed.empty())
            return done(0);
        next(sessions.find(consumer)->second->port(), std::move(needed), std::move(done));
    }

  private:
    using Targets = std::vector<std::pair<Grant, Endpoint>>;
    void next(Endpoint client, Targets todo, Notify done) const noexcept {
        if (todo.empty())
            return done(0);
        auto [key, server] = std::move(todo.back());
        todo.pop_back();
        server->activate([self = self_, client, server, key = std::move(key),
                          todo = std::move(todo), done = std::move(done)](int rc) mutable {
            if (rc)
                return done(rc);
            self->pair(
                std::move(key), client, server,
                [self, client, todo = std::move(todo), done = std::move(done)](int error) mutable {
                    if (error)
                        return done(error);
                    self->next(client, std::move(todo), std::move(done));
                });
        });
    }
};
}
