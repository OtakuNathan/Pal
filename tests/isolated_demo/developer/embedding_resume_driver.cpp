#include "../../../src/history/embedding_start.hpp"
#include <iostream>

namespace m = pal::native_v1::memory::embedding_resume;
class NoProvider final {
  public:
    m::Reply invoke(m::Request request) noexcept {
        if (request.action == m::Action::describe) {
            if (!request.configuration)
                return {false, "missing provider configuration"};
            auto const* config = &*request.configuration;
            auto identity =
                m::Json{{"provider_id", "fixture"},
                        {"model_name", config->embedding_ollama_model_name},
                        {"model_revision", config->embedding_model_revision.empty()
                                               ? m::Json(nullptr)
                                               : m::Json(config->embedding_model_revision)},
                        {"text_processing_version", config->embedding_text_processing_version},
                        {"configuration_fingerprint", "fixture:new"}};
            return {true, {}, identity.dump()};
        }
        return {false, "unexpected provider invocation"};
    }
};
static_assert(m::Facet<NoProvider>);
int main(int argc, char** argv) {
    NoProvider provider;
    auto invoke = [argc, argv](auto facet) -> std::optional<m::Receipt> {
        if (argc == 2)
            return m::run(argv[1], 32, pal::native_v1::transfer::move(facet));
        else if (argc == 4 && std::string_view(argv[2]) == "--migrate")
            return m::migrate(argv[1], argv[3], 32, pal::native_v1::transfer::move(facet));
        else if (argc == 4 && std::string_view(argv[2]) == "--upgrade")
            return m::upgrade(argv[1], argv[3], false, pal::native_v1::transfer::move(facet));
        return {};
    };
    auto observed = invoke(lease::access::make_rw(provider));
    if (!observed)
        return 2;
    auto result = *pal::native_v1::transfer::move(observed);
    m::Json output{{"stage", static_cast<int>(result.stage)},
                   {"record", std::exchange(result.record, {})},
                   {"error", std::exchange(result.error, {})},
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
