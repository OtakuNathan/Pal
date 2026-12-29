// Immutable offline fixture corpus: selection, verification and indexed ingress.
//
// This translation unit implements the corpus half of the frozen
// include/pal_native/fixture_contract.hpp contract. The package bytes themselves are
// authored by corpus/author_corpus.py; both sessions read the SAME verified file,
// never a regenerated fixture. The C++ side exposes only the indexed ingress view
// (read_fixture_input), so it verifies the digest, the selection header, stream
// grouping and every ingress record it can expose; the Python reader verifies the
// remaining stream schemas and correlations over the identical bytes.
//
// A selection resolves to <packages>/<script>.<wire>.<sha256>.palcorpus, so the
// expected digest is carried by the immutable content-addressed file name and no
// mutable index or second generator exists. PAL_NATIVE_CORPUS_ROOT (or the
// PAL_NATIVE_CORPUS_PACKAGES compile definition) names the packages directory.

#include "pal_native/fixture_contract.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace pal::native_v1 {
namespace {

constexpr std::string_view kMagic = "#pal-native-corpus/1";
constexpr std::string_view kSuffix = ".palcorpus";
constexpr std::string_view kPackagesEnv = "PAL_NATIVE_CORPUS_ROOT";
constexpr std::string_view kStreamNames[] = {
    "ingress",        "tool_schemas",        "provider_frames",
    "tool_responses", "transport_responses", "schedule"};

std::string_view script_name(Replay script) {
    switch (script) {
    case Replay::ordinary:
        return "ordinary";
    case Replay::priority_and_barriers:
        return "priority_and_barriers";
    case Replay::stale_teardown:
        return "stale_teardown";
    case Replay::stop_before_accept:
        return "stop_before_accept";
    case Replay::stop_after_accept:
        return "stop_after_accept";
    case Replay::restart:
        return "restart";
    case Replay::revoked_tool:
        return "revoked_tool";
    case Replay::outbox_rejection:
        return "outbox_rejection";
    case Replay::remote_failure:
        return "remote_failure";
    case Replay::transport_loss:
        return "transport_loss";
    case Replay::long_history:
        return "long_history";
    }
    throw std::runtime_error("unknown replay script");
}

std::string_view wire_name(Wire wire) {
    switch (wire) {
    case Wire::openai_completion:
        return "openai_completion";
    case Wire::anthropic_messages:
        return "anthropic_messages";
    }
    throw std::runtime_error("unknown wire shape");
}

// ---------------------------------------------------------------- SHA-256 ---
// Self-contained because the contract requires content-addressed verification
// and no crypto dependency is pinned for this isolated experiment.

class Sha256 final {
  public:
    Sha256() {
        state_ = kInitial;
    }

    void update(std::string_view bytes) noexcept {
        total_ += bytes.size();
        for (char ch : bytes) {
            buffer_[length_++] = static_cast<std::uint8_t>(ch);
            if (length_ == buffer_.size()) {
                compress();
                length_ = 0;
            }
        }
    }

    std::string hex() noexcept {
        std::uint64_t const bits = total_ * 8;
        buffer_[length_++] = 0x80;
        if (length_ > 56) {
            while (length_ < buffer_.size())
                buffer_[length_++] = 0;
            compress();
            length_ = 0;
        }
        while (length_ < 56)
            buffer_[length_++] = 0;
        for (std::size_t index = 0; index < 8; ++index) {
            buffer_[56 + index] = static_cast<std::uint8_t>(bits >> (56 - 8 * index));
        }
        compress();
        static char const* digits = "0123456789abcdef";
        std::string text;
        text.reserve(64);
        for (std::uint32_t word : state_) {
            for (int shift = 28; shift >= 0; shift -= 4)
                text.push_back(digits[(word >> shift) & 0xfu]);
        }
        return text;
    }

  private:
    static constexpr std::array<std::uint32_t, 8> kInitial = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                                                              0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                                                              0x1f83d9abu, 0x5be0cd19u};
    static constexpr std::array<std::uint32_t, 64> kRound = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
        0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
        0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
        0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
        0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
        0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
        0xc67178f2u};

    static std::uint32_t rotr(std::uint32_t value, int shift) noexcept {
        return (value >> shift) | (value << (32 - shift));
    }

    void compress() noexcept {
        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t index = 0; index < 16; ++index) {
            schedule[index] = (static_cast<std::uint32_t>(buffer_[4 * index]) << 24) |
                              (static_cast<std::uint32_t>(buffer_[4 * index + 1]) << 16) |
                              (static_cast<std::uint32_t>(buffer_[4 * index + 2]) << 8) |
                              static_cast<std::uint32_t>(buffer_[4 * index + 3]);
        }
        for (std::size_t index = 16; index < 64; ++index) {
            std::uint32_t const s0 = rotr(schedule[index - 15], 7) ^
                                     rotr(schedule[index - 15], 18) ^ (schedule[index - 15] >> 3);
            std::uint32_t const s1 = rotr(schedule[index - 2], 17) ^ rotr(schedule[index - 2], 19) ^
                                     (schedule[index - 2] >> 10);
            schedule[index] = schedule[index - 16] + s0 + schedule[index - 7] + s1;
        }
        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (std::size_t index = 0; index < 64; ++index) {
            std::uint32_t const s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            std::uint32_t const ch = (e & f) ^ (~e & g);
            std::uint32_t const t1 = h + s1 + ch + kRound[index] + schedule[index];
            std::uint32_t const s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            std::uint32_t const maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t const t2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t length_ = 0;
    std::uint64_t total_ = 0;
};

// ------------------------------------------------------------------ lines ---

struct Line {
    std::string_view tag;
    std::string_view body;
};

Line split_line(std::string_view const text, std::filesystem::path const& file,
                std::size_t number) {
    std::size_t const tab = text.find('\t');
    if (tab == std::string_view::npos) {
        throw std::runtime_error(file.string() + ": line " + std::to_string(number) +
                                 ": missing TAB separator");
    }
    return Line{text.substr(0, tab), text.substr(tab + 1)};
}

std::string line_name(std::filesystem::path const& file, std::size_t number,
                      std::string_view what) {
    return file.string() + ": line " + std::to_string(number) + ": " + std::string(what);
}

// One immutable package opened for a single sequential scan.
class PackageScan final {
  public:
    explicit PackageScan(std::filesystem::path file)
        : file_(std::move(file)), input_(file_, std::ios::binary) {
        if (!input_)
            throw std::runtime_error(file_.string() + ": cannot open fixture package");
    }

    // Reads the next LF-terminated line into text(); returns false at clean EOF.
    bool next() {
        if (!std::getline(input_, line_))
            return false;
        if (input_.eof())
            throw std::runtime_error(file_.string() + ": package lines must end with LF");
        if (input_.bad())
            throw std::runtime_error(file_.string() + ": read error");
        ++number_;
        return true;
    }

    std::string_view text() const noexcept {
        return line_;
    }
    std::size_t number() const noexcept {
        return number_;
    }
    std::filesystem::path const& file() const noexcept {
        return file_;
    }

  private:
    std::filesystem::path file_;
    std::ifstream input_;
    std::string line_;
    std::size_t number_ = 0;
};

// The canonical header line this corpus format authors; a package whose header
// differs is not this selection, so it fails before any input is exposed.
std::string canonical_header(std::string_view script, std::string_view wire) {
    std::string header = "{\"format\":1,\"script\":\"";
    header.append(script);
    header.append("\",\"wire\":\"");
    header.append(wire);
    header.append("\",\"streams\":[");
    bool first = true;
    for (std::string_view const stream : kStreamNames) {
        if (!first)
            header.push_back(',');
        first = false;
        header.push_back('"');
        header.append(stream);
        header.push_back('"');
    }
    header.append("]}");
    return header;
}

// ---------------------------------------------------------------- ingress ---

bool is_blank(std::string_view const text) noexcept {
    return std::all_of(text.begin(), text.end(), [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
    });
}

// Strict reader for one canonical ingress record. The record has exactly the
// three declared string members in order; anything else is a malformed package.
class IngressReader final {
  public:
    IngressReader(std::string_view body, std::string where)
        : body_(body), where_(std::move(where)) {}

    FixtureInput read() {
        expect("{\"message_id\":");
        FixtureInput input;
        input.message_id = read_string();
        expect(",\"text\":");
        input.text = read_string();
        expect(",\"binding\":");
        input.binding = read_string();
        expect("}");
        if (position_ != body_.size())
            fail("trailing bytes after ingress record");
        if (is_blank(input.message_id))
            fail("message_id must be non-empty");
        if (is_blank(*input.text))
            fail("text must be non-empty");
        if (is_blank(input.binding))
            fail("binding must be non-empty");
        return input;
    }

  private:
    [[noreturn]] void fail(std::string_view what) const {
        throw std::runtime_error(where_ + ": " + std::string(what));
    }

    void expect(std::string_view const literal) {
        if (body_.compare(position_, literal.size(), literal) != 0)
            fail("unexpected ingress record shape");
        position_ += literal.size();
    }

    static int hex_value(char ch) noexcept {
        if (ch >= '0' && ch <= '9')
            return ch - '0';
        if (ch >= 'a' && ch <= 'f')
            return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F')
            return ch - 'A' + 10;
        return -1;
    }

    std::uint32_t read_hex4() {
        if (position_ + 4 > body_.size())
            fail("truncated \\u escape");
        std::uint32_t value = 0;
        for (int index = 0; index < 4; ++index) {
            int const digit = hex_value(body_[position_++]);
            if (digit < 0)
                fail("invalid \\u escape");
            value = (value << 4) | static_cast<std::uint32_t>(digit);
        }
        return value;
    }

    static void append_utf8(std::string& out, std::uint32_t point) {
        if (point < 0x80) {
            out.push_back(static_cast<char>(point));
        } else if (point < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (point >> 6)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3f)));
        } else if (point < 0x10000) {
            out.push_back(static_cast<char>(0xe0 | (point >> 12)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xf0 | (point >> 18)));
            out.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3f)));
        }
    }

    std::string read_string() {
        if (position_ >= body_.size() || body_[position_] != '"')
            fail("expected a JSON string");
        ++position_;
        std::string out;
        while (true) {
            if (position_ >= body_.size())
                fail("unterminated JSON string");
            char const ch = body_[position_++];
            if (ch == '"')
                return out;
            if (static_cast<unsigned char>(ch) < 0x20)
                fail("unescaped control character in JSON string");
            if (ch != '\\') {
                out.push_back(ch);
                continue;
            }
            if (position_ >= body_.size())
                fail("unterminated escape");
            char const escape = body_[position_++];
            switch (escape) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                std::uint32_t point = read_hex4();
                if (point >= 0xd800 && point <= 0xdbff) {
                    if (body_.compare(position_, 2, "\\u") != 0)
                        fail("unpaired UTF-16 surrogate");
                    position_ += 2;
                    std::uint32_t const low = read_hex4();
                    if (low < 0xdc00 || low > 0xdfff)
                        fail("unpaired UTF-16 surrogate");
                    point = 0x10000 + ((point - 0xd800) << 10) + (low - 0xdc00);
                } else if (point >= 0xdc00 && point <= 0xdfff) {
                    fail("unpaired UTF-16 surrogate");
                }
                append_utf8(out, point);
                break;
            }
            default:
                fail("invalid JSON escape");
            }
        }
    }

    std::string_view body_;
    std::string where_;
    std::size_t position_ = 0;
};

// --------------------------------------------------------------- packages ---

std::filesystem::path packages_root() {
    if (char const* configured = std::getenv(kPackagesEnv.data());
        configured != nullptr && *configured != '\0') {
        return std::filesystem::path(configured);
    }
#ifdef PAL_NATIVE_CORPUS_PACKAGES
    return std::filesystem::path(PAL_NATIVE_CORPUS_PACKAGES);
#else
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
           "tests/native_support/corpus/packages";
#endif
}

bool is_digest(std::string_view const text) noexcept {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}

std::string digest_of(std::filesystem::path const& file) {
    PackageScan scan(file);
    Sha256 sha;
    while (scan.next()) {
        sha.update(scan.text());
        sha.update("\n");
    }
    return sha.hex();
}

// Verifies digest, selection header, stream grouping and every exposed ingress
// record; returns the number of ingress envelopes.
std::size_t verify_package(std::filesystem::path const& file, std::string_view script,
                           std::string_view wire, std::string_view expected) {
    std::string const actual = digest_of(file);
    if (actual != expected) {
        throw std::runtime_error(file.string() + ": SHA-256 " + actual +
                                 " does not match expected " + std::string(expected));
    }
    PackageScan scan(file);
    if (!scan.next())
        throw std::runtime_error(file.string() + ": empty fixture package");
    Line const header = split_line(scan.text(), file, scan.number());
    if (header.tag != kMagic)
        throw std::runtime_error(line_name(file, scan.number(), "not a corpus package header"));
    if (std::string_view(header.body) != canonical_header(script, wire)) {
        throw std::runtime_error(
            line_name(file, scan.number(), "package header does not match the selection"));
    }
    std::size_t ingress = 0, schemas = 0, frames = 0, rank = 0;
    std::set<std::string, std::less<>> message_ids;
    while (scan.next()) {
        Line const line = split_line(scan.text(), file, scan.number());
        std::size_t const index =
            std::distance(std::begin(kStreamNames),
                          std::find(std::begin(kStreamNames), std::end(kStreamNames), line.tag));
        if (index == std::size(kStreamNames)) {
            throw std::runtime_error(line_name(file, scan.number(), "unknown stream tag"));
        }
        if (index < rank)
            throw std::runtime_error(
                line_name(file, scan.number(), "streams are not grouped in order"));
        rank = index;
        if (index == 0) {
            FixtureInput input =
                IngressReader(line.body, line_name(file, scan.number(), "malformed ingress record"))
                    .read();
            if (!message_ids.emplace(std::move(input.message_id)).second) {
                throw std::runtime_error(
                    line_name(file, scan.number(), "duplicate ingress message_id"));
            }
            ++ingress;
        } else if (index == 1) {
            ++schemas;
        } else if (index == 2) {
            ++frames;
        }
    }
    if (ingress == 0)
        throw std::runtime_error(file.string() + ": package has no ingress records");
    if (schemas == 0)
        throw std::runtime_error(file.string() + ": package has no tool_schemas records");
    if (frames == 0)
        throw std::runtime_error(file.string() + ": package has no provider_frames records");
    return ingress;
}

} // namespace

FixtureCorpus select_fixture(ReplayInput selection) {
    std::string const script(script_name(selection.script));
    std::string const wire(wire_name(selection.wire));
    std::filesystem::path const root = packages_root();
    std::error_code error;
    if (!std::filesystem::is_directory(root, error)) {
        throw std::runtime_error(root.string() + ": fixture packages directory is missing");
    }
    std::string const prefix = script + "." + wire + ".";
    std::optional<std::filesystem::path> found;
    std::string digest;
    for (std::filesystem::directory_iterator entry(root, error), end; entry != end;
         entry.increment(error)) {
        if (error)
            break;
        std::string const name = entry->path().filename().string();
        if (name.size() != prefix.size() + 64 + kSuffix.size() ||
            name.compare(0, prefix.size(), prefix) != 0 ||
            name.compare(name.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) {
            continue;
        }
        std::string_view const middle(name.data() + prefix.size(), 64);
        if (!is_digest(middle))
            continue;
        if (found) {
            throw std::runtime_error(root.string() + ": ambiguous corpus slice for " + script +
                                     "/" + wire);
        }
        found = entry->path();
        digest = std::string(middle);
    }
    if (error) {
        throw std::runtime_error(root.string() +
                                 ": cannot list fixture packages: " + error.message());
    }
    if (!found) {
        throw std::runtime_error(root.string() + ": missing corpus slice for " + script + "/" +
                                 wire);
    }
    verify_package(*found, script, wire, digest);
    return FixtureCorpus{selection, *found, digest};
}

std::optional<FixtureInput> read_fixture_input(FixtureCorpus const& corpus, std::size_t index) {
    std::string const script(script_name(corpus.selection.script));
    std::string const wire(wire_name(corpus.selection.wire));
    PackageScan scan(corpus.file);
    if (!scan.next())
        throw std::runtime_error(corpus.file.string() + ": empty fixture package");
    Line const header = split_line(scan.text(), corpus.file, scan.number());
    if (header.tag != kMagic || std::string_view(header.body) != canonical_header(script, wire)) {
        throw std::runtime_error(
            line_name(corpus.file, scan.number(), "package header does not match the selection"));
    }
    std::size_t seen = 0;
    while (scan.next()) {
        Line const line = split_line(scan.text(), corpus.file, scan.number());
        if (line.tag != kStreamNames[0]) {
            if (seen == 0) {
                throw std::runtime_error(
                    line_name(corpus.file, scan.number(), "package has no ingress records"));
            }
            break; // all six streams are grouped: the ingress view has ended.
        }
        FixtureInput input = IngressReader(line.body, line_name(corpus.file, scan.number(),
                                                                "malformed ingress record"))
                                 .read();
        if (seen == index)
            return input;
        ++seen;
    }
    return std::nullopt;
}

} // namespace pal::native_v1
