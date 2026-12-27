#pragma once
#include "stream_owner.hpp"
#include "journal.hpp"
#include "../../../src/transport/sse.hpp"
#include <sys/stat.h>
#include <fstream>
namespace tg {
struct RelaySource {
    using Parser = pal::native_v1::http::detail::SseParser;
    using E = Stream::Event;
    Stream phase;
    Http* io{};
    CURL *stream{}, *post{};
    curl_slist* headers{};
    std::optional<Parser> parser;
    std::string url, bot, file, body, key, last, result;
    Json next;
    Clock::time_point due{}, activity{};
    unsigned retries{};
    uint64_t counter{};
    bool enabled() const {
        return !url.empty();
    }
    bool ready() const {
        return next.is_object() && !post && key.empty();
    }
    bool configure(Http& owner, const std::string& endpoint) {
        auto dir = getenv("PAL_PLUGIN_STATE");
        if (!dir)
            return true;
        auto path = std::string(dir) + "/update-source.json";
        struct stat st{};
        if (lstat(path.c_str(), &st))
            return errno == ENOENT;
        if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077) ||
            st.st_size > 16384)
            return false;
        std::ifstream in(path);
        if (!in)
            return false;
        auto c = Json::parse(in, nullptr, false);
        if (text(c, "mode") == "long_polling")
            return true;
        if (text(c, "mode") != "webhook_relay" || text(c, "endpoint") != endpoint)
            return false;
        auto origin = text(c, "origin"), id = text(c, "id"), token = text(c, "consumer");
        bot = text(c, "bot");
        auto valid = [](const std::string& s) {
            return !s.empty() && s.size() <= 128 &&
                   s.find_first_not_of(
                       "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                       s.npos;
        };
        if (!valid(id) || !valid(token) || token.size() < 32 || !positive(bot))
            return false;
#ifdef TG_LOOPBACK
        if (!origin.starts_with("http://127.0.0.1:") || origin.size() <= 17 ||
            origin.find_first_not_of("0123456789", 17) != origin.npos)
            return false;
#else
        if (!origin.starts_with("https://") || origin.size() <= 8 ||
            origin.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:", 8) !=
                origin.npos)
            return false;
#endif
        url = origin + "/telegram-relay/v1/" + id + "/";
        file = std::string(dir) + "/receipt-" + bot;
        if (!lstat(file.c_str(), &st)) {
            if (!S_ISREG(st.st_mode) || st.st_size > 256)
                return false;
            std::ifstream previous(file);
            if (!(previous >> last >> result) || (result != "hold" && result != "accepted"))
                return false;
        } else if (errno != ENOENT)
            return false;
        headers = curl_slist_append(nullptr, ("Authorization: Bearer " + token).c_str());
        if (!headers)
            return false;
        auto h = curl_slist_append(headers, "Content-Type: application/json");
        if (!h)
            return false;
        headers = h;
        io = &owner;
        writer = std::make_unique<ReceiptWriter>();
        return writer->start(io->multi.get());
    }
    Journal journal;
    std::unique_ptr<ReceiptWriter> writer;
    Json staged;
    using J = Journal::Event;
    using State = Journal::State;
    bool busy() const {
        return journal.state() != State::Idle;
    }
    bool committing() const {
        return journal.state() == State::Committing;
    }
    bool commit() {
        if (committing())
            return true;
        return journal.dispatch<J::Commit>() && writer->submit(file, key + " accepted\n");
    }
    void cancel(CURL*& h) {
        if (h) {
            curl_multi_remove_handle(io->multi.get(), h);
            curl_easy_cleanup(h);
            h = nullptr;
        }
    }
    void disconnect() {
        cancel(post);
        cancel(stream);
        next = nullptr;
        parser.reset();
        if (phase.state() != Stream::State::Offline && !phase.dispatch<E::Disconnect>())
            fprintf(stderr, "relay disconnect rejected\n");
    }
    ~RelaySource() {
        writer.reset();
        journal.dispatch<J::Stop>();
        disconnect();
        phase.dispatch<E::Stop>();
        curl_slist_free_all(headers);
    }
    static size_t write_data(char* p, size_t n, size_t m, void* ctx) {
        auto& s = *static_cast<RelaySource*>(ctx);
        s.activity = Clock::now();
        long status{};
        char* type{};
        curl_easy_getinfo(s.stream, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(s.stream, CURLINFO_CONTENT_TYPE, &type);
        if (status != 200 || !type || std::string_view(type) != "text/event-stream")
            return 0;
        for (size_t i = 0; i < n * m; ++i) {
            auto r = s.parser->push(p[i]);
            if (r.code != pal::native_v1::http::detail::SseCode::ok)
                return 0;
            if (!r.event)
                continue;
            auto j = parse(r.event->data);
            if (!s.next.is_null() || r.event->event != "update" || text(j, "bot") != s.bot ||
                !positive(r.event->id) || text(j, "seq") != r.event->id ||
                text(j, "receipt").size() != 32 || !j["update"].is_object() ||
                !number(j["update"]["update_id"]))
                return 0;
            s.next = std::move(j);
        }
        return n * m;
    }
    static size_t discard(char*, size_t n, size_t m, void*) {
        return n * m;
    }
    bool start(bool ack) {
        auto& h = ack ? post : stream;
        h = curl_easy_init();
        if (!h)
            return false;
        return !curl_easy_setopt(h, CURLOPT_URL, (url + (ack ? "ack" : "events")).c_str()) &&
               !curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers) &&
               !curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L) &&
               !curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L) &&
               !curl_easy_setopt(h, CURLOPT_TIMEOUT, ack ? 10L : 0L) &&
               (!ack || !curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.c_str())) &&
               !curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, ack ? discard : write_data) &&
               !curl_easy_setopt(h, CURLOPT_WRITEDATA, this) &&
               curl_multi_add_handle(io->multi.get(), h) == CURLM_OK;
    }
    void failed() {
        disconnect();
        auto delay = std::min(30u, 1u << std::min(5u, retries++));
        due = Clock::now() + std::chrono::milliseconds(
                                 delay * 900 + Clock::now().time_since_epoch().count() % 100);
        fprintf(stderr, "telegram relay disconnected retry=%u\n", delay);
    }
    bool done(CURL* h, CURLcode code) {
        long status{};
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
        if (h == post && code == CURLE_OK && status == 204) {
            cancel(post);
            retries = 0;
            return phase.dispatch<E::Ack>();
        }
        fprintf(stderr, "relay %s curl=%d http=%ld\n", h == post ? "ACK" : "SSE", int(code),
                status);
        failed();
        return true;
    }
    bool ack() {
        key.clear();
        if (!stream)
            return true;
        auto receipt = parse(body);
        receipt["result"] = result;
        body = receipt.dump();
        if (!start(true))
            failed();
        return true;
    }
    bool pump(Mount& m) {
        auto now = Clock::now();
        if (m.poll.paused())
            return true;
        if (stream && now - activity > std::chrono::seconds(75))
            failed();
        if (busy()) {
            auto ok = writer->take();
            if (!ok)
                return true;
            if (!*ok) {
                fprintf(stderr, "telegram local journal write failed\n");
                return false;
            }
            last = key;
            if (committing()) {
                result = "accepted";
                return journal.dispatch<J::Committed>() && m.poll.enqueued() && ack();
            }
            result = "hold";
            return journal.dispatch<J::Prepared>() && m.poll.received(++counter) &&
                   m.ingress(std::move(staged));
        }
        if (!stream && now >= due) {
            parser.emplace(2 * 1024 * 1024);
            activity = now;
            if (!phase.dispatch<E::Connect>())
                return false;
            if (!start(false))
                failed();
        }
        if (!ready() || m.routes.size() >= 128 || !m.poll.ready(now))
            return true;
        if (!phase.dispatch<E::Offer>())
            return false;
        auto j = std::exchange(next, Json(nullptr));
        key = text(j, "seq") + "-" + std::to_string(number(j["update"]["update_id"]));
        body = Json{{"seq", j["seq"]}, {"receipt", j["receipt"]}}.dump();
        if (last == key) {
            if (result == "hold")
                fprintf(stderr, "relay prior delivery uncertain; quarantining\n");
            return ack();
        }
        staged = std::move(j["update"]);
        return m.poll.fetch() && journal.dispatch<J::Prepare>() &&
               writer->submit(file, key + " hold\n");
    }
};
}
