#pragma once
#include "cards.hpp"
#include "cleanup.hpp"
#include "display.hpp"
#include "host_owner.hpp"
#include "media.hpp"
#include "notices.hpp"
#include "poll_owner.hpp"
#include "portal_io.hpp"
#include "transport.hpp"
#include <csignal>
#include <deque>
#include <map>
#include <optional>
namespace tg {
constexpr char description[] =
    R"({"protocol":"pal.sidecar.v1","provider":"telegram","tools":[],"consumes":["artifact.ingest.v1"],"continuous":true,"observations":true})";
struct Route {
    uint64_t token;
    Json address;
    std::string scope, partial, snapshot;
    bool rich{};
    uint64_t edit{};
};
struct Send {
    uint64_t ticket, extent;
    std::string request;
    Json payload;
    std::string method = "sendMessage";
    std::optional<Card> card{};
    uint64_t decision{};
    std::optional<Upload> upload{};
    uint64_t edit_thread{};
};
struct Mount {
    Socket stream, echo;
    Display display;
    Cleanup cleanup;
    size_t limit = 4096;
    uint64_t link{}, serial{}, token{};
    std::string ticket, endpoint, binding, url;
    std::map<std::string, Route> routes;
    std::deque<Send> sends;
    std::deque<Card> cards;
    struct Approval {
        api::Request reply;
        Card card;
        Json address;
        std::optional<double> deadline;
        bool expired() const {
            return deadline && std::chrono::duration<double>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                       .count() >= *deadline;
        }
    };
    std::map<uint64_t, Approval> approvals;
    std::deque<std::pair<api::Request, std::string>> answers;
    static bool rich_safe(std::string_view body) noexcept {
        if (body.find("![") != body.npos)
            return false;
        // A quoted less-than operator cannot start a Telegram tag. Check every
        // occurrence so a subsequent real tag still forces plain text.
        for (auto i = body.find('<'); i != body.npos; i = body.find('<', i + 1)) {
            if (!i || body[i - 1] != '`' || i + 1 == body.size() || body[i + 1] != '`')
                return false;
        }
        return true;
    }
    // Only the last part owns the buttons. All parts carry the same
    // ticket or decision ID, so a failed detail revokes the whole tail.
    bool stage(std::deque<Send>& out, Send item, bool rich = false) const {
        if (item.method != "sendMessage") {
            out.push_back(std::move(item));
            return true;
        }
        auto body = text(item.payload, "text");
        if (body.empty())
            return false;
        item.payload.erase("text");
        for (size_t begin = 0; begin < body.size();) {
            size_t end = begin, units = 0;
            while (end < body.size()) {
                auto c = static_cast<unsigned char>(body[end]);
                size_t cost = c >= 0xf0 ? 2 : 1;
                if (units + cost > limit)
                    break;
                units += cost;
                end += c < 128 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            }
            if (end == begin || out.size() >= 64)
                return false;
            if (end == body.size()) {
                // Only whole, ordinary Markdown documents are eligible for Rich.
                if (rich && !begin && rich_safe(body)) {
                    item.method = "sendRichMessage";
                    item.payload["rich_message"]["markdown"] = std::move(body);
                } else
                    item.payload["text"] = body.substr(begin);
                out.push_back(std::move(item));
                return true;
            }
            auto payload = item.payload;
            payload.erase("reply_markup");
            payload["text"] = body.substr(begin, end - begin);
            out.push_back({item.ticket,
                           item.extent,
                           item.request,
                           std::move(payload),
                           "sendMessage",
                           {},
                           item.decision});
            begin = end;
        }
        return false;
    }
    bool queue(Send item, bool rich = false) {
        std::deque<Send> pending;
        if (!stage(pending, std::move(item), rich) || sends.size() + pending.size() > 64)
            return false;
        for (auto& part : pending)
            sends.push_back(std::move(part));
        return true;
    }
    bool present(const api::Request& q, Json row) {
        auto& route = row["route"];
        auto identity = text(row, "identity"), prompt = text(row, "text");
        if (!route.is_array() || route.size() != 4 || route[0] != endpoint ||
            route[1] != "telegram" || identity.empty() || prompt.empty() ||
            approvals.size() >= 28 || sends.size() >= 64 ||
            (!row["expires"].is_null() && !row["expires"].is_number()))
            return false;
        auto owner = std::find_if(routes.begin(), routes.end(), [&](const auto& r) {
            return route[2] == r.second.snapshot && route[3] == endpoint + ":" + r.second.scope;
        });
        if (owner == routes.end())
            return false;
        Approval a{{q.method, q.attachment, q.serial, {}}, {}, owner->second.address, {}};
        a.card.scope = owner->second.scope;
        a.card.identity = identity;
        if (row["expires"].is_number())
            a.deadline = row["expires"].get<double>();
        if (a.expired())
            return false;
        Json keyboard = Json::array();
        auto options = Json::array({Json{{"label", "Approve once"}, {"token", "approved"}},
                                    Json{{"label", "Reject"}, {"token", "denied"}}});
        if (!a.card.buttons(keyboard, Json::array({options})))
            return false;
        auto payload = a.address;
        payload["text"] = prompt;
        payload["reply_markup"] = {{"inline_keyboard", std::move(keyboard)}};
        if (approvals.contains(q.serial) ||
            !queue({0, 0, {}, std::move(payload), "sendMessage", {}, q.serial}))
            return false;
        approvals.emplace(q.serial, std::move(a));
        return true;
    }
    void settle(uint64_t id, std::string outcome) {
        auto node = approvals.extract(id);
        if (!node)
            return;
        // Keep the active transfer alive, but drop all unsent details/buttons.
        auto start = sends.begin();
        if (outgoing.active() && start != sends.end())
            ++start;
        sends.erase(
            std::remove_if(start, sends.end(), [&](auto& item) { return item.decision == id; }),
            sends.end());
        auto& a = node.mapped();
        if (a.expired())
            outcome = "expired";
        answers.emplace_back(std::move(a.reply), Json::array({a.card.identity, outcome}).dump());
        if (a.card.message)
            cleanup.retire(a.address["chat_id"], a.card.message, outcome);
    }
    bool decisions(Control& control) {
        for (auto it = approvals.begin(); it != approvals.end();) {
            auto current = it++;
            if (current->second.expired())
                settle(current->first, "expired");
        }
        while (!answers.empty()) {
            auto& a = answers.front();
            if (!control.respond(a.first, true, std::move(a.second)))
                return false;
            answers.pop_front();
        }
        while (!outgoing.active() && !sends.empty() && sends.front().decision &&
               !approvals.contains(sends.front().decision))
            sends.pop_front();
        return true;
    }
    bool auxiliary(std::string method, Json payload) {
        if (sends.size() >= 64)
            return false;
        sends.push_back({0, 0, {}, std::move(payload), std::move(method)});
        return true;
    }
    bool menu(Json entries) {
        if (!entries.is_array())
            return false;
        if (entries.empty())
            return true;
        auto commands = Json::array();
        for (auto& e : entries) {
            if (!e.is_array() || e.size() != 2 || !e[0].is_string() || !e[1].is_string())
                return false;
            commands.push_back({{"command", e[0]}, {"description", e[1]}});
        }
        return sends.size() <= 62 &&
               auxiliary("setMyCommands", {{"commands", std::move(commands)}}) &&
               auxiliary("setChatMenuButton", {{"menu_button", {{"type", "commands"}}}});
    }
    Out output;
    Poll poll;
    Request incoming, outgoing, file;
    Media media;
    std::string file_url;
    bool refuse_media() {
        auto it = routes.find(media.request);
        if (it == routes.end() || sends.size() >= 64)
            return false;
        auto payload = it->second.address;
        payload["text"] = "Pal could not receive this attachment. Check file size "
                          "and Artifact availability before resending.";
        sends.push_back({0, 0, media.request, std::move(payload)});
        routes.erase(it);
        media = Media{};
        return poll.rejected();
    }
    bool file_result(CURLcode code) {
        auto status = file.status_code();
        auto bytes = file.take();
        if (status != 200 || code != CURLE_OK) {
            bool again = media.wait(code, status);
            std::fprintf(stderr, "telegram %s curl=%d http=%ld retry=%d\n",
                         poll.lookup() ? "getFile" : "download", int(code), status, int(again));
            return again || refuse_media();
        }
        if (poll.lookup())
            return media.locate(parse(bytes)) ? poll.located() : refuse_media();
        if (media.document) {
            if (bytes.size() != media.size)
                return refuse_media();
            media.contents = std::move(bytes);
            return poll.borrow();
        }
        if (!media.encode(bytes))
            return refuse_media();
        bool ok = emit(std::move(media.envelope));
        media = Media{};
        return ok && poll.downloaded();
    }

    Mount(Socket fd, Socket signals) : stream(std::move(fd)), echo(std::move(signals)) {}
    bool matches(std::string chat, std::string user) const {
        return binding == "user:" + user || binding == "chat:" + chat ||
               binding == "chat_user:" + chat + ":" + user;
    }
    std::optional<Json> marker;
    bool emit(Json row) {
        auto bytes = row.dump();
        if (!chunks(output, link, ++serial, bytes))
            return false;
        if (row.contains("input") &&
            !row["input"][1].get_ref<const std::string&>().starts_with("callback:")) {
            auto target = parse(text(row, "target"));
            marker = Json{{"chat_id", text(target, "chat_id")},
                          {"message_id", positive(text(target, "message_id"))},
                          {"reaction", Json::array({Json{{"type", "emoji"}, {"emoji", "👀"}}})}};
        }
        return true;
    }
    bool ingress(Json update) {
        auto& query = update["callback_query"];
        bool callback = query.is_object();
        auto& m = callback ? query["message"] : update["message"];
        if (callback && m.is_object())
            m["from"] = query["from"];
        if (!m.is_object())
            return true;
        if (!m["chat"].is_object() || !m["from"].is_object() ||
            !m["chat"]["id"].is_number_integer())
            return false;
        auto chat = m["chat"]["id"].dump();
        auto user = number(m["from"]["id"]), id = number(m["message_id"]);
        auto u = std::to_string(user), msg = std::to_string(id);
        if (!user || !id || !matches(chat, u))
            return true;
        auto body = text(m, "text");
        auto correlation = text(query, "id");
        auto key = callback ? "callback:" + correlation : chat + ":" + msg;
        if (routes.contains(key) || routes.size() >= 128)
            return false;
        auto thread = number(m["message_thread_id"]);
        auto scope = thread ? std::to_string(thread) : "root";
        auto target = destination(endpoint, chat, u, msg, thread ? scope : "");
        Json address = {{"chat_id", chat}};
        if (thread)
            address["message_thread_id"] = thread;
        auto actor = chat + ":" + scope + ":" + u;
        auto& reply = m["reply_to_message"];
        if (!callback && reply.is_object()) {
            auto prompt = number(reply["message_id"]);
            auto found = std::find_if(cards.begin(), cards.end(), [&](auto& card) {
                return card.message == prompt && !card.input.empty() && card.scope == actor;
            });
            if (found != cards.end()) {
                if (body.empty() || body.size() > 65536 || body.find('\0') != body.npos)
                    return true;
                auto selection = Json::array({"interaction", found->identity, found->input, body});
                cards.erase(found);
                if (!auxiliary("editMessageReplyMarkup",
                               {{"chat_id", chat},
                                {"message_id", prompt},
                                {"reply_markup", {{"inline_keyboard", Json::array()}}}}))
                    return false;
                routes.emplace(key, Route{++token, std::move(address), actor, {}, target.dump()});
                return emit({{"input", Json::array({actor, key, token, std::move(selection)})},
                             {"target", target.dump()}});
            }
            if (text(reply, "text").starts_with(prompt_marker)) {
                address["text"] = "This prompt is unavailable. Reopen the card.";
                return auxiliary("sendMessage", std::move(address));
            }
        }
        if (callback) {
            if (correlation.empty())
                return true;
            auto data = text(query, "data");
            for (const auto& [serial, a] : approvals) {
                if (!a.expired() && a.card.message == id && a.card.scope == actor &&
                    a.card.choices.contains(data)) {
                    auto outcome = a.card.choices.at(data);
                    settle(serial, std::move(outcome));
                    return auxiliary("answerCallbackQuery", {{"callback_query_id", correlation},
                                                             {"text", "Decision received."}});
                }
            }
            auto card = std::find_if(cards.begin(), cards.end(), [&](const auto& c) {
                return c.scope == actor && c.message == id && c.choices.contains(data);
            });
            if (card == cards.end())
                return auxiliary("answerCallbackQuery",
                                 {{"callback_query_id", correlation},
                                  {"text", "Selection unavailable. Reopen the menu."}});
            auto selection =
                Json::array({card->tag, card->identity, card->choices.at(data), nullptr});
            auto reuse = card->tag == "control_panel" || card->tag == "model_menu";
            cards.erase(card);
            if (!auxiliary("answerCallbackQuery",
                           {{"callback_query_id", correlation}, {"text", "Selection received."}}))
                return false;
            if (!reuse && !auxiliary("editMessageReplyMarkup",
                                     {{"chat_id", chat},
                                      {"message_id", id},
                                      {"reply_markup", {{"inline_keyboard", Json::array()}}}}))
                return false;
            routes.emplace(
                key,
                Route{
                    ++token, std::move(address), actor, {}, target.dump(), false, reuse ? id : 0});
            return emit({{"input", Json::array({actor, key, token, std::move(selection)})},
                         {"target", target.dump()}});
        }
        routes.emplace(
            key,
            Route{++token, std::move(address), actor, {}, target.dump(), !body.starts_with("/")});
        Json envelope = {{"input", Json::array({chat + ":" + scope + ":" + u, key, token, body})},
                         {"target", target.dump()}};
        if (!body.empty())
            return emit(std::move(envelope));
        if (!poll.resolve())
            return false;
        media.request = key;
        media.envelope = std::move(envelope);
        media.caption = text(m, "caption");
        auto& photos = m["photo"];
        bool photo = photos.is_array() && !photos.empty();
        // Telegram can present an animation twice, once as a document.
        // Pick a single artifact owner in the same order as the Python adapter.
        constexpr std::pair<const char*, const char*> files[] = {
            {"document", "document.bin"}, {"audio", "audio.bin"},
            {"voice", "voice.ogg"},       {"video", "video.mp4"},
            {"video_note", "video.mp4"},  {"animation", "animation.bin"},
            {"sticker", "sticker.bin"}};
        auto file = std::find_if(std::begin(files), std::end(files), [&](auto entry) {
            return m.contains(entry.first) && m[entry.first].is_object();
        });
        if (file == std::end(files) && !photo)
            return refuse_media();
        photo = file == std::end(files);
        auto& item = photo ? photos.back() : m[file->first];
        if (!item.is_object() ||
            (!item["file_size"].is_null() && !item["file_size"].is_number_unsigned()))
            return refuse_media();
        media.mime = photo ? "image/jpeg" : text(item, "mime_type");
        media.id = text(item, "file_id");
        media.size = number(item["file_size"]);
        media.declared = !item["file_size"].is_null();
        media.document = !photo && (std::string_view(file->first) != "document" ||
                                    !media.mime.starts_with("image/"));
        if (media.document) {
            media.filename = text(item, "file_name");
            if (media.filename.empty())
                media.filename = file->second;
            auto slash = media.mime.find('/');
            if (slash == 0 || slash == media.mime.npos || slash + 1 == media.mime.size() ||
                slash != media.mime.rfind('/') || media.mime.size() > 128 ||
                media.mime.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLM"
                                             "NOPQRSTUVWXYZ0123456789.+_-/") != media.mime.npos)
                media.mime.clear();
            return !media.id.empty() && media.size <= media.maximum() &&
                           media.filename.size() <= 1024
                       ? true
                       : refuse_media();
        }
        if (media.id.empty() || media.size > Media::limit ||
            (media.mime != "image/jpeg" && media.mime != "image/png" &&
             media.mime != "image/webp" && media.mime != "image/gif"))
            return refuse_media();
        return true;
    }
    bool pull(Json row) {
        if (!row.is_object() || row["ok"] != true || !row["result"].is_array()) {
            uint64_t delay{};
            if (row.is_object() && row["parameters"].is_object())
                delay = number(row["parameters"]["retry_after"]);
            return poll.failed(Clock::now(), std::min<uint64_t>(delay, UINT32_MAX));
        }
        auto& list = row["result"];
        if (list.empty())
            return poll.received(0);
        if (list.size() != 1 || !list.front().is_object())
            return false;
        auto id = number(list.front()["update_id"]);
        if (!id || id >= INT64_MAX || !poll.received(id + 1))
            return false;
        return ingress(std::move(list.front()));
    }
    Remembered observed;
    bool notice(std::string op, Json data) {
        if (data.size() < 3 || !number(data[0]) || !data[1].is_string() || !data[2].is_string() ||
            sends.size() >= 64)
            return false;
        Send part{number(data[0]), 1, {}, observed.address};
        if (op == "task") {
            if (data.size() != 5 || !data[3].is_string() || data[3] == "")
                return false;
            auto target = parse(data[2].get<std::string>());
            auto chat = text(target, "chat_id"), user = text(target, "user_id"),
                 thread = text(target, "thread_id"), message = text(target, "message_id");
            auto scope = chat + ":" + (thread.empty() ? "root" : thread) + ":" + user;
            if (!positive(user) || !positive(chat.starts_with("-") ? chat.substr(1) : chat) ||
                !matches(chat, user) || data[1] != endpoint + ":" + scope ||
                target != destination(endpoint, chat, user, message, thread) ||
                (!thread.empty() && !positive(thread)))
                return false;
            if (message.empty()) {
                auto flags = capabilities(endpoint, binding)["flags"];
                if (flags.size() != 10 || flags.back()[1] != target.dump())
                    return false;
            } else if (!positive(message))
                return false;
            part.payload = {{"chat_id", chat}};
            if (!thread.empty())
                part.payload["message_thread_id"] = positive(thread);
            auto& content = data[4];
            if (content.is_string() && content != "")
                part.payload["text"] = content;
            else if (content.is_array() && content.size() == 5 &&
                     std::all_of(content.begin(), content.end(),
                                 [](auto& x) { return x.is_string(); })) {
                part.method = "sendDocument";
                part.upload = Upload{content[0].get<std::string>(), content[1].get<std::string>(),
                                     content[2].get<std::string>(), content[3].get<std::string>(),
                                     content[4].get<std::string>()};
            } else if (content.is_array() && content.size() == 2 && content[1].is_string()) {
                Card card;
                card.scope = scope;
                auto projection = parse(content[1].get<std::string>());
                auto kind = text(projection, "interaction_kind");
                if (!(content[0] == "memory" ? kind == "memory_candidate_approval"
                                             : ((content[0] == "resolve" || content[0] == "open") &&
                                                kind.starts_with("bunshin_"))) ||
                    !card.project(std::move(projection), part.payload))
                    return false;
                part.card = std::move(card);
            } else
                return false;
        } else if (op == "cache" && data.size() == 4 && data[3].is_array() && data[3].size() >= 2 &&
                   data[3][1].is_string()) {
            auto& p = data[3];
            if (p[0] == "withdraw") {
                auto found = std::find_if(cards.begin(), cards.end(), [&](auto& c) {
                    return c.tag == "cache_notice" && p[1] == c.identity && data[1] == c.request &&
                           data[2] == c.target;
                });
                if (found == cards.end())
                    return false;
                part.method = "editMessageReplyMarkup";
                part.payload = {{"chat_id", text(parse(found->target), "chat_id")},
                                {"message_id", found->message},
                                {"reply_markup", {{"inline_keyboard", Json::array()}}}};
                cards.erase(found);
            } else {
                if (observed.request.empty() || data[1] != observed.request ||
                    data[2] != observed.snapshot)
                    return false;
                if (p[0] == "show") {
                    Card card;
                    card.scope = observed.scope;
                    card.target = observed.snapshot;
                    card.request = observed.request;
                    if (!cache_card(p, card, part.payload))
                        return false;
                    part.card = std::move(card);
                } else if (p[0] == "result" && p.size() == 5 && p[2].is_string() &&
                           !observed.reported) {
                    part.payload["text"] = "Cache maintenance: " + p[2].get<std::string>() +
                                           (p[4] == true ? ". Proposal not confirmed." : "");
                    observed.reported = true;
                } else
                    return false;
            }
        } else if (op == "sleep" && data.size() == 3 && !observed.request.empty() &&
                   data[1] == observed.request && data[2] == observed.snapshot) {
            part.extent = sleep_text.size();
            part.payload["text"] = std::string(sleep_text);
        } else
            return false;
        return queue(std::move(part), op == "task" && data[4].is_string());
    }
    bool deliver(Json row) {
        auto op = text(row, "op");
        auto& data = row["data"];
        if (!data.is_array())
            return false;
        if (op == "remember" && data.size() == 3 && data[0].is_string()) {
            auto route = routes.find(data[0].get<std::string>());
            if (route == routes.end() || route->second.token != number(data[1]) || data[2] != true)
                return false;
            auto& r = route->second;
            if (observed.request != route->first || observed.snapshot != r.snapshot)
                observed = {route->first, r.snapshot, r.scope, r.address};
            return true;
        }
        if (op == "task" || op == "cache" || op == "sleep") {
            if (data.empty() || !number(data[0]))
                return false;
            auto id = number(data[0]);
            return notice(op, std::move(data)) || emit({{"receipt", Json::array({id, 1, 0})}});
        }
        if (op != "present" || data.size() != 6 || !data[1].is_string() || !data[3].is_array() ||
            !number(data[0]))
            return false;
        auto request = data[1].get<std::string>();
        auto found = routes.find(request);
        auto receipt = [&](bool ok) {
            return emit(
                {{"receipt", Json::array({data[0], ok ? 0 : 1, ok ? number(data[4]) : 0})}});
        };
        if (found == routes.end() || found->second.token != number(data[2]))
            return receipt(false);
        bool terminal = data[5] == "terminal";
        if (!terminal && data[5] != "preview")
            return receipt(false);
        Route target = found->second;
        if (terminal)
            routes.erase(found);
        std::deque<Send> staged;
        bool oversized = false;
        auto flush = [&]() {
            if (target.partial.empty())
                return;
            auto payload = target.address;
            payload["text"] = std::move(target.partial);
            target.partial.clear();
            if (!stage(staged, {0, 0, request, std::move(payload)}, target.rich))
                oversized = true;
        };
        for (auto& item : data[3]) {
            if (!item.is_array() || item.empty())
                return receipt(false);
            if (item[0] == "text" && item.size() == 2 && item[1].is_string())
                target.partial += item[1].get<std::string>();
            else if (terminal && item[0] == "failure" && item.size() == 3 && item[2].is_string()) {
                target.rich = false;
                target.partial += item[2].get<std::string>();
            } else if (item[0] == "message_end")
                flush();
            else if (terminal && item[0] == "interaction" && item.size() == 3 &&
                     item[2].is_string()) {
                flush();
                Card card;
                card.scope = target.scope;
                auto payload = target.address;
                if (!card.project(parse(item[2].get<std::string>()), payload))
                    return receipt(false);
                if (card.tag == "reset_confirmation") {
                    auto details = target.address;
                    details["text"] = std::move(payload["text"]);
                    if (!stage(staged, {0, 0, request, std::move(details)}))
                        return receipt(false);
                    payload["text"] = "Reset confirmation";
                }
                if (!stage(staged,
                           {0, 0, request, std::move(payload), "sendMessage", std::move(card)}))
                    return receipt(false);
            } else if (!terminal || item[0] != "complete")
                return receipt(false);
            if (target.partial.size() > 16 * 1024 * 1024 || staged.size() > 64)
                return receipt(false);
        }
        if (terminal)
            flush();
        if (terminal && target.edit) {
            if (staged.empty()) {
                if (!auxiliary("editMessageReplyMarkup",
                               {{"chat_id", target.address["chat_id"]},
                                {"message_id", target.edit},
                                {"reply_markup", {{"inline_keyboard", Json::array()}}}}))
                    return receipt(false);
            } else {
                auto& first = staged.front();
                first.method = "editMessageText";
                first.edit_thread = number(target.address["message_thread_id"]);
                first.payload.erase("message_thread_id");
                first.payload["message_id"] = target.edit;
            }
        }
        if (oversized || sends.size() + staged.size() > 64)
            return receipt(false);
        if (!terminal)
            found->second.partial = std::move(target.partial);
        if (staged.empty())
            return receipt(true);
        for (auto& part : staged) {
            part.ticket = number(data[0]);
            part.extent = number(data[4]);
            sends.push_back(std::move(part));
        }
        return true;
    }
};
} // namespace tg
