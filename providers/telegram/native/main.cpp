#include "mount.hpp"
#include "update_source.hpp"
namespace tg {
class Server {
    Http io;
    Control control;
    UpdateSource source;
    std::unique_ptr<Mount> mount;
    std::unique_ptr<Artifact> peer;
    uint64_t demand{}, waiting{};
    Clock::time_point deadline{};
    bool unavailable() {
        waiting = 0;
        peer.reset();
        if (!mount)
            return false;
        if (mount->poll.settling()) {
            std::fprintf(stderr, "telegram Artifact settlement unconfirmed; no replay\n");
            mount->media = Media{};
            return mount->poll.settle(false);
        }
        return mount->refuse_media();
    }
    bool submit_file() {
        auto& media = mount->media;
        auto header = Json::array({"receive", media.filename, media.mime}).dump();
        deadline = Clock::now() + std::chrono::seconds(15);
        if (!peer || header.size() > 4096 || !peer->send(header + "\n" + media.contents))
            return unavailable();
        std::string{}.swap(media.contents);
        return mount->poll.granted();
    }
    bool links(Json row) {
        if (!mount)
            return false;
        if (row.contains("demand")) {
            if (!waiting || number(row["demand"]) != waiting)
                return false;
            waiting = 0;
            return row["ready"] == true ? submit_file() : unavailable();
        }
        auto id = number(row["id"]);
        auto socket = receive_descriptor(id);
        if (!id || socket.fd < 0 || row["service"] != "artifact.ingest.v1" ||
            row["consumer"] != "telegram" || row["provider"] != "artifact" ||
            number(row["consumer_generation"]) != control.attachment ||
            (mount && (mount->poll.importing() || mount->poll.settling())))
            return false;
        peer = std::make_unique<Artifact>(std::move(socket), id);
        return true;
    }
    bool artifact_result(std::string body) {
        auto& m = *mount;
        if (m.poll.settling()) {
            if (body != "ok")
                return false;
            m.media = Media{};
            return m.poll.settle(true);
        }
        auto data = parse(body);
        if (!m.poll.importing() || !data.is_array() || data.size() != 4 || !data[0].is_string() ||
            !data[1].is_string() || !data[2].is_number_unsigned() ||
            number(data[2]) != m.media.size || !data[3].is_string())
            return false;
        for (unsigned i : {0, 1, 3})
            if (data[i].empty() || data[i].get_ref<const std::string&>().empty() ||
                data[i].get_ref<const std::string&>().size() > 4096)
                return false;
        m.media.receipt = data[3].get<std::string>();
        auto notice = "Attachment: " + data[1].get<std::string>() + " (" +
                      std::to_string(m.media.size) +
                      " bytes). Use inspect_artifact_info(artifact_id=" + data[0].dump() +
                      ") for local paths, then read_file for text.";
        if (!m.media.caption.empty())
            notice += "\n" + m.media.caption;
        m.media.envelope["input"][3] = notice;
        return m.emit(std::move(m.media.envelope)) && m.poll.imported();
    }
    Host host;
    using E = Host::Event;
    std::optional<api::Request> opening;
    std::optional<api::Request> closing;
    bool open(Json row) {
        auto id = number(row["link"]);
        if (!id)
            return false;
        auto stream = receive_descriptor(id), echo = receive_descriptor(id);
        if (stream.fd < 0 || echo.fd < 0 || mount)
            return false;
        auto& record = row["record"];
        if (!record.is_array() || record.size() != 16 || record[0] != row["endpoint"] ||
            record[1] != "telegram" || record[3] != true || !record[2].is_string() ||
            !record[11].is_string() || text(row, "ticket").empty() || text(row, "endpoint").empty())
            return false;
        auto binding = record[2].get<std::string>();
        if (binding.starts_with("chat:")) {
            auto id = std::string_view(binding).substr(5);
            if (!positive(id.starts_with("-") ? id.substr(1) : id))
                return false;
        } else if (capabilities("", binding)["flags"].size() != 10)
            return false;
        auto meta = parse(record[11].get<std::string>());
        auto token = text(meta, "bot_token"), base = text(meta, "base_url");
        if (token.empty() ||
            token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRST"
                                    "UVWXYZ0123456789-_:") != token.npos)
            return false;
        if (base.empty())
            base = "https://api.telegram.org";
#ifdef TG_LOOPBACK
        if (!base.starts_with("http://127.0.0.1:") || base.size() <= 17 ||
            base.find_first_not_of("0123456789", 17) != base.npos ||
            token != "offline-fixture-bot-token")
            return false;
#else
        if (base != "https://api.telegram.org")
            return false;
#endif
        mount = std::make_unique<Mount>(std::move(stream), std::move(echo));
        if (auto size = number(record[4]); size)
            mount->limit = std::min<uint64_t>(size, 4096);

        mount->link = id;
        mount->ticket = text(row, "ticket");
        mount->endpoint = text(row, "endpoint");
        mount->binding = std::move(binding);
        mount->file_url = base + "/file/bot" + token + "/";
        mount->url = base + "/bot" + token + "/";
        source.target.reset();
        if (!tg::bind(source, io, *mount) || !mount->menu(row["menu"]) ||
            !mount->incoming.start(io, mount->url + "getMe", Json::object(), 4) ||
            !host.dispatch<E::Open>()) {
            source.target.reset();
            mount.reset();
            return false;
        }
        return true;
    }
    bool idle() const {
        return !mount ||
               (!source.target->busy() && mount->approvals.empty() && mount->answers.empty() &&
                mount->cleanup.empty() && mount->sends.empty() && mount->routes.empty() &&
                mount->output.empty() && !mount->poll.offering() && !mount->poll.media() &&
                !mount->poll.artifact());
    }
    bool command(const api::Request& q) {
        auto reply = [&](bool ok, std::string data = {}) {
            return control.respond(q, ok, std::move(data));
        };
        if (q.method == api::Describe::id)
            return reply(true, description);
        if (q.method == api::ProbeIdle::id)
            return reply(true, !mount ? "true" : "false");
        if (q.method == api::Drain::id) {
            return reply(host.draining() || (!mount && host.dispatch<E::Drain>()));
        }
        if (q.method == api::Shutdown::id && host.draining()) {
            return reply(host.dispatch<E::Shutdown>());
        }
        if (host.draining())
            return reply(false);
        if (q.method == api::Cancel::id && mount) {
            auto found = std::find_if(
                mount->approvals.begin(), mount->approvals.end(),
                [&](const auto& item) { return std::to_string(item.first) == q.body; });
            if (found == mount->approvals.end())
                return reply(false);
            mount->settle(found->first, "cancelled");
            return reply(true);
        }
        auto row = parse(q.body);
        if (!row.is_object())
            return reply(false);
        if (q.method == api::Observation::id) {
            if (mount)
                mount->display.observe(std::move(row), mount->routes, mount->endpoint);
            return reply(true);
        }
        auto op = text(row, "op");
        if (q.method == api::Links::id)
            return reply(links(std::move(row)));
        if (q.method == api::Configure::id && op == "open") {
            if (!open(row))
                return reply(false);
            opening = api::Request{q.method, q.attachment, q.serial, {}};
            return true;
        }
        if (q.method == api::Configure::id && op == "release")
            return reply(!mount, "0");
        if (q.method == api::Menu::id && mount)
            return reply(mount->menu(row["menu"]), "0");
        if (!mount || mount->ticket != text(row, "ticket"))
            return reply(false);
        auto& m = *mount;
        if (q.method == api::Decision::id && op == "present")
            return m.present(q, std::move(row)) || reply(false);
        if (q.method == api::Deliver::id)
            return reply(m.deliver(std::move(row)), "0");
        if (q.method != api::Configure::id)
            return reply(false);
        if (op == "fence" && row["pause"].is_boolean()) {
            if (row["pause"] == true && !idle())
                return reply(true, "1");
            if (!portal::call_fence_updates(source,
                                            Fence{lease::access::make_rw(m), row["pause"] == true}))
                return reply(false);

            return reply(true, "0");
        }
        if (op != "close" || !idle())
            return reply(false);
        m.display.request.cancel();
        if (!portal::call_close_updates(source, Close{lease::access::make_rw(m)}) ||
            !host.dispatch<E::Close>())
            return reply(false);
        if (!source.target->flushing(m)) {

            source.target.reset();
            mount.reset();
            return reply(host.dispatch<E::Released>(), "0");
        }
        closing = q;
        return true;
    }
    bool schedule() {
        if (!mount || closing || opening)
            return true;
        auto& m = *mount;
        // Acknowledge local ingress once the Portal frame has drained. Never
        // hold the model response or polling offset for a Telegram reaction.
        if (m.marker && m.output.empty()) {
            if (m.display.markers.size() < 128)
                m.display.markers.push_back(std::move(*m.marker));
            else
                std::fprintf(stderr, "telegram receipt marker queue full\n");
            m.marker.reset();
        }
        m.cleanup.pump(io, m.url);
        if (!m.display.pump(io, m.url) || !m.decisions(control))
            return false;
        if (m.poll.acquiring() && !waiting) {
            if (peer)
                return submit_file();
            waiting = ++demand;
            deadline = Clock::now() + std::chrono::seconds(15);
            return control.acquire(waiting);
        }
        if (m.poll.publishing() && m.output.empty()) {
            if (!m.poll.published())
                return false;
            deadline = Clock::now() + std::chrono::seconds(15);
            if (!peer || !peer->send(Json::array({"accept", m.media.receipt}).dump()))
                return unavailable();
        }
        if ((waiting || m.poll.importing() || m.poll.settling()) && Clock::now() >= deadline)
            return unavailable();
        if (m.poll.media() && !m.file.active() && Clock::now() >= m.media.due) {
            bool started = m.poll.lookup()
                               ? m.file.start(io, m.url + "getFile", {{"file_id", m.media.id}}, 12)
                               : m.file.start(io, m.file_url + m.media.path, nullptr, 30);
            if (!started)
                return false;
        }
        if (m.poll.offering() && m.output.empty() &&
            !portal::call_ack_update(source, Ack{lease::access::make_rw(m),
                                                 control.output.empty() && m.answers.empty()}))
            return false;
        if (!portal::call_subscribe_updates(source, Subscribe{lease::access::make_rw(m)}))
            return false;
        if (m.sends.empty() || m.outgoing.active())
            return true;
        auto& part = m.sends.front();
        if (m.outgoing.start(io, m.url + part.method, part.payload, 30,
                             part.upload ? &*part.upload : nullptr))
            return true;
        if (!part.upload)
            return false;
        auto id = part.ticket;
        m.sends.pop_front();
        std::fprintf(stderr, "telegram attachment preparation failed; not sent\n");
        return m.emit({{"receipt", Json::array({id, 1, 0})}});
    }
    bool complete(CURL* handle, CURLcode code) {
        if (!mount)
            return false;
        auto& m = *mount;
        if (m.cleanup.request.owns(handle)) {
            m.cleanup.finish(code);
            return true;
        }
        if (m.display.request.owns(handle)) {
            m.display.finish(code);
            return true;
        }
        if (m.file.owns(handle))
            return m.file_result(code);
        if (!opening && !closing && source.target->owns(m, handle))
            return source.target->done(m, handle, code);
        if (m.incoming.owns(handle)) {
            auto row = m.incoming.result(code);
            if (opening) {
                bool valid =
                    row.is_object() && row["ok"] == true && row["result"].is_object() &&
                    row["result"]["is_bot"] == true && number(row["result"]["id"]) &&
                    portal::call_open_updates(source, OpenUpdates{number(row["result"]["id"])});
                if (!(valid ? host.dispatch<E::Verified>() : host.dispatch<E::Rejected>()))
                    return false;
                auto ack = control.respond(*opening, valid,
                                           valid ? capabilities(m.endpoint, m.binding).dump() : "");
                opening.reset();
                if (!valid) {
                    std::fprintf(stderr, "telegram getMe rejected\n");
                    source.target.reset();
                    mount.reset();
                }
                return ack;
            }
            if (!closing)
                return false;
            bool confirmed = row.is_object() && row["ok"] == true && row["result"].is_array();
            if (!confirmed)
                std::fprintf(stderr, "telegram offset unconfirmed; replay possible\n");
            if (!m.poll.finish(confirmed))
                return false;
            source.target.reset();
            mount.reset();
            bool ok = control.respond(*closing, host.dispatch<E::Released>(), "0");
            closing.reset();
            return ok;
        }
        if (!m.outgoing.owns(handle) || m.sends.empty())
            return false;
        auto status = m.outgoing.status_code();
        auto row = m.outgoing.result(code);
        bool ok = row.is_object() && row["ok"] == true && row["result"].is_object() &&
                  number(row["result"]["message_id"]);
        auto item = std::move(m.sends.front());
        m.sends.pop_front();
        // Retry only an explicit Bot API parse refusal. No second send on
        // ambiguous delivery, rate limits, or unrelated request errors.
        if (item.method == "sendRichMessage" && status == 400 && row.is_object() &&
            row["ok"] == false && row["error_code"] == 400 && !row.contains("result")) {
            auto reason = text(row, "description");
            if (reason.starts_with("Bad Request: can't parse") ||
                reason.starts_with("Bad Request: failed to parse")) {
                item.method = "sendMessage";
                item.payload["text"] = std::move(item.payload["rich_message"]["markdown"]);
                item.payload.erase("rich_message");
                m.sends.push_front(std::move(item));
                return true;
            }
        }
        if (item.method == "editMessageText" && !ok) {
            if (stale_edit(status, row)) {
                item.method = "sendMessage";
                item.payload.erase("message_id");
                if (item.edit_thread)
                    item.payload["message_thread_id"] = item.edit_thread;
                m.sends.push_front(std::move(item));
                return true;
            }
            if (unchanged(status, row)) {
                ok = true;
                row["result"] = Json{{"message_id", item.payload["message_id"]}};
            }
        }
        if (item.decision) {
            auto a = m.approvals.find(item.decision);
            if (!ok)
                m.settle(item.decision, "unavailable");
            else if (!item.payload.contains("reply_markup"))
                return true;
            else if (a != m.approvals.end())
                a->second.card.message = number(row["result"]["message_id"]);
            else
                m.cleanup.retire(item.payload["chat_id"], number(row["result"]["message_id"]),
                                 "cancelled");
            return true;
        }
        if (item.prompt) {
            if (ok)
                m.bind_prompt(std::move(*item.prompt), item.payload["chat_id"],
                              number(row["result"]["message_id"]));
            else
                std::fprintf(stderr, "telegram ForceReply unconfirmed; edit remains available\n");
            return true;
        }
        if (ok && item.card) {
            std::erase_if(m.cards, [&](auto& prior) {
                if (prior.scope != item.card->scope || prior.identity != item.card->identity)
                    return false;
                m.discard_prompt(item.payload["chat_id"], prior.prompt);
                return true;
            });
        }
        if (ok && item.card && (!item.card->choices.empty() || !item.card->input.empty())) {
            item.card->message = number(row["result"]["message_id"]);
            if (item.card->memory && !item.card->input.empty() &&
                !m.ask(*item.card, item.payload["chat_id"],
                       item.edit_thread ? item.edit_thread
                                        : number(item.payload["message_thread_id"]),
                       {}))
                std::fprintf(stderr, "telegram ForceReply unavailable; edit remains available\n");
            if (m.cards.size() >= 128) {
                auto& old = m.cards.front();
                m.discard_prompt(old.scope.substr(0, old.scope.find(':')), old.prompt);
                m.cards.pop_front();
            }
            m.cards.push_back(std::move(*item.card));
        }
        if (!item.ticket) {
            if (item.method != "sendMessage")
                ok = row.is_object() && row["ok"] == true;
            if (!ok)
                std::fprintf(stderr, "telegram auxiliary request unconfirmed\n");
            return true;
        }
        if (!ok) {
            while (!m.sends.empty() && m.sends.front().ticket == item.ticket)
                m.sends.pop_front();
        } else if (!m.sends.empty() && m.sends.front().ticket == item.ticket)
            return true;
        return m.emit({{"receipt", Json::array({item.ticket, ok ? 0 : 1, ok ? item.extent : 0})}});
    }

  public:
    int run() {
        if (!io.multi || !control.socket.setup())
            return 1;
        for (;;) {
            if (!schedule())
                return 2;
            int running{};
            if (curl_multi_perform(io.multi.get(), &running) != CURLM_OK)
                return 3;
            int left{};
            while (auto* msg = curl_multi_info_read(io.multi.get(), &left))
                if (msg->msg == CURLMSG_DONE && !complete(msg->easy_handle, msg->data.result))
                    return 4;
            if (!control.output.flush(3))
                return 5;
            if (host.closed() && control.output.empty())
                return 0;
            if (mount && !mount->output.flush(mount->stream.fd))
                return 6;
            if (mount && !mount->poll.paused() && !closing && mount->output.empty() &&
                ((mount->poll.media() && !mount->file.active() &&
                  Clock::now() >= mount->media.due) ||
                 (mount->poll.offering() && !source.target->writing() && control.output.empty()) ||
                 (source.target->ready(*mount) && mount->routes.size() < 128 &&
                  mount->poll.ready(Clock::now()))))
                continue;
            if (mount && !closing && !opening && !mount->sends.empty() && !mount->outgoing.active())
                continue;
            if (mount && ((mount->poll.acquiring() && !waiting) ||
                          (mount->poll.publishing() && mount->output.empty())))
                continue;
            curl_waitfd wait[4] = {
                {3,
                 short(control.output.empty()
                           ? (!closing && !opening && !host.closed() ? CURL_WAIT_POLLIN : 0)
                           : CURL_WAIT_POLLOUT),
                 0},
                {}};
            unsigned count = 1;
            if (mount && !mount->output.empty())
                wait[count++] = {mount->stream.fd, CURL_WAIT_POLLOUT, 0};
            auto echo_index = count;
            if (mount && !opening && !closing)
                wait[count++] = {mount->echo.fd, CURL_WAIT_POLLIN, 0};
            auto peer_index = count;
            if (peer && mount && (mount->poll.importing() || mount->poll.settling())) {
                wait[count++] = {peer->socket.fd,
                                 short(peer->out.empty() ? CURL_WAIT_POLLIN : CURL_WAIT_POLLOUT),
                                 0};
            }
            int active{};
            if (curl_multi_poll(io.multi.get(), wait, count,
                                mount ? mount->cleanup.timeout() : 1000, &active) != CURLM_OK)
                return 7;
            if (echo_index < peer_index && wait[echo_index].revents & CURL_WAIT_POLLIN) {
                std::array<uint8_t, 32769> packet{};
                auto n = recv(mount->echo.fd, packet.data(), packet.size(), MSG_DONTWAIT);
                if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                    return 11;
                if (n > 0 && n <= 32768)
                    mount->display.echo(
                        Json::from_msgpack(packet.begin(), packet.begin() + n, true, false),
                        mount->routes);
            }
            if (peer_index < count && wait[peer_index].revents) {
                auto ok = peer->out.empty() ? peer->receive([this](auto receipt) {
                    return artifact_result(std::move(receipt));
                })
                                            : peer->out.flush(peer->socket.fd);
                if (!ok && !unavailable())
                    return 10;
            }
            if (wait[0].revents & CURL_WAIT_POLLIN)
                if (!control.read([this](auto const& q) { return command(q); }))
                    return 8;
        }
    }
};
} // namespace tg
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--describe") {
        puts(tg::description);
        return 0;
    }
    // Portal passes only control (3) and descriptor transfer (4) at exec.
    // The actual streams arrive later over SCM_RIGHTS.
#ifdef HAVE_CLOSEFROM
    ::closefrom(5);
#endif
    std::signal(SIGPIPE, SIG_IGN);
    if (curl_global_init(CURL_GLOBAL_DEFAULT))
        return 9;
    int rc = tg::Server{}.run();
    curl_global_cleanup();
    return rc;
}
