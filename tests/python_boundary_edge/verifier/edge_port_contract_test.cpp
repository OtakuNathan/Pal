// Verifier-owned contract checks for python_boundary_edge.
//
// These cases are independent of the developer corpus: they assert the frozen
// promises of include/pal_native/python_edge.hpp and include/pal_native/effects.hpp
// through the module's own seam (open_session_with_owner) over a verifier-owned
// interpreter double. python_edge.hpp forbids a surrogate interpreter ABI, so the
// production Portal binding is never substituted here.
//
// Covered contract clauses:
//   * content-addressed corpus verification: a streaming SHA-256 over the exact bytes
//     the run will replay (independent vectors, including a 1 MiB multi-block file).
//   * "submit transfers one owned call on queued; otherwise no work or callback".
//   * "Completion/cancel capacity is reserved": capacity is returned by each terminal.
//   * "wait returns false if the session closes/fails before reaching this occurrence"
//     while the admitted operation still produces exactly one terminal.
//   * EdgeClose.unresolved keeps the known-unsettled close diagnosable with its
//     operation-specific extent (effects.hpp: CloseTurn extent is carried by memory:
//     closed=applied, pending=not_applied, unconfirmed=uncertain).
//   * the concrete destructor joins and completes the shutdown sequence.

#include "verifier_owner.hpp"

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
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <variant>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            ++failures;                                                                    \
        }                                                                                 \
    } while (false)

using namespace pal::native_v1;
using pal::native_v1::verifier::Ledger;
using pal::native_v1::verifier::ScriptedOwner;

struct Workspace {
    std::filesystem::path base;

    explicit Workspace(std::string const& name) {
        static int counter = 0;
        base = std::filesystem::temp_directory_path() /
               ("pal-edge-verifier-" + name + "-" + std::to_string(++counter) + "-" +
                   std::to_string(static_cast<long>(::getpid())));
        std::filesystem::create_directories(base / "corpus");
        std::filesystem::create_directories(base / "root");
        std::filesystem::create_directories(base / "evidence");
        std::ofstream(base / "corpus" / "slice.palcorpus", std::ios::binary)
            << "pal-native verifier slice v1\n";
    }

    ~Workspace() {
        std::error_code error;
        std::filesystem::remove_all(base, error);
    }

    std::filesystem::path corpus_file() const { return base / "corpus" / "slice.palcorpus"; }

    FixtureCorpus corpus() const {
        return FixtureCorpus{ReplayInput{Replay::ordinary, Wire::openai_completion}, corpus_file(),
            edge::sha256_file_hex(corpus_file())};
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

    std::size_t size() {
        std::lock_guard<std::mutex> lock(mutex_);
        return items_.size();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Terminal> items_;
};

Ticket ticket(std::string turn = "turn:1", std::uint64_t generation = 1,
    std::uint64_t sequence = 1) {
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

Effect close_effect(Sink<CloseReceipt>& sink, Ticket t = ticket()) {
    return Request<CloseTurn>{t, CloseTurn{ExitKind::completed, "done"}, collector(sink)};
}

Effect present_effect(Sink<Terminal<PresentUpdate>>& sink, MidTextRef text, Ticket t = ticket()) {
    return Request<PresentUpdate>{t, PresentUpdate{text}, collector(sink)};
}

std::optional<Fault> find_fault(EdgeClose const& close, FaultKind kind) {
    for (Fault const& fault : close.unresolved) {
        if (fault.kind == kind) {
            return fault;
        }
    }
    return std::nullopt;
}

int read_counter(std::shared_ptr<Ledger> const& ledger, int Ledger::*slot) {
    std::lock_guard<std::mutex> lock(ledger->mutex);
    return ledger.get()->*slot;
}

// The corpus digest is the module's only guard that the bytes it replays are the
// selected ones, so the streaming implementation is checked against vectors computed
// outside this module (python hashlib) for block boundaries and a 1 MiB file.
void test_streaming_digest_matches_independent_vectors() {
    CHECK(edge::sha256_hex(std::string_view{}) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(edge::sha256_hex(std::string_view{"abc"}) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    std::string block64;
    for (int value = 0; value < 64; ++value) {
        block64.push_back(static_cast<char>(value));
    }
    CHECK(edge::sha256_hex(block64) ==
          "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108");
    CHECK(edge::sha256_hex(std::string(55, 'x')) ==
          "d5e285683cd4efc02d021a5c62014694958901005d6f71e89e0989fac77e4072");
    CHECK(edge::sha256_hex(std::string(56, 'x')) ==
          "04c26261370ee7541549d16dee320c723e3fd14671e66a099afe0a377c16888e");
    CHECK(edge::sha256_hex(std::string(119, 'y')) ==
          "0ee964660d4956e34132b7b0f5bdc15fd0d365e26186ac9fd97a090d8d5e5508");

    Workspace workspace("digest");
    std::filesystem::path const large = workspace.base / "corpus" / "large.bin";
    {
        std::ofstream out(large, std::ios::binary);
        std::string block;
        for (int value = 0; value < 256; ++value) {
            block.push_back(static_cast<char>(value));
        }
        for (int repeat = 0; repeat < 4096; ++repeat) {
            out.write(block.data(), static_cast<std::streamsize>(block.size()));
        }
    }
    CHECK(std::filesystem::file_size(large) == 1048576u);
    CHECK(edge::sha256_file_hex(large) ==
          "fbbab289f7f94b25736c58be46a994c441fd02552cc6022352e3d86d2fab7c83");
}

// effects.hpp: "submit transfers one owned call on queued; otherwise no work or
// callback, and no claim about a provider or outbox."
void test_rejected_admission_runs_no_owner_call_and_no_callback() {
    Workspace workspace("rejected");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));

    Sink<Terminal<Open>> sink;
    Ticket const anonymous{Lease{"", TurnKind::chat, 1}, 1};
    CHECK(session->submit(open_effect(sink, anonymous)) == Enqueue::invalid);
    CHECK(sink.size() == 0);
    CHECK(owner.count("open") == 0);
    (void)session->close_and_join();
}

void test_background_open_requires_its_own_kind_and_reference() {
    Workspace workspace("background");
    auto probe = std::make_unique<ScriptedOwner>();
    auto& owner = *probe;
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));
    Ticket const background{Lease{"background", TurnKind::background, 1}, 1};
    Sink<Terminal<OpenBackground>> sink;
    auto effect = [&](Ticket t, std::string turn, std::uint64_t ref) -> Effect {
        return Request<OpenBackground>{std::move(t), OpenBackground{{std::move(turn), ref}}, collector(sink)};
    };
    Sink<Terminal<Open>> chat_only;
    CHECK(session->submit(open_effect(chat_only, background)) == Enqueue::invalid);
    Sink<Terminal<Interject>> fold;
    CHECK(session->submit(Request<Interject>{background, Interject{{UserInput{"user", "text", "binding"}}}, collector(fold)}) == Enqueue::invalid);
    CHECK(session->submit(effect(ticket("background"), "background", 42)) == Enqueue::invalid);
    CHECK(session->submit(effect(background, "different", 42)) == Enqueue::invalid);
    CHECK(session->submit(effect(background, "background", 0)) == Enqueue::invalid);
    CHECK(owner.count("open_background") == 0 && sink.size() == 0);
    CHECK(session->submit(effect(background, "background", 999)) == Enqueue::queued);
    auto missing = sink.next();
    auto const* fault = missing ? std::get_if<Fault>(&*missing) : nullptr;
    CHECK(fault && fault->kind == FaultKind::stale && fault->extent == Extent::not_applied);
    CHECK(session->submit(effect(Ticket{background.owner, 2}, "background", 42)) == Enqueue::queued);
    auto terminal = sink.next();
    CHECK(terminal && std::holds_alternative<Point>(*terminal));
    CHECK(owner.count("open_background") == 2 && owner.count("open") == 0);
    (void)session->close_and_join();
}

// python_edge.hpp: completion/cancel capacity is reserved, so a terminal must give
// the admission slot back instead of shrinking the session for good.
void test_admission_capacity_is_released_by_each_terminal() {
    Workspace workspace("capacity");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    owner.hold_generate = true;
    auto session = edge::open_session_with_owner(workspace.config(1), std::move(probe));

    Sink<Terminal<Generate>> first;
    Sink<Terminal<Generate>> second;
    Sink<Terminal<Generate>> third;
    CHECK(session->submit(generate_effect(first, ticket("turn:1", 1, 1))) == Enqueue::queued);
    CHECK(owner.await_started(1));
    CHECK(session->submit(generate_effect(second, ticket("turn:2", 1, 1))) == Enqueue::full);

    owner.open_latch();
    auto delivered = first.next();
    CHECK(delivered.has_value());
    CHECK(delivered && (std::holds_alternative<Generate::Result>(*delivered) && std::holds_alternative<DraftRef>(std::get<Generate::Result>(*delivered))));

    // The single reserved slot is reusable once that terminal arrived.
    CHECK(session->submit(generate_effect(third, ticket("turn:3", 1, 1))) == Enqueue::queued);
    auto third_delivered = third.next();
    CHECK(third_delivered.has_value());
    CHECK(owner.count("generate") == 2);
    (void)session->close_and_join();
}

// python_edge.hpp: "wait returns false if the session closes/fails before reaching
// this occurrence" - and the already admitted operation still produces one terminal
// instead of being dropped or reported as run.
void test_wait_at_reports_false_when_the_session_closes_before_the_occurrence() {
    Workspace workspace("gate-stop");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    owner.stop_open_at_gate = true;
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));

    Sink<Terminal<Open>> sink;
    CHECK(session->submit(open_effect(sink)) == Enqueue::queued);

    // The driver closes while the owner is held at the fixture occurrence.
    EdgeClose const close = session->close_and_join();

    auto delivered = sink.next();
    CHECK(delivered.has_value());
    auto const* fault = delivered ? std::get_if<Fault>(&*delivered) : nullptr;
    CHECK(fault != nullptr);
    if (fault != nullptr) {
        CHECK(fault->kind == FaultKind::cancelled);
        CHECK(fault->extent == Extent::not_applied);
    }
    CHECK(close.unresolved.empty());
    CHECK(owner.gate_released.has_value());
    CHECK(owner.gate_released.value_or(true) == false);

    // An occurrence the closed session never reached reports false, never a release.
    CHECK(session->wait_at(Gate::first_tool_in_flight) == false);
    CHECK(session->wait_at(Gate::accepted_round_saved) == false);
}

// effects.hpp: "Its extent is carried by memory itself: closed=applied,
// pending=not_applied, unconfirmed=uncertain." EdgeClose.unresolved keeps the
// unresolved close diagnosable after task exit, so the retained fault must not claim
// that a known unclosed turn might have been settled.
void test_unresolved_close_pending_keeps_the_known_unsettled_extent() {
    Workspace workspace("close-pending");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    owner.close_receipt =
        CloseReceipt{ClosePending{"ram still open"}, ClosePoint::not_attempted, std::nullopt};
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));

    Sink<CloseReceipt> sink;
    CHECK(session->submit(close_effect(sink)) == Enqueue::queued);
    auto receipt = sink.next();
    CHECK(receipt.has_value());
    CHECK(receipt && std::holds_alternative<ClosePending>(receipt->memory));
    CHECK(receipt && receipt->checkpoint == ClosePoint::not_attempted);

    EdgeClose const close = session->close_and_join();
    auto const pending = find_fault(close, FaultKind::closure_pending);
    CHECK(pending.has_value());
    if (pending.has_value()) {
        // Known unclosed: the RAM settlement boundary was provably not crossed.
        CHECK(pending->extent == Extent::not_applied);
    }
}

void test_unresolved_close_unconfirmed_stays_diagnosable() {
    Workspace workspace("close-unconfirmed");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    owner.close_receipt = CloseReceipt{CloseUnconfirmed{"ram settlement lost"},
        ClosePoint::unconfirmed, CloseDiagnostic{FaultKind::transport, "close receipt lost"}};
    auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));

    Sink<CloseReceipt> sink;
    CHECK(session->submit(close_effect(sink)) == Enqueue::queued);
    auto receipt = sink.next();
    CHECK(receipt.has_value());
    // Both stages stay reportable: unknown is unconfirmed, never synthesized.
    CHECK(receipt && std::holds_alternative<CloseUnconfirmed>(receipt->memory));
    CHECK(receipt && receipt->checkpoint == ClosePoint::unconfirmed);

    EdgeClose const close = session->close_and_join();
    auto const unconfirmed = find_fault(close, FaultKind::closure_pending);
    CHECK(unconfirmed.has_value());
    if (unconfirmed.has_value()) {
        CHECK(unconfirmed->extent == Extent::uncertain);
    }
    auto const lost = find_fault(close, FaultKind::transport);
    CHECK(lost.has_value());
    if (lost.has_value()) {
        CHECK(lost->extent == Extent::uncertain);
    }
}

// python_edge.hpp: "The Python reference writer captures equivalent semantic
// boundaries" and "concrete destructor also joins"; an explicit close is optional but
// the session must still finish its evidence and release the interpreter exactly once.
void test_destructor_completes_the_shutdown_sequence() {
    Workspace workspace("destructor");
    auto ledger = std::make_shared<Ledger>();
    {
        auto probe = std::make_unique<ScriptedOwner>(ledger);
        ScriptedOwner& owner = *probe;
        auto session = edge::open_session_with_owner(workspace.config(2), std::move(probe));
        Sink<Terminal<Open>> sink;
        CHECK(session->submit(open_effect(sink)) == Enqueue::queued);
        CHECK(sink.next().has_value());
        CHECK(owner.count("open") == 1);
    }
    CHECK(read_counter(ledger, &Ledger::finishes) == 1);
    CHECK(read_counter(ledger, &Ledger::aborts) == 0);
    CHECK(read_counter(ledger, &Ledger::shutdowns) == 1);
}

// effects.hpp:53-58: for a confirmed Batch with mid_text, the continuing text is
// presented once on the opening binding and settled before the first Invoke; a
// MidTextRef is never a terminal TextRef and vice versa.
void test_continuing_text_is_presented_once_and_never_a_terminal_reply() {
    Workspace workspace("present");
    auto probe = std::make_unique<ScriptedOwner>();
    ScriptedOwner& owner = *probe;
    owner.contribution =
        Batch{BatchRef{21}, std::vector<CallId>{CallId{"call:1"}}, MidTextRef{22}};
    auto session = edge::open_session_with_owner(workspace.config(4), std::move(probe));

    Sink<Terminal<Generate>> generate_sink;
    CHECK(session->submit(generate_effect(generate_sink)) == Enqueue::queued);
    auto drafted = generate_sink.next();
    CHECK(drafted && (std::holds_alternative<Generate::Result>(*drafted) && std::holds_alternative<DraftRef>(std::get<Generate::Result>(*drafted))));
    DraftRef const draft = drafted ? std::get<DraftRef>(std::get<Generate::Result>(*drafted)) : DraftRef{0};

    Sink<Terminal<Accept>> accept_sink;
    CHECK(session->submit(Request<Accept>{ticket(), Accept{draft}, collector(accept_sink)}) ==
          Enqueue::queued);
    auto accepted = accept_sink.next();
    auto const* result = accepted ? std::get_if<Accept::Result>(&*accepted) : nullptr;
    auto const* batch = result ? std::get_if<Batch>(result) : nullptr;
    CHECK(batch != nullptr);
    auto const* mid = batch ? std::get_if<MidTextRef>(&batch->mid_text) : nullptr;
    CHECK(mid != nullptr);
    if (mid == nullptr) {
        (void)session->close_and_join();
        return;
    }

    // Cross-kind use never advances: an unknown reference and the mid-text value used
    // as a terminal reply are both refused before issue.
    Sink<Terminal<PresentUpdate>> unknown;
    CHECK(session->submit(present_effect(unknown, MidTextRef{999})) == Enqueue::invalid);
    Sink<Terminal<Reply>> mislabelled;
    CHECK(session->submit(Request<Reply>{ticket(), Reply{TextRef{mid->value}},
                                        collector(mislabelled)}) == Enqueue::invalid);
    CHECK(owner.count("present_update") == 0);

    Sink<Terminal<PresentUpdate>> presentation;
    CHECK(session->submit(present_effect(presentation, *mid)) == Enqueue::queued);
    auto presented = presentation.next();
    CHECK(presented && std::holds_alternative<UpdatePresented>(*presented));
    CHECK(owner.count("present_update") == 1);
    CHECK(owner.presented.size() == 1);
    if (!owner.presented.empty()) {
        CHECK(owner.presented.front() == mid->value);
    }

    // Presented once: the reference is consumed and cannot be presented again.
    Sink<Terminal<PresentUpdate>> repeated;
    CHECK(session->submit(present_effect(repeated, *mid)) == Enqueue::invalid);
    CHECK(!repeated.next().has_value());

    EdgeClose const close = session->close_and_join();
    CHECK(close.checkpoint == Persistence::saved);
    CHECK(close.unresolved.empty());
}

} // namespace

// python_boundary_evidence owns project_resident. This executable doubles the
// projection so native-capture accounting can be observed without the shared format;
// projection content is verified by that module's own corpus.
namespace pal::native_v1 {
std::string project_resident(Trace const&) { return "[]"; }
} // namespace pal::native_v1

int main() {
    test_streaming_digest_matches_independent_vectors();
    test_rejected_admission_runs_no_owner_call_and_no_callback();
    test_background_open_requires_its_own_kind_and_reference();
    test_admission_capacity_is_released_by_each_terminal();
    test_wait_at_reports_false_when_the_session_closes_before_the_occurrence();
    test_unresolved_close_pending_keeps_the_known_unsettled_extent();
    test_unresolved_close_unconfirmed_stays_diagnosable();
    test_destructor_completes_the_shutdown_sequence();
    test_continuing_text_is_presented_once_and_never_a_terminal_reply();
    if (failures != 0) {
        std::fprintf(stderr, "%d verifier check(s) failed\n", failures);
        return 1;
    }
    std::printf("edge port contract checks: all passed\n");
    return 0;
}
