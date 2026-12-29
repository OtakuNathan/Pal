#include "checkpoint_msgpack.hpp"
#include <cassert>
#include <limits>

namespace {
namespace h = pal::native_v1::history;
using Json = pal::native_v1::ir::Json;
void check(Json value) {
  auto expected = Json::to_msgpack(value);
  const auto size = expected.size();
  assert(size && h::checkpoint_packed_size(&value, size) == size);
  assert(!h::checkpoint_packed_size(&value, size - 1));
  h::CheckpointBufferSink exact(size);
  assert(exact.append(&value) && !exact.exceeded() && exact.size() == size);
  assert(exact.finish() == expected);
  h::CheckpointBufferSink shorter(size - 1);
  assert(!shorter.append(&value) && shorter.exceeded());
  assert(shorter.size() < size && !shorter.append(&value));
}
}
int main() {
  using Limits = std::numeric_limits<double>;
  check(Json::array({nullptr, true, false, "", Json::array(), Json::object()}));
  check(Json{{"hello", "中文\n🙂"}, {"text", std::string("a\0b", 3)}, {"nested", Json::array({false, Json{{"x", 1}}})}});
  for(auto n : std::array<std::int64_t, 16>{INT64_MIN, INT32_MIN - 1LL, INT32_MIN, INT16_MIN - 1, INT16_MIN, -129, -128, -33, -32, -1, 0, 127, 128, 65536,
                                            UINT32_MAX, INT64_MAX})
    check(n);
  for(auto n : std::array<std::uint64_t, 10>{0, 127, 128, 255, 256, 65535, 65536, UINT32_MAX, UINT32_MAX + 1ULL, UINT64_MAX}) check(n);
  for(auto n : {0.0, -0.0, 0.125, 0.1, Limits::max(), Limits::lowest(), Limits::denorm_min(), Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN()})
    check(n);
  for(auto n : std::array<std::size_t, 17>{0, 1, 2, 3, 4, 8, 15, 16, 17, 31, 32, 255, 256, 4095, 4096, 65535, 65536}) {
    check(std::string(n, 'w'));
    check(Json::binary(std::vector<std::uint8_t>(n, 0xef)));
    check(Json::binary(std::vector<std::uint8_t>(n, 0xfe), 192));
    check(Json(n, nullptr));
    if(n < 32) {
      auto object = Json::object();
      for(std::size_t i = 0; i < n; ++i) object.emplace(std::to_string(i), i);
      check(pal::native_v1::transfer::move(object));
    }
  }
  for(auto n : std::array<std::size_t, 6>{0, 1, 15, 16, 65535, 65536}) {
    h::CheckpointCursor cursor{UINT64_MAX, {{"你好", 128}, {"b", UINT64_MAX}}};
    h::CheckpointCursor prior{UINT64_MAX, {{"a", 255}}};
    Json envelope{{"table", cursor.table},
                  {"prior_table", prior.table},
                  {"prior", Json::array({Json::array({"a", 255})})},
                  {"keys", Json::array({Json::array({"你好", 128}), Json::array({"b", UINT64_MAX})})},
                  {"changed", Json(n, nullptr)}};
    auto bytes = Json::to_msgpack(envelope);
    h::CheckpointBufferSink packed(bytes.size(), bytes.size());
    assert(packed.begin(&cursor, &prior, n));
    Json nil;
    for(std::size_t i = 0; i < n; ++i) assert(packed.append(&nil));
    assert(packed.finish() == bytes);
  }
  Json invalid(Json::value_t::discarded);
  assert(!h::checkpoint_packed_size(&invalid, 100));
  h::CheckpointBufferSink refused(100);
  assert(!refused.append(&invalid));
}
