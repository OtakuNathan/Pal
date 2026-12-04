// Developer test for the native effect port edge machinery: bounded capacity,
// ticket/handle validation, generation cancellation, fixture gates, evidence capture
// and the two-stage close report. Runs over the owner seam with a fake interpreter,
// which never replaces the production Portal binding.

#include "fake_owner.hpp"

#include "edge/edge_session.hpp"
#include "edge/sha256.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <variant>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                                     \
    do {                                                                                     \
        if (!(condition)) {                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);         \
            ++failures;                                                                      \
        }                                                                                    \
    } while (false)

using namespace pal::native_v1;
using pal::native_v1::edge::test::FakeOwner;

std::string const kCorpusBytes = "pal-native fixture slice v1\nselector=ordinary\n";

struct Workspace {
    std::filesystem::path base;

    explicit Workspace(std::string const& name) {
        static int counter = 0;
        base = std::filesystem::temp_directory_path() /
               ("pal-edge-" + name + "-" + std::to_string(++counter) + "-" +
                   std::to_string(static_cast<long>(::getpid())));
        std::filesystem::create_directories(base / "corpus");
        std::filesystem::create_directories(base / "root");
        std::filesystem::create_directories(base / "evidence");
        std::ofstream(base / "corpus" / "slice.palcorpus", std::ios::binary) << kCorpusBytes;
    }

    ~Workspace() {
        std::error_code error;
        std::filesystem::remove_all(base, error);
    }

    std::filesystem::path corpus_file() const { return base / "corpus" / "slice.palcorpus"; }
    std::string digest() const { return edge::sha256_file_hex(corpus_file()); }

    FixtureCorpus corpus() const {
        return FixtureCorpus{ReplayInput{Replay::ordinary, Wire::openai_completion}, corpus_file(),
            digest()};
    }

    EdgeConfig config(std::size_t capacity) const {
        return EdgeConfig{corpus(), base / "root", base / "evidence", capacity};
    }
};

template <class Terminal>
class Sink {
public:
    void operator()(Terminal terminal) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            items_.push_back(std::move(terminal));
        }
        cv_.notify_all();
    }

    std::optional<Terminal> next() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::seconds(10), [this] { return !items_.empty(); })) {
            return std::nullopt;
        }
        Terminal value = std::move(items_.front());
        items_.erase(items_.begin());
        return value;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Terminal> items_;
};

Ticket ticket(std::string turn = "turn:1", std::uint64_t generation = 1, std::uint64_t sequence = 1) {
    return Ticket{Lease{std::move(turn), TurnKind::chat, generation}, sequence};
}

template <class Terminal>
std::function<void(Terminal)> collector(Sink<Terminal>& sink) {
    return [&sink](Terminal value) { sink(std::move(value)); };
}

Effect open_effect(Sink<Terminal<Open>>& sink, Ticket t = ticket()) {
    return Request<Open>{t, Open{UserInput{"msg:1", "hello", "binding:1"}}, collector(sink)};
}

Effect generate_effect(Sink<Terminal<Generate>>& sink, Ticket t = ticket()) {
    return Request<Generate>{t, Generate{}, collector(sink)};
}

Effect accept_effect(Sink<Terminal<Accept>>& sink, DraftRef draft, Ticket t = ticket()) {
    return Request<Accept>{t, Accept{draft}, collector(sink)};
}

Effect seal_effect(Sink<Terminal<SealRound>>& sink, BatchRef batch, Ticket t = ticket()) {
    return Request<SealRound>{t, SealRound{batch}, collector(sink)};
}

Effect invoke_effect(Sink<Terminal<Invoke>>& sink, BatchRef batch, CallId id, Ticket t = ticket()) {
    return Request<Invoke>{t, Invoke{batch, std::move(id), {0, 1, 0}}, collector(sink)};
}

Effect reply_effect(Sink<Terminal<Reply>>& sink, TextRef text, Ticket t = ticket()) {
    return Request<Reply>{t, Reply{text}, collector(sink)};
}

Effect present_effect(Sink<Terminal<PresentUpdate>>& sink, MidTextRef text, Ticket t = ticket()) {
    return Request<PresentUpdate>{t, PresentUpdate{text}, collector(sink)};
}

Effect close_effect(Sink<CloseReceipt>& sink, Ticket t = ticket()) {
    return Request<CloseTurn>{t, CloseTurn{ExitKind::completed, "done"}, collector(sink)};
}

void test_sha256() {
    CHECK(edge::sha256_hex(std::string_view{}) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(edge::sha256_hex(std::string_view{"abc"}) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(edge::sha256_hex(std::string_view{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"}) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(edge::is_sha256_hex(edge::sha256_hex(std::string_view{"x"})));
    CHECK(!edge::is_sha256_hex(std::string_view{"E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"}));
    CHECK(!edge::is_sha256_hex(std::string_view{"abc"}));
}

void test_input_validation() {
    Workspace workspace("validation");
    EdgeConfig config = workspace.config(4);

    EdgeConfig zero_capacity = config;
    zero_capacity.capacity = 0;
    bool rejected = false;
    try {
        edge::open_session_with_owner(zero_capacity, std::make_unique<FakeOwner>());
    } catch (std::exception const&) {
        rejected = true;
    }
    CHECK(rejected);

    EdgeConfig wrong_digest = config;
    wrong_digest.corpus.sha256 =
        "0000000000000000000000000000000000000000000000000000000000000000";
    rejected = false;
    try {
        edge::open_session_with_owner(wrong_digest, std::make_unique<FakeOwner>());
    } catch (std::exception const&) {
        rejected = true;
    }
    CHECK(rejected);

    EdgeConfig missing_corpus = config;
    missing_corpus.corpus.file = workspace.base / "corpus" / "absent.palcorpus";
    rejected = false;
    try {
        edge::open_session_with_owner(missing_corpus, std::make_unique<FakeOwner>());
    } catch (std::exception const&) {
        rejected = true;
    }
    CHECK(rejected);

    std::ofstream(workspace.base / "evidence" / "stale.v1") << "not fresh";
    rejected = false;
    try {
        edge::open_session_with_owner(config, std::make_unique<FakeOwner>());
    } catch (std::exception const&) {
        rejected = true;
    }
    CHECK(rejected);
}

void test_ticket_and_handle_refusals() {
    Workspace workspace("refusals");
    auto session = edge::open_session_with_owner(workspace.config(8), std::make_unique<FakeOwner>());

    Sink<Terminal<Open>> open_sink;
    Ticket bad_ticket{Lease{"", TurnKind::chat, 1}, 1};
    CHECK(session->submit(open_effect(open_sink, bad_ticket)) == Enqueue::invalid);

    Ticket zero_generation{Lease{"turn:1", TurnKind::chat, 0}, 1};
    CHECK(session->submit(open_effect(open_sink, zero_generation)) == Enqueue::invalid);

    Ticket zero_sequence{Lease{"turn:1", TurnKind::chat, 1}, 0};
    CHECK(session->submit(open_effect(open_sink, zero_sequence)) == Enqueue::invalid);

    // An expired or foreign handle is refused before issue, never issued and retried.
    Sink<Terminal<Accept>> accept_sink;
    CHECK(session->submit(accept_effect(accept_sink, DraftRef{42})) == Enqueue::invalid);

    Sink<Terminal<Reply>> reply_sink;
    CHECK(session->submit(reply_effect(reply_sink, TextRef{42})) == Enqueue::invalid);

    Sink<Terminal<Invoke>> invoke_sink;
    CHECK(session->submit(invoke_effect(invoke_sink, BatchRef{42}, CallId{"call:1"})) ==
          Enqueue::invalid);

    Sink<Terminal<SealRound>> seal_sink;
    CHECK(session->submit(seal_effect(seal_sink, BatchRef{42})) == Enqueue::invalid);

    Sink<Terminal<Interject>> interject_sink;
    std::vector<UserInput> duplicated{UserInput{"msg:2", "a", "b"}, UserInput{"msg:2", "c", "d"}};
    CHECK(session->submit(Request<Interject>{ticket(), Interject{duplicated}, collector(interject_sink)}) ==
          Enqueue::invalid);

    EdgeClose const close = session->close_and_join();
    CHECK(close.checkpoint == Persistence::saved);
    CHECK(close.unresolved.empty());
}

void test_ordinary_chain_and_handles() {
    Workspace workspace("chain");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    auto session = edge::open_session_with_owner(workspace.config(8), std::move(probe));

    Sink<Terminal<Open>> open_sink;
    CHECK(session->submit(open_effect(open_sink)) == Enqueue::queued);
    auto opened = open_sink.next();
    CHECK(opened.has_value());
    CHECK(opened && std::holds_alternative<Point>(*opened));
    CHECK(opened && std::get<Point>(*opened).persistence == Persistence::saved);

    Sink<Terminal<Generate>> generate_sink;
    CHECK(session->submit(generate_effect(generate_sink)) == Enqueue::queued);
    auto drafted = generate_sink.next();
    CHECK(drafted && (std::holds_alternative<Generate::Result>(*drafted) && std::holds_alternative<DraftRef>(std::get<Generate::Result>(*drafted))));
    DraftRef const draft = drafted ? std::get<DraftRef>(std::get<Generate::Result>(*drafted)) : DraftRef{0};
    CHECK(draft.value != 0);

    Sink<Terminal<Accept>> accept_sink;
    CHECK(session->submit(accept_effect(accept_sink, draft)) == Enqueue::queued);
    auto accepted = accept_sink.next();
    CHECK(accepted && std::holds_alternative<Accept::Result>(*accepted));
    auto const* result = accepted ? std::get_if<Accept::Result>(&*accepted) : nullptr;
    CHECK(result != nullptr);
    auto const* batch = result ? std::get_if<Batch>(result) : nullptr;
    CHECK(batch != nullptr);
    BatchRef const batch_ref = batch ? batch->handle : BatchRef{0};

    // The adopted draft is consumed exactly once.
    Sink<Terminal<Accept>> second_accept;
    CHECK(session->submit(accept_effect(second_accept, draft)) == Enqueue::invalid);

    Sink<Terminal<Invoke>> invoke_sink;
    CHECK(session->submit(invoke_effect(invoke_sink, batch_ref, CallId{"call:1"})) == Enqueue::queued);
    auto invoked = invoke_sink.next();
    CHECK(invoked && std::holds_alternative<RecordedResult>(*invoked));
    CHECK(invoked && std::get<RecordedResult>(*invoked).tool_ok);

    Sink<Terminal<SealRound>> seal_sink;
    CHECK(session->submit(seal_effect(seal_sink, batch_ref)) == Enqueue::queued);
    auto sealed = seal_sink.next();
    CHECK(sealed && std::holds_alternative<Point>(*sealed));

    // Sealing the round retires the batch handle: no late issue against it.
    Sink<Terminal<Invoke>> late_invoke;
    CHECK(session->submit(invoke_effect(late_invoke, batch_ref, CallId{"call:2"})) == Enqueue::invalid);

    CHECK(fake.count("generate") == 1);
    CHECK(fake.count("invoke") == 1);

    EdgeClose const close = session->close_and_join();
    CHECK(close.checkpoint == Persistence::saved);
    CHECK(fake.finishes == 1);
    CHECK(fake.aborts == 0);
    CHECK(fake.shutdowns == 1);
    CHECK(fake.saw("checkpoint"));
}

void test_continuing_text_is_presented_once() {
    Workspace workspace("present");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.accept_result = Batch{BatchRef{11}, std::vector<CallId>{CallId{"call:1"}}, MidTextRef{12}};
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<Terminal<Generate>> generate_sink;
    CHECK(session->submit(generate_effect(generate_sink)) == Enqueue::queued);
    auto drafted = generate_sink.next();
    CHECK(drafted && (std::holds_alternative<Generate::Result>(*drafted) && std::holds_alternative<DraftRef>(std::get<Generate::Result>(*drafted))));
    DraftRef const draft = drafted ? std::get<DraftRef>(std::get<Generate::Result>(*drafted)) : DraftRef{0};

    Sink<Terminal<Accept>> accept_sink;
    CHECK(session->submit(accept_effect(accept_sink, draft)) == Enqueue::queued);
    auto accepted = accept_sink.next();
    auto const* result = accepted ? std::get_if<Accept::Result>(&*accepted) : nullptr;
    auto const* batch = result ? std::get_if<Batch>(result) : nullptr;
    CHECK(batch != nullptr);
    auto const* mid = batch ? std::get_if<MidTextRef>(&batch->mid_text) : nullptr;
    CHECK(mid != nullptr);
    MidTextRef const continuing = mid ? *mid : MidTextRef{0};

    // The continuing text is presented once on the opening binding.
    Sink<Terminal<PresentUpdate>> present_sink;
    CHECK(session->submit(present_effect(present_sink, continuing)) == Enqueue::queued);
    auto presented = present_sink.next();
    CHECK(presented && std::holds_alternative<UpdatePresented>(*presented));
    CHECK(fake.count("present_update") == 1);

    // A presented reference is consumed, and continuing text is never a terminal reply.
    Sink<Terminal<PresentUpdate>> again;
    CHECK(session->submit(present_effect(again, continuing)) == Enqueue::invalid);
    Sink<Terminal<Reply>> reply_sink;
    CHECK(session->submit(reply_effect(reply_sink, TextRef{continuing.value})) == Enqueue::invalid);
    CHECK(session->submit(present_effect(present_sink, MidTextRef{999})) == Enqueue::invalid);
    (void)session->close_and_join();
}

void test_bounded_capacity() {
    Workspace workspace("capacity");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.hold_generate = true;
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));

    Sink<Terminal<Generate>> first_sink;
    Sink<Terminal<Generate>> second_sink;
    Sink<Terminal<Generate>> third_sink;
    CHECK(session->submit(generate_effect(first_sink, ticket("turn:1", 1, 1))) == Enqueue::queued);
    CHECK(session->submit(generate_effect(second_sink, ticket("turn:1", 1, 2))) == Enqueue::queued);
    // Full means not issued: no work for this call and no callback.
    CHECK(session->submit(generate_effect(third_sink, ticket("turn:1", 1, 3))) == Enqueue::full);
    CHECK(!third_sink.next().has_value());

    fake.open_latch();
    CHECK(first_sink.next().has_value());
    CHECK(second_sink.next().has_value());
    CHECK(fake.count("generate") == 2);
    (void)session->close_and_join();
}

void test_cancel_before_issue() {
    Workspace workspace("cancel-queued");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.hold_generate = true;
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<Terminal<Generate>> running;
    Sink<Terminal<Generate>> queued;
    Ticket const running_ticket = ticket("turn:1", 1, 1);
    Ticket const queued_ticket = ticket("turn:2", 1, 1);
    CHECK(session->submit(generate_effect(running, running_ticket)) == Enqueue::queued);
    CHECK(session->submit(generate_effect(queued, queued_ticket)) == Enqueue::queued);

    // Abandon the queued generation before it is issued: it never runs.
    session->cancel_generation(queued_ticket);
    fake.open_latch();
    CHECK(running.next().has_value());
    auto cancelled_queued = queued.next();
    CHECK(cancelled_queued.has_value());
    auto const* fault = cancelled_queued ? std::get_if<Fault>(&*cancelled_queued) : nullptr;
    CHECK(fault != nullptr);
    if (fault != nullptr) {
        CHECK(fault->kind == FaultKind::cancelled);
        CHECK(fault->extent == Extent::not_applied);
    }
    CHECK(fake.count("generate") == 1);
    CHECK(fake.await_cancellations(1));

    EdgeClose const close = session->close_and_join();
    // A provably unissued cancellation is not unresolved work.
    CHECK(close.unresolved.empty());
}

void test_cancel_during_execution() {
    Workspace workspace("cancel-running");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.hold_generate = true;
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<Terminal<Generate>> running;
    Ticket const running_ticket = ticket("turn:1", 1, 1);
    CHECK(session->submit(generate_effect(running, running_ticket)) == Enqueue::queued);
    CHECK(fake.await_generate_started(1));
    session->cancel_generation(running_ticket);
    fake.open_latch();

    // Abandon the executing generation: its late data must not publish.
    auto cancelled_running = running.next();
    CHECK(cancelled_running.has_value());
    auto const* fault = cancelled_running ? std::get_if<Fault>(&*cancelled_running) : nullptr;
    CHECK(fault != nullptr);
    if (fault != nullptr) {
        CHECK(fault->kind == FaultKind::cancelled);
        CHECK(fault->extent == Extent::uncertain);
    }
    CHECK(fake.await_cancellations(1));

    EdgeClose const close = session->close_and_join();
    // An uncertain cancellation stays diagnosable after teardown.
    CHECK(close.unresolved.size() == 1);
    CHECK(close.unresolved.front().kind == FaultKind::cancelled);
}

void test_fixture_gate_rendezvous() {
    Workspace workspace("gate");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.open_reaches_gate = true;
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<Terminal<Open>> sink;
    CHECK(session->submit(open_effect(sink)) == Enqueue::queued);
    // The gate is reached by real effect handling; the driver waits, acts, releases.
    CHECK(session->wait_at(Gate::model_stream_open));
    session->release(Gate::model_stream_open);
    auto opened = sink.next();
    CHECK(opened && std::holds_alternative<Point>(*opened));

    // The second occurrence keeps its own reach and release handshake.
    Sink<Terminal<Open>> second;
    CHECK(session->submit(open_effect(second)) == Enqueue::queued);
    CHECK(session->wait_at(Gate::model_stream_open));
    session->release(Gate::model_stream_open);
    CHECK(second.next().has_value());
    (void)session->close_and_join();
}

void test_close_receipt_stages_and_unresolved() {
    Workspace workspace("close");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.close_receipt = CloseReceipt{ClosePending{"ram still open"}, ClosePoint::saved, std::nullopt};
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<CloseReceipt> sink;
    Ticket const closing = ticket("turn:1", 1, 7);
    session->cancel_generation(closing);
    CHECK(session->submit(close_effect(sink, closing)) == Enqueue::queued);
    auto receipt = sink.next();
    CHECK(receipt.has_value());
    // Cancellation never erases the close stage report.
    CHECK(receipt && std::holds_alternative<ClosePending>(receipt->memory));
    CHECK(receipt && receipt->checkpoint == ClosePoint::saved);

    EdgeClose const close = session->close_and_join();
    CHECK(close.checkpoint == Persistence::saved);
    CHECK(!close.unresolved.empty());
    CHECK(close.unresolved.front().kind == FaultKind::closure_pending);
    CHECK(fake.finishes == 1);
}

void test_skipped_checkpoint_is_not_a_failed_save() {
    Workspace workspace("skipped");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    fake.close_receipt = CloseReceipt{ClosePending{"ram still open"}, ClosePoint::not_attempted,
        std::nullopt};
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<CloseReceipt> sink;
    CHECK(session->submit(close_effect(sink)) == Enqueue::queued);
    auto receipt = sink.next();
    CHECK(receipt.has_value());
    CHECK(receipt && receipt->checkpoint == ClosePoint::not_attempted);
    EdgeClose const close = session->close_and_join();
    CHECK(close.checkpoint == Persistence::saved);

    // An unobserved clean-shutdown save reports degraded plus a transport diagnostic.
    Workspace second("skipped-second");
    auto probe_two = std::make_unique<FakeOwner>();
    (*probe_two).shutdown_point = ClosePoint::unconfirmed;
    auto session_two = edge::open_session_with_owner(second.config(4), std::move(probe_two));
    EdgeClose const unobserved = session_two->close_and_join();
    CHECK(unobserved.checkpoint == Persistence::degraded);
    CHECK(!unobserved.unresolved.empty());
    CHECK(unobserved.unresolved.back().kind == FaultKind::transport);
}

void test_evidence_capture_is_bounded_and_complete_only_when_whole() {
    Workspace workspace("capture");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Trace const trace{TraceEvent<Mark::reserved, Lease>{Lease{"turn:1", TurnKind::chat, 1}},
        std::optional<std::uint64_t>{1}, "diagnostic prose is never evidence"};
    for (int i = 0; i < 2048; ++i) {
        session->observe_native(trace);
    }
    EdgeClose const close = session->close_and_join();
    (void)close;
    // Overflowed native capture cannot finalize as a complete artifact.
    CHECK(fake.aborts == 1);
    CHECK(fake.abort_reason == "resident capture lost");
    CHECK(fake.finishes == 0);
}

void test_observed_traces_reach_the_writer_before_finalization() {
    Workspace workspace("observe");
    auto probe = std::make_unique<FakeOwner>();
    FakeOwner& fake = *probe;
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Trace const trace{TraceEvent<Mark::reserved, Lease>{Lease{"turn:1", TurnKind::chat, 1}},
        std::optional<std::uint64_t>{1}, "ignored"};
    session->observe_native(trace);
    session->observe_native(trace);
    Sink<Terminal<Preflight>> sink;
    CHECK(session->submit(Request<Preflight>{ticket(), Preflight{}, collector(sink)}) ==
          Enqueue::queued);
    CHECK(sink.next().has_value());
    EdgeClose const close = session->close_and_join();
    (void)close;
    CHECK(fake.resident_observations.size() == 2);
    CHECK(fake.finishes == 1);
    CHECK(fake.aborts == 0);
}

void test_close_is_idempotent() {
    Workspace workspace("idempotent");
    auto session = edge::open_session_with_owner(workspace.config(2), std::make_unique<FakeOwner>());
    EdgeClose const first = session->close_and_join();
    EdgeClose const second = session->close_and_join();
    CHECK(first.checkpoint == second.checkpoint);
    CHECK(first.unresolved.size() == second.unresolved.size());
    Sink<Terminal<Open>> sink;
    CHECK(session->submit(open_effect(sink)) == Enqueue::closed);
}

} // namespace

// python_boundary_evidence owns project_resident; the developer test doubles the
// projection so capture accounting can be observed without the shared format.
namespace pal::native_v1 {
std::string project_resident(Trace const&) { return "[\"resident\",null,null,null,\"resident\"]"; }
} // namespace pal::native_v1

int main() {
    test_sha256();
    test_input_validation();
    test_ticket_and_handle_refusals();
    test_ordinary_chain_and_handles();
    test_continuing_text_is_presented_once();
    test_bounded_capacity();
    test_cancel_before_issue();
    test_cancel_during_execution();
    test_fixture_gate_rendezvous();
    test_close_receipt_stages_and_unresolved();
    test_skipped_checkpoint_is_not_a_failed_save();
    test_evidence_capture_is_bounded_and_complete_only_when_whole();
    test_observed_traces_reach_the_writer_before_finalization();
    test_close_is_idempotent();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("edge developer test: all checks passed\n");
    return 0;
}
