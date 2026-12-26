// Verifier probe for the frozen corpus C++ surface
// (include/pal_native/fixture_contract.hpp: select_fixture, read_fixture_input).
//
// usage: corpus_probe <select|enumerate|enumerate_twice|index> <script> <wire> [index]
//
// Ingress fields are emitted as lowercase hex so that escaped, quoted, tab or
// newline content round-trips exactly; the verifier decodes them itself.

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

void emit_hex(std::string_view const bytes) {
    static char const* digits = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (char const ch : bytes) {
        auto const byte = static_cast<unsigned char>(ch);
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 0x0fu]);
    }
    std::cout << text;
}

void emit_input(std::size_t const index, pal::native_v1::FixtureInput const& input) {
    std::cout << index << '\t';
    emit_hex(input.message_id);
    std::cout << '\t';
    emit_hex(input.text.value());
    std::cout << '\t';
    emit_hex(input.binding);
    std::cout << '\n';
}

// Reads the indexed envelope directly: the driver's own access pattern.
bool fetch(pal::native_v1::FixtureCorpus const& corpus, std::size_t const index,
           pal::native_v1::FixtureInput& out) {
    std::optional<pal::native_v1::FixtureInput> const input = pal::native_v1::read_fixture_input(corpus, index);
    if (!input) return false;
    out = *input;
    return true;
}

void enumerate(pal::native_v1::FixtureCorpus const& corpus) {
    for (std::size_t index = 0;; ++index) {
        pal::native_v1::FixtureInput input;
        if (!fetch(corpus, index, input)) {
            std::cout << "end\n";
            return;
        }
        emit_input(index, input);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: corpus_probe <select|enumerate|enumerate_twice|index> <script> <wire> [index]\n";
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
        pal::native_v1::FixtureCorpus const corpus = pal::native_v1::select_fixture(selection);
        if (mode == "select") {
            std::cout << corpus.file.string() << '\t' << corpus.sha256 << '\n';
            return 0;
        }
        if (mode == "enumerate") {
            enumerate(corpus);
            return 0;
        }
        if (mode == "enumerate_twice") {
            enumerate(corpus);
            std::cout << "--\n";
            enumerate(corpus);
            return 0;
        }
        if (mode == "index") {
            if (argc != 5) {
                std::cerr << "index mode needs one index\n";
                return 2;
            }
            std::size_t const index = static_cast<std::size_t>(std::strtoull(argv[4], nullptr, 10));
            pal::native_v1::FixtureInput input;
            if (!fetch(corpus, index, input)) {
                std::cout << "nullopt\n";
                return 0;
            }
            std::cout << "present\t";
            emit_hex(input.message_id);
            std::cout << '\t';
            emit_hex(input.text.value());
            std::cout << '\t';
            emit_hex(input.binding);
            std::cout << '\n';
            return 0;
        }
        std::cerr << "unknown mode " << mode << "\n";
        return 2;
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << "\n";
        return 1;
    }
}
