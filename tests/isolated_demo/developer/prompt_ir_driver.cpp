#include "pal_native/prompt_ir.hpp"
#include <iostream>
#include <iterator>
#include <fstream>
#include <ctime>
#include <chrono>
std::optional<std::uint64_t> pss() {
  std::ifstream stream("/proc/self/smaps_rollup");
  std::string line;
  while(std::getline(stream, line))
    if(line.starts_with("Pss:")) return std::stoull(line.substr(4));
  return {};
}
int main(int argc, char** argv) {
  using namespace pal::native_v1::ir;
  if(argc != 2) return 2;
  try {
    auto baseline = pss();
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto mode = std::string_view(argv[1]);
    auto start = std::chrono::steady_clock::now();
    auto cpu = std::clock();
    auto json = parse_json(input);
    if(mode == "measure") {
      auto hint = json.size();
      auto batch = decode_messages(std::move(json), hint);
      std::string{}.swap(input);
      std::uint64_t parts = 0, bytes = 0;
      for(auto const& m : *batch)
        for(auto const& part : m.parts) {
          ++parts;
          if(auto* t = std::get_if<Text>(&part)) bytes += t->text.size();
        }
      auto duration = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      auto measured = pss();
      std::cout << Json{{"mode", "native"},
                        {"messages", batch->size()},
                        {"parts", parts},
                        {"text_bytes", bytes},
                        {"baseline_pss_kib", baseline ? Json(*baseline) : Json(nullptr)},
                        {"held_pss_kib", measured ? Json(*measured) : Json(nullptr)},
                        {"cpu_seconds", double(std::clock() - cpu) / CLOCKS_PER_SEC},
                        {"wall_seconds", duration}}
                       .dump()
                << '\n';
      return 0;
    }
    if(mode == "messages") std::cout << encode_messages(decode_messages(std::move(json), 1024)).dump();
    else if(mode == "request") std::cout << encode_request(*decode_request(std::move(json), 1024)).dump();
    else if(mode == "frozen_request") {
      auto request = *decode_request(std::move(json.at("request")), 1024);
      auto const original = request.messages;
      FrozenLeftRef left;
      std::size_t offset = 0, revision = 0;
      for(auto const& size : json.at("segments")) {
        auto count = size.get<std::size_t>();
        if(count > original->size() - offset) throw SchemaError("invalid fixture cut");
        std::vector<Message> segment(original->begin() + offset, original->begin() + offset + count);
        auto previous = left;
        ++revision;
        left = NativeValues::seal_left({"scope", "cut-" + std::to_string(revision), revision, 0}, NativeValues::seal_messages(std::move(segment)), left);
        offset += count;
        left->read([&](FrozenLeftData const& data) {
          if(data.parent != previous || data.message_count != offset || data.depth != revision) throw SchemaError("invalid frozen chain");
        });
      }
      request.left = left;
      request.messages = NativeValues::seal_messages(std::vector<Message>(original->begin() + offset, original->end()));
      std::cout << encode_request(*NativeValues::seal_request(std::move(request))).dump();
    } else if(mode == "response") std::cout << encode_response(*decode_response(std::move(json))).dump();
    else return 2;
    std::cout << '\n';
    return 0;
  } catch(SchemaError const& e) {
    std::cerr << e.what() << '\n';
    return 1;
  } catch(std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 2;
  }
}
