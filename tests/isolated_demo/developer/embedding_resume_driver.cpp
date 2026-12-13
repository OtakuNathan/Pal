#include "../../../experiments/native_core/history/embedding_start.hpp"
#include <iostream>

namespace m = pal::native_v1::memory::embedding_resume;
class NoProvider final : public m::Facet {
  public:
    m::Reply invoke(m::Request request) override {
        if (request.action == m::Action::describe) {
            if (!request.configuration)
                return {false, "missing provider configuration"};
            auto const& config = *request.configuration;
            auto identity =
                m::Json{{"provider_id", "fixture"},
                        {"model_name", config.embedding_ollama_model_name},
                        {"model_revision", config.embedding_model_revision.empty()
                                               ? m::Json(nullptr)
                                               : m::Json(config.embedding_model_revision)},
                        {"text_processing_version", config.embedding_text_processing_version},
                        {"configuration_fingerprint", "fixture:new"}};
            return {true, {}, identity.dump()};
        }
        return {false, "unexpected provider invocation"};
    }
};
int main(int argc, char** argv) {
    m::Receipt result;
    if (argc == 2)
        result = m::run(argv[1], 32, std::make_unique<NoProvider>());
    else if (argc == 4 && std::string_view(argv[2]) == "--migrate")
        result = m::migrate(argv[1], argv[3], 32, std::make_unique<NoProvider>());
    else if (argc == 4 && std::string_view(argv[2]) == "--upgrade")
        result = m::upgrade(argv[1], argv[3], false, std::make_unique<NoProvider>());
    else
        return 2;
    m::Json output{{"stage", static_cast<int>(result.stage)},
                   {"record", std::move(result.record)},
                   {"error", std::move(result.error)},
                   {"code", result.native_code},
                   {"system", result.system},
                   {"sqlite", result.sqlite},
                   {"cleanup", result.cleanup},
                   {"journal", static_cast<int>(result.journal)},
                   {"effects", m::Json::array({static_cast<int>(result.effects.recovered_guard),
                                               static_cast<int>(result.effects.recovered_marker),
                                               static_cast<int>(result.effects.snapshot),
                                               static_cast<int>(result.effects.reservation),
                                               static_cast<int>(result.effects.seal),
                                               static_cast<int>(result.effects.publication),
                                               static_cast<int>(result.effects.configuration),
                                               static_cast<int>(result.effects.declaration)})}};
    std::cout << output.dump() << '\n';
    return result.stage == m::Stage::complete || result.stage == m::Stage::not_needed ? 0 : 1;
}
