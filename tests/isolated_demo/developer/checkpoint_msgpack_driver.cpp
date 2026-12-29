#include "checkpoint_msgpack.hpp"
#include "values.hpp"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {
namespace h = pal::native_v1::history;
namespace p = pal::native_v1::persistence;
using Json = pal::native_v1::ir::Json;
void check(Json value) {
    auto expected = Json::to_msgpack(value);
    const auto size = expected.size();
    assert(size && h::checkpoint_packed_size(&value, size) == size);
    assert(!h::checkpoint_packed_size(&value, size - 1));
    h::CheckpointBufferSink exact(size);
    assert(exact.append(&value) && !exact.exceeded() && exact.size() == size);
    auto packed = exact.finish();
    assert(packed == expected);
    auto decoded = p::decode_value(pal::native_v1::transfer::move(packed));
    // The writer covers all MessagePack types in the fixtures. Checkpoints
    // accept JSON only, so the binary and nonfinite probes must be refused.
    if (value.is_binary() || (value.is_number_float() && !std::isfinite(value.get<double>()))) {
        assert(decoded.failure.code == p::Code::invalid);
    } else {
        assert(decoded.failure.ok() && Json::to_msgpack(decoded.value) == expected);
    }
    h::CheckpointBufferSink shorter(size - 1);
    assert(!shorter.append(&value) && shorter.exceeded());
    assert(shorter.size() < size && !shorter.append(&value));
}
void check_frame_limits() {
    // Truncated array32 and map32 headers, at and above the node budget.
    for (auto tag : std::array<std::uint8_t, 2>{0xdd, 0xdf}) {
        for (auto count : {p::max_nodes, p::max_nodes + 1}) {
            p::Bytes header{tag};
            for (auto shift : {24, 16, 8, 0})
                header.push_back(static_cast<std::uint8_t>(count >> shift));
            assert(p::decode_value(pal::native_v1::transfer::move(header)).failure.code ==
                   p::Code::invalid);
        }
    }
    assert(p::decode_value(p::Bytes{0x82, 0xa1, 'x', 1, 0xa1, 'x', 2}).failure.code ==
           p::Code::invalid);
    p::Bytes deep(128, 0x91);
    deep.push_back(0xc0);
    auto limit = p::decode_value(deep);
    assert(limit.failure.ok() && Json::to_msgpack(limit.value) == deep);
    deep.insert(deep.begin(), 0x91);
    assert(p::decode_value(pal::native_v1::transfer::move(deep)).failure.code == p::Code::invalid);
}
}
int main() {
    using Limits = std::numeric_limits<double>;
    check_frame_limits();
    check(Json::array({nullptr, true, false, "", Json::array(), Json::object()}));
    check(Json{{"hello", "中文\n🙂"},
               {"text", std::string("a\0b", 3)},
               {"nested", Json::array({false, Json{{"x", 1}}})}});
    for (auto n : std::array<std::int64_t, 16>{INT64_MIN, INT32_MIN - 1LL, INT32_MIN, INT16_MIN - 1,
                                               INT16_MIN, -129, -128, -33, -32, -1, 0, 127, 128,
                                               65536, UINT32_MAX, INT64_MAX})
        check(n);
    for (auto n : std::array<std::uint64_t, 10>{0, 127, 128, 255, 256, 65535, 65536, UINT32_MAX,
                                                UINT32_MAX + 1ULL, UINT64_MAX})
        check(n);
    for (auto n : {0.0, -0.0, 0.125, 0.1, Limits::max(), Limits::lowest(), Limits::denorm_min(),
                   Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN()})
        check(n);
    for (auto n : std::array<std::size_t, 17>{0, 1, 2, 3, 4, 8, 15, 16, 17, 31, 32, 255, 256, 4095,
                                              4096, 65535, 65536}) {
        check(std::string(n, 'w'));
        check(Json::binary(std::vector<std::uint8_t>(n, 0xef)));
        check(Json::binary(std::vector<std::uint8_t>(n, 0xfe), 192));
        check(Json(n, nullptr));
        if (n <= 256) {
            auto object = Json::object();
            for (std::size_t i = 0; i < n; ++i)
                object.emplace(std::to_string(n - i), Json::array({i, nullptr}));
            check(pal::native_v1::transfer::move(object));
        }
    }
    for (auto n : std::array<std::size_t, 6>{0, 1, 15, 16, 65535, 65536}) {
        h::CheckpointCursor cursor{UINT64_MAX, {{"你好", 128}, {"b", UINT64_MAX}}};
        h::CheckpointCursor prior{UINT64_MAX, {{"a", 255}}};
        Json envelope{
            {"table", cursor.table},
            {"prior_table", prior.table},
            {"prior", Json::array({Json::array({"a", 255})})},
            {"keys", Json::array({Json::array({"你好", 128}), Json::array({"b", UINT64_MAX})})},
            {"changed", Json(n, nullptr)}};
        auto bytes = Json::to_msgpack(envelope);
        h::CheckpointBufferSink packed(bytes.size(), bytes.size());
        assert(packed.begin(&cursor, &prior, n));
        Json nil;
        for (std::size_t i = 0; i < n; ++i)
            assert(packed.append(&nil));
        assert(packed.finish() == bytes);
    }
    Json invalid(Json::value_t::discarded);
    assert(!h::checkpoint_packed_size(&invalid, 100));
    h::CheckpointBufferSink refused(100);
    assert(!refused.append(&invalid));
}
