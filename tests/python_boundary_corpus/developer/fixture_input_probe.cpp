// Developer probe for the corpus C++ surface: selects one authored package and
// enumerates its indexed ingress view exactly as a native driver would consume it.
//
// usage: fixture_input_probe <select|enumerate> <script> <wire>
// The packages directory comes from PAL_NATIVE_CORPUS_ROOT, as select_fixture does.

#include "pal_native/fixture_contract.hpp"

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct NamedReplay {
    std::string_view name;
    pal::native_v1::Replay value;
};

constexpr NamedReplay kReplays[] = {
    {"ordinary", pal::native_v1::Replay::ordinary},
    {"priority_and_barriers", pal::native_v1::Replay::priority_and_barriers},
    {"stale_teardown", pal::native_v1::Replay::stale_teardown},
    {"stop_before_accept", pal::native_v1::Replay::stop_before_accept},
    {"stop_after_accept", pal::native_v1::Replay::stop_after_accept},
    {"restart", pal::native_v1::Replay::restart},
    {"revoked_tool", pal::native_v1::Replay::revoked_tool},
    {"outbox_rejection", pal::native_v1::Replay::outbox_rejection},
    {"remote_failure", pal::native_v1::Replay::remote_failure},
    {"transport_loss", pal::native_v1::Replay::transport_loss},
    {"long_history", pal::native_v1::Replay::long_history},
};

bool parse_replay(std::string_view const name, pal::native_v1::Replay& out) {
    for (NamedReplay const& entry : kReplays) {
        if (entry.name == name) {
            out = entry.value;
            return true;
        }
    }
    return false;
}

bool parse_wire(std::string_view const name, pal::native_v1::Wire& out) {
    if (name == "openai_completion") {
        out = pal::native_v1::Wire::openai_completion;
        return true;
    }
    if (name == "anthropic_messages") {
        out = pal::native_v1::Wire::anthropic_messages;
        return true;
    }
    return false;
}

void emit(std::string_view const field) {
    // Ingress fields are tab/newline free in every authored package; reject
    // anything else rather than hiding a probe encoding fault.
    if (field.find_first_of("\t\n") != std::string_view::npos) {
        throw std::runtime_error("ingress field contains a probe separator");
    }
    std::cout << field;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: fixture_input_probe <select|enumerate> <script> <wire>\n";
        return 2;
    }
    std::string_view const mode = argv[1];
    pal::native_v1::ReplayInput selection{};
    if (!parse_replay(argv[2], selection.script)) {
        std::cerr << "unknown script " << argv[2] << "\n";
        return 2;
    }
    if (!parse_wire(argv[3], selection.wire)) {
        std::cerr << "unknown wire " << argv[3] << "\n";
        return 2;
    }
    try {
        pal::native_v1::FixtureCorpus corpus = pal::native_v1::select_fixture(selection);
        if (mode == "select") {
            std::cout << corpus.file.string() << "\t" << corpus.sha256 << "\n";
            return 0;
        }
        if (mode != "enumerate") {
            std::cerr << "unknown mode " << mode << "\n";
            return 2;
        }
        for (std::size_t index = 0;; ++index) {
            std::optional<pal::native_v1::FixtureInput> const input = pal::native_v1::read_fixture_input(corpus, index);
            if (!input) {
                std::cout << "end\n";
                return 0;
            }
            std::cout << index << "\t";
            emit(input->message_id);
            std::cout << "\t";
            emit(input->text.value());
            std::cout << "\t";
            emit(input->binding);
            std::cout << "\n";
        }
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << "\n";
        return 1;
    }
}
