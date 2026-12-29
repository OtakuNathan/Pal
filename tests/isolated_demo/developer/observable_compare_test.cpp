#include "observable_compare.hpp"
#include "evidence_compare.hpp"
#include "test_support.hpp"

#include <stdexcept>
#include <utility>

using namespace pal::native_v1;
using namespace pal::native_v1::demo;
namespace {
FixtureCorpus const corpus{
    {Replay::ordinary, Wire::openai_completion}, "fixture", std::string(64, 'a')};
struct Reader : EvidenceReader {
    EvidenceOrigin origin;
    std::vector<EvidenceRecord> records;
    std::size_t cursor = 0;
    Reader(EvidenceOrigin o, std::vector<EvidenceRecord> r) : origin(o), records(std::move(r)) {}
    EvidenceHeader header() const override {
        return {origin, corpus.selection, corpus.sha256};
    }
    std::optional<EvidenceRecord> next() override {
        if (cursor == records.size())
            return std::nullopt;
        return records[cursor++];
    }
};
EvidenceRecord row(EvidenceLane lane, std::uint64_t ordinal, std::string payload) {
    return {{1, lane, ordinal}, {}, std::move(payload)};
}
std::vector<EvidenceRecord> native_rows() {
    return {
        row(EvidenceLane::resident, 1, R"([null,null,null,"queued_user",null,null,"message-1"])"),
        row(EvidenceLane::tool, 1, R"(["turn-1",1,1,"issue","call_1","read",{"name":"alpha"}])"),
        row(EvidenceLane::tool, 2, R"(["turn-1",1,1,"result","call_1","read",{"text":"ok"}])"),
        row(EvidenceLane::outbox, 1,
            R"(["turn-1",1,1,"accepted","reply-1",{"binding":"binding:1"},"answer"])"),
        row(EvidenceLane::delivery, 1,
            R"(["turn-1",1,1,"delivered","reply-1",{"delivered":true}])"),
        row(EvidenceLane::closure, 1,
            R"(["turn-1",1,null,"completed","closed","saved",null,"applied",false])")};
}
std::vector<EvidenceRecord> reference_rows() {
    return {
        row(EvidenceLane::resident, 1,
            R"(["turn-1",null,null,"queued_user",null,null,"message-1"])"),
        row(EvidenceLane::resident, 2, R"(["turn-1",1,null,"reserved",null,null,"chat"])"),
        row(EvidenceLane::tool, 1, R"(["turn-1",null,1,"issue","call_1","read",{"name":"alpha"}])"),
        row(EvidenceLane::tool, 2,
            R"(["turn-1",null,1,"result","call_1","read",{"value":{"text":"ok"},"outcome":"return","call_id":"call_1","incarnation":1}])"),
        row(EvidenceLane::outbox, 1,
            R"(["turn-1",null,1,"accepted","reply-1",{"endpoint":"reference-offline"},"answer"])"),
        row(EvidenceLane::delivery, 1,
            R"(["turn-1",null,1,"delivered","reply-1",{"endpoint":"reference-offline"}])"),
        row(EvidenceLane::closure, 1,
            R"(["turn-1",1,1,"completed","closed","saved",null,"applied",false])")};
}
ObservableComparison compare(std::vector<EvidenceRecord> a, std::vector<EvidenceRecord> b) {
    Reader left{EvidenceOrigin::native, std::move(a)},
        right{EvidenceOrigin::reference, std::move(b)};
    return compare_observables(left, right, corpus, "/private/native-root",
                               "/private/reference-root");
}
} // namespace
int main() {
    auto a = native_rows(), b = reference_rows();
    demo_test::require(compare(a, b).matched,
                       "different internal traces and typed envelopes agree externally");
    b[4].payload =
        R"(["turn-1",null,1,"accepted","reply-1",{"endpoint":"reference-offline"},"wrong answer"])";
    demo_test::require(!compare(a, b).matched, "different reply is not normalized away");
    b = reference_rows();
    b[2].payload = R"(["turn-1",null,1,"issue","call_1","read",{"name":"beta"}])";
    demo_test::require(!compare(a, b).matched, "different call arguments are observable");
    b = reference_rows();
    b.erase(b.begin() + 3);
    demo_test::require(!compare(a, b).matched, "missing tool outcome is a difference");
    b = reference_rows();
    b.back().payload =
        R"(["turn-1",1,1,"completed","closed","not_attempted",null,"applied",false])";
    demo_test::require(!compare(a, b).matched, "checkpoint disposition is retained");
    b = reference_rows();
    b[3].payload =
        R"(["turn-1",null,1,"result","call_1","read",{"value":{"text":"ok"},"outcome":"return","call_id":"call_other","incarnation":1}])";
    bool rejected = false;
    try {
        (void)compare(a, b);
    } catch (std::runtime_error const&) {
        rejected = true;
    }
    demo_test::require(rejected, "a mismatched tool result wrapper cannot manufacture equality");
    a = {
        row(EvidenceLane::history, 1, R"(["turn-1",1,null,"round",[]])"),
        row(EvidenceLane::history, 2,
            R"(["turn-1",1,null,"close",[{"turn_id":"msg:1","state":"settled","messages":[{"role":"assistant","state":"complete","semantic_kind":"assistant_reply","prompt_region":"unspecified","message_id":"local-A","replay":null,"metadata":{"conversation_timestamp":"time-A","committed_items":[{"item_kind":"message","item_id":"local-A:0"}]},"parts":[{"kind":"text","text":"answer"}]}]}]])")};
    b = {row(
        EvidenceLane::history, 1,
        R"(["turn-1",1,1,"close",[{"turn_id":"msg:1","state":"settled","messages":[{"role":"assistant","state":"complete","semantic_kind":"assistant_reply","prompt_region":"unspecified","message_id":"local-B","replay":null,"instruction_scope":"persistent","metadata":{"conversation_timestamp":"time-B","committed_items":[{"item_kind":"message","item_id":"local-B:0"}]},"parts":[{"text":"answer"}]}]}]])")};
    demo_test::require(
        compare(a, b).matched,
        "history retains content but ignores private round cuts and self-generated message namespace");
    auto text_at = b[0].payload.find("answer");
    b[0].payload.replace(text_at, 6, "wrong!");
    demo_test::require(!compare(a, b).matched, "changed committed L1 content is observable");
    b[0].payload.replace(text_at, 6, "answer");
    auto id_at = b[0].payload.find("local-B:0");
    b[0].payload.replace(id_at, 9, "provider-id");
    demo_test::require(!compare(a, b).matched, "provider item identity is not ignored");
    a = {row(
        EvidenceLane::provider, 1,
        R"(["turn-1",1,1,["json",{"messages":[{"role":"system","content":"<pal_defaults key=\"memory_guide\">For original dialogue removed by compact or reset, look in /private/native-root/data/conversation-history.</pal_defaults>"}]}],[],[],null,{"request_id":"llm_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","wire_shape":"openai_completion","stream":true}])")};
    b = a;
    auto root_at = b[0].payload.find("native-root");
    b[0].payload.replace(root_at, 11, "reference-root");
    auto request_at = b[0].payload.find("llm_aaaa");
    b[0].payload.replace(request_at + 4, 32, std::string(32, 'b'));
    demo_test::require(
        compare(a, b).matched,
        "only the exact generated archive path and request identity are private to each fixture");
    auto stream_at = b[0].payload.find("true");
    b[0].payload.replace(stream_at, 4, "false");
    demo_test::require(!compare(a, b).matched,
                       "provider route and request semantics remain observable");
    auto second = b.front();
    second.id.ordinal = 2;
    auto original = a.front();
    original.id.ordinal = 2;
    a.push_back(original);
    b.push_back(second);
    b.back().payload.replace(b.back().payload.find("system"), 6, "user");
    auto mismatch = compare(a, b);
    demo_test::require(!mismatch.matched && mismatch.differences.size() == 2,
                       "repeated route difference must not hide later role drift");
    demo_test::require(mismatch.differences[0].find("stream (value) x2") != std::string::npos &&
                           mismatch.differences[1].find("provider #2[2][1].messages[0].role") !=
                               std::string::npos,
                       "bounded diagnostics retain first ordinal and occurrence count");
    demo_test::require(!mismatch.truncated, "two distinct paths fit in the diagnostic budget");
    a.resize(1);
    b = a;
    auto fields = a[0].payload.find("[]");
    std::string left = "[0", right = "[1";
    for (std::size_t i = 0; i < kMaxDifferences; ++i) {
        left += ",0";
        right += ",1";
    }
    a[0].payload.replace(fields, 2, left + "]");
    b[0].payload.replace(fields, 2, right + "]");
    auto bounded = compare(a, b);
    demo_test::require(!bounded.matched && bounded.truncated &&
                           bounded.differences.size() == kMaxDifferences,
                       "bounded path report exposes truncation without accepting mismatched input");
    return demo_test::finish();
}
