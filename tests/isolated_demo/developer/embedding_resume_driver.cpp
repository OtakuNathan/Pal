#include "../../../experiments/native_core/history/embedding_resume.hpp"
#include <iostream>

namespace m = pal::native_v1::memory::embedding_resume;
class NoProvider final : public m::Facet {
public:
  m::Reply invoke(m::Request) override { return {false, "unexpected provider invocation"}; }
};
int main(int argc, char** argv) {
  if(argc != 2) return 2;
  auto result = m::run(argv[1], 32, std::make_unique<NoProvider>());
  m::Json output{{"stage", static_cast<int>(result.stage)},
                 {"record", std::move(result.record)},
                 {"error", std::move(result.error)},
                 {"code", result.native_code},
                 {"system", result.system},
                 {"sqlite", result.sqlite},
                 {"cleanup", result.cleanup},
                 {"journal", static_cast<int>(result.journal)},
                 {"effects", m::Json::array({static_cast<int>(result.effects.recovered_guard), static_cast<int>(result.effects.recovered_marker),
                                             static_cast<int>(result.effects.snapshot), static_cast<int>(result.effects.reservation),
                                             static_cast<int>(result.effects.seal), static_cast<int>(result.effects.publication),
                                             static_cast<int>(result.effects.configuration)})}};
  std::cout << output.dump() << '\n';
  return result.stage == m::Stage::complete ? 0 : 1;
}
