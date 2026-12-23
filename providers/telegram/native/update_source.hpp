#pragma once
#include "relay_source.hpp"
#include <lease/lease.hpp>
namespace tg {
// All commands are synchronous non-escaping calls on the multi owner.
struct OpenUpdates {
    uint64_t bot;
};
using Receiver = lease::access::exclusive_access<Mount>;
struct Subscribe {
    Receiver receiver;
};
struct Ack {
    Receiver receiver;
    bool control_flushed;
};
struct Fence {
    Receiver receiver;
    bool pause;
};
struct Close {
    Receiver receiver;
};
}
#define PORTAL_IMPORT_DEF "update_source.def"
#include <portal/portal.h>
namespace tg {
struct UpdateSource {
    struct Backend {
        virtual ~Backend() = default;
        virtual bool apply(OpenUpdates) = 0;
        virtual bool apply(Subscribe) = 0;
        virtual bool apply(Ack) = 0;
        virtual bool apply(Fence) = 0;
        virtual bool apply(Close) = 0;
        virtual bool busy() const {
            return false;
        }
        virtual bool writing() const {
            return false;
        }
        virtual bool ready(const Mount& m) const = 0;
        virtual bool owns(const Mount&, CURL*) const = 0;
        virtual bool done(Mount&, CURL*, CURLcode) = 0;
        virtual bool flushing(const Mount& m) const = 0;
    };
    using backend_t = UpdateSource;
    std::unique_ptr<Backend> target;
    template <class Contract, class Operation>
    static bool invoke_contract(UpdateSource& ctx, portal::no_receiver_t, Operation op) {
        static_assert(std::is_same_v<typename Contract::signature_t, bool(Operation)>);
        return ctx.target->apply(std::move(op));
    }
};
struct Polling final : UpdateSource::Backend {
    Http& io;
    explicit Polling(Http& i) : io(i) {}
    bool apply(OpenUpdates) override {
        return true;
    }
    bool apply(Subscribe op) override {
        return op.receiver.write([this](Mount& m) {
            if (m.poll.paused() || m.routes.size() >= 128 || !m.poll.ready(Clock::now()))
                return true;
            return m.poll.fetch() &&
                   m.incoming.start(
                       io, m.url + "getUpdates",
                       {{"offset", m.poll.offset()},
                        {"timeout", 30},
                        {"limit", 1},
                        {"allowed_updates", Json::array({"message", "callback_query"})}},
                       45);
        });
    }
    bool apply(Ack a) override {
        return a.receiver->poll.enqueued();
    }
    bool apply(Fence f) override {
        if (!f.receiver->poll.pause(f.pause))
            return false;
        if (f.pause)
            f.receiver->incoming.cancel();
        return true;
    }
    bool apply(Close c) override {
        return c.receiver.write([this](Mount& m) {
            m.incoming.cancel();
            return m.poll.stop() &&
                   (!flushing(m) ||
                    m.incoming.start(io, m.url + "getUpdates",
                                     {{"offset", m.poll.offset()}, {"timeout", 0}, {"limit", 1}},
                                     1));
        });
    }
    bool flushing(const Mount& m) const override {
        return m.poll.needs_confirmation();
    }
    bool ready(const Mount& m) const override {
        return !m.incoming.active();
    }
    bool owns(const Mount& m, CURL* h) const override {
        return m.incoming.owns(h);
    }
    bool done(Mount& m, CURL*, CURLcode code) override {
        return m.pull(m.incoming.result(code));
    }
};
struct Push final : UpdateSource::Backend {
    RelaySource s;
    bool apply(OpenUpdates op) override {
        return s.bot == std::to_string(op.bot);
    }
    bool apply(Subscribe op) override {
        return op.receiver.write([this](Mount& m) { return s.pump(m); });
    }
    bool busy() const override {
        return s.busy();
    }
    bool writing() const override {
        return s.committing();
    }
    bool apply(Ack a) override {
        return !a.control_flushed || s.commit();
    }
    bool apply(Fence f) override {
        if (!f.receiver->poll.pause(f.pause))
            return false;
        if (f.pause)
            s.disconnect();
        return true;
    }
    bool apply(Close c) override {
        return c.receiver.write([this](Mount& m) {
            if (s.post)
                fprintf(stderr, "relay ACK pending; resume from local receipt\n");
            return m.poll.stop() &&
                   (!m.poll.needs_confirmation() || m.poll.finish(!s.post && s.stream));
        });
    }
    bool flushing(const Mount&) const override {
        return false;
    }
    bool ready(const Mount&) const override {
        return s.ready();
    }
    bool owns(const Mount&, CURL* h) const override {
        return s.stream == h || s.post == h;
    }
    bool done(Mount&, CURL* h, CURLcode c) override {
        return s.done(h, c);
    }
};
inline bool bind(UpdateSource& port, Http& io, Mount& m) {
    auto push = std::make_unique<Push>();
    if (!push->s.configure(io, m.endpoint))
        return false;
    if (push->s.enabled())
        port.target = std::move(push);
    else
        port.target = std::make_unique<Polling>(io);
    return true;
}
}
