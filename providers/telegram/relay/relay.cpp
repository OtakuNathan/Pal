#include <set>
#include "stream_owner.hpp"
#include <event2/buffer.h>
#include <event2/http.h>
#include <event2/event.h>
#include <event2/bufferevent.h>
#include <sqlite3.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <map>
#include <csignal>
#include <sys/stat.h>
#include <sys/random.h>
#include <unistd.h>
using Json = nlohmann::json;
using Req = evhttp_request;
using E = tg::Stream::Event;
using S = tg::Stream::State;
using namespace std;
static string field(const Json& v, const char* k) {
    if (!v.is_object() || !v.contains(k) || !v[k].is_string())
        return {};
    return v[k].get<string>();
}
static bool valid(const string& v, size_t lo = 1) {
    return v.size() >= lo && v.size() <= 128 &&
           v.find_first_not_of(
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == string::npos;
}
static bool auth(Req* r, const char* name, const string& expected) {
    auto h = evhttp_find_header(evhttp_request_get_input_headers(r), name);
    if (!h || strlen(h) != expected.size())
        return false;
    unsigned diff = 0;
    for (size_t i = 0; i < expected.size(); ++i)
        diff |= unsigned(h[i] ^ expected[i]);
    return !diff;
}
struct Statement {
    sqlite3_stmt* q{};
    Statement(sqlite3* d, const char* sql) {
        if (sqlite3_prepare_v2(d, sql, -1, &q, nullptr) != SQLITE_OK)
            fprintf(stderr, "relay statement unavailable\n");
    }
    Statement(const Statement&) = delete;
    ~Statement() {
        sqlite3_finalize(q);
    }
    bool bind(int i, const string& v) {
        return q && sqlite3_bind_text(q, i, v.data(), int(v.size()), SQLITE_TRANSIENT) == SQLITE_OK;
    }
    int step() {
        return q ? sqlite3_step(q) : SQLITE_ERROR;
    }
    string value(int i) {
        auto p = sqlite3_column_text(q, i);
        return p ? string(reinterpret_cast<const char*>(p), sqlite3_column_bytes(q, i)) : string{};
    }
};
static void reply(Req* r, int code) {
    evhttp_send_reply(r, code, nullptr, nullptr);
}
struct Tenant {
    sqlite3* db{};
    string bot, secret, consumer, nonce, seq;
    tg::Stream phase;
    Req* stream{};
    bool sql(const char* cmd) {
        return sqlite3_exec(db, cmd, nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    bool open(string id, const Json& config) {
        bot = field(config, "bot");
        secret = field(config, "secret");
        consumer = field(config, "consumer");
        if (!valid(id) || !valid(bot) || !valid(secret, 32) || !valid(consumer, 32) ||
            secret == consumer)
            return false;
        consumer = "Bearer " + consumer;
        if (sqlite3_open_v2((id + ".db").c_str(), &db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                            nullptr) != SQLITE_OK)
            return false;
        if (!sql(
                "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA secure_delete=ON; PRAGMA wal_autocheckpoint=256;"
                "CREATE TABLE IF NOT EXISTS identity(k INTEGER PRIMARY KEY,bot TEXT);"
                "CREATE TABLE IF NOT EXISTS q(seq INTEGER PRIMARY KEY AUTOINCREMENT,uid INTEGER UNIQUE,body TEXT,done INTEGER,held INTEGER DEFAULT 0);"
                "CREATE INDEX IF NOT EXISTS active ON q(seq) WHERE done IS NULL; CREATE INDEX IF NOT EXISTS expiry ON q(done);"))
            return false;
        Statement add(db, "INSERT OR IGNORE INTO identity VALUES(1,?)"),
            check(db, "SELECT bot FROM identity WHERE k=1");
        return add.bind(1, bot) && add.step() == SQLITE_DONE && check.step() == SQLITE_ROW &&
               check.value(0) == bot;
    }
    ~Tenant() {
        sqlite3_close(db);
    }
    void drop() {
        if (!stream)
            return;
        stream = nullptr;
        nonce.clear();
        seq.clear();
        if (!phase.dispatch<E::Disconnect>())
            fprintf(stderr, "disconnect rejected\n");
    }
    void end() {
        if (!stream)
            return;
        auto r = stream;
        evhttp_connection_set_closecb(evhttp_request_get_connection(r), nullptr, nullptr);
        drop();
        evhttp_send_reply_end(r);
    }
    void chunk(string data) {
        auto b = evbuffer_new();
        if (!b || evbuffer_add(b, data.data(), data.size()) != 0) {
            if (b)
                evbuffer_free(b);
            end();
            return;
        }
        evhttp_send_reply_chunk(stream, b);
        evbuffer_free(b);
    }
    void pump() {
        if (phase.state() != S::Streaming)
            return;
        Statement get(db,
                      "SELECT seq,body FROM q WHERE done IS NULL AND held=0 ORDER BY seq LIMIT 1");
        int rc = get.step();
        if (rc == SQLITE_DONE)
            return;
        unsigned char rnd[16];
        if (rc != SQLITE_ROW || getrandom(rnd, sizeof rnd, 0) != sizeof rnd ||
            !phase.dispatch<E::Offer>()) {
            end();
            return;
        }
        seq = get.value(0);
        nonce.clear();
        for (auto c : rnd) {
            const char* h = "0123456789abcdef";
            nonce += h[c >> 4];
            nonce += h[c & 15];
        }
        chunk("id: " + seq + "\nevent: update\ndata: {\"bot\":\"" + bot + "\",\"seq\":\"" + seq +
              "\",\"receipt\":\"" + nonce + "\",\"update\":" + get.value(1) + "}\n\n");
    }
    int enqueue(Json j) {
        if (!j.is_object() || !j["update_id"].is_number_unsigned())
            return 400;
        auto uid = j["update_id"].get<uint64_t>();
        if (!uid || uid > INT64_MAX)
            return 400;
        if (!sql("DELETE FROM q WHERE done<unixepoch()-172800"))
            return 503;
        auto key = to_string(uid);
        Statement prev(db, "SELECT 1 FROM q WHERE uid=?");
        if (!prev.bind(1, key))
            return 503;
        int rc = prev.step();
        if (rc == SQLITE_ROW)
            return 204;
        if (rc != SQLITE_DONE)
            return 503;
        auto body = j.dump();
        Statement put(
            db,
            "INSERT INTO q(uid,body) SELECT ?,? WHERE (SELECT count(*) FROM q WHERE done IS NULL)<4096 AND (SELECT coalesce(sum(length(cast(body as blob))),0) FROM q WHERE done IS NULL)+? <=67108864");
        if (!put.bind(1, key) || !put.bind(2, body) ||
            sqlite3_bind_int(put.q, 3, int(body.size())) || put.step() != SQLITE_DONE ||
            !sqlite3_changes(db))
            return 503;
        return 204;
    }
    void handle(Req* r, string op) {
        auto method = evhttp_request_get_command(r);
        bool hook = op == "webhook";
        if (!auth(r, hook ? "X-Telegram-Bot-Api-Secret-Token" : "Authorization",
                  hook ? secret : consumer))
            return reply(r, 403);
        if (op == "events" && method == EVHTTP_REQ_GET) {
            if (stream || !phase.dispatch<E::Connect>())
                return reply(r, 409);
            stream = r;
            evhttp_connection_set_closecb(
                evhttp_request_get_connection(r),
                [](auto*, void* p) {
                    auto t = static_cast<Tenant*>(p);
                    auto request = t->stream;
                    t->drop();
                    if (!evhttp_request_get_connection(request))
                        evhttp_request_free(request);
                },
                this);
            auto hdr = evhttp_request_get_output_headers(r);
            evhttp_add_header(hdr, "Content-Type", "text/event-stream");
            evhttp_add_header(hdr, "Cache-Control", "no-store");
            evhttp_send_reply_start(r, 200, "OK");
            chunk(": connected\n\n");
            pump();
            return;
        }
        if (method != EVHTTP_REQ_POST || (!hook && op != "ack"))
            return reply(r, 404);
        auto b = evhttp_request_get_input_buffer(r);
        auto n = evbuffer_get_length(b);
        auto p = evbuffer_pullup(b, -1);
        if (!p || !n)
            return reply(r, 400);
        auto j = Json::parse(p, p + n, nullptr, false);
        if (hook) {
            auto code = enqueue(std::move(j));
            reply(r, code);
            if (code == 204)
                pump();
            else
                fprintf(stderr, "webhook refused code=%d\n", code);
            return;
        }
        if (!stream || phase.state() != S::Pending || field(j, "receipt") != nonce ||
            field(j, "seq") != seq)
            return reply(r, 409);
        auto result = field(j, "result");
        if (result != "hold" && result != "accepted")
            return reply(r, 400);
        Statement update(
            db, result == "hold"
                    ? "UPDATE q SET held=1 WHERE seq=? AND done IS NULL"
                    : "UPDATE q SET done=unixepoch(),body=NULL WHERE seq=? AND done IS NULL");
        if (!update.bind(1, seq) || update.step() != SQLITE_DONE || !sqlite3_changes(db) ||
            !phase.dispatch<E::Ack>())
            return reply(r, 503);
        if (result == "hold")
            fprintf(stderr, "ambiguous delivery quarantined seq=%s\n", seq.c_str());
        nonce.clear();
        seq.clear();
        reply(r, 204);
        pump();
    }
};
using Tenants = map<string, Tenant>;
int main(int argc, char** argv) {
    if (argc != 4)
        return 2;
    umask(0077);
    signal(SIGPIPE, SIG_IGN);
    ifstream file(argv[1]);
    if (!file)
        return 2;
    auto config = Json::parse(file, nullptr, false);
    if (!config.is_object() || config.empty())
        return 2;
    Tenants tenants;
    set<string> keys;
    for (auto& [id, row] : config.items()) {
        auto& t = tenants[id];
        if (!t.open(id, row) || !keys.insert(t.secret).second ||
            !keys.insert(t.consumer.substr(7)).second || !keys.insert("bot:" + t.bot).second)
            return 3;
    }
    auto base = event_base_new();
    if (!base)
        return 4;
    auto server = evhttp_new(base);
    if (!server)
        return 4;
    evhttp_set_max_body_size(server, 1024 * 1024);
    evhttp_set_max_headers_size(server, 16384);
    evhttp_set_timeout(server, 90);
    evhttp_set_gencb(
        server,
        [](Req* r, void* p) {
            string_view path = evhttp_request_get_uri(r);
            if (!path.starts_with("/telegram-relay/v1/"))
                return reply(r, 404);
            path.remove_prefix(strlen("/telegram-relay/v1/"));
            auto pos = path.find('/');
            auto& all = *static_cast<Tenants*>(p);
            auto it = all.find(string(path.substr(0, pos)));
            if (pos == path.npos || it == all.end())
                return reply(r, 404);
            it->second.handle(r, string(path.substr(pos + 1)));
        },
        &tenants);
    if (evhttp_bind_socket(server, argv[2], atoi(argv[3])))
        return 5;
    auto timer = event_new(
        base, -1, EV_PERSIST,
        [](auto, auto, void* p) {
            for (auto& [id, t] : *static_cast<Tenants*>(p))
                if (t.stream) {
                    auto bev =
                        evhttp_connection_get_bufferevent(evhttp_request_get_connection(t.stream));
                    if (evbuffer_get_length(bufferevent_get_output(bev)) > 2097152)
                        t.end();
                    else
                        t.chunk(": ping\n\n");
                }
        },
        &tenants);
    timeval interval{25, 0};
    event_add(timer, &interval);
    auto stop = [](auto, auto, void* p) { event_base_loopbreak(static_cast<event_base*>(p)); };
    auto term = evsignal_new(base, SIGTERM, stop, base);
    event_add(term, nullptr);
    int code = event_base_dispatch(base);
    for (auto& [id, t] : tenants) {
        t.end();
        t.phase.dispatch<E::Stop>();
    }
    event_free(term);
    event_free(timer);
    evhttp_free(server);
    event_base_free(base);
    return code < 0;
}
