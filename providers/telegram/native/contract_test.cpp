#include "mount.hpp"
#include <fstream>
using namespace tg;
#define CHECK(expression)                                                                                                                                      \
  do {                                                                                                                                                         \
    if(!(expression)) {                                                                                                                                        \
      std::fprintf(stderr, "contract failed line %d: %s\n", __LINE__, #expression);                                                                            \
      return 1;                                                                                                                                                \
    }                                                                                                                                                          \
  } while(false)
int main() {
  for(auto body : {"**分两层**：`<pal_defaults key=…>`", "**阵风**（|raw|<0.35 时归零）", "![a](b)", "```cpp\nstd::vector<int> v;\n```"}) {
    Send part{};
    Mount::set_body(part, body, true);
    CHECK(part.method == "sendRichMessage" && part.payload["rich_message"]["markdown"] == body);
  }
  auto status = StatusText::render("**🤖 Pal status**\n\n> **State**: in\\_turn\n> **Active**: deepseek\\-flash"
                                   "\n\n**🧠 Context**\n\n> **Input**: 152,339 · **Output**: 335"
                                   "\n\n**💰 Billing**\n\n> **Known cost subtotal**: &#36;0\\.000000"
                                   "\n> **Literal**: &#38;#36; &#60;tag&#62; &#92;\\*");
  CHECK(status.body == "🤖 Pal status\n\nState: in_turn\nActive: deepseek-flash"
                       "\n\n🧠 Context\n\nInput: 152,339 · Output: 335"
                       "\n\n💰 Billing\n\nKnown cost subtotal: $0.000000"
                       "\nLiteral: &#36; <tag> \\*");
  CHECK(status.entities.size() == 12);
  CHECK(StatusText::render("**🤖 Pal status**\n\n> **State**: ok\nbroken").body.empty());
  auto menu = StatusText::control("# Model\nActive: **deepseek\\-flash**\n- a\\_b — cost &#36;0\\.1\nUse `/model <endpoint>`");
  CHECK(menu.body == "Model\nActive: deepseek-flash\n• a_b — cost $0.1\nUse /model <endpoint>");
  CHECK(menu.entities.size() == 3 && menu.entities.back()["type"] == "code");
  CHECK(StatusText::control("**Debug log:** **off**").body == "Debug log: off");
  CHECK(StatusText::control("# Cache policy\nCurrent: **keep\\-alive**\n> **Lead time**: 30 seconds").body ==
        "Cache policy\nCurrent: keep-alive\nLead time: 30 seconds");
  CHECK(StatusText::control("**Thinking level updated**\n\nThinking level: x\\_high").body == "Thinking level updated\n\nThinking level: x_high");
  CHECK(StatusText::control("**Model switched**\n\nActive model: a\\-b").body == "Model switched\n\nActive model: a-b");
  CHECK(StatusText::control("# Model switch\n\nTarget model: x\\_1").body == "Model switch\n\nTarget model: x_1");
  CHECK(StatusText::control("**LLM endpoints refreshed.**\nAdded: x\\-y").body == "LLM endpoints refreshed.\nAdded: x-y");
  CHECK(StatusText::control("**arbitrary** &#36;").body.empty());
  Mount m(Socket{}, Socket{});
  m.endpoint = "fixture";
  m.link = 12;
  m.binding = "chat_user:-100:200";
  CHECK(capabilities("fixture", "chat:-100")["flags"].size() == 9);
  auto target = destination(m.endpoint, "-100", "200", "5", "7").dump();
  {
    Mount q(Socket{}, Socket{});
    q.endpoint = m.endpoint;
    q.binding = m.binding;
    q.link = 12;
    q.ingress_ack = true;
    q.bot_id = 765;
    CHECK(q.emit({{"input",Json::array({"-100:7:200","req",4u,"hi"})},{"target",target}}));
    CHECK(q.pending_input && q.marker);
    CHECK(!q.deliver({{"op","ingress_ack"},{"data",Json::array({"req",5u})}}));
    CHECK(!q.deliver({{"op","ingress_ack"},{"data",Json::array({"other",4u})}}));
    CHECK(q.pending_input && q.deliver({{"op","ingress_ack"},{"data",Json::array({"req",4u})}}));
    CHECK(!q.pending_input && !q.deliver({{"op","ingress_ack"},{"data",Json::array({"req",4u})}}));
    CHECK(!q.resume_inputs(Json::array({Json::array({"-100:8:200","req",4u,target})})));
    CHECK(q.resume_inputs(Json::array({Json::array({"-100:7:200","req",4u,target})})));
    CHECK(q.routes.size()==1 && q.token==4);
    q.admitted_cursor="765/42";
    CHECK(q.poll.fetch());
    CHECK(q.pull({{"ok",true},{"result",Json::array({Json{{"update_id",42u}}})}}));
    CHECK(q.poll.offering() && !q.pending_input && q.poll.enqueued() && q.poll.offset()==43);
  }
  Json task = Json::array({1u, "fixture:-100:7:200", target, "notice-1", "done"});
  {
    // A network-bound notice followed by a buffered preview and a refusal.
    Mount q(Socket{}, Socket{});
    q.endpoint = m.endpoint;
    q.binding = m.binding;
    q.link = 12;
    q.routes.emplace("key", Route{45, {{"chat_id", "-100"}}, "-100:7:200", {}, target});
    CHECK(q.deliver({{"op", "task"}, {"data", task}}));
    CHECK(q.sends.size() == 1 && q.sends.front().ticket == 1);
    auto frames = Json::array({Json::array({"text", "hello"})});
    CHECK(q.deliver({{"op", "present"}, {"data", Json::array({2u, "key", 45u, frames, 6u, "preview"})}}));
    CHECK(q.deliver({{"op", "present"}, {"data", Json::array({3u, "missing", 45u, frames, 6u, "terminal"})}}));
    Mount expected(Socket{}, Socket{});
    expected.link = q.link;
    CHECK(expected.emit({{"receipt", Json::array({2u, 0, 6u})}}));
    CHECK(expected.emit({{"receipt", Json::array({3u, 1, 0u})}}));
    CHECK(q.output.bytes == expected.output.bytes && q.sends.front().ticket == 1);
  }
  CHECK(m.notice("task", task));
  CHECK(m.sends.back().payload["message_thread_id"] == 7);
  task[1] = "fixture:-100:8:200";
  CHECK(!m.notice("task", task));
  task[1] = "fixture:-100:7:201";
  task[2] = destination(m.endpoint, "-100", "201", "5", "7").dump();
  CHECK(!m.notice("task", task));
  auto d = capabilities(m.endpoint, m.binding)["flags"].back();
  CHECK(m.notice("task", Json::array({2u, d[0], d[1], "notice-2", "default"})));
  auto sleep = Json::array({3u, "key", target});
  CHECK(!m.notice("sleep", sleep));
  m.routes.emplace("key", Route{45, {{"chat_id", "-100"}, {"message_thread_id", 7}}, "-100:7:200", {}, target});
  CHECK(m.deliver({{"op", "remember"}, {"data", Json::array({"key", 45u, true})}}));
  m.routes.clear();
  CHECK(m.notice("sleep", sleep));
  CHECK(m.sends.back().extent == sleep_text.size());
  auto show = Json::array({4u, "key", target, Json::array({"show", "id", "a", "b", "c", 4200u, 100u, "reasoning_removed"})});
  CHECK(m.notice("cache", show));
  CHECK(m.sends.back().card && m.sends.back().card->choices.size() == 3);
  for(auto choice : {"a", "b", "c"}) {
    Mount q(Socket{}, Socket{});
    q.endpoint = m.endpoint;
    q.binding = m.binding;
    q.link = 12;
    q.ingress_ack = true;
    q.cards.push_back(*m.sends.back().card);
    q.selection_ack = true;
    q.cards.back().message = 42;
    auto click = parse(R"({"callback_query":{"id":"cb","from":{"id":200},"message":{"chat":{"id":-100},"message_thread_id":7,"message_id":42}}})");
    for(auto& [key, value] : q.cards.back().choices)
      if(value == choice) click["callback_query"]["data"] = key;
    CHECK(q.ingress(click) && q.pending_input && q.cards.size() == 1 && q.sends.empty());
    CHECK(!q.deliver({{"op", "ingress_ack"}, {"data", Json::array({"callback:cb", 2u})}}));
    CHECK(q.cards.size() == 1 && q.sends.empty());
    CHECK(q.deliver({{"op", "ingress_ack"}, {"data", Json::array({"callback:cb", 1u})}}));
    CHECK(q.cards.empty() && !q.pending_input && q.routes.contains("callback:cb"));
    CHECK(q.sends.size() == 2 && q.sends[0].method == "answerCallbackQuery" && q.sends[1].method == "editMessageReplyMarkup");
    CHECK(q.sends[1].payload["message_id"] == 42);
    CHECK(!q.deliver({{"op", "ingress_ack"}, {"data", Json::array({"callback:cb", 1u})}}));
    click["callback_query"]["id"] = "second";
    CHECK(q.ingress(click) && !q.pending_input && q.sends.size() == 3 && q.routes.size() == 1);
  }
  // A late receipt may answer the callback, but never clear a replacement
  // keyboard. Legacy peers still withdraw an admitted cache notice explicitly.
  for(bool replaced : {false, true}) {
    Mount q(Socket{}, Socket{});
    q.endpoint = m.endpoint;
    q.binding = m.binding;
    q.link = 12;
    q.ingress_ack = true;
    q.selection_ack = replaced;
    q.cards.push_back(*m.sends.back().card);
    q.cards.back().message = 42;
    auto click = parse(R"({"callback_query":{"id":"old","from":{"id":200},"message":{"chat":{"id":-100},"message_thread_id":7,"message_id":42}}})");
    click["callback_query"]["data"] = q.cards.back().choices.begin()->first;
    CHECK(q.ingress(click) && q.pending_input);
    if(replaced) {
      q.cards.back().choices.clear();
      q.cards.back().choices.emplace("new-handle", "new-choice");
    }
    CHECK(q.deliver({{"op", "ingress_ack"}, {"data", Json::array({"callback:old", 1u})}}));
    CHECK(q.sends.size() == 1 && q.sends.front().method == "answerCallbackQuery");
    CHECK(q.cards.size() == 1 && q.routes.contains("callback:old"));
    if(replaced) CHECK(q.cards.back().choices.contains("new-handle"));
    else CHECK(q.cards.back().choices.empty());
  }
  m.cards.push_back(*m.sends.back().card);
  m.cards.back().message = 42;
  show[3] = Json::array({"withdraw", "id"});
  show[1] = "wrong";
  CHECK(!m.notice("cache", show));
  show[1] = "key";
  CHECK(m.notice("cache", show));
  CHECK(m.cards.empty() && m.sends.back().method == "editMessageReplyMarkup");
  auto result = Json::array({5u, "key", target, Json::array({"result", "id", "compacted", nullptr, false})});
  CHECK(m.notice("cache", result));
  CHECK(!m.notice("cache", result));
  char path[] = "/tmp/pal-tg-pin-XXXXXX";
  int fd = mkstemp(path);
  CHECK(fd >= 0);
  CHECK(write(fd, "abc", 3) == 3);
  close(fd);
  Upload f{path, "test.txt", "text/plain", "", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"};
  std::string bytes;
  CHECK(f.pin(bytes) && bytes == "abc");
  std::ofstream(path) << "changed";
  CHECK(!f.pin(bytes));
  CHECK(unlink(path) == 0);
  CHECK(!f.pin(bytes));
  {
    Mount q(Socket{}, Socket{});
    q.endpoint = "fixture";
    q.link = 12;
    q.binding = "chat:-100";
    for(bool full : {true, false}) {
      auto projection = Json{{"interaction_kind", full ? "skill_review_full" : "skill_review_diff"},
                             {"interaction_id", "task_card_skill_1"}, {"text", std::string(19000, 'x')}};
      auto view = Json::array({"open", projection.dump()});
      CHECK(q.notice("task", Json::array({7u, "fixture:-100:7:200", target, "review", view})));
      auto& send = q.sends.back();
      CHECK(send.method == "sendDocument" && send.upload && !send.payload.contains("text"));
      CHECK(send.upload->name == (full ? "SKILL.md" : "skill.diff"));
      CHECK(send.upload->pin(bytes) && bytes == text(projection, "text"));
      q.sends.clear();
    }
    for(unsigned n : {1, 2}) {
      auto projection = parse(R"({"interaction_kind":"bunshin_clarification","text":"Which target?",
          "buttons":[[{"label":"Local","token":"one"},{"label":"Remote","token":"two"}]],"items":[],
          "inputs":[{"input_id":"value","label":"Answer","multiline":true,"submit":{}}]})");
      projection["interaction_id"] = "question" + std::to_string(n);
      projection["inputs"][0]["submit"]["token"] = "submit" + std::to_string(n);
      auto content = Json::array({"open", projection.dump()});
      CHECK(q.notice("task", Json::array({n, "fixture:-100:7:200", target, "notice", content})));
      auto& send = q.sends.back();
      auto& kb = send.payload["reply_markup"]["inline_keyboard"];
      CHECK(kb.size() == 3 && kb[1][1]["text"] == "Edit" && kb[2][0]["text"] == "Custom answer");
      auto data = kb[1][1]["callback_data"];
      CHECK(send.card && !send.card->choices.contains(data.get<std::string>()));
      send.card->message = 20 + n;
      q.cards.push_back(std::move(*send.card));
      q.sends.clear();
      auto click = parse(R"({"callback_query":{"id":"cb","from":{"id":200},"message":{"chat":{"id":-100},"message_thread_id":7}}})");
      click["callback_query"]["message"]["message_id"] = 20 + n;
      click["callback_query"]["data"] = data;
      CHECK(q.ingress(click) && q.sends.size() == 2 && q.output.empty());
      auto& send_prompt = q.sends.back();
      CHECK(send_prompt.prompt && send_prompt.payload["reply_markup"]["force_reply"] == true);
      CHECK(send_prompt.payload["reply_markup"]["selective"] == true && send_prompt.payload["message_thread_id"] == 7);
      CHECK(send_prompt.payload["reply_parameters"]["message_id"] == 20 + n);
      CHECK(text(send_prompt.payload, "text").find("Remote") != std::string::npos);
      q.bind_prompt(*send_prompt.prompt, "-100", 30 + n);
      q.sends.clear();
    }
    auto reply = parse(
        R"({"message":{"message_id":51,"from":{"id":201},"chat":{"id":-100},"message_thread_id":7,"text":"only after approval","reply_to_message":{"message_id":32,"text":"Pal • Reply to this card"}}})");
    CHECK(q.ingress(reply) && q.output.empty());
    reply["message"]["from"]["id"] = 200u;
    reply["message"]["message_thread_id"] = 8u;
    CHECK(q.ingress(reply) && q.output.empty());
    reply["message"]["message_thread_id"] = 7u;
    CHECK(q.ingress(reply) && q.cards.size() == 1 && q.cards.front().message == 21);
    auto packet = std::string(reinterpret_cast<const char*>(q.output.bytes.data()), q.output.bytes.size());
    CHECK(packet.find("question2") != packet.npos && packet.find("submit2") != packet.npos);
    CHECK(packet.find("Option: Remote") != packet.npos && packet.find("only after approval") != packet.npos);
    CHECK(packet.find("submit1") == packet.npos);
    reply["message"]["message_id"] = 52u;
    CHECK(q.ingress(reply) && q.serial == 1);
    auto stale = PromptTarget{q.cards.front().scope, q.cards.front().input, {}, 21};
    q.bind_prompt(stale, "-100", 33);
    reply["message"]["reply_to_message"]["message_id"] = 31u;
    CHECK(q.ingress(reply) && q.serial == 1);
    reply["message"]["reply_to_message"]["message_id"] = 33u;
    CHECK(q.ingress(reply) && q.serial == 2 && q.cards.empty());
    auto closed = Json::array(
        {"resolve", R"({"interaction_id":"question2","interaction_kind":"bunshin_clarification","text":"Done","buttons":[],"items":[],"inputs":[]})"});
    CHECK(q.notice("task", Json::array({9u, "fixture:-100:7:200", target, "resolved", closed})));
    CHECK(q.sends.back().method == "editMessageText" && q.sends.back().payload["message_id"] == 22);
    CHECK(!q.sends.back().payload.contains("message_thread_id"));
    q.bind_prompt(stale, "-100", 34);
    CHECK(q.cards.empty() && q.sends.back().method == "deleteMessage");
  }
  Card c;
  c.scope = "-100:7:200";
  c.message = 21;
  Json payload = Json::object();
  CHECK(c.project(
      parse(
          R"({"interaction_id":"i","interaction_kind":"bunshin_clarification","text":"name?","buttons":[],"items":[],"inputs":[{"input_id":"value","label":"name","multiline":true,"submit":{"token":"private"}}]})"),
      payload));
  m.cards.push_back(c);
  Json msg =
      parse(R"({"message":{"message_id":52,"from":{"id":200},"chat":{"id":-100},"message_thread_id":8,"text":"answer","reply_to_message":{"message_id":21}}})");
  msg["message"]["reply_to_message"]["text"] = payload["text"];
  CHECK(m.ingress(msg) && m.cards.size() == 1 && m.routes.empty());
  msg["message"]["message_thread_id"] = 7u;
  CHECK(m.ingress(msg) && m.cards.empty() && m.routes.size() == 1);
  CHECK(m.serial == 1);
  m.sends.clear();
  m.limit = 4;
  auto& route = m.routes.begin()->second;
  Json decision = {
      {"route", Json::array({m.endpoint, "telegram", route.snapshot, m.endpoint + ":" + route.scope})}, {"identity", "approval"}, {"text", "12345678🎄"}};
  CHECK(m.present({api::Decision::id, 1, 7, {}}, decision));
  CHECK(m.sends.size() == 3 && !m.sends[0].payload.contains("reply_markup") && !m.sends[1].payload.contains("reply_markup"));
  CHECK(m.sends[2].payload.contains("reply_markup"));
  m.sends.pop_front();
  m.sends.pop_front();
  m.settle(7, "unavailable");
  CHECK(m.sends.empty() && m.approvals.empty() && m.answers.size() == 1);

  m.limit = 4096;
  const std::string command = "echo '``` <b> * 中文 🎄' && cat";
  decision["text"] = "🔐 Command:\n````sh\n" + command + "\n````\n\nStandard input (3 UTF-8 bytes, then EOF):\n```\n&<>\n```";
  CHECK(m.present({api::Decision::id, 1, 8, {}}, decision));
  CHECK(m.sends.size() == 1 && m.sends.front().method == "sendMessage");
  auto rendered = m.sends.front().payload;
  CHECK(rendered.contains("reply_markup") && !rendered.contains("parse_mode"));
  CHECK(rendered["text"] == "🔐 Command:\n" + command + "\n\nStandard input (3 UTF-8 bytes, then EOF):\n&<>");
  CHECK(rendered["entities"].size() == 2 && rendered["entities"][0]["language"] == "sh");
  CHECK(rendered["entities"][0]["offset"] == 12 && rendered["entities"][1]["length"] == 3);
  CHECK(rendered["entities"][1]["type"] == "pre" && !rendered["entities"][1].contains("language"));
  m.settle(8, "unavailable");
  m.limit = 4;
  decision["text"] = "X\n```sh\n🎄abcdZ\n```\n!";
  CHECK(m.present({api::Decision::id, 1, 9, {}}, decision));
  CHECK(m.sends.size() == 3 && m.sends[0].payload["text"] == "X\n🎄" && m.sends[1].payload["text"] == "abcd");
  CHECK(m.sends[0].payload["entities"][0]["offset"] == 2 && m.sends[0].payload["entities"][0]["length"] == 2);
  CHECK(m.sends[1].payload["entities"][0]["offset"] == 0 && m.sends[1].payload["entities"][0]["length"] == 4);
  CHECK(m.sends[2].payload["entities"][0]["length"] == 1 && m.sends[2].payload.contains("reply_markup"));
  CHECK(!m.sends[0].payload.contains("reply_markup") && !m.sends[1].payload.contains("reply_markup"));
  m.settle(9, "unavailable");
  CHECK(approval_text("```sh\nunfinished").body == "```sh\nunfinished");

  Cleanup cleanup;
  cleanup.retire("100", 55, "expired");
  CHECK(text(cleanup.jobs.front().payload, "text").find("No authorization was granted") != std::string::npos);
  CHECK(stale_edit(400, {{"description", "Bad Request: message to edit not found"}}));
  CHECK(!stale_edit(502, {{"description", "Bad Request: message to edit not found"}}));
  CHECK(!stale_edit(400, {{"description", "Bad Request: malformed reply markup"}}));
  return 0;
}
