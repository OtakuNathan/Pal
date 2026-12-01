#pragma once
#include <curl/curl.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace pal::native_v1::transport_detail {
inline bool token(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
  });
}
inline bool clean(std::string_view s) { return s.find_first_of(std::string_view("\r\n\0", 3)) == s.npos; }
inline std::string_view trim(std::string_view s) {
  while(!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while(!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
  return s;
}
inline bool same(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
           return (x >= 'A' && x <= 'Z' ? x + 32 : x) == (y >= 'A' && y <= 'Z' ? y + 32 : y);
         });
}
inline bool valid_url(std::string const& s, bool websocket = false) {
  if(!clean(s)) return false;
  auto u = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>(curl_url(), curl_url_cleanup);
  if(!u || curl_url_set(u.get(), CURLUPART_URL, s.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK) return false;
  char* p = nullptr;
  if(curl_url_get(u.get(), CURLUPART_SCHEME, &p, 0) != CURLUE_OK) return false;
  auto scheme = std::unique_ptr<char, decltype(&curl_free)>(p, curl_free);
  return (websocket ? (same(scheme.get(), "wss") || same(scheme.get(), "ws")) : (same(scheme.get(), "https") || same(scheme.get(), "http"))) &&
         s.find('#') == s.npos;
}
inline void curl_init() {
  struct CurlGlobal {
    CurlGlobal() {
      if(curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) throw std::runtime_error("curl init");
    }
    ~CurlGlobal() { curl_global_cleanup(); }
  };
  static CurlGlobal global;
  (void)global;
}
inline bool utf8(std::string_view s) noexcept {
  for(std::size_t i = 0; i < s.size();) {
    unsigned char c = static_cast<unsigned char>(s[i++]);
    if(c < 0x80) continue;
    unsigned count;
    std::uint32_t cp;
    if(c >= 0xc2 && c <= 0xdf) {
      count = 1;
      cp = c & 31;
    } else if(c >= 0xe0 && c <= 0xef) {
      count = 2;
      cp = c & 15;
    } else if(c >= 0xf0 && c <= 0xf4) {
      count = 3;
      cp = c & 7;
    } else return false;
    if(count > s.size() - i) return false;
    for(unsigned j = 0; j < count; ++j) {
      auto next = static_cast<unsigned char>(s[i++]);
      if((next & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (next & 63);
    }
    if((count == 2 && cp < 0x800) || (count == 3 && cp < 0x10000) || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
  }
  return true;
}
}
