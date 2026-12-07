// Detached historical record conversion, no resident, model client or execution.
#include "cold_record.hpp"
#include <iostream>
#include <iterator>

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "Cold history record driver must compile without exceptions"
#endif

int main(int argc, char** argv) {
  namespace ir = pal::native_v1::ir;
  namespace cold = pal::native_v1::history::cold_record;
  if(argc != 2) return 2;
  auto payload = std::string(std::istreambuf_iterator<char>(std::cin), {});
  auto outcome = cold::decode(std::move(payload), argv[1]);
  if(auto* error = std::get_if<pal::native_v1::history::TableOutcome>(&outcome)) {
    std::cout << ir::Json{{"code", static_cast<int>(error->code)}, {"diagnostic", error->diagnostic}}.dump();
    return 0;
  }
  auto restored = std::get<cold::Record>(std::move(outcome));
  auto messages = ir::encode_messages(restored.messages);
  if(auto* error = std::get_if<ir::Error>(&messages)) {
    std::cout << ir::Json{{"code", static_cast<int>(cold::invalid_ir(*error).code)}, {"diagnostic", error->diagnostic}}.dump();
    return 0;
  }
  std::cout << ir::Json{{"code", 0},
                        {"record",
                         {{"turn_id", restored.id},
                          {"state", restored.state},
                          {"revision", restored.revision},
                          {"metadata", std::move(restored.metadata)},
                          {"messages", std::get<ir::Json>(std::move(messages))}}}}
                   .dump();
}
