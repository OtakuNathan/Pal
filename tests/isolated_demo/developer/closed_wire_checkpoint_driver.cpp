#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/json_write.hpp>
#include "pal_native/http.hpp"
#include "../../../src/model/shapes/closed_wire_checkpoint.hpp"
#include "journal.hpp"
#include <iostream>
#include <source_location>
using namespace pal::native_v1;
namespace p = pal::native_v1::persistence;
namespace shapes = pal::native_v1::model::shapes;
namespace wire = shapes::closed_wire;
using Json = ir::Json;

void check(bool ok, std::source_location site) {
  if(!ok) {
    std::cerr << "checkpoint probe failed at " << site.line() << '\n';
    std::abort();
  }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct Storage final {
  bool refuse = false;
  http::UploadChunk seal(std::string bytes) {
    if(refuse) return {};
    return http::Pool::seal_upload_chunk(transfer::move(bytes));
  }
};
p::PackedValue pack(Json value) {
  auto bytes = p::encode_value(value);
  CHECK(bytes.failure.ok());
  return {transfer::move(bytes).value};
}
int main(int argc, char** argv) {
  CHECK(argc == 3);
  const bool write = std::string_view(argv[1]) == "write";
  const bool reject = std::string_view(argv[1]) == "reject";
  const bool switching = std::string_view(argv[1]) == "switch";
  CHECK(write || switching || reject || std::string_view(argv[1]) == "read");
  const wire::Binding binding{"openai_response", "closed-input-v1", "ordinary/no-markers/medium", "fixture"};
  p::Hash key{};
  key.fill(0x38); // isolated synthetic journal only
  p::Journal journal(argv[2], p::Key(key), !write);
  auto loaded = journal.read();
  if(reject) {
    CHECK(loaded.failure.code == p::Code::authentication && loaded.snapshot.empty());
    std::cout << Json{{"rejected", true}}.dump();
    return 0;
  }
  CHECK(loaded.failure.ok());
  auto input = Json::parse(std::cin, nullptr, false);
  CHECK(input.is_object());
  auto storage = flux_foundry::make_lite_ptr<Storage>();
  model::IoPort<model::WireStorage> port(storage);
  auto first = Json::array({std::size_t{3}});
  for(auto bad : {"", "{}", "{", ",", ",{]", ",{},", ",{}{}", ",1", ",[]", ",{}, {}"}) CHECK((!wire::valid_run(bad, &first, false)));
  for(auto ends : {Json::array(), Json::array({-1}), Json::array({3u, 3u}), Json::array({2u, 6u}), Json::array({3u, 7u}), Json::array({3.0, 6u})})
    CHECK((!wire::valid_run(",{},{}", &ends, false)));
  if(write) {
    CHECK(!loaded.sequence && input.contains("blocks"));
    Json keys = Json::array(), sizes = Json::array();
    std::string parent;
    auto* blocks = &input.at("blocks");
    for(auto item = blocks->cbegin(); item != blocks->cend(); ++item) {
      auto cut = "cut-" + std::to_string(keys.size());
      auto pin = storage->seal(item->at("wire").get<std::string>());
      auto saved = wire::capture(&binding, cut, parent, keys.size(), transfer::move(pin), item->at("ends"), item->at("satellite"));
      CHECK(std::holds_alternative<Json>(saved));
      auto turn = Json{{"turn_id", cut}, {"messages", Json::array({std::get<Json>(transfer::move(saved))})}};
      auto prior = keys;
      keys.push_back(Json::array({cut, 1}));
      p::SnapshotShellQuery shell{{"pal:resident", "pal:resident", "round", keys.size(), 1, "closed-wire-probe"},
                                  {{"memory", "test-wire-v1", pack({{"l1_turns", Json::array()}, {"last_cut", cut}})}}};
      auto receipt = journal.save_history(
          transfer::move(shell),
          pack({{"table", 1}, {"prior_table", prior.empty() ? 0 : 1}, {"prior", prior}, {"keys", keys}, {"changed", Json::array({transfer::move(turn)})}}),
          false);
      CHECK(receipt.failure.ok() && receipt.changed && receipt.sequence == keys.size());
      sizes.push_back(receipt.last_bytes);
      parent.assign(cut);
    }
    std::cout << sizes.dump();
    return 0;
  }
  auto decoded = p::decode_value(std::exchange(loaded.snapshot, {}));
  CHECK(decoded.failure.ok());
  auto* payload = p::memory_payload(&decoded.value);
  CHECK(payload && payload->contains("last_cut") && payload->contains("l1_turns"));
  auto cut = payload->at("last_cut").get<std::string>();
  auto turns = std::exchange(payload->at("l1_turns"), {});
  CHECK(turns.size() == 2 && loaded.sequence == 2);
  auto target = binding;
  if(switching) {
    target.shape.assign(input.at("shape").get<std::string>());
    target.policy.assign(input.at("policy").get<std::string>());
    target.wire_generation.assign(input.at("generation").get<std::string>());
    auto request = std::exchange(input.at("request"), {});
    wire_json::replace(&input, transfer::move(request));
  }
  auto other = binding;
  other.policy.assign("ordinary/no-markers/high");
  CHECK((std::get<wire::Refusal>(wire::restore(&other, cut, turns, port.get())) == wire::Refusal::incompatible));
  auto different_wire = binding;
  different_wire.wire_generation.assign("v2");
  CHECK((std::get<wire::Refusal>(wire::restore(&different_wire, cut, turns, port.get())) == wire::Refusal::incompatible));
  CHECK((std::get<wire::Refusal>(wire::restore(&binding, "stale", turns, port.get())) == wire::Refusal::invalid));
  for(auto field : {"parent", "ordinal", "ends", "wire"}) {
    auto broken = turns;
    wire_json::put(&broken[1]["messages"][0], field, "invalid");
    CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, transfer::move(broken), port.get())) == wire::Refusal::invalid));
  }
  storage->refuse = true;
  CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, turns, port.get())) == wire::Refusal::storage));
  storage->refuse = false;
  auto restored = wire::restore(&target, cut, transfer::move(turns), port.get());
  if(switching && std::get_if<wire::Refusal>(&restored) && std::get<wire::Refusal>(restored) == wire::Refusal::incompatible) {
    std::cout << Json{{"refusal", "incompatible"}}.dump();
    return 0;
  }
  CHECK(std::holds_alternative<wire::RestoredPrefix>(restored));
  auto prefix = std::get<wire::RestoredPrefix>(transfer::move(restored));
  auto refs = prefix.input.frozen;
  std::array splices{std::exchange(prefix.input, {}).take_splice("input")};
  auto body = shapes::assemble_wire(&input, splices, port.get());
  CHECK(std::holds_alternative<http::ChunkBody>(body));
  std::string text;
  std::size_t reused = 0;
  auto chunks = std::get<http::ChunkBody>(transfer::move(body)).chunks;
  for(auto chunk = chunks.cbegin(); chunk != chunks.cend(); ++chunk) {
    text.append(chunk->bytes());
    if(reused < refs.size() && chunk->shares_backing(refs[reused])) ++reused;
  }
  CHECK(reused == refs.size());
  std::cout << Json{{"request", transfer::move(text)}, {"index", transfer::move(prefix).index}}.dump();
}
