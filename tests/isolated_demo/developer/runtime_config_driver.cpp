#include "pal_native/runtime_config.hpp"
#include <fstream>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Runtime configuration driver must compile without exceptions
#endif
using namespace pal::native_v1::config;
int main() {
    auto defaults = load_runtime_config("");
    if (defaults.code != LoadCode::missing || defaults.value.max_lines_to_read != 2000 ||
        defaults.value.llm_wait_status_seconds != std::vector<double>({120., 300., 600., 1200.}))
        return 1;
    char path[] = "/tmp/pal-config-XXXXXX";
    auto fd = mkstemp(path);
    if (fd < 0)
        return 2;
    close(fd);
    struct Cleanup {
        char const* path;
        ~Cleanup() {
            unlink(path);
        }
    } cleanup{path};
    {
        std::ofstream output(path);
        output
            << "[read]\nmax_lines_to_read = \"+1_024\"\n"
               "[budget]\ncontext_margin_factor = 0.07\ndefault_max_result_size_chars = \"bad\"\n"
               "[llm]\nwait_status_seconds = [30,90,-2,30]\n"
               "[memory]\nembedding_ollama_remote_base_url = \"a,b,a\"\n";
    }
    Owner owner(path);
    auto loaded = owner.read();
    if (loaded.code != LoadCode::loaded || loaded.value.max_lines_to_read != 1024 ||
        loaded.value.context_margin_factor != 0.07 ||
        loaded.value.default_max_result_size_chars != 5000 ||
        loaded.value.llm_wait_status_seconds != std::vector<double>({30, 90}) ||
        loaded.value.embedding_ollama_remote_base_urls != std::vector<std::string>({"a", "b"}) ||
        loaded.diagnostics.size() != 2)
        return 3;
    {
        std::ofstream output(path);
        output << "[budget\ninvalid";
    }
    auto invalid = load_runtime_config(path);
    if (invalid.code != LoadCode::malformed || invalid.line == 0 ||
        invalid.value.max_lines_to_read != 2000)
        return 4;
    loaded.value.max_lines_to_read = 99;
    auto retained = owner.read();
    if (retained.code != LoadCode::loaded || retained.value.max_lines_to_read != 1024 ||
        retained.diagnostics.size() != 2 || owner.value().max_lines_to_read != 1024)
        return 5;
    Owner second(path);
    if (second.read().code != LoadCode::malformed || second.value().max_lines_to_read != 2000)
        return 6;
    auto default_receipt = Owner("").dialogue();
    auto* default_config = std::get_if<DialogueConfig>(&default_receipt);
    if (!default_config || default_config->source != LoadCode::missing ||
        default_config->request_ms != 600000 || default_config->compact_ms != 180000 ||
        default_config->fallback_output != 4096)
        return 7;
    auto original = owner.dialogue();
    auto* original_failure = std::get_if<DialogueConfigFailure>(&original);
    if (!original_failure || original_failure->code != DialogueConfigCode::field_diagnostics ||
        original_failure->source != LoadCode::loaded || original_failure->diagnostics.size() != 2)
        return 8;
    auto malformed = second.dialogue();
    auto* malformed_failure = std::get_if<DialogueConfigFailure>(&malformed);
    if (!malformed_failure || malformed_failure->code != DialogueConfigCode::load ||
        malformed_failure->source != LoadCode::malformed || !malformed_failure->line)
        return 9;
    auto refused = [&](std::string config, DialogueConfigCode expected) {
        {
            std::ofstream output(path);
            output << config;
        }
        auto receipt = Owner(path).dialogue();
        auto* failure = std::get_if<DialogueConfigFailure>(&receipt);
        return failure && failure->source == LoadCode::loaded && failure->code == expected;
    };
    if (!refused("[llm]\nrequest_timeout_seconds=0.0009\n", DialogueConfigCode::request_timeout) ||
        !refused("[llm]\ncompaction_timeout_seconds=4294968\n",
                 DialogueConfigCode::compact_timeout) ||
        !refused("[llm]\ncompaction_timeout_seconds=0\n", DialogueConfigCode::compact_timeout) ||
        !refused("[llm]\nmax_output_recovery_attempts=-1\n",
                 DialogueConfigCode::recovery_attempts) ||
        !refused("[budget]\ncontext_margin_min=-1\n", DialogueConfigCode::context_margin) ||
        !refused("[budget]\nfallback_max_output_tokens=0\n", DialogueConfigCode::fallback_output))
        return 10;
    {
        std::ofstream output(path);
        output
            << "[budget]\ncontext_margin_min=0\nfallback_max_output_tokens=1\n"
               "[llm]\nrequest_timeout_seconds=0.001\ncompaction_timeout_seconds=4294967\nmax_output_recovery_attempts=0\n";
    }
    Owner valid_owner(path);
    auto admitted = valid_owner.dialogue();
    auto* config = std::get_if<DialogueConfig>(&admitted);
    if (!config || config->source != LoadCode::loaded || config->request_ms != 1 ||
        config->compact_ms != 4294967000U || config->context_margin != 0 ||
        config->fallback_output != 1 || config->recovery_attempts != 0)
        return 11;
    {
        std::ofstream output(path);
        output << "[llm]\ncompaction_timeout_seconds=-1\n";
    }
    auto unchanged = valid_owner.dialogue();
    auto* unchanged_config = std::get_if<DialogueConfig>(&unchanged);
    if (!unchanged_config || unchanged_config->compact_ms != 4294967000U)
        return 12;
}
