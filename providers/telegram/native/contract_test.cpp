#include "mount.hpp"
#include <fstream>
using namespace tg;
#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "contract failed line %d: %s\n", __LINE__,          \
                   #expression);                                               \
      return 1;                                                                \
    }                                                                          \
  } while (false)
int main() {
  CHECK(Mount::rich_safe("**分两层**：`<pal_defaults key=…>` 与 `<repository_guidance>`"));
  CHECK(Mount::rich_safe("``a ` <tag> ![demo](url)``"));
  CHECK(Mount::rich_safe("例子\n```cpp\nstd::vector<int> x; // `\n```\n**end**"));
  CHECK(Mount::rich_safe("  ````md\r\n```\r\n![a](b)\r\n  ````\r\n"));
  CHECK(!Mount::rich_safe("`<safe>` <tag>"));
  CHECK(!Mount::rich_safe("```html\n<x>\n```\n![a](b)"));
  CHECK(!Mount::rich_safe("```html\n<x>\n``"));
  CHECK(!Mount::rich_safe("`<unclosed>"));
  CHECK(!Mount::rich_safe("\\`<escaped>`"));
  CHECK(!Mount::rich_safe("`a` ![a](b)"));

  Mount m(Socket{}, Socket{});
  m.endpoint = "fixture";
  m.link = 12;
  m.binding = "chat_user:-100:200";
  CHECK(capabilities("fixture", "chat:-100")["flags"].size() == 9);
  auto target = destination(m.endpoint, "-100", "200", "5", "7").dump();
  Json task =
      Json::array({1u, "fixture:-100:7:200", target, "notice-1", "done"});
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
  m.routes.emplace("key", Route{45,
                                {{"chat_id", "-100"}, {"message_thread_id", 7}},
                                "-100:7:200",
                                {},
                                target});
  CHECK(m.deliver(
      {{"op", "remember"}, {"data", Json::array({"key", 45u, true})}}));
  m.routes.clear();
  CHECK(m.notice("sleep", sleep));
  CHECK(m.sends.back().extent == sleep_text.size());
  auto show = Json::array({4u, "key", target,
                           Json::array({"show", "id", "a", "b", "c", 4200u,
                                        100u, "reasoning_removed"})});
  CHECK(m.notice("cache", show));
  CHECK(m.sends.back().card && m.sends.back().card->choices.size() == 3);
  m.cards.push_back(*m.sends.back().card);
  m.cards.back().message = 42;
  show[3] = Json::array({"withdraw", "id"});
  show[1] = "wrong";
  CHECK(!m.notice("cache", show));
  show[1] = "key";
  CHECK(m.notice("cache", show));
  CHECK(m.cards.empty() && m.sends.back().method == "editMessageReplyMarkup");
  auto result =
      Json::array({5u, "key", target,
                   Json::array({"result", "id", "compacted", nullptr, false})});
  CHECK(m.notice("cache", result));
  CHECK(!m.notice("cache", result));
  char path[] = "/tmp/pal-tg-pin-XXXXXX";
  int fd = mkstemp(path);
  CHECK(fd >= 0);
  CHECK(write(fd, "abc", 3) == 3);
  close(fd);
  Upload f{path, "test.txt", "text/plain", "",
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"};
  std::string bytes;
  CHECK(f.pin(bytes) && bytes == "abc");
  std::ofstream(path) << "changed";
  CHECK(!f.pin(bytes));
  CHECK(unlink(path) == 0);
  CHECK(!f.pin(bytes));
  Card c;
  c.scope = "-100:7:200";
  c.message = 21;
  Json payload = Json::object();
  CHECK(c.project(
      parse(
          R"({"interaction_id":"i","interaction_kind":"bunshin_clarification","text":"name?","buttons":[],"items":[],"inputs":[{"input_id":"value","label":"name","multiline":true,"submit":{"token":"private"}}]})"),
      payload));
  m.cards.push_back(c);
  Json msg = parse(
      R"({"message":{"message_id":52,"from":{"id":200},"chat":{"id":-100},"message_thread_id":8,"text":"answer","reply_to_message":{"message_id":21}}})");
  msg["message"]["reply_to_message"]["text"] = payload["text"];
  CHECK(m.ingress(msg) && m.cards.size() == 1 && m.routes.empty());
  msg["message"]["message_thread_id"] = 7u;
  CHECK(m.ingress(msg) && m.cards.empty() && m.routes.size() == 1);
  CHECK(m.serial == 1);
  m.sends.clear();
  m.limit = 4;
  auto &route = m.routes.begin()->second;
  Json decision = {
      {"route", Json::array({m.endpoint, "telegram", route.snapshot,
                             m.endpoint + ":" + route.scope})},
      {"identity", "approval"},
      {"text", "12345678🎄"}};
  CHECK(m.present({api::Decision::id, 1, 7, {}}, decision));
  CHECK(m.sends.size() == 3 && !m.sends[0].payload.contains("reply_markup") &&
        !m.sends[1].payload.contains("reply_markup"));
  CHECK(m.sends[2].payload.contains("reply_markup"));
  m.sends.pop_front();
  m.sends.pop_front();
  m.settle(7, "unavailable");
  CHECK(m.sends.empty() && m.approvals.empty() && m.answers.size() == 1);

  Cleanup cleanup;
  cleanup.retire("100", 55, "expired");
  CHECK(text(cleanup.jobs.front().payload, "text")
            .find("No authorization was granted") != std::string::npos);
  CHECK(stale_edit(
      400, {{"description", "Bad Request: message to edit not found"}}));
  CHECK(!stale_edit(
      502, {{"description", "Bad Request: message to edit not found"}}));
  CHECK(!stale_edit(400,
                    {{"description", "Bad Request: malformed reply markup"}}));
  return 0;
}
