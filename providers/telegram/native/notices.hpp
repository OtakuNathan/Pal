#pragma once
#include "cards.hpp"
#include <charconv>
namespace tg {
inline constexpr std::string_view sleep_text =
    "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。";
inline uint64_t positive(std::string_view s) {
  uint64_t value{};
  if (s.empty() || s.front() == '0')
    return 0;
  auto result = std::from_chars(s.data(), s.data() + s.size(), value);
  return result.ec == std::errc{} && result.ptr == s.data() + s.size() &&
                 value <= INT64_MAX
             ? value
             : 0;
}
inline Json destination(std::string endpoint, std::string chat,
                        std::string user, std::string message = {},
                        std::string thread = {}) {
  return {{"chat_id", chat},
          {"user_id", user},
          {"message_id", message},
          {"thread_id", thread},
          {"control_scope_key", "telegram:" + endpoint + ":" + chat + ":" +
                                    (thread.empty() ? "root" : thread)}};
}
inline Json capabilities(std::string endpoint, std::string binding) {
  auto flags =
      Json::array({true, true, true, true, true, true, true, true, true});
  std::string chat, user;
  if (binding.starts_with("user:"))
    chat = user = binding.substr(5);
  if (binding.starts_with("chat_user:")) {
    auto split = binding.find(':', 10);
    if (split != binding.npos) {
      chat = binding.substr(10, split - 10);
      user = binding.substr(split + 1);
    }
  }
  if (positive(user) && positive(chat.starts_with("-") ? chat.substr(1) : chat))
    flags.push_back(Json::array({endpoint + ":" + chat + ":root:" + user,
                                 destination(endpoint, chat, user).dump()}));
  return {{"flags", flags},
          {"echo", true},
          {"activity", false},
          {"auth", "[\"bot_token\"]"}};
}
struct Remembered {
  std::string request, snapshot, scope;
  Json address;
  bool reported{};
};
inline bool cache_card(Json projection, Card &card, Json &payload) {
  if (projection.size() != 8 || !number(projection[6]))
    return false;
  card.tag = "cache_notice";
  card.identity = projection[1].get<std::string>();
  auto options = Json::array();
  for (auto label : {"Compact", "Dismiss", "Disable reminders"})
    options.push_back(
        {{"label", label}, {"token", projection[options.size() + 2]}});
  auto keys = Json::array();
  if (!card.buttons(keys, Json::array({options})))
    return false;
  payload["reply_markup"] = {{"inline_keyboard", keys}};
  payload["text"] = "Estimated cache lifetime: " + projection[6].dump() +
                    " seconds remaining for " + projection[5].dump() +
                    " tokens. Cache reuse is not guaranteed.";
  return true;
}
} // namespace tg
