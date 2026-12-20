#include "tool_snapshot.hpp"
#include "native_tool_execution.hpp"
#include "discovery_controls.hpp"
#include "tool_plugin_management.hpp"
#include "dialogue.hpp"
#include "recall_tool.hpp"
#include "mutation_tool.hpp"
#include "../execution/output_receipt.hpp"
#include "../execution/tool_delivery.hpp"
#include <list>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cerrno>
#include <limits>
#include <map>
#include <fcntl.h>
#include <filesystem>
#include <new>
#include <semaphore>
#include <system_error>
#include <lease/lease.hpp>
#include <executor/uv_executor.h>
#include <pal_native/utf8_whitespace.hpp>
#include <pal_native/json_values.hpp>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <uv.h>
#include <utility/close_gate.h>

#include "../execution/observation_receipt.hpp"

namespace pal::native_v1::execution {
std::optional<ObservationReceipt> prepare_observation(std::string text, std::string origin,
                                                      std::string root) {
    if (prefix_bytes(text, default_inline_chars) == text.size())
        return ObservationReceipt{std::move(text)};
    auto receipt = spill_or_clamp(std::move(text), default_inline_chars, root);
    if (!receipt.capture)
        return std::nullopt;
    auto& ref = *receipt.capture;
    return ObservationReceipt{std::move(receipt.text),
                              ir::SnapshotRef{std::move(ref.id), std::move(ref.path),
                                              std::move(ref.digest), ref.size, std::move(origin),
                                              std::move(ref.coverage)}};
}
void discard_observation(ir::SnapshotRef ref, std::string root) {
    auto removed = snapshots::files::remove_snapshot(
        std::move(root), {std::move(ref.snapshot_id), std::move(ref.path), std::move(ref.digest),
                          ref.size_bytes, std::move(ref.origin_call_id), std::move(ref.coverage)});
    if (!removed.ok())
        std::fprintf(stderr,
                     "pal-diag {\"event\":\"observation_snapshot_cleanup_failed\",\"errno\":%d}\n",
                     removed.system_error);
}
}
namespace pal::native_v1::bootstrap {
namespace {

std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input)
        out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

std::string trim_whitespace(std::string_view input) {
    std::size_t first = 0;
    while (first < input.size() && std::isspace(static_cast<unsigned char>(input[first])))
        ++first;
    std::size_t last = input.size();
    while (last > first && std::isspace(static_cast<unsigned char>(input[last - 1])))
        --last;
    return std::string(input.substr(first, last - first));
}

// Mirrors Python tool_search_terms for ASCII text: lowercase runs of letters
// and digits, split on every other character. A CJK run is one opaque token,
// the declared difference from legacy jieba segmentation.
execution::search::Words intent_terms(std::string const& text) {
    execution::search::Words terms;
    std::string current;
    bool cjk = false;
    auto flush = [&] {
        if (current.empty())
            return;
        if (std::find(terms.begin(), terms.end(), current) == terms.end())
            terms.push_back(current);
        current.clear();
    };
    std::size_t position = 0;
    while (position < text.size()) {
        auto const lead = static_cast<unsigned char>(text[position]);
        if (lead < 0x80) {
            auto const lower =
                static_cast<unsigned char>(lead >= 'A' && lead <= 'Z' ? lead + ('a' - 'A') : lead);
            bool const alnum = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9');
            if (cjk || !alnum)
                flush();
            cjk = false;
            if (alnum)
                current.push_back(static_cast<char>(lower));
            ++position;
            continue;
        }
        auto const begin = position;
        auto const scalar = utf8::consume_scalar(text, position);
        if (scalar < 0x4E00 || scalar > 0x9FFF) {
            flush();
            cjk = false;
            continue;
        }
        if (!cjk)
            flush();
        cjk = true;
        current.append(text, begin, position - begin);
    }
    flush();
    return terms;
}

// Tool search expresses intent in English: the searcher is the model itself.
constexpr char search_miss_guidance[] =
    "No tools matched. Search in English with the tool vocabulary: its purpose, objects or search terms; or pass a domain.";

ir::Json facet_payload(execution::CatalogFacets facets) {
    auto rows = [](std::string key, auto counts) {
        auto values = ir::Json::array();
        for (auto const& [value, count] : counts)
            values.push_back({{key, value}, {"count", count}});
        return values;
    };
    return {{"namespaces", rows("namespace", std::move(facets.namespaces))},
            {"modules", rows("module_id", std::move(facets.modules))},
            {"families", rows("family", std::move(facets.families))}};
}

ir::ToolDefinition builtin_search_tools_def() {
    ir::ToolDefinition def;
    def.name = "search_tools";
    def.description =
        "Search available indirect tools by query, domain, or tags. Write the query in English with the tool vocabulary (purpose, objects, search terms).";
    def.input_schema = {
        {"type", "object"},
        {"properties",
         {{"query", {{"type", "string"}, {"description", "English keyword or tool alias query"}}},
          {"domain", {{"type", "string"}, {"description", "Optional domain filter"}}},
          {"namespace",
           {{"type", "string"},
            {"enum", ir::Json::array({"inspect", "action", "introspection", "operation"})}}},
          {"facets",
           {{"type", "boolean"},
            {"description",
             "Default false. Set true to include namespace/module/family counts for broad-search narrowing."}}},
          {"family", {{"type", "string"}}},
          {"module_name", {{"type", "string"}}},
          {"top_k", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5}}},
          {"tags", {{"type", "array"}, {"items", {{"type", "string"}}}}},
          {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5}}}}},
        {"additionalProperties", false}};
    return def;
}

ir::ToolDefinition builtin_man_tool_def() {
    ir::ToolDefinition def;
    def.name = "man_tool";
    def.description = "Inspect the full parameter schema and contract for a discovered tool alias.";
    def.input_schema = {
        {"type", "object"},
        {"properties",
         {{"name", {{"type", "string"}}},
          {"view",
           {{"type", "string"},
            {"enum", ir::Json::array({"input", "output", "full"})},
            {"default", "input"},
            {"description",
             "Input contract by default; output/full includes the output schema for provider contract diagnosis."}}}}},
        {"required", ir::Json::array({"name"})},
        {"additionalProperties", false}};
    return def;
}

ir::ToolDefinition builtin_call_tool_def() {
    ir::ToolDefinition def;
    def.name = "call_tool";
    def.description = "Invoke an indirect tool by its discovered alias with JSON object arguments.";
    def.input_schema = {
        {"type", "object"},
        {"properties",
         {{"name",
           {{"type", "string"},
            {"minLength", 1},
            {"pattern", "\\S"},
            {"description",
             "Exact nonempty indirect alias. If no suitable tool exists, report the capability gap instead of calling an empty name."}}},
          {"args",
           {{"type", "object"},
            {"additionalProperties", true},
            {"description",
             "Arguments for the capability. Arguments must match the selected alias's input schema."}}}}},
        {"required", ir::Json::array({"name"})},
        {"additionalProperties", false}};
    return def;
}

ir::ToolDefinition builtin_read_snapshot_def() {
    ir::ToolDefinition def;
    def.name = "read_result_snapshot";
    def.description =
        "Read a slice of an oversized tool result spilled to a native result snapshot.";
    def.input_schema = {
        {"type", "object"},
        {"properties",
         {{"snapshot_id",
           {{"type", "string"},
            {"description", "Snapshot identifier from the truncated result hint"}}},
          {"offset",
           {{"type", "integer"}, {"minimum", 0}, {"description", "Byte offset into the snapshot"}}},
          {"limit",
           {{"type", "integer"},
            {"minimum", 1},
            {"maximum", 32768},
            {"description", "Maximum bytes to read"}}}}},
        {"required", ir::Json::array({"snapshot_id"})},
        {"additionalProperties", false}};
    return def;
}

bool valid_snapshot_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96)
        return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_';
    });
}

namespace snapshot_files = execution::snapshots::files;

void attach_spill(ToolCallResult& out, std::optional<execution::snapshots::Ref> capture) {
    if (!capture)
        return;
    auto ref = std::move(*capture);
    ref.origin = out.result.value.call_id;
    out.result.value.snapshot_refs.push_back(
        {ref.id, ref.path, ref.digest, ref.size, ref.origin, ref.coverage});
    auto prev_commit = std::move(out.commit_delivery);
    out.commit_delivery = [prev_commit = std::move(prev_commit), path = ref.path,
                           bytes = ref.size]() mutable noexcept {
        struct stat details{};
        return ::lstat(path.c_str(), &details) == 0 && S_ISREG(details.st_mode) &&
               details.st_size >= 0 && static_cast<std::uint64_t>(details.st_size) == bytes &&
               (!prev_commit || prev_commit());
    };
    auto prev_abort = std::move(out.abort_delivery);
    out.abort_delivery = [prev_abort = std::move(prev_abort),
                          ref = std::move(ref)]() mutable noexcept {
        auto root = std::filesystem::path(ref.path).parent_path().string();
        auto removed = snapshot_files::remove_snapshot(std::move(root), std::move(ref));
        return (!prev_abort || prev_abort()) && removed.ok();
    };
}

// Prompt material is indivisible. Admission precedes both publication and
// spill so a rejected attachment cannot leave a partial prompt or a file.
constexpr std::size_t prompt_context_bytes = 256 * 1024;
bool prompt_fits(std::vector<history::ToolContextBody> const& contexts) noexcept {
    auto remaining = prompt_context_bytes;
    for (auto const& body : contexts) {
        if (body.content.size() > remaining)
            return false;
        remaining -= body.content.size();
    }
    return true;
}

// Charge body and attached output to one invocation. Snapshot
// references, recovery guidance and delivery metadata sit outside the budget.
void budget_receipt(ToolCallResult& out, std::size_t limit, std::string const& root,
                    ContentPurpose purpose = ContentPurpose::tool_output) {
    if (!limit)
        return;
    auto remaining = limit;
    auto publish = [&](std::string& text) {
        if (text.empty())
            return;
        if (execution::prefix_bytes(text, remaining) == text.size()) {
            remaining -= execution::catalog_text_detail::scalar_count(text);
            return;
        }
        auto receipt = execution::spill_or_clamp(std::move(text), remaining, root);
        remaining = 0;
        text = std::move(receipt.text);
        attach_spill(out, std::move(receipt.capture));
    };
    publish(out.result.value.content);
    if (purpose == ContentPurpose::tool_output)
        for (auto& body : out.contexts)
            publish(body.content);
}

std::string make_signature(ir::ToolDefinition const& def) {
    ir::Json doc = {
        {"name", def.name}, {"description", def.description}, {"input_schema", def.input_schema}};
    return doc.dump();
}

std::string_view retry_label(execution::Retry value) {
    using Retry = execution::Retry;
    switch (value) {
    case Retry::correct_input:
        return "correct_input";
    case Retry::safe:
        return "safe";
    case Retry::reconcile_first:
        return "reconcile_first";
    case Retry::do_not_retry:
        return "do_not_retry";
    }
    return "do_not_retry";
}

std::string_view effect_label(ir::Effect value) {
    using Effect = ir::Effect;
    switch (value) {
    case Effect::none:
        return "none";
    case Effect::not_started:
        return "not_started";
    case Effect::not_applied:
        return "not_applied";
    case Effect::applied:
        return "applied";
    case Effect::unknown:
        return "unknown";
    }
    return "unknown";
}

std::string_view failure_instruction(ir::Effect effect, execution::Retry retry) noexcept {
    using Retry = execution::Retry;
    if (effect == ir::Effect::applied)
        return "Do not repeat the change. Inspect the affected state to recover the result.";
    if (retry == Retry::do_not_retry)
        return "Stop here and report the blocker. Do not retry this operation.";
    if (effect == ir::Effect::unknown || retry == Retry::reconcile_first)
        return "Check the operation's actual state before retrying. If it cannot be verified, stop and ask the user.";
    if (retry == Retry::correct_input)
        return "Check the tool contract and correct the reported input before retrying.";
    return "Check the reported condition first. Retry only once it has cleared.";
}

void append_model_metadata(ToolCallResult& out, std::string const& metadata_json = {}) {
    const auto& receipt = out.receipt;
    const bool failure = !out.result.value.ok && receipt.has_value();
    if (metadata_json.empty() && !failure)
        return;
    ir::Json metadata = ir::Json::object();
    if (!metadata_json.empty()) {
        auto decoded = ir::parse_json(metadata_json);
        if (auto* payload = std::get_if<ir::Json>(&decoded); payload && payload->is_object())
            metadata = std::move(*payload);
    }
    if (failure) {
        metadata["kind"] = receipt->kind == InvocationKind::rejected ? "rejected" : "failed";
        metadata["effect"] = effect_label(receipt->effect);
        if (receipt->retry)
            metadata["retry"] = retry_label(*receipt->retry);
    }
    // Project public failure prose after clipping, outside the business output budget.
    if (!out.stagnation_text)
        out.stagnation_text = out.result.value.content;
    auto& content = out.result.value.content;
    if (failure) {
        auto append = [&](std::string_view text) {
            if (!text.empty() && content.find(text) == std::string::npos) {
                if (!content.empty())
                    content.push_back('\n');
                content.append(text);
            }
        };
        bool instructed = false;
        if (out.failure_advice) {
            metadata["error_code"] = std::move(out.failure_advice->code);
            metadata["recovery"] = std::move(out.failure_advice->instruction);
            out.failure_advice.reset();
        }
        for (auto key : {"error", "recovery"}) {
            auto item = metadata.find(key);
            if (item == metadata.end())
                continue;
            if (item->is_string()) {
                auto const& text = item->get_ref<std::string const&>();
                if (text.find_first_not_of(" \r\n\t") != std::string::npos) {
                    append(text);
                    if (std::string_view(key) == "recovery")
                        instructed = true;
                }
            }
            metadata.erase(item);
        }
        auto actions = metadata.find("affordances");
        if (!instructed && (actions == metadata.end() || !actions->is_array() || actions->empty()))
            append(failure_instruction(receipt->effect,
                                       receipt->retry.value_or(execution::Retry::do_not_retry)));
    }
    if (metadata.empty())
        return;
    out.result.value.content += "\n\nTool result metadata: " + metadata.dump();
    if (out.success_hint)
        out.success_hint->metadata_suffix = true;
}

std::string snapshot_io_reason(std::string_view operation, int error) {
    return "snapshot " + std::string(operation) +
           " failed: " + std::error_code(error, std::generic_category()).message();
}

ToolCallResult make_error_result(ToolCallRequest const& req, std::string code, std::string message,
                                 std::string retry = "correct_input",
                                 std::string provider_id = "native.execution",
                                 ir::Effect effect = ir::Effect::none) {
    using Retry = execution::Retry;
    if (retry == "correct_input" &&
        (code == "unavailable" || code == "catalog_error" || code == "invalid_contract"))
        retry = "do_not_retry";
    const auto directive = retry == "correct_input"     ? Retry::correct_input
                           : retry == "safe"            ? Retry::safe
                           : retry == "reconcile_first" ? Retry::reconcile_first
                                                        : Retry::do_not_retry;
    const auto advice = code == "unknown_tool" || code == "unknown_alias"
                            ? "Use search_tools to find a currently available alias."
                        : retry == "inspect_storage"
                            ? "Ask the user to check the named subsystem before continuing."
                            : failure_instruction(effect, directive);
    // A local rejection has no business body. Bound reflected input before
    // adding the recovery instruction and keep this structured receipt intact.
    message = execution::clamp_inline_text(std::move(message), 2048);
    message += " ";
    message += advice;
    ir::Json body = {
        {"ok", false},
        {"error", {{"code", code}, {"message", message}, {"retry", retry_label(directive)}}}};
    ToolCallResult out;
    out.result.value.call_id = req.call_id;
    out.result.value.name = req.tool_name;
    const bool rejected = code == "missing_execution_context" || code == "invalid_arguments" ||
                          code == "invalid_snapshot_id" || code == "invalid_route" ||
                          code == "unknown_tool" || code == "unknown_alias";
    out.receipt = InvocationReceipt{rejected ? InvocationKind::rejected : InvocationKind::failed,
                                    rejected ? ir::Effect::not_started : effect, directive};
    body["error"]["effect"] = effect_label(out.receipt->effect);
    out.result.value.content = body.dump();
    out.result.value.effect = out.receipt->effect;
    out.result.value.ok = false;
    out.result.value.status = "error";
    out.result.structured_json = out.result.value.content;
    out.provider_id = std::move(provider_id);
    return out;
}

ToolCallResult make_ok_result(ToolCallRequest const& req, ir::Json structured,
                              std::string provider_id = "native.execution") {
    auto dumped = structured.dump();
    ToolCallResult out;
    out.result.value.call_id = req.call_id;
    out.result.value.name = req.tool_name;
    out.result.value.content = dumped;
    out.receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none};
    out.result.value.effect = out.receipt->effect;
    out.result.value.ok = true;
    out.result.value.status = "ok";
    out.result.structured_json = std::move(dumped);
    out.provider_id = std::move(provider_id);
    return out;
}

// A stable FF worker lane for the optional physical language facet.
// No per-invocation thread creation; its executor drains before thread join.
class FacetWorkerLane {
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::optional<flux_foundry::uv_executor> executor_;
    std::binary_semaphore ready_{0};
    int error_ = UV_EINVAL;
    bool started_ = false;
    static void entry(void* raw) noexcept {
        auto* self = static_cast<FacetWorkerLane*>(raw);
        auto status = uv_loop_init(&self->loop_);
        if (status) {
            self->error_ = status;
            self->ready_.release();
            return;
        }
        self->executor_.emplace(std::nothrow, &self->loop_, 64, 16);
        self->error_ = self->executor_->error();
        if (self->error_) {
            self->executor_.reset();
            (void)uv_loop_close(&self->loop_);
            self->ready_.release();
            return;
        }
        self->ready_.release();
        (void)uv_run(&self->loop_, UV_RUN_DEFAULT);
        if (uv_loop_close(&self->loop_))
            std::fputs("native tool FF worker loop close failed\n", stderr);
    }

  public:
    FacetWorkerLane() noexcept {
        auto status = uv_thread_create(&thread_, entry, this);
        if (status) {
            error_ = status;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    ~FacetWorkerLane() {
        if (!started_)
            return;
        if (executor_)
            executor_->close();
        if (uv_thread_join(&thread_))
            std::terminate();
    }
    void start_recall(recall_tool::Work work, ToolReplyOwner reply) noexcept {
        work.start(loop_, std::move(reply));
    }
    [[nodiscard]] int error() const noexcept {
        return error_;
    }
    [[nodiscard]] bool submit(flux_foundry::task_wrapper_sbo task) noexcept {
        return !error_ && executor_->try_dispatch_batch(&task, 1) == 1;
    }
};

struct DeliveryPin;
struct FacetState;
using FacetAccess = lease::access::shared_access<FacetState const, lease::access::shared>;
struct FacetState {
    // The host owns the service while mounted. If the host disappears before
    // quiescence, the outstanding FF drain owns the final release. The last
    // ticket takes the owner out before running callbacks or destroying ports.
    mutable std::unique_ptr<FacetState> drain;
    mutable std::unique_ptr<ToolFacet> facet;
    mutable std::unique_ptr<FacetWorkerLane> worker;
    std::atomic<bool> alive{true};
    mutable flux_foundry::detail::close_gate calls;
    // Only the owner loop mutates the ledger. Workers use the physical ports.
    mutable std::vector<std::function<void()>> waiters;
    // The owner loop accounts for accepted calls, including jobs still queued
    // on the worker and delivery handles retained by history publication.
    struct Pins {
        std::size_t count{}, deadlines{};
        std::function<void(std::uint64_t)> retired;
    };
    mutable std::map<std::uint64_t, Pins> pins;
    // Owner-loop delivery handles may outlive their original admission and
    // submit settlement while the FF gate is already closed to new invocations.
    struct Reservation {
        std::string token;
        std::function<bool()> check_snapshot, remove_snapshot;
        execution::ToolDelivery phase;
        std::function<void(DeliveryPin, ToolFacetDeliveryAction, DeliveryDone)> submit;
        std::size_t refs{};
        bool local_ok = true;
        Reservation(std::string value, std::function<bool()> check, std::function<bool()> remove)
            : token(std::move(value)), check_snapshot(std::move(check)),
              remove_snapshot(std::move(remove)) {}
    };
    mutable std::list<Reservation> reservations;
    mutable std::size_t deliveries{};
    bool drained() const noexcept {
        return calls.drained() && !deliveries;
    }
    using TransformKey = std::pair<std::string, std::string>;
    mutable std::map<TransformKey, ToolFacetInvokeRequest> suspended;
    FacetAccess access = lease::access::make_ro<lease::access::shared>(std::as_const(*this));
    void release_generation(std::uint64_t generation) const noexcept {
        auto found = pins.find(generation);
        if (--found->second.count || !found->second.retired)
            return;
        auto done = std::move(found->second.retired);
        pins.erase(found);
        if (alive.load(std::memory_order_acquire))
            done(generation);
    }
    void release_deadline(std::uint64_t generation) const noexcept {
        --pins.find(generation)->second.deadlines;
        release_generation(generation);
    }
    void retire(std::uint64_t generation, std::function<void(std::uint64_t)> done) const noexcept {
        auto found = pins.find(generation);
        if (found != pins.end()) {
            if (found->second.count) {
                found->second.retired = std::move(done);
                return;
            }
            pins.erase(found);
        }
        done(generation);
    }
    void discard_transforms(std::optional<std::string_view> turn) const noexcept {
        for (;;) {
            auto found = std::ranges::find_if(
                suspended, [&](auto const& item) { return !turn || item.first.first == *turn; });
            if (found == suspended.end())
                return;
            auto generation = found->second.generation;
            suspended.erase(found);
            release_generation(generation);
        }
    }
    void notify_drained() const noexcept {
        if (!drained())
            return;
        // All physical work and escaped delivery closures have released custody.
        // Destroy the language-owned facet before any waiter may unload its image.
        auto departing = std::move(drain);
        worker.reset();
        facet.reset();
        auto done = std::move(waiters);
        for (auto& callback : done)
            if (callback)
                callback();
    }
    void complete() const noexcept {
        calls.release();
        notify_drained();
    }
};

// One invocation admission runs through the libuv close callback.
struct InvocationPin {
    FacetAccess state;
    std::uint64_t generation;
    InvocationPin(FacetAccess value, std::uint64_t id) : state(std::move(value)), generation(id) {
        ++state->pins[generation].count;
    }
    InvocationPin(InvocationPin const&) = delete;
    InvocationPin& operator=(InvocationPin const&) = delete;
    [[nodiscard]] DeliveryPin delivery(std::string token, std::function<bool()> check = {},
                                       std::function<bool()> remove = {}) const noexcept;
    ~InvocationPin() {
        state->release_generation(generation);
        state->complete();
    }
};

// Each independently retained delivery callback and queued delivery job
// borrows the same facet via Lease. Only the owner loop copies or drops a
// handle. A worker borrows the job and never touches the generation ledger.
struct DeliveryPin {
    FacetAccess state;
    std::uint64_t generation;
    std::list<FacetState::Reservation>::iterator slot;
    DeliveryPin(DeliveryPin const& prior)
        : state(prior.state), generation(prior.generation), slot(prior.slot) {
        retain();
    }
    DeliveryPin(DeliveryPin&& prior) noexcept
        : state(std::move(prior.state)), generation(std::exchange(prior.generation, 0)),
          slot(prior.slot) {}
    DeliveryPin& operator=(DeliveryPin const&) = delete;
    DeliveryPin& operator=(DeliveryPin&&) = delete;
    ~DeliveryPin() {
        if (!generation)
            return;
        if (slot->refs == 1)
            settle_abandoned();
        if (!--slot->refs)
            state->reservations.erase(slot);
        // Retirement may re-enter quiesce or destroy the host. Retain the drain
        // obligation until the generation callback has returned.
        state->release_generation(generation);
        if (--state->deliveries == 0)
            state->notify_drained();
    }

    // Admit before any snapshot effect. Only the owner loop touches this slot.
    bool begin(ToolFacetDeliveryAction action) const noexcept {
        switch (action) {
        case ToolFacetDeliveryAction::commit:
            if (!slot->phase.commit())
                return false;
            if (slot->check_snapshot && !slot->check_snapshot())
                return finish(false);
            return true;
        case ToolFacetDeliveryAction::abort:
            if (!slot->phase.abort())
                return false;
            slot->local_ok = !slot->remove_snapshot || slot->remove_snapshot();
            return true;
        case ToolFacetDeliveryAction::acknowledge:
            return slot->phase.acknowledge();
        }
        return false;
    }
    bool finish(bool ok) const noexcept {
        ok = ok && slot->local_ok;
        return slot->phase.complete(ok) && ok;
    }
    bool settle(ToolFacetDeliveryAction action) const noexcept {
        if (!begin(action))
            return false;
        return finish(state->facet && state->facet->settle_delivery(slot->token, action));
    }

  private:
    // The final callback can disappear while an accepted commit is still
    // running. Its job owns a pin until the actual receipt has been reduced.
    // Probe a copy of the generated relation before handing the real pin to
    // the same dispatcher as an explicit terminal action.
    void settle_abandoned() const noexcept {
        if (slot->phase.state() == execution::ToolDelivery::State::Settled)
            return;
        auto probe = slot->phase;
        auto action = ToolFacetDeliveryAction::abort;
        if (!probe.abort()) {
            if (!probe.acknowledge()) {
                std::fputs("native tool delivery lost its in-flight job\n", stderr);
                return;
            }
            action = ToolFacetDeliveryAction::acknowledge;
        }
        auto report = [action](bool ok) noexcept {
            if (!ok)
                std::fputs(action == ToolFacetDeliveryAction::abort
                               ? "abandoned tool delivery abort failed\n"
                               : "committed tool delivery acknowledgement failed\n",
                           stderr);
        };
        if (slot->submit)
            slot->submit(*this, action, report);
        else
            report(settle(action));
    }
    friend struct InvocationPin;
    DeliveryPin(FacetAccess access, std::uint64_t id, std::string token,
                std::function<bool()> check, std::function<bool()> remove) noexcept
        : state(std::move(access)), generation(id),
          slot(state->reservations.emplace(state->reservations.end(), std::move(token),
                                           std::move(check), std::move(remove))) {
        retain();
    }
    void retain() noexcept {
        if (!generation)
            return;
        ++slot->refs;
        ++state->pins.find(generation)->second.count;
        ++state->deliveries;
    }
};
DeliveryPin InvocationPin::delivery(std::string token, std::function<bool()> check,
                                    std::function<bool()> remove) const noexcept {
    return DeliveryPin(state, generation, std::move(token), std::move(check), std::move(remove));
}

} // namespace

ToolCallResult with_snapshot(ToolCallResult result, execution::snapshots::Ref ref) {
    attach_spill(result, std::move(ref));
    return result;
}

struct NativeToolExecutionHost::Impl {
    uv_loop_t* loop_ = nullptr;
    uv_thread_t owner_ = uv_thread_self();
    std::uint64_t generation_{};
    std::vector<NativeToolSpec> native_specs_;
    std::unordered_map<std::string, std::string> frozen_bindings_;
    static std::variant<std::unique_ptr<Impl>, ToolHostError> assemble(ToolFacetManifest,
                                                                       NativeToolHostOptions, bool);
    std::unique_ptr<FacetState> facet_owner_;
    std::optional<execution::FrozenSurface> surface_;
    std::optional<execution::DispatchIndex> dispatch_;
    std::optional<execution::DiscoveryCatalog> catalog_;
    std::optional<execution::search::Index> rank_;
    execution::search::Words ranked_;
    ir::ToolBatch frozen_tools_{};
    prompt::ToolGuidance guidance_;
    std::unordered_map<std::string, NativeOperation> native_handlers_; // alias -> handler
    std::size_t direct_count_ = 0;
    std::size_t indirect_count_ = 0;
    std::size_t max_inline_chars_ = execution::default_inline_chars;
    std::string snapshot_root_;
    bool discovery_builtins_ = false;
    bool snapshot_reader_builtin_ = false;
    bool resident_management_ = false;
    bool service_deadline_ = false;
    std::vector<std::string> deadline_writes_;
    std::vector<std::string> manageable_;
    BindRecall bind_recall_;
    std::function<memory::mutation::Binding()> bind_mutation_;
    std::vector<std::string> mutation_aliases_;
    struct TransformBinding {
        std::string canonical;
        TransformPolicy policy;
    };
    std::unordered_map<std::string, TransformBinding> transform_routes_;
    std::unordered_map<std::string, std::string> success_hints_;
    std::unordered_map<std::string, std::string> echo_tags_;
    std::unordered_map<std::string, ContentPurpose> context_purposes_;

    struct DeferredResult {
        uv_timer_t handle{};
        FacetAccess guard;
        explicit DeferredResult(FacetAccess state) : guard(std::move(state)) {}
        std::function<void()> finish;
    };

    template <class Job, class Result> struct Completion {
        Result result{};
        std::atomic<bool> sent{false};
        // Join submission and completion. Neither producer may free the
        // libuv-owned handle, even when the callback completes inline.
        std::atomic<unsigned> remaining{2};
        static void arrive(uv_async_t* signal) noexcept {
            auto* job = static_cast<Job*>(signal->data);
            if (job->remaining.fetch_sub(1, std::memory_order_acq_rel) != 1)
                return;
            if (uv_async_send(signal) != 0)
                std::fputs("Native tool wake failed\n", stderr);
            job->sent.store(true, std::memory_order_release);
        }
        struct Reply final : FacetReplyPort<Result> {
            // libuv callback cookie valid until both arrivals and uv_close.
            uv_async_t* signal;
            explicit Reply(uv_async_t* handle) noexcept : signal(handle) {}
            void finish(Result result) noexcept override {
                if (!signal)
                    return;
                auto* handle = std::exchange(signal, nullptr);
                static_cast<Job*>(handle->data)->result = std::move(result);
                arrive(handle);
            }
            ~Reply() override {
                if (!signal)
                    return;
                Result failed{};
                if constexpr (std::is_same_v<Result, int>)
                    failed = -1;
                else if constexpr (std::is_same_v<Result, ToolBindingOutcome>)
                    failed = std::string("tool binding completion missing");
                else if constexpr (std::is_same_v<Result, ToolFacetInvokeReply>)
                    failed.diagnostic = "tool completion missing or malformed";
                finish(std::move(failed));
            }
        };
    };
    struct DeliveryJob final : Completion<DeliveryJob, int> {
        uv_async_t async{};
        DeliveryPin custody;
        explicit DeliveryJob(DeliveryPin pin) : custody(std::move(pin)) {}
        DeliveryDone done;
        static void submit(uv_loop_t* loop, DeliveryPin custody, ToolFacetDeliveryAction action,
                           DeliveryDone done) noexcept {
            if (!custody.begin(action))
                return done(false);
            auto token = custody.slot->token;
            auto job =
                std::unique_ptr<DeliveryJob>(new (std::nothrow) DeliveryJob{std::move(custody)});
            if (!job)
                return done(custody.finish(false));
            job->async.data = job.get();
            job->result = -1;
            if (uv_async_init(loop, &job->async, [](uv_async_t* handle) {
                    auto* self = static_cast<DeliveryJob*>(handle->data);
                    if (!self->sent.load(std::memory_order_acquire)) {
                        (void)uv_async_send(handle);
                        return;
                    }
                    auto finish = std::move(self->done);
                    uv_close(reinterpret_cast<uv_handle_t*>(handle), [](uv_handle_t* closed) {
                        delete static_cast<DeliveryJob*>(closed->data);
                    });
                    finish(self->custody.finish(self->result == 0));
                }))
                return done(job->custody.finish(false));
            job->done = std::move(done);
            auto* pending = job.release();
            flux_foundry::task_wrapper_sbo task{
                [access = lease::access::make_rw<lease::access::shared>(*pending),
                 token = std::move(token), action]() mutable noexcept {
                    uv_async_t* handle{};
                    {
                        auto writer = std::move(access);
                        writer.write([&](DeliveryJob& entry) {
                            handle = &entry.async;
                            FacetReplyOwner<int> port(new (std::nothrow) Reply(handle));
                            if (!port)
                                return arrive(handle);
                            entry.custody.state->facet->start_delivery(std::move(token), action,
                                                                       std::move(port));
                        });
                    }
                    arrive(handle);
                }};
            if (!pending->custody.state->worker->submit(std::move(task))) {
                arrive(&pending->async);
                arrive(&pending->async);
            }
        }
    };

    struct FacetWorkJob : Completion<FacetWorkJob, ToolFacetInvokeReply> {
        uv_async_t async{};
        InvocationPin admission;
        FacetWorkJob(FacetAccess state, std::uint64_t generation)
            : admission(std::move(state), generation) {}
        ToolFacetInvokeRequest invoke_req;
        std::optional<history::ToolSuccessHint> success_hint;
        std::string echo_tag;
        ContentPurpose context_purpose = ContentPurpose::tool_output;
        std::optional<TransformPolicy> transform_policy;
        std::optional<recall_tool::Work> recall;
        std::optional<mutation_tool::Work> mutation;
        ToolCallRequest original;
        std::size_t max_inline_chars = execution::default_inline_chars;
        std::string snapshot_root;
        std::function<void(ToolCallOutcome)> finish;
        std::optional<lease::access::shared_access<Management const>> management;
    };

    Enqueue schedule_deferred(std::function<void(ToolCallOutcome)> finish,
                              ToolCallOutcome outcome) noexcept {
        return defer([finish = std::move(finish), outcome = std::move(outcome),
                      limit = max_inline_chars_, root = snapshot_root_]() mutable {
            // Local failures are metadata. Snapshot pages have already been
            // bounded before encoding, and must never spill into another snapshot.
            if (auto* result = std::get_if<ToolCallResult>(&outcome);
                result && result->result.value.ok &&
                result->result.value.name != "read_result_snapshot")
                budget_receipt(*result, limit, root);
            if (finish)
                finish(std::move(outcome));
        });
    }
    Enqueue defer(std::function<void()> action) noexcept {
        auto* job = new (std::nothrow) DeferredResult(facet_owner_->access);
        if (!job)
            return Enqueue::full;
        if (!job->guard->calls.try_acquire()) {
            delete job;
            return Enqueue::closed;
        }
        job->finish = std::move(action);
        if (uv_timer_init(loop_, &job->handle) != 0) {
            job->guard->complete();
            delete job;
            return Enqueue::full;
        }
        job->handle.data = job;
        if (uv_timer_start(
                &job->handle,
                [](uv_timer_t* handle) {
                    auto* self = static_cast<DeferredResult*>(handle->data);
                    auto cb = std::move(self->finish);
                    bool alive = self->guard->alive.load(std::memory_order_acquire);
                    uv_close(reinterpret_cast<uv_handle_t*>(handle), [](uv_handle_t* h) {
                        auto* job = static_cast<DeferredResult*>(h->data);
                        auto guard = std::move(job->guard);
                        delete job;
                        guard->complete();
                    });
                    if (alive && cb)
                        cb();
                },
                0, 0) != 0) {
            uv_close(reinterpret_cast<uv_handle_t*>(&job->handle), [](uv_handle_t* h) {
                auto* job = static_cast<DeferredResult*>(h->data);
                auto guard = std::move(job->guard);
                delete job;
                guard->complete();
            });
            return Enqueue::full;
        }
        return Enqueue::queued;
    }

    ToolCallOutcome handle_search_tools(ToolCallRequest const& req) const {
        if (!catalog_)
            return make_error_result(req, "unavailable", "discovery catalog unavailable");
        execution::CatalogQuery query;
        std::string raw_query;
        std::size_t limit = 3;
        bool explicit_limit = false;
        auto invalid = [&](std::string detail) {
            return make_error_result(req, "invalid_arguments",
                                     "search_tools: " + std::move(detail));
        };
        for (auto const& [key, value] : req.arguments.items()) {
            if (key == "limit" || key == "top_k") {
                if (!value.is_number_integer() || value < 1 || value > 5)
                    return invalid(std::string(key) + " must be an integer from 1 to 5");
                if (key == "top_k" || !req.arguments.contains("top_k"))
                    limit = value.get<std::size_t>();
                explicit_limit = true;
            } else if (key == "facets") {
                if (!value.is_boolean())
                    return invalid("facets must be a boolean");
            } else if (key == "tags") {
                if (!value.is_array())
                    return invalid("tags must be an array of strings");
                for (auto const& tag : value) {
                    if (!tag.is_string())
                        return invalid("tags must contain only strings");
                    auto filter = to_lower_ascii(trim_whitespace(tag.get<std::string>()));
                    if (!filter.empty())
                        query.tags.push_back(std::move(filter));
                }
            } else {
                if (key != "domain" && key != "query" && key != "family" && key != "module_name" &&
                    key != "module_id" && key != "namespace")
                    return invalid(
                        "unexpected argument; accepted fields: query, domain, namespace, facets, family, module_name (or module_id), top_k (or limit), tags");
                if (!value.is_string())
                    return invalid(std::string(key) + " must be a string");
                auto text = trim_whitespace(value.get<std::string>());
                if (key != "query")
                    text = to_lower_ascii(std::move(text));
                if (key == "domain")
                    query.domain = catalog_->search_owner(std::move(text));
                else if (key == "query") {
                    raw_query = std::move(text);
                    query.lower_query = to_lower_ascii(raw_query);
                } else if (key == "family")
                    query.family = std::move(text);
                else if (key == "module_name" || key == "module_id") {
                    if (req.arguments.contains("module_name") &&
                        req.arguments.contains("module_id"))
                        return invalid("specify only one of module_name and module_id");
                    query.module = std::move(text);
                } else if (key == "namespace") {
                    if (text == "inspect" || text == "introspection")
                        query.name_space = "introspection";
                    else if (text == "action" || text == "operation")
                        query.name_space = "operation";
                    else
                        return invalid(
                            "namespace must be inspect, action, introspection, or operation");
                }
            }
        }
        auto selected = catalog_->select(query);
        if (selected.code != execution::CatalogCode::ok)
            return make_error_result(req, "catalog_error", "discovery catalog selection failed");
        if (rank_)
            return handle_ranked_search(req, raw_query, query, selected, limit, explicit_limit);

        struct ScoredRow {
            int score;
            std::string alias;
            ir::Json payload;
        };
        std::vector<ScoredRow> matches;
        matches.reserve(selected.selected.size());
        for (auto const& alias : selected.selected) {
            auto raw_search =
                catalog_->payload(alias, static_cast<int>(execution::CatalogView::search));
            if (raw_search.code != execution::CatalogCode::ok)
                return make_error_result(req, "catalog_error", "missing discovery payload");
            auto parsed = ir::parse_json(raw_search.value);
            if (!std::holds_alternative<ir::Json>(parsed) ||
                !std::get<ir::Json>(parsed).is_object())
                return make_error_result(req, "catalog_error", "invalid discovery payload");
            auto entry = std::get<ir::Json>(std::move(parsed));
            int score = 1;
            if (!query.lower_query.empty()) {
                auto lower_alias = to_lower_ascii(alias);
                auto lower_blob = to_lower_ascii(raw_search.value);
                if (lower_alias == query.lower_query)
                    score = 100;
                else if (lower_alias.find(query.lower_query) != std::string::npos)
                    score = 50;
                else if (lower_blob.find(query.lower_query) != std::string::npos)
                    score = 20;
                else
                    continue;
            }
            matches.push_back({score, alias, std::move(entry)});
        }
        std::sort(matches.begin(), matches.end(), [](auto const& a, auto const& b) {
            if (a.score != b.score)
                return a.score > b.score;
            return a.alias < b.alias;
        });
        std::optional<ir::Json> facets;
        if (req.arguments.value("facets", false)) {
            std::vector<std::string> aliases;
            for (auto const& match : matches)
                aliases.push_back(match.alias);
            auto counts = catalog_->facets(std::move(aliases));
            if (counts.code != execution::CatalogCode::ok)
                return make_error_result(req, "catalog_error", "missing search facet record");
            facets = facet_payload(std::move(counts));
        }
        if (matches.size() > limit)
            matches.resize(limit);
        ir::Json tools_arr = ir::Json::array();
        for (auto& item : matches)
            tools_arr.push_back(std::move(item.payload));
        ir::Json domains_arr = ir::Json::array();
        for (auto const& d : selected.domains)
            domains_arr.push_back(d);
        bool const missed = tools_arr.empty();
        ir::Json result = {{"ok", true},
                           {"count", tools_arr.size()},
                           {"tools", std::move(tools_arr)},
                           {"domains", std::move(domains_arr)}};
        if (facets)
            result["facets"] = std::move(*facets);
        if (missed)
            result["guidance"] = search_miss_guidance;
        return make_ok_result(req, std::move(result));
    }

    // Legacy semantic rank over the facet's search records. The catalog's
    // selection is the visibility set; only tools with a rank record are ranked.
    ToolCallOutcome handle_ranked_search(ToolCallRequest const& req, std::string const& raw_query,
                                         execution::CatalogQuery const& query,
                                         execution::CatalogSelection const& selected,
                                         std::size_t limit, bool explicit_limit) const {
        auto rank_scope = [&](execution::search::Words visible) {
            std::erase_if(visible, [&](auto const& alias) {
                return !std::binary_search(ranked_.begin(), ranked_.end(), alias);
            });
            execution::search::Query terms{raw_query,
                                           query.lower_query,
                                           query.domain,
                                           intent_terms(query.domain),
                                           intent_terms(raw_query),
                                           std::move(visible)};
            if (!query.domain.empty())
                return rank_->domain(std::move(terms));
            auto plan = rank_->keywords(terms);
            if (plan.code != execution::CatalogCode::ok || !plan.rows.empty() || raw_query.empty())
                return plan;
            auto purpose = rank_->domain(std::move(terms));
            if (purpose.code != execution::CatalogCode::ok || !purpose.rows.empty())
                return purpose;
            return plan;
        };
        auto eligible_count = [explicit_limit](auto const& rows) -> std::size_t {
            if (explicit_limit || rows.empty() || rows.front().tier < 3)
                return rows.size();
            auto best = rows.front().score;
            return std::count_if(rows.begin(), rows.end(),
                                 [best](auto const& row) { return row.score == best; });
        };
        auto plan = rank_scope(selected.selected);
        if (plan.code != execution::CatalogCode::ok)
            return make_error_result(req, "catalog_error", "search rank rejected the query");
        auto const total = plan.rows.size();
        auto const eligible = eligible_count(plan.rows);
        bool alternate = false;
        if (!total && plan.suggestions.empty() && !query.name_space.empty() && !raw_query.empty()) {
            auto retry = query;
            retry.name_space = query.name_space == "operation" ? "introspection" : "operation";
            auto other = catalog_->select(std::move(retry));
            if (other.code != execution::CatalogCode::ok)
                return make_error_result(req, "catalog_error", "alternate namespace unavailable");
            auto candidates = rank_scope(std::move(other.selected));
            if (candidates.code != execution::CatalogCode::ok)
                return make_error_result(req, "catalog_error",
                                         "alternate namespace ranking failed");
            if (!candidates.rows.empty()) {
                candidates.rows.resize(eligible_count(candidates.rows));
                plan.suggestions = std::move(candidates.rows);
                alternate = true;
            }
        }
        auto contract = [&](auto const& row) -> std::optional<ir::Json> {
            auto raw =
                catalog_->payload(row.alias, static_cast<int>(execution::CatalogView::search));
            if (raw.code != execution::CatalogCode::ok)
                return {};
            auto parsed = ir::parse_json(raw.value);
            if (!std::holds_alternative<ir::Json>(parsed) ||
                !std::get<ir::Json>(parsed).is_object())
                return {};
            auto entry = std::get<ir::Json>(std::move(parsed));
            if (row.show_evidence) {
                entry["matched_terms"] = row.matched;
                entry["unmatched_terms"] = row.unmatched;
            }
            return entry;
        };
        auto hits = ir::Json::array();
        for (auto const& row : plan.rows) {
            if (hits.size() == std::min(eligible, limit))
                break;
            auto hit = contract(row);
            if (!hit)
                return make_error_result(req, "catalog_error", "invalid discovery payload");
            hits.push_back(std::move(*hit));
        }
        auto filters = ir::Json::object();
        if (!query.domain.empty())
            filters["domain"] = query.domain;
        if (!query.lower_query.empty())
            filters["query"] = query.lower_query;
        if (!query.name_space.empty())
            filters["namespace"] = query.name_space;
        if (!query.family.empty())
            filters["family"] = query.family;
        if (!query.module.empty())
            filters["module_id"] = query.module;
        if (!query.tags.empty()) {
            auto tags = query.tags;
            execution::search::normalize(tags);
            filters["tags"] = std::move(tags);
        }
        ir::Json result = {{"applied_filters", std::move(filters)},
                           {"returned_count", hits.size()},
                           {"hits", std::move(hits)},
                           {"total_count", total},
                           {"omitted_weaker_count", total - eligible},
                           {"truncated", eligible > limit},
                           {"top_k", limit}};
        if (!total && !plan.suggestions.empty()) {
            auto suggestions = ir::Json::array();
            for (auto const& row : plan.suggestions) {
                if (suggestions.size() == std::min<std::size_t>(limit, 3))
                    break;
                auto suggested = contract(row);
                if (!suggested)
                    return make_error_result(req, "catalog_error", "invalid discovery suggestion");
                ir::Json candidate = {{"contract", std::move(*suggested)}};
                if (alternate && !row.show_evidence) {
                    candidate["matched_terms"] = ir::Json::array();
                    candidate["unmatched_terms"] = ir::Json::array();
                }
                suggestions.push_back(std::move(candidate));
            }
            result["suggestions"] = std::move(suggestions);
        }
        if (req.arguments.value("facets", false)) {
            std::vector<std::string> aliases;
            for (auto const& row : plan.rows)
                aliases.push_back(row.alias);
            auto counts = catalog_->facets(std::move(aliases));
            if (counts.code != execution::CatalogCode::ok)
                return make_error_result(req, "catalog_error", "missing search facet record");
            result["facets"] = facet_payload(std::move(counts));
        }
        std::string hint;
        if (alternate) {
            hint =
                "No hits in namespace=" + query.name_space +
                ". Suggestions keep all other filters. Ignore them if the namespace is required.";
        } else if (!query.domain.empty() &&
                   !std::binary_search(selected.domains.begin(), selected.domains.end(),
                                       query.domain)) {
            result["available_domains"] = selected.domains;
            hint =
                "Unknown or unavailable domain. No other bucket was searched. Choose an available domain or omit the filter.";
        } else if (!total && !query.domain.empty() && plan.suggestions.empty() &&
                   !selected.selected.empty()) {
            auto directory = ir::Json::array();
            for (auto const& alias : selected.selected) {
                if (!std::binary_search(ranked_.begin(), ranked_.end(), alias))
                    continue;
                auto raw =
                    catalog_->payload(alias, static_cast<int>(execution::CatalogView::search));
                if (raw.code != execution::CatalogCode::ok)
                    return make_error_result(req, "catalog_error", "missing directory entry");
                auto parsed = ir::parse_json(raw.value);
                if (!std::holds_alternative<ir::Json>(parsed) ||
                    !std::get<ir::Json>(parsed).is_object())
                    return make_error_result(req, "catalog_error", "invalid directory entry");
                auto entry = std::get<ir::Json>(std::move(parsed));
                auto key = entry.contains("purpose") ? "purpose" : "summary";
                if (entry.contains(key) && !entry[key].is_string())
                    return make_error_result(req, "catalog_error", "invalid directory purpose");
                auto purpose = entry.value(key, std::string{});
                ir::Json item = {{"alias", alias}};
                if (execution::catalog_text_detail::scalar_count(purpose) > 160) {
                    auto prefix = execution::catalog_text_detail::prefix(purpose, 159);
                    auto [start, length] = utf8::trim_extent(prefix);
                    purpose.resize(start + length);
                    purpose += "…";
                    item["purpose_truncated"] = true;
                }
                item["purpose"] = std::move(purpose);
                directory.push_back(std::move(item));
            }
            result["directory"] = {{"domain", query.domain},
                                   {"total_count", directory.size()},
                                   {"tools", std::move(directory)}};
            hint = raw_query.empty()
                       ? "Domain directory requested."
                       : "Directory entries are navigation only. No positive query evidence.";
            hint +=
                " Use man_tool for a plausible alias or query this domain. For a spilled snapshot_id use read_result_snapshot. Use read_file only for a file path.";
        } else if (!total && !plan.suggestions.empty()) {
            hint =
                query.domain.empty()
                    ? "No exact match. Check suggestions and unmatched terms against the task."
                    : "Spelling-recovery candidates include full contracts. Verify the original request before invoking. Unmatched words do not establish supported features.";
        } else if (!total)
            hint = search_miss_guidance;
        else if (!query.domain.empty())
            hint = "Check unmatched terms and the contract before invoking a match.";
        if (!total && !alternate && query.domain.empty()) {
            result["available_domains"] = selected.domains;
            if (!plan.query_matches.empty()) {
                auto counts = catalog_->facets(std::move(plan.query_matches));
                if (counts.code != execution::CatalogCode::ok)
                    return make_error_result(req, "catalog_error", "missing filter suggestion");
                result["filter_suggestions"] = facet_payload(std::move(counts));
                hint = "The supplied filters exclude matching tools. Check filter_suggestions.";
            }
            hint +=
                " Choose a domain from available_domains and pass domain alone to browse its directory.";
        }
        if (!total && !alternate)
            hint +=
                " If rephrasing, corrected filters and the relevant directory still yield no suitable tool, report possible unavailability and uncertainty. Stop repeating discovery.";
        if (!hint.empty())
            result["usage_hint"] = std::move(hint);
        return make_ok_result(req, std::move(result));
    }

    ToolCallOutcome handle_man_tool(ToolCallRequest const& req) const {
        if (!catalog_)
            return make_error_result(req, "unavailable", "discovery catalog unavailable");
        const auto key = req.arguments.contains("alias") ? "alias" : "name";
        auto selection = req.arguments.find("view");
        bool const specified = selection != req.arguments.end();
        if (specified && *selection != "input" && *selection != "output" && *selection != "full")
            return make_error_result(req, "invalid_arguments",
                                     "man_tool view must be input, output or full");
        if (!req.arguments.contains(key))
            return make_error_result(req, "invalid_arguments", "man_tool name is required");
        if (req.arguments.contains("name") && req.arguments.contains("alias"))
            return make_error_result(req, "invalid_arguments",
                                     "man_tool: specify only one of name and alias");
        if (!req.arguments[key].is_string())
            return make_error_result(req, "invalid_arguments",
                                     std::string("man_tool ") + key + " must be a string");
        if (req.arguments.size() != (specified ? 2u : 1u))
            return make_error_result(
                req, "invalid_arguments",
                "man_tool: unexpected argument; accepted fields: name (or alias), view");
        auto alias = trim_whitespace(req.arguments[key].get<std::string>());
        if (alias.empty())
            return make_error_result(req, "invalid_arguments",
                                     std::string("man_tool ") + key + " must not be blank");
        auto project = [&](ir::Json contract) -> ToolCallOutcome {
            if (!contract.is_object())
                return make_error_result(req, "invalid_contract", "invalid tool contract");
            if (!specified || *selection == "input")
                contract.erase("output_schema");
            else {
                if (!contract.contains("output_schema"))
                    return make_error_result(req, "unavailable",
                                             "No output schema was published for this tool.");
                if (*selection == "output")
                    contract.erase("input_schema");
            }
            return make_ok_result(
                req, {{"ok", true}, {"alias", alias}, {"contract", std::move(contract)}});
        };
        // Discovery builtins are frozen on the wire but have no provider dispatch row.
        if (alias == "search_tools" || alias == "man_tool" || alias == "call_tool" ||
            (snapshot_reader_builtin_ && alias == "read_result_snapshot")) {
            for (auto const& def : ir::tool_definitions(frozen_tools_))
                if (def.name == alias)
                    return project({{"alias", alias},
                                    {"description", def.description},
                                    {"input_schema", def.input_schema}});
        }
        auto raw = catalog_->payload(alias, static_cast<int>(execution::CatalogView::contract));
        if (raw.code != execution::CatalogCode::ok) {
            return make_error_result(req, "unknown_tool", "unknown tool alias: " + alias);
        }
        auto parsed = ir::parse_json(raw.value);
        if (!std::holds_alternative<ir::Json>(parsed))
            return make_error_result(req, "invalid_contract", "corrupt tool contract payload");
        return project(std::get<ir::Json>(std::move(parsed)));
    }

    ToolCallOutcome handle_read_snapshot(ToolCallRequest const& req) const {
        auto invalid = [&](std::string detail) {
            return make_error_result(req, "invalid_arguments",
                                     "read_result_snapshot: " + std::move(detail));
        };
        for (auto const& [key, value] : req.arguments.items())
            if (key != "snapshot_id" && key != "offset" && key != "limit")
                return invalid("unexpected argument; accepted fields: snapshot_id, offset, limit");
        if (!req.arguments.contains("snapshot_id"))
            return invalid("snapshot_id is required");
        if (!req.arguments["snapshot_id"].is_string())
            return invalid("snapshot_id must be a string");
        auto id = trim_whitespace(req.arguments["snapshot_id"].get<std::string>());
        if (!valid_snapshot_id(id))
            return make_error_result(
                req, "invalid_snapshot_id",
                "read_result_snapshot: snapshot_id must be 1..96 ASCII letters, digits, hyphens or underscores");
        std::size_t offset = 0;
        std::size_t limit = 4096;
        auto read_integer = [&](char const* key, std::uint64_t maximum, std::size_t& target,
                                bool positive) {
            auto found = req.arguments.find(key);
            if (found == req.arguments.end())
                return true;
            if (!found->is_number_integer())
                return false;
            std::uint64_t value;
            if (found->is_number_unsigned())
                value = found->get<std::uint64_t>();
            else {
                auto signed_value = found->get<std::int64_t>();
                if (signed_value < 0)
                    return false;
                value = static_cast<std::uint64_t>(signed_value);
            }
            if (value > maximum || (positive && value == 0))
                return false;
            target = static_cast<std::size_t>(value);
            return true;
        };
        if (!read_integer("offset", std::numeric_limits<std::size_t>::max(), offset, false))
            return invalid("offset must be a nonnegative integer within the native size range");
        if (!read_integer("limit", 32768, limit, true))
            return invalid("limit must be an integer from 1 to 32768");

        if (snapshot_root_.empty())
            return make_error_result(req, "unavailable", "result snapshot storage unavailable",
                                     "inspect_storage");
        auto path = (std::filesystem::path(snapshot_root_) / (id + ".txt")).string();
        int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0 && errno != ENOENT)
            return make_error_result(req, "io_error", snapshot_io_reason("open", errno),
                                     "inspect_storage");
        if (fd < 0)
            return make_error_result(req, "not_found", "snapshot not found: " + id);
        struct stat st{};
        if (::fstat(fd, &st) != 0) {
            const auto error = errno;
            ::close(fd);
            return make_error_result(req, "io_error", snapshot_io_reason("stat", error),
                                     "inspect_storage");
        }
        if (!S_ISREG(st.st_mode) || st.st_size < 0) {
            ::close(fd);
            return make_error_result(req, "io_error", "snapshot is not a readable regular file",
                                     "inspect_storage");
        }
        const auto total = static_cast<std::size_t>(st.st_size);
        std::string chunk;
        if (offset < total) {
            // Look ahead by at most one scalar to validate a split character without charging it to this page.
            auto to_read = std::min(limit + 3, total - offset);
            chunk.resize(to_read);
            if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
                const auto error = errno;
                ::close(fd);
                return make_error_result(req, "io_error", snapshot_io_reason("seek", error),
                                         "inspect_storage");
            }
            std::size_t got_total = 0;
            while (got_total < to_read) {
                ssize_t n = ::read(fd, chunk.data() + got_total, to_read - got_total);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0) {
                    const auto error = errno;
                    ::close(fd);
                    return make_error_result(
                        req, "io_error",
                        n == 0 ? "snapshot ended before the requested range was read"
                               : snapshot_io_reason("read", error),
                        "inspect_storage");
                }
                got_total += static_cast<std::size_t>(n);
            }
        }
        ::close(fd);
        if (!chunk.empty()) {
            if (utf8::continuation_byte(chunk.front()))
                return make_error_result(req, "invalid_utf8_boundary",
                                         "offset must start a UTF-8 character");
            auto end = utf8::prefix_end(chunk, std::min(limit, chunk.size()));
            auto checked = utf8::suffix_begin(chunk, std::min(limit, chunk.size()));
            if (!ir::valid_utf8(std::string_view(chunk).substr(0, checked)))
                return make_error_result(req, "invalid_snapshot_encoding",
                                         "snapshot contains invalid UTF-8", "inspect_storage");
            if (!end)
                return make_error_result(
                    req, "invalid_utf8_boundary",
                    "increase limit to at least 4 bytes to read a UTF-8 character");
            if (max_inline_chars_)
                end = execution::prefix_bytes(std::string_view(chunk).substr(0, end),
                                              max_inline_chars_);
            chunk.resize(end);
        }
        return make_ok_result(req, {{"ok", true},
                                    {"snapshot_id", id},
                                    {"offset", offset},
                                    {"bytes_read", chunk.size()},
                                    {"total_bytes", total},
                                    {"eof", offset + chunk.size() >= total},
                                    {"content", std::move(chunk)}});
    }

    Enqueue
    dispatch_facet_call(ToolCallRequest req, std::string alias, std::string canonical,
                        std::string args_json, std::string mode,
                        std::function<void(ToolCallOutcome)> finish,
                        std::optional<lease::access::shared_access<Management const>> management,
                        std::uint64_t resumed_generation = 0) noexcept {
        if (!facet_owner_ || !facet_owner_->facet) {
            return schedule_deferred(
                std::move(finish), make_error_result(req, "unavailable",
                                                     "no tool facet attached for alias: " + alias));
        }
        std::optional<recall_tool::Work> recall;
        std::optional<mutation_tool::Work> mutation;
        if (bind_recall_ && alias == "recall_memory") {
            auto decoded = recall_tool::decode(std::move(req.arguments));
            if (auto* error = std::get_if<ir::Error>(&decoded))
                return schedule_deferred(
                    std::move(finish),
                    make_error_result(req, "invalid_arguments",
                                      "recall_memory: " + std::string(error->diagnostic),
                                      "correct_input", "builtin:memory"));
            auto input = std::get<memory::recall::Input>(std::move(decoded));
            auto binding = bind_recall_();
            if (!binding.operation || binding.provider.empty() ||
                (!input.provider.empty() && input.provider != binding.provider))
                return schedule_deferred(
                    std::move(finish), make_error_result(req, "unavailable",
                                                         "Requested memory provider is not mounted",
                                                         "inspect_storage", "builtin:memory"));
            input.active_provider = std::move(binding.provider);
            auto query = memory::recall::prepare(std::move(input));
            if (!query)
                return schedule_deferred(std::move(finish),
                                         make_error_result(req, "invalid_arguments",
                                                           "Invalid recall_memory query",
                                                           "correct_input", "builtin:memory"));
            recall.emplace(std::move(binding.operation), std::move(*query));
        }
        if (bind_mutation_ &&
            std::ranges::find(mutation_aliases_, alias) != mutation_aliases_.end()) {
            if (req.call_id.empty() || req.turn_id.empty())
                return schedule_deferred(
                    std::move(finish),
                    make_error_result(
                        req, "missing_execution_context",
                        alias +
                            ": the runtime did not supply a turn or call identifier. No write started.",
                        "do_not_retry", "builtin:memory"));
            auto prepared = mutation_tool::prepare(
                alias, std::move(req.arguments), req.turn_id + ":" + req.call_id + ":" + canonical);
            if (auto* error = std::get_if<mutation_tool::InvalidArguments>(&prepared))
                return schedule_deferred(std::move(finish),
                                         make_error_result(req, "invalid_arguments",
                                                           alias + ": " + error->diagnostic,
                                                           "correct_input", "builtin:memory"));
            auto binding = bind_mutation_();
            if (!binding.operation || binding.provider.empty() || binding.generation.empty())
                return schedule_deferred(
                    std::move(finish),
                    make_error_result(req, "unavailable", "Memory provider is not ready for writes",
                                      "inspect_storage", "builtin:memory"));
            mutation.emplace(std::move(binding),
                             std::get<memory::mutation::Request>(std::move(prepared)));
        }
        if (!facet_owner_->calls.try_acquire())
            return Enqueue::closed;
        const auto generation = resumed_generation ? resumed_generation : generation_;
        std::unique_ptr<FacetWorkJob> job(new (std::nothrow)
                                              FacetWorkJob(facet_owner_->access, generation));
        if (!job) {
            facet_owner_->complete();
            return Enqueue::full;
        }
        if (management && service_deadline_ &&
            std::ranges::find(deadline_writes_, alias) != deadline_writes_.end()) {
            // The write is durable before its physical callback returns. Even a
            // lost reply must re-read the ledger, never repeat the operation.
            finish = [port = *management,
                      done = std::move(finish)](ToolCallOutcome outcome) mutable {
                if (port->state->host->impl_->service_deadline_ &&
                    port->state->host->deadline_changed_)
                    port->state->host->deadline_changed_(true);
                done(std::move(outcome));
            };
        }
        if (management)
            job->management.emplace(std::move(*management));
        job->recall = std::move(recall);
        job->mutation = std::move(mutation);
        // Own the cold-rendered body across reload. The history publication
        // alone decides eligibility, including other calls in this same batch.
        if (auto it = success_hints_.find(alias); it != success_hints_.end())
            job->success_hint.emplace(history::ToolSuccessHint{alias, it->second});
        if (auto it = context_purposes_.find(alias); it != context_purposes_.end())
            job->context_purpose = it->second;
        if (auto it = echo_tags_.find(alias); it != echo_tags_.end())
            job->echo_tag = it->second;
        auto route = transform_routes_.find(alias);
        if (route != transform_routes_.end() && route->second.canonical == canonical &&
            mode == "indirect")
            job->transform_policy = route->second.policy;
        job->invoke_req = {req.turn_id,
                           req.call_id,
                           std::move(alias),
                           std::move(canonical),
                           std::move(args_json),
                           std::move(mode),
                           req.round_index,
                           req.position.index,
                           req.position.count,
                           std::move(req.transform),
                           generation};
        if (job->invoke_req.mode == "direct" && job->invoke_req.alias == "read_file" &&
            job->invoke_req.canonical == "op_file_read")
            job->invoke_req.source_hints = ir::Json(std::move(req.following)).dump();
        job->original = std::move(req);
        job->max_inline_chars = max_inline_chars_;
        job->snapshot_root = snapshot_root_;
        job->finish = std::move(finish);
        job->async.data = job.get();

        if (uv_async_init(loop_, &job->async, [](uv_async_t* handle) {
                auto* self = static_cast<FacetWorkJob*>(handle->data);
                // The send may wake the resident before it returns on the
                // producer. Do not close its handle until that call has finished.
                if (!self->sent.load(std::memory_order_acquire)) {
                    (void)uv_async_send(handle);
                    return;
                }
                auto cb = std::move(self->finish);
                const auto generation = self->admission.generation;
                auto original = std::move(self->original);
                auto reply = std::move(self->result);
                auto max_chars = self->max_inline_chars;
                auto snap_root = std::move(self->snapshot_root);
                uv_close(reinterpret_cast<uv_handle_t*>(handle), [](uv_handle_t* h) {
                    auto* job = static_cast<FacetWorkJob*>(h->data);
                    delete job;
                });
                // A physical invocation may have reserved a delivery even when
                // its consumer retired or its transport receipt failed. No L1
                // publication happened, so release that reservation on the owner.
                auto abort_unpublished =
                    [&](Fault failure, std::optional<ToolCallResult> rejection = {}) noexcept {
                        bool live = self->admission.state->alive.load(std::memory_order_acquire);
                        auto finish = [done = live ? std::move(cb)
                                                   : std::function<void(ToolCallOutcome)>{},
                                       error = std::move(failure),
                                       rejection = std::move(rejection)](bool released) mutable {
                            if (released && done && rejection)
                                return done(std::move(*rejection));
                            if (!released)
                                error.diagnostic += "; unpublished delivery abort failed";
                            if (done)
                                done(std::move(error));
                            else if (!released)
                                std::fputs(
                                    "native tool delivery abort failed after consumer retirement\n",
                                    stderr);
                        };
                        if (!reply.delivery_token || reply.delivery_token->empty())
                            return finish(true);
                        auto& facet = self->admission.state->facet;
                        if (!facet || !facet->asynchronous_delivery())
                            return finish(facet &&
                                          facet->settle_delivery(*reply.delivery_token,
                                                                 ToolFacetDeliveryAction::abort));
                        DeliveryJob::submit(
                            handle->loop,
                            self->admission.delivery(std::move(*reply.delivery_token)),
                            ToolFacetDeliveryAction::abort, std::move(finish));
                    };
                if (!self->admission.state->alive.load(std::memory_order_acquire) || !cb)
                    return abort_unpublished(
                        {FaultKind::stale, Extent::uncertain, "tool consumer retired"});
                if (!reply.transport_ok)
                    return abort_unpublished({FaultKind::transport, Extent::uncertain,
                                              reply.diagnostic.empty()
                                                  ? std::string("tool facet transport failure")
                                                  : std::move(reply.diagnostic)});
                if (reply.transform) {
                    if (!self->transform_policy || self->invoke_req.transform ||
                        reply.delivery_token || reply.receipt || !reply.captures.empty() ||
                        reply.ok || !reply.contexts.empty() || !reply.content.empty() ||
                        !reply.structured_json.empty() || !reply.model_metadata_json.empty() ||
                        reply.finalization_required || reply.stop_after_batch) {
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "invalid tool transform"});
                    }
                    auto key = FacetState::TransformKey{self->invoke_req.turn_id,
                                                        self->invoke_req.call_id};
                    if (self->admission.state->calls.closing() ||
                        !self->admission.state->suspended
                             .emplace(std::move(key), std::move(self->invoke_req))
                             .second) {
                        cb(Fault{FaultKind::stale, Extent::not_applied,
                                 "tool transform no longer admissible"});
                        return;
                    }
                    ++self->admission.state->pins[generation].count;
                    reply.transform->policy = *self->transform_policy;
                    cb(std::move(*reply.transform));
                    return;
                }
                if (reply.receipt && !reply.receipt->valid(reply.ok)) {
                    return abort_unpublished(
                        {FaultKind::schema, Extent::uncertain, "invalid tool receipt"});
                }
                ToolCallResult out;
                out.receipt = reply.receipt;
                if (!reply.ok && !out.receipt)
                    out.receipt = InvocationReceipt{InvocationKind::failed, ir::Effect::unknown,
                                                    execution::Retry::reconcile_first};
                if (out.receipt)
                    out.result.value.effect = out.receipt->effect;
                out.result.value.call_id = original.call_id;
                out.result.value.name = original.tool_name;
                for (auto& capture : reply.captures) {
                    constexpr std::string_view hex = "0123456789abcdef";
                    if (snap_root.empty() || capture.id.size() != 32 ||
                        capture.id.find_first_not_of(hex) != std::string::npos ||
                        capture.digest.size() != 64 ||
                        capture.digest.find_first_not_of(hex) != std::string::npos ||
                        !reply.delivery_token || reply.delivery_token->empty() ||
                        std::ranges::any_of(out.result.value.snapshot_refs, [&](auto const& prior) {
                            return prior.snapshot_id == capture.id;
                        })) {
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "invalid capture receipt"});
                    }
                    auto path = (std::filesystem::path(snap_root) / (capture.id + ".txt")).string();
                    out.result.value.snapshot_refs.push_back(
                        {std::move(capture.id), std::move(path), std::move(capture.digest),
                         capture.bytes, original.call_id, std::move(capture.coverage)});
                }
                if (self->context_purpose == ContentPurpose::prompt_context) {
                    if (!reply.ok)
                        reply.contexts.clear();
                    else if (!prompt_fits(reply.contexts)) {
                        auto effect = out.receipt ? out.receipt->effect : ir::Effect::unknown;
                        auto rejected = make_error_result(
                            original, "prompt_context_limit",
                            "No prompt was injected. Attached instructions exceed the " +
                                std::to_string(prompt_context_bytes) +
                                " byte limit. Request a shorter version or read the material in sections.",
                            "do_not_retry", "native.execution", effect);
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "prompt context exceeds budget"},
                            std::move(rejected));
                    }
                }
                out.result.value.content = std::move(reply.content);
                out.result.value.ok = reply.ok;
                out.result.value.status =
                    reply.status.empty() ? (reply.ok ? "ok" : "error") : std::move(reply.status);
                if (!reply.structured_json.empty())
                    out.result.structured_json = std::move(reply.structured_json);
                out.provider_id =
                    reply.provider_id.empty() ? "python.tool_facet" : std::move(reply.provider_id);
                out.stop_after_batch = reply.stop_after_batch;
                out.finalization_required = reply.finalization_required;
                out.stagnation_structured_json = std::move(reply.stagnation_structured_json);
                out.stagnation_text = std::move(reply.stagnation_text);
                if (reply.ok)
                    out.success_hint = self->success_hint ? std::move(self->success_hint)
                                                          : std::move(reply.success_hint);
                out.echo_tag = std::move(self->echo_tag);
                out.echo_alias = std::move(self->invoke_req.alias);
                out.contexts = std::move(reply.contexts);
                budget_receipt(out, max_chars, snap_root, self->context_purpose);
                if (reply.delivery_token && !reply.delivery_token->empty()) {
                    auto custody = self->admission.delivery(std::move(*reply.delivery_token),
                                                            std::exchange(out.commit_delivery, {}),
                                                            std::exchange(out.abort_delivery, {}));
                    if (custody.state->facet->asynchronous_delivery()) {
                        custody.slot->submit = [loop = handle->loop](DeliveryPin pin,
                                                                     ToolFacetDeliveryAction action,
                                                                     DeliveryDone done) {
                            DeliveryJob::submit(loop, std::move(pin), action, std::move(done));
                        };
                        out.physical_delivery = [custody](ToolFacetDeliveryAction action,
                                                          DeliveryDone done) {
                            custody.slot->submit(custody, action, std::move(done));
                        };
                    } else {
                        out.commit_delivery = [custody]() noexcept {
                            return DeliveryPin(custody).settle(ToolFacetDeliveryAction::commit);
                        };
                        out.abort_delivery = [custody]() noexcept {
                            return DeliveryPin(custody).settle(ToolFacetDeliveryAction::abort);
                        };
                        out.acknowledge = [custody]() noexcept {
                            return DeliveryPin(custody).settle(
                                ToolFacetDeliveryAction::acknowledge);
                        };
                    }
                }
                if (!reply.refresh_provider.empty()) {
                    auto complete = [cb = std::move(cb), out = std::move(out),
                                     metadata = std::move(reply.model_metadata_json)](
                                        ToolPluginReceipt publication) mutable {
                        if (!publication.ok) {
                            out.result.value.ok = false;
                            out.result.value.status = "error";
                            out.result.value.content +=
                                "\nTool catalogue refresh failed. " + publication.diagnostic;
                            out.result.structured_json = ir::Json{{"error",
                                                                   {{"code", "projection_failed"},
                                                                    {"retry", "reconcile_first"}}}}
                                                             .dump();
                            out.receipt = InvocationReceipt{
                                InvocationKind::failed,
                                out.result.value.effect.value_or(ir::Effect::unknown),
                                execution::Retry::reconcile_first};
                            out.success_hint.reset();
                            metadata = ir::Json{{"code", "projection_failed"}}.dump();
                        }
                        append_model_metadata(out, metadata);
                        cb(std::move(out));
                    };
                    if (!self->management || !reply.receipt || reply.delivery_token) {
                        ToolPluginReceipt refused{};
                        refused.diagnostic = "refresh requires a managed provider receipt";
                        return complete(std::move(refused));
                    }
                    return (*self->management)
                        ->refresh(std::move(reply.refresh_provider), generation,
                                  std::move(complete));
                }
                append_model_metadata(out, reply.model_metadata_json);
                cb(std::move(out));
            }) != 0)
            return Enqueue::full;

        // The libuv close callback owns destruction after successful init.
        auto* pending = job.release();
        flux_foundry::task_wrapper_sbo work{[access = lease::access::make_rw<lease::access::shared>(
                                                 *pending)]() mutable noexcept {
            uv_async_t* signal = nullptr;
            bool delegated = false;
            {
                auto writer = std::move(access);
                writer.write([&](FacetWorkJob& value) {
                    signal = &value.async;
                    if (value.mutation)
                        value.result = value.mutation->execute();
                    else if (value.recall || value.admission.state->facet) {
                        ToolReplyOwner port(new (std::nothrow) FacetWorkJob::Reply(signal));
                        if (!port) {
                            value.result.diagnostic = "tool completion allocation failed";
                            return;
                        }
                        delegated = true;
                        if (value.recall)
                            value.admission.state->worker->start_recall(std::move(*value.recall),
                                                                        std::move(port));
                        else
                            value.admission.state->facet->start(value.invoke_req, std::move(port));
                    }
                });
            }
            if (!delegated)
                FacetWorkJob::arrive(signal);
            FacetWorkJob::arrive(signal);
        }};
        if (!facet_owner_->worker || !facet_owner_->worker->submit(std::move(work))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&pending->async),
                     [](uv_handle_t* h) { delete static_cast<FacetWorkJob*>(h->data); });
            return Enqueue::full;
        }
        return Enqueue::queued;
    }

    template <class Work, class Result>
    Enqueue submit_lane(Work, std::function<void(Result)>) const noexcept;
    struct NativeOutput {
        std::string outer, root;
        std::size_t limit{};
        std::string alias{};
        ToolCallOutcome deliver(ToolCallOutcome result) {
            if (auto* ok = std::get_if<ToolCallResult>(&result)) {
                ok->result.value.name = std::move(outer);
                ok->echo_alias = std::move(alias);
                if (!ok->result.value.ok && !ok->receipt) {
                    ok->receipt = InvocationReceipt{InvocationKind::failed, ir::Effect::unknown,
                                                    execution::Retry::reconcile_first};
                    ok->result.value.effect = ir::Effect::unknown;
                }
                budget_receipt(*ok, limit, root);
                append_model_metadata(*ok);
            }
            return result;
        }
    };
    struct NativeDelivery {
        NativeToolWork work;
        NativeOutput output;
        ToolCallOutcome apply() {
            return output.deliver(work());
        }
    };
    Enqueue invoke_native(NativeOperation const& operation, ToolCallRequest req, std::string outer,
                          NativeToolDone finish) {
        NativeOutput output{std::move(outer), snapshot_root_, max_inline_chars_};
        if (output.outer != req.tool_name)
            output.alias = req.tool_name;
        if (auto* start = std::get_if<NativeToolStart>(&operation)) {
            return defer([begin = *start, req = std::move(req), output = std::move(output),
                          finish = std::move(finish)]() mutable {
                begin(std::move(req), [output = std::move(output),
                                       finish = std::move(finish)](ToolCallOutcome result) mutable {
                    finish(output.deliver(std::move(result)));
                });
            });
        }
        if (auto* prepare = std::get_if<NativeToolPreparation>(&operation)) {
            auto work = (*prepare)(std::move(req));
            if (!work)
                return schedule_deferred(std::move(finish),
                                         Fault{FaultKind::unavailable, Extent::not_applied,
                                               "native work preparation failed"});
            return submit_lane<NativeDelivery, ToolCallOutcome>(
                {std::move(work), std::move(output)}, std::move(finish));
        }
        auto result = std::get<NativeToolHandler>(operation)(req);
        return defer(
            [finish = std::move(finish), output = std::move(output),
             result = std::move(result)]() mutable { finish(output.deliver(std::move(result))); });
    }

    Enqueue
    submit(ToolCallRequest req, std::function<void(ToolCallOutcome)> finish,
           std::optional<lease::access::shared_access<Management const>> management) noexcept {
        if (!loop_ || facet_owner_->calls.closing())
            return Enqueue::closed;
        if (!req.allow_tools)
            return schedule_deferred(std::move(finish),
                                     Fault{FaultKind::revoked, Extent::not_applied,
                                           "tool invocation disabled for this round"});
        if (!ir::valid_utf8(req.tool_name) || !ir::valid_utf8(req.call_id) ||
            !ir::valid_utf8(req.turn_id))
            return schedule_deferred(std::move(finish),
                                     Fault{FaultKind::schema, Extent::not_applied,
                                           "invalid tool invocation identity encoding"});
        if (!req.arguments.is_object() || ir::validate_wire_json(req.arguments))
            return schedule_deferred(
                std::move(finish),
                make_error_result(req, "invalid_arguments",
                                  "expected a JSON object with valid wire values"));
        // Only resident discovery, snapshot reads and the canonical file read are
        // audited here. In particular call_tool cannot tunnel a mutation.
        if (req.read_only) {
            const bool discovery = discovery_builtins_ &&
                                   (req.tool_name == "search_tools" || req.tool_name == "man_tool");
            const bool snapshot =
                snapshot_reader_builtin_ && req.tool_name == "read_result_snapshot";
            if (req.transform || (!discovery && !snapshot && req.tool_name != "read_file"))
                return schedule_deferred(
                    std::move(finish),
                    make_error_result(
                        req, "invalid_route",
                        "This side question permits read-only tools only. Leave changes to the main conversation."));
        }
        if (req.transform && (!discovery_builtins_ || req.tool_name != "call_tool"))
            return schedule_deferred(std::move(finish), Fault{FaultKind::stale, Extent::not_applied,
                                                              "invalid transform route"});
        if (snapshot_reader_builtin_ && req.tool_name == "read_result_snapshot") {
            return schedule_deferred(std::move(finish), handle_read_snapshot(req));
        }
        if (discovery_builtins_) {
            if (req.tool_name == "search_tools")
                return schedule_deferred(std::move(finish), handle_search_tools(req));
            if (req.tool_name == "man_tool")
                return schedule_deferred(std::move(finish), handle_man_tool(req));
            if (req.tool_name == "call_tool") {
                const bool named = req.arguments.contains("name");
                const auto key = named ? "name" : "alias";
                const auto args = named ? "args" : "arguments";
                const bool supplied = req.arguments.contains(args);
                auto invalid = [&](std::string message) {
                    return schedule_deferred(std::move(finish),
                                             make_error_result(req, "invalid_arguments",
                                                               "call_tool: " + std::move(message)));
                };
                if (!req.arguments.contains(key))
                    return invalid("name is required");
                if (req.arguments.contains("name") && req.arguments.contains("alias"))
                    return invalid("specify only one of name and alias");
                if (!req.arguments[key].is_string())
                    return invalid(std::string(key) + " must be a string");
                if (req.arguments.contains(named ? "arguments" : "args"))
                    return invalid(named ? "use args with name, not arguments"
                                         : "use arguments with alias, not args");
                if (supplied && !req.arguments[args].is_object())
                    return invalid(std::string(args) + " must be a JSON object");
                if (req.arguments.size() != (supplied ? 2u : 1u))
                    return invalid(
                        "unexpected argument; accepted fields: name, args (or alias, arguments)");
                auto alias = trim_whitespace(req.arguments[key].get<std::string>());
                if (alias.empty())
                    return invalid(std::string(key) + " must not be blank");
                ir::Json inner_args =
                    supplied ? std::move(req.arguments[args]) : ir::Json::object();
                if (req.transform) {
                    auto state = facet_owner_->access;
                    auto found = state->suspended.find({req.turn_id, req.call_id});
                    if (found == state->suspended.end() || found->second.alias != alias ||
                        found->second.arguments_json != inner_args.dump() ||
                        found->second.round_index != req.round_index ||
                        found->second.call_index != req.position.index ||
                        found->second.batch_size != req.position.count)
                        return schedule_deferred(std::move(finish),
                                                 Fault{FaultKind::stale, Extent::not_applied,
                                                       "invalid transform continuation"});
                    auto prior = std::move(found->second);
                    state->suspended.erase(found);
                    auto queued = dispatch_facet_call(
                        std::move(req), std::move(alias), std::move(prior.canonical),
                        std::move(prior.arguments_json), "indirect", std::move(finish),
                        std::move(management), prior.generation);
                    state->release_generation(prior.generation);
                    return queued;
                }
                if (!dispatch_)
                    return schedule_deferred(
                        std::move(finish),
                        make_error_result(req, "unavailable", "dispatch index unavailable"));
                if (management && (*management)->fenced(alias))
                    return schedule_deferred(
                        std::move(finish),
                        make_error_result(
                            req, "provider_switching",
                            "Plugin retirement in progress. Wait for the published routes before retrying.",
                            "safe", "native.execution", ir::Effect::not_started));
                if (management && (*management)->unavailable(alias))
                    return schedule_deferred(
                        std::move(finish),
                        make_error_result(
                            req, "manager_unavailable",
                            "The Manager exited. No call was submitted. Check plugin status and wait for attachment recovery before retrying.",
                            "reconcile_first", "native.execution", ir::Effect::not_started));
                auto route = dispatch_->resolve(alias, execution::Mode::indirect);
                if (!route.outcome) {
                    return schedule_deferred(
                        std::move(finish),
                        make_error_result(req, "invalid_route",
                                          std::string(route.outcome.diagnostic) + ": " + alias));
                }
                auto canonical = dispatch_->canonical(alias);
                if (!canonical.outcome) {
                    return schedule_deferred(std::move(finish),
                                             make_error_result(req, "unknown_alias",
                                                               "unknown indirect alias: " + alias));
                }
                if (resident_management_ && alias == "manage_plugin") {
                    if (!management || canonical.canonical != "op_plugin_mgmt_manage" ||
                        !req.position.valid() || req.position.count != 1)
                        return schedule_deferred(
                            std::move(finish),
                            make_error_result(req, "invalid_route",
                                              "Plugin management requires an exclusive call."));
                    auto invalid = [&](std::string detail) {
                        return schedule_deferred(
                            std::move(finish),
                            make_error_result(req, "invalid_arguments",
                                              "manage_plugin: " + std::move(detail)));
                    };
                    if (!inner_args.contains("name"))
                        return invalid("name is required");
                    if (!inner_args["name"].is_string() ||
                        trim_whitespace(inner_args["name"].get_ref<std::string const&>()).empty())
                        return invalid("name must be a nonblank string");
                    if (!inner_args.contains("operation"))
                        return invalid("operation is required");
                    if (!inner_args["operation"].is_string())
                        return invalid("operation must be a string");
                    if (inner_args.size() != 2)
                        return invalid("unexpected argument; accepted fields: name, operation");
                    auto name = inner_args["name"].get<std::string>();
                    auto op = inner_args["operation"].get<std::string>();
                    ToolPluginAction action;
                    if (op == "attach")
                        action = ToolPluginAction::attach;
                    else if (op == "detach")
                        action = ToolPluginAction::detach;
                    else if (op == "enable")
                        action = ToolPluginAction::enable;
                    else if (op == "disable")
                        action = ToolPluginAction::disable;
                    else if (op == "reload")
                        action = ToolPluginAction::reload;
                    else
                        return invalid(
                            "operation must be attach, detach, enable, disable or reload");
                    if (!(*management)->manages(name))
                        return schedule_deferred(
                            std::move(finish),
                            make_error_result(
                                req, "invalid_route",
                                "No independently manageable tool plugin with this name."));
                    return defer([port = std::move(*management), req = std::move(req),
                                  finish = std::move(finish), name = std::move(name),
                                  op = std::move(op), action, limit = max_inline_chars_,
                                  root = snapshot_root_]() mutable {
                        auto code = port->begin(
                            name, action,
                            [name, op, req, finish, limit, root](ToolPluginReceipt receipt) {
                                ir::Json result = {
                                    {"plugin_id", name},
                                    {"operation", op},
                                    {"status", receipt.ok ? "ok" : "error"},
                                    {"attached", receipt.attached},
                                    {"enabled", receipt.enabled},
                                    {"preference_unknown", receipt.preference_unknown},
                                    {"logical_unload_committed", receipt.logical_unload_committed},
                                    {"generation", receipt.generation}};
                                auto out =
                                    receipt.ok
                                        ? make_ok_result(req, result, "builtin:plugins")
                                        : make_error_result(req, "plugin_management_failed",
                                                            receipt.diagnostic, "reconcile_first",
                                                            "builtin:plugins");
                                out.echo_alias = "manage_plugin";
                                if (receipt.reconciliation_only)
                                    result["reconciliation_only"] = true;
                                if (!receipt.ok) {
                                    out.receipt->retry = execution::Retry::reconcile_first;
                                    result["reason"] = receipt.diagnostic;
                                    out.result.structured_json = result.dump();
                                    out.result.value.content = *out.result.structured_json;
                                }
                                if (receipt.changed)
                                    out.result.value.effect = out.receipt->effect =
                                        ir::Effect::applied;
                                else if (receipt.preference_unknown && !receipt.reconciliation_only)
                                    out.result.value.effect = out.receipt->effect =
                                        ir::Effect::unknown;
                                budget_receipt(out, limit, root);
                                if (!receipt.ok) {
                                    out.failure_advice = ToolCallResult::FailureAdvice{
                                        "plugin_management_failed",
                                        receipt.logical_unload_committed
                                            ? "Logical unload already committed. Check the saved enablement and current attachment before any further change. Do not repeat the unload."
                                        : receipt.preference_unknown
                                            ? "Verify saved enablement and current attachment before retrying. The saved preference is unconfirmed."
                                            : "Check the reported attachment and enablement, then resolve the reported blocker before retrying."};
                                    append_model_metadata(out);
                                }
                                finish(std::move(out));
                            });
                        if (code == Enqueue::full)
                            finish(make_error_result(req, "unavailable",
                                                     "Plugin management is busy.", "safe"));
                        else if (code != Enqueue::queued)
                            finish(make_error_result(
                                req, "unavailable",
                                "Plugin management did not accept the operation."));
                    });
                }
                if (auto found = native_handlers_.find(alias); found != native_handlers_.end()) {
                    auto outer = std::move(req.tool_name);
                    req.tool_name = std::move(alias);
                    req.arguments = std::move(inner_args);
                    return invoke_native(found->second, std::move(req), std::move(outer),
                                         std::move(finish));
                }
                return dispatch_facet_call(std::move(req), std::move(alias),
                                           std::move(canonical.canonical), inner_args.dump(),
                                           "indirect", std::move(finish), std::move(management));
            }
        }

        // Direct tool call path: validate through DispatchIndex first!
        auto normalized = trim_whitespace(req.tool_name);
        if (!dispatch_)
            return schedule_deferred(
                std::move(finish),
                make_error_result(req, "unavailable", "no dispatch index configured"));
        if (management && (*management)->fenced(normalized))
            return schedule_deferred(
                std::move(finish),
                make_error_result(
                    req, "provider_switching",
                    "Plugin retirement in progress. Wait for the published routes before retrying.",
                    "safe", "native.execution", ir::Effect::not_started));
        if (management && (*management)->lost_override(normalized))
            return schedule_deferred(
                std::move(finish),
                make_error_result(
                    req, "provider_unavailable",
                    "The replacement failed after retirement. Inspect plugin status and explicitly reattach the enhanced provider or detach it to select the basic one.",
                    "reconcile_first", "native.execution", ir::Effect::not_started));
        if (management && (*management)->unavailable(normalized))
            return schedule_deferred(
                std::move(finish),
                make_error_result(
                    req, "manager_unavailable",
                    "The Manager exited. No call was submitted. Check plugin status and wait for attachment recovery before retrying.",
                    "reconcile_first", "native.execution", ir::Effect::not_started));
        auto selected = dispatch_->select_model(req.tool_name, normalized);
        if (!selected.route.outcome) {
            return schedule_deferred(
                std::move(finish),
                make_error_result(req, "unknown_tool",
                                  std::string(selected.route.outcome.diagnostic) + ": " +
                                      req.tool_name));
        }
        auto canonical = dispatch_->canonical(normalized);
        if (!canonical.outcome) {
            return schedule_deferred(
                std::move(finish),
                make_error_result(req, "unknown_tool", "unknown tool alias: " + req.tool_name));
        }
        if (req.read_only &&
            (canonical.canonical != "op_file_read" || native_handlers_.contains(normalized)))
            return schedule_deferred(
                std::move(finish),
                make_error_result(req, "invalid_route", "Unaudited side-question tool binding."));
        if (auto found = native_handlers_.find(normalized); found != native_handlers_.end()) {
            auto outer = req.tool_name;
            return invoke_native(found->second, std::move(req), std::move(outer),
                                 std::move(finish));
        }
        auto arguments = req.arguments.dump();
        return dispatch_facet_call(std::move(req), std::move(normalized),
                                   std::move(canonical.canonical), std::move(arguments), "direct",
                                   std::move(finish), std::move(management));
    }
};

NativeToolExecutionHost::NativeToolExecutionHost(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

void NativeToolExecutionHost::Management::fence_manager(Watch& watch, std::string id) const {
    if (auto owner = state->probes.find(id); owner != state->probes.end()) {
        watch.blocked = owner->second;
        return;
    }
    auto const& catalog = state->host->impl_->catalog_;
    if (!catalog)
        return;
    execution::CatalogQuery query{};
    query.module = std::move(id);
    auto selection = catalog->select(std::move(query));
    if (selection.code == execution::CatalogCode::ok)
        watch.blocked = std::move(selection.selected);
    else
        std::fputs("Manager route quarantine failed\n", stderr);
}
bool NativeToolExecutionHost::reserve_continuation() noexcept {
    return impl_->facet_owner_->calls.try_acquire();
}
void NativeToolExecutionHost::release_continuation() noexcept {
    auto guard = impl_->facet_owner_->access;
    guard->complete();
}
void NativeToolExecutionHost::settle_channel_change(PluginChangeDone done,
                                                    ToolPluginReceipt receipt) noexcept {
    auto guard = impl_->facet_owner_->access;
    done(std::move(receipt));
    guard->complete();
}

void NativeToolExecutionHost::quiesce(std::function<void()> joined) noexcept {
    auto guard = impl_->facet_owner_->access;
    if (management_ && management_->state->clock) {
        if (guard->calls.try_acquire())
            management_->state->clock->closed = [guard] { guard->complete(); };
        management_->state->clock.reset();
    }
    if (joined)
        guard->waiters.push_back(std::move(joined));
    // Retiring a suspended generation can re-enter quiesce or release the host.
    // Hold the first close ticket through the entire discard operation.
    if (!guard->calls.request_close(true))
        return guard->notify_drained();
    guard->discard_transforms({});
    guard->complete();
}

NativeToolExecutionHost::~NativeToolExecutionHost() {
    if (management_)
        management_->state->clock.reset();
    if (!impl_ || !impl_->facet_owner_)
        return;
    auto owner = std::move(impl_->facet_owner_);
    owner->alive.store(false, std::memory_order_release);
    (void)owner->calls.request_close();
    if (!owner->drained())
        owner->drain = std::move(owner);
}

NativeToolExecutionHost::CreateResult
NativeToolExecutionHost::create(uv_loop_s* loop, NativeToolHostOptions options) noexcept {
    if (!loop)
        return ToolHostError{ToolHostCode::invalid_manifest, "null libuv loop"};
    auto publisher = std::move(options.publish_controls);
    auto resolver = std::move(options.resolve_action);
    auto captures = std::move(options.control_captures);
    auto text = std::move(options.control_text);
    auto reviews = std::move(options.control_reviews);
    auto installed = std::move(options.installed_tool_plugins);
    auto community_versions = std::move(options.community_versions);
    auto task_events = std::move(options.task_events);
    auto channels = std::move(options.channel_plugins);
    auto facet = std::move(options.facet);
    ToolFacetManifest merged;
    if (facet) {
        auto described = facet->describe();
        if (auto* err = std::get_if<std::string>(&described))
            return ToolHostError{ToolHostCode::facet_error, std::move(*err)};
        merged = std::get<ToolFacetManifest>(std::move(described));
    } else {
        merged.dispatch.generation = merged.catalog.generation = merged.generation;
        merged.catalog.domains = "[]";
    }
    for (auto const& id : merged.manageable)
        if (std::ranges::find(installed, id) == installed.end())
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "unbound plugin management target"};
    auto unavailable = std::move(merged.unavailable_on_start);
    auto disabled = std::move(options.disabled_tool_plugins);
    auto defaults = std::move(options.default_disabled_tool_plugins);
    auto dependencies = std::move(options.tool_dependencies);
    auto database = std::move(options.preference_database);
    std::unordered_map<std::string, std::string> reserved;
    for (auto& slot : merged.dormant) {
        if ((disabled.empty() && unavailable.empty()) ||
            !reserved.emplace(slot.tool.name, std::move(slot.canonical)).second)
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "invalid disabled provider declarations"};
        merged.provider_tools.push_back(std::move(slot.tool));
    }
    auto controls = std::move(merged.controls);
    if (!controls.empty() && (!publisher || !resolver || merged.manageable.empty()))
        return ToolHostError{ToolHostCode::invalid_manifest, "unbound human control owner"};
    auto granted = std::move(options.execution_extensions);
    auto offer = std::move(merged.extension);
    if (offer && (std::ranges::find(granted, offer->id) == granted.end() ||
                  std::ranges::find(installed, offer->id) == installed.end()))
        return ToolHostError{ToolHostCode::invalid_manifest, "ungranted execution extension"};
    auto probes = std::move(merged.idle_probes);
    auto managers = std::move(merged.manager_pids);
    installed = merged.manageable;
    auto assembled = Impl::assemble(std::move(merged), std::move(options), false);
    if (auto* error = std::get_if<ToolHostError>(&assembled))
        return std::move(*error);
    auto impl = std::get<std::unique_ptr<Impl>>(std::move(assembled));
    impl->loop_ = loop;
    for (auto const& tool : ir::tool_definitions(impl->frozen_tools_))
        impl->frozen_bindings_.emplace(
            tool.name,
            impl->dispatch_ ? impl->dispatch_->canonical(tool.name).canonical : std::string{});
    for (auto& [name, canonical] : reserved) {
        auto found = impl->frozen_bindings_.find(name);
        if (found == impl->frozen_bindings_.end() || !found->second.empty())
            return ToolHostError{ToolHostCode::invalid_manifest, "disabled route conflict"};
        found->second = std::move(canonical);
    }
    impl->facet_owner_ = std::make_unique<FacetState>();
    impl->facet_owner_->facet = std::move(facet);
    if (impl->facet_owner_->facet) {
        impl->facet_owner_->worker = std::make_unique<FacetWorkerLane>();
        if (auto code = impl->facet_owner_->worker->error(); code)
            return ToolHostError{ToolHostCode::facet_error,
                                 std::string("tool FF worker initialization failed: ") +
                                     uv_strerror(code)};
    }
    auto host = std::unique_ptr<NativeToolExecutionHost>(
        new (std::nothrow) NativeToolExecutionHost(std::move(impl)));
    if (!host)
        return ToolHostError{ToolHostCode::invalid_manifest, "allocation failed"};
    if (!installed.empty() || host->impl_->resident_management_) {
        if (!host->impl_->facet_owner_->facet)
            return ToolHostError{ToolHostCode::invalid_manifest, "missing plugin facet"};
        host->management_.reset(new (std::nothrow)
                                    Management(lease::access::make_rw(*host), host->generation()));
        if (!host->management_ || !host->management_->state)
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "plugin management allocation failed"};
        for (auto const& [id, info] : channels.providers)
            if (info.version.empty() || !channels.change || id.empty() ||
                std::ranges::find(installed, id) != installed.end())
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "ambiguous channel management target"};
        host->management_->state->publish_controls = std::move(publisher);
        host->management_->state->resolve_action = std::move(resolver);
        host->management_->state->control_captures = std::move(captures);
        host->management_->state->control_text = std::move(text);
        host->management_->state->control_reviews = std::move(reviews);
        host->management_->state->channels = std::move(channels);
        host->management_->state->task_events = std::move(task_events);
        host->management_->state->database = std::move(database);
        for (auto& id : installed) {
            bool active = std::ranges::find(disabled, id) == disabled.end();
            bool default_enabled = std::ranges::find(defaults, id) == defaults.end();
            auto required = std::move(dependencies[id]);
            auto mounted = active && std::ranges::find(unavailable, id) == unavailable.end();
            Management::Registration registration{
                mounted, active, {}, default_enabled, std::move(required)};
            if (auto observer = community_versions.find(id); observer != community_versions.end()) {
                registration.source = pm::Source::third_party;
                registration.community_version = observer->second;
            }
            if (id.empty() ||
                id.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != id.npos ||
                !host->management_->state->entries
                     .try_emplace(std::move(id), std::move(registration))
                     .second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "invalid installed tool plugin"};
        }
        if (!host->management_->configure_dependencies())
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "invalid installed tool dependency graph"};
        auto& registry = *host->management_->state;
        if (offer) {
            auto active = registry.entries.find(offer->id);
            if (active == registry.entries.end() ||
                active->second.attached != probes.contains(offer->id) ||
                !registry.extension.initialize(std::move(*offer), host->generation(),
                                               active->second.attached))
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "execution extension admission refused"};
        }
        registry.probes = std::move(probes);
        registry.managers = std::move(managers);
        if (!registry.managers.empty() && !host->management_->supervise(loop))
            return ToolHostError{ToolHostCode::invalid_manifest, "manager watch unavailable"};
        for (auto& group : controls) {
            auto id = group.owner;
            auto found = registry.entries.find(id);
            if (found == registry.entries.end() || !found->second.attached ||
                group.binding_generation != host->generation() || registry.controls.contains(id))
                return ToolHostError{ToolHostCode::invalid_manifest, "invalid human control owner"};
            auto review_slot = host->management_->review_slot(group);
            auto published = registry.publish_controls(std::move(group), {});
            if (published.code != execution::GateCode::ok)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "plugin command registration refused"};
            registry.controls.emplace(
                id, Management::State::Grant{published.mount, host->generation(), review_slot});
        }
        for (auto const& [id, info] : host->management_->state->channels.providers)
            host->management_->state->entries.try_emplace(
                id, Management::Registration{info.enabled,
                                             info.enabled,
                                             {},
                                             info.default_enabled,
                                             {},
                                             {},
                                             info.version,
                                             1,
                                             info.origin == ChannelOrigin::builtin
                                                 ? pm::Source::first_party
                                                 : pm::Source::third_party});
    }
    return host;
}

Enqueue
NativeToolExecutionHost::manage_plugin(std::string id, ToolPluginAction action,
                                       std::function<void(ToolPluginReceipt)> finish) noexcept {
    auto caller = uv_thread_self();
    if (!management_ || !uv_thread_equal(&caller, &impl_->owner_))
        return Enqueue::invalid;
    if (impl_->facet_owner_->calls.closing())
        return Enqueue::closed;
    return management_->begin(std::move(id), action, std::move(finish));
}

std::variant<std::unique_ptr<NativeToolExecutionHost::Impl>, ToolHostError>
NativeToolExecutionHost::Impl::assemble(ToolFacetManifest merged, NativeToolHostOptions options,
                                        bool replacing) {
    auto impl = std::unique_ptr<Impl>(new (std::nothrow) Impl{});
    if (!impl)
        return ToolHostError{ToolHostCode::invalid_manifest, "allocation failed"};
    impl->generation_ = merged.generation;
    impl->guidance_.guides = std::move(merged.guides);
    impl->resident_management_ = merged.resident_management;
    impl->service_deadline_ = merged.service_deadline;
    impl->deadline_writes_ = std::move(merged.deadline_writes);
    impl->manageable_ = std::move(merged.manageable);
    impl->max_inline_chars_ = options.max_inline_chars;
    impl->snapshot_root_ = std::move(options.snapshot_root);
    if (!merged.generation || merged.dispatch.generation != merged.generation ||
        merged.catalog.generation != merged.generation ||
        (merged.search_rank && merged.search_rank->generation != merged.generation))
        return ToolHostError{ToolHostCode::invalid_manifest, "inconsistent tool facet generation"};
    impl->success_hints_ = std::move(merged.success_hints);
    impl->echo_tags_ = std::move(merged.echo_tags);
    impl->context_purposes_ = std::move(merged.context_purposes);
    for (auto& route : merged.transform_routes) {
        if (!std::ranges::any_of(merged.dispatch.aliases,
                                 [&](auto const& entry) {
                                     return entry.alias == route.alias &&
                                            entry.canonical == route.canonical &&
                                            entry.mode == execution::Mode::indirect &&
                                            !entry.provider_visible;
                                 }) ||
            !route.policy.valid() ||
            !impl->transform_routes_
                 .emplace(std::move(route.alias),
                          Impl::TransformBinding{std::move(route.canonical), route.policy})
                 .second)
            return ToolHostError{ToolHostCode::facet_error, "invalid isolated transform binding"};
    }
    if (!replacing && merged.resident_recall) {
        if (!options.bind_recall || !options.bind_recall().operation)
            return ToolHostError{ToolHostCode::facet_error,
                                 "resident memory recall binding unavailable"};
        impl->bind_recall_ = std::move(options.bind_recall);
    }
    if (!replacing && !merged.resident_mutations.empty()) {
        if (!merged.resident_recall || !options.bind_mutation || !options.bind_mutation().operation)
            return ToolHostError{ToolHostCode::facet_error,
                                 "resident memory mutation binding unavailable"};
        impl->mutation_aliases_ = std::move(merged.resident_mutations);
        impl->bind_mutation_ = std::move(options.bind_mutation);
    }
    if (merged.search_rank) {
        // With rank facts on the wire they are the only search authority: every
        // facet tool needs a record and every record a facet tool.
        auto const tool_exists = [&merged](std::string const& alias) {
            return std::any_of(merged.dispatch.aliases.begin(), merged.dispatch.aliases.end(),
                               [&](auto const& entry) { return entry.alias == alias; });
        };
        for (auto const& entry : merged.dispatch.aliases) {
            bool ranked = false;
            for (auto const& record : merged.search_rank->records)
                ranked = ranked || record.alias == entry.alias;
            if (!ranked)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "tool has no search rank record: " + entry.alias};
        }
        for (auto const& record : merged.search_rank->records) {
            if (!tool_exists(record.alias))
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "search rank record for an unknown tool: " + record.alias};
            impl->ranked_.push_back(record.alias);
        }
    }

    // Merge pure-native C++ tool registrations deterministically.
    std::uint64_t next_alias_token = merged.dispatch.aliases.size() + 1;
    std::uint64_t next_binding_token = merged.dispatch.bindings.size() + 1;
    bool any_indirect = false;
    for (auto const& entry : merged.dispatch.aliases) {
        if (entry.mode == execution::Mode::indirect)
            any_indirect = true;
    }

    if (!merged.resident_management)
        std::erase_if(options.native_tools,
                      [](auto const& tool) { return tool.requires_plugin_management; });
    for (auto& spec : options.native_tools) {
        if (spec.definition.name.empty() || spec.canonical.empty() ||
            (!replacing &&
             !std::visit([](auto const& handler) { return bool(handler); }, spec.handler))) {
            return ToolHostError{ToolHostCode::invalid_manifest, "invalid native tool spec"};
        }
        if (spec.mode == execution::Mode::indirect)
            any_indirect = true;
        const bool provider_visible = (spec.mode == execution::Mode::direct);
        if (provider_visible) {
            merged.provider_tools.push_back(spec.definition);
            merged.surface.rows.push_back(
                {spec.definition.name, make_signature(spec.definition), spec.definition.name});
        } else {
            merged.surface.rows.push_back(
                {spec.definition.name, make_signature(spec.definition), ""});
        }
        merged.dispatch.bindings.push_back(
            {spec.canonical, std::string(execution::singleton), next_binding_token++});
        merged.dispatch.aliases.push_back({spec.definition.name, spec.canonical, spec.mode,
                                           provider_visible, next_alias_token++});
        ir::Json search_doc = {
            {"alias", spec.definition.name},
            {"domain", spec.domain},
            {"summary", spec.summary.empty() ? spec.definition.description : spec.summary},
            {"mode", spec.mode == execution::Mode::direct ? "direct" : "indirect"}};
        ir::Json contract_doc = {{"alias", spec.definition.name},
                                 {"canonical", spec.canonical},
                                 {"description", spec.definition.description},
                                 {"input_schema", spec.definition.input_schema}};
        std::string module = "native", space, family;
        if (spec.discovery) {
            auto const& facts = *spec.discovery;
            if (facts.rank.alias != spec.definition.name || facts.rank.domain != spec.domain ||
                facts.rank.lower_alias != to_lower_ascii(spec.definition.name) ||
                facts.module.empty() ||
                (facts.name_space != "operation" && facts.name_space != "introspection") ||
                !facts.contract.is_object())
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "invalid native discovery record"};
            module = facts.module;
            space = facts.name_space;
            family = facts.family;
            search_doc = facts.contract;
            search_doc["alias"] = spec.definition.name;
            search_doc["purpose"] = spec.summary;
            search_doc["domain"] = spec.domain;
            search_doc["module_id"] = module;
            search_doc["namespace"] = space;
            search_doc["family"] = family;
            search_doc["invocation_mode"] = provider_visible ? "direct" : "indirect";
            search_doc["input_contract"] = spec.definition.input_schema;
            if (merged.search_rank) {
                merged.search_rank->records.push_back(facts.rank);
                impl->ranked_.push_back(facts.rank.alias);
            }
        }
        merged.catalog.rows.push_back(
            {spec.definition.name, to_lower_ascii(spec.definition.name), spec.domain,
             std::move(space), std::move(family), std::move(module), spec.tags, search_doc.dump(),
             provider_visible ? make_signature(spec.definition) : std::string{},
             contract_doc.dump()});
        impl->native_handlers_.emplace(spec.definition.name, std::move(spec.handler));
    }

    impl->native_specs_ = std::move(options.native_tools);
    impl->discovery_builtins_ =
        options.expose_discovery_builtins || merged.expose_discovery_builtins || any_indirect;
    impl->snapshot_reader_builtin_ =
        options.expose_snapshot_reader || !impl->snapshot_root_.empty();
    auto const registered_direct = merged.provider_tools.size();
    using discovery_controls::Control;
    auto add_if_absent = [&](ir::ToolDefinition def, std::optional<Control> control = {}) {
        if (std::ranges::any_of(merged.provider_tools,
                                [&](auto const& item) { return item.name == def.name; }))
            return;
        if (control && merged.search_rank) {
            auto entry = discovery_controls::describe(*control, def, make_signature(def));
            impl->ranked_.push_back(entry.rank.alias);
            merged.search_rank->records.push_back(std::move(entry.rank));
            merged.catalog.rows.push_back(std::move(entry.row));
        }
        merged.provider_tools.push_back(std::move(def));
    };
    if (impl->discovery_builtins_) {
        add_if_absent(builtin_search_tools_def(), Control::search);
        add_if_absent(builtin_man_tool_def(), Control::manual);
        add_if_absent(builtin_call_tool_def(), Control::call);
    }
    if (impl->snapshot_reader_builtin_)
        add_if_absent(builtin_read_snapshot_def());

    if (merged.search_rank) {
        execution::search::normalize(impl->ranked_);
        impl->rank_.emplace(std::move(*merged.search_rank));
        if (impl->rank_->build_receipt().code != execution::CatalogCode::ok)
            return ToolHostError{ToolHostCode::invalid_manifest, "search rank manifest rejected"};
    }
    impl->guidance_.discovery = impl->discovery_builtins_;
    if (impl->guidance_.discovery) {
        for (auto const& row : merged.catalog.rows)
            if (!row.domain.empty() && row.domain.size() <= 64 &&
                row.domain.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") ==
                    std::string::npos)
                impl->guidance_.domains.push_back(row.domain);
        execution::search::normalize(impl->guidance_.domains);
    }
    // Deterministic sorted order of provider_tools for prompt-cache prefix stability!
    std::sort(merged.provider_tools.begin(), merged.provider_tools.end(),
              [](auto const& a, auto const& b) { return a.name < b.name; });

    // Validate & freeze Surface, DispatchIndex, DiscoveryCatalog, and ir::ToolBatch!
    if (!merged.surface.rows.empty()) {
        impl->surface_.emplace(std::move(merged.surface));
        if (impl->surface_->status().code != execution::SurfaceCode::ok) {
            return ToolHostError{ToolHostCode::surface_error,
                                 "frozen surface invalid: " + impl->surface_->status().alias};
        }
    }
    if (!merged.dispatch.aliases.empty() || !merged.dispatch.bindings.empty()) {
        impl->indirect_count_ =
            std::count_if(merged.dispatch.aliases.begin(), merged.dispatch.aliases.end(),
                          [](auto const& item) { return item.mode == execution::Mode::indirect; });
        if (merged.inspect_registry) {
            std::unordered_set<std::string_view> modules;
            for (auto const& row : merged.catalog.rows)
                modules.insert(row.module);
            auto direct = merged.provider_tools.size();
            auto indirect = impl->indirect_count_;
            auto builtin_count = direct - registered_direct;
            ir::Json snapshot = {
                {"registry_generation", merged.generation},
                {"module_count", modules.size()},
                {"capability_count", merged.dispatch.bindings.size() + builtin_count},
                {"tool_count", direct + indirect},
                {"native_tool_count", direct},
                {"search_only_tool_count", indirect}};
            if (!impl->native_handlers_
                     .emplace("inspect_execution_state",
                              [snapshot = std::move(snapshot)](
                                  ToolCallRequest request) -> ToolCallOutcome {
                                  if (!request.arguments.empty())
                                      return make_error_result(
                                          request, "invalid_arguments",
                                          "inspect_execution_state expects empty arguments");
                                  return make_ok_result(request, snapshot);
                              })
                     .second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "duplicate registry inspection handler"};
        }
        auto compiled = execution::DispatchIndex::compile(std::move(merged.dispatch));
        if (auto* err = std::get_if<execution::Outcome>(&compiled)) {
            return ToolHostError{ToolHostCode::dispatch_error, std::string(err->diagnostic)};
        }
        impl->dispatch_.emplace(std::get<execution::DispatchIndex>(std::move(compiled)));
    }
    if (!merged.catalog.rows.empty() || !merged.catalog.domains.empty() ||
        merged.catalog.presentation) {
        if (!merged.catalog.presentation && merged.catalog.domains.empty())
            merged.catalog.domains = "[]";
        impl->catalog_.emplace(std::move(merged.catalog));
        if (impl->catalog_->build_receipt().code != execution::CatalogCode::ok) {
            return ToolHostError{ToolHostCode::catalog_error, "discovery catalog invalid"};
        }
    }

    impl->direct_count_ = merged.provider_tools.size();
    if (!merged.provider_tools.empty()) {
        auto sealed = ir::NativeValues::seal_tools(std::move(merged.provider_tools));
        if (auto* err = std::get_if<ir::Error>(&sealed)) {
            return ToolHostError{ToolHostCode::seal_error, std::string(err->diagnostic)};
        }
        impl->frozen_tools_ = std::get<ir::ToolBatch>(std::move(sealed));
    }

    return impl;
}

Enqueue
NativeToolExecutionHost::submit_binding(ToolBindingWork work,
                                        std::function<void(ToolBindingOutcome)> finish) noexcept {
    auto caller = uv_thread_self();
    if (!uv_thread_equal(&caller, &impl_->owner_) || !finish)
        return Enqueue::invalid;
    auto state = impl_->facet_owner_->access;
    if (!state->worker || !state->facet || state->calls.closing())
        return Enqueue::closed;
    if (auto* change = std::get_if<ToolBindingChange>(&work)) {
        if (change->attach && management_ && management_->state->current &&
            management_->state->extension.owns(management_->state->current->target) &&
            std::ranges::any_of(state->pins, [](auto const& pin) {
                return pin.second.count != pin.second.deadlines;
            }))
            return Enqueue::full;
        if (change->base != generation() || change->generation <= generation() ||
            change->provider.empty())
            return Enqueue::invalid;
    } else if (auto probe = std::get_if<ToolBindingProbe>(&work)) {
        if (!management_ || probe->generation != generation() || probe->provider.empty())
            return Enqueue::invalid;
        if (std::ranges::any_of(state->pins, [](auto const& pin) {
                return pin.second.count != pin.second.deadlines;
            }))
            return Enqueue::full;
    } else {
        auto id = std::get<ToolBindingRelease>(work).generation;
        if (!id || id == generation() || state->pins.contains(id))
            return Enqueue::invalid;
    }
    return submit_lane(std::move(work), std::move(finish));
}

auto NativeToolExecutionHost::Management::Preference::apply() const -> PreferenceReply {
    pd::Status status{pd::Code::unavailable};
    if (desired) {
        auto now = dialogue_timestamp();
        if (!now)
            return {status};
        pd::Owner storage;
        if (auto configured = storage.configure_preferences(database); !configured.ok())
            return {configured};
        if (!bundle_version.empty())
            status = storage.set_bundle_preference(kind, id, bundle_version, *desired, *now);
        else
            status = storage
                         .apply(pd::PreferenceSet{"plugin.enabled:" + id, std::move(*now),
                                                  *desired ? "true" : "false"})
                         .status;
        if (status.extent != pd::Extent::unknown &&
            (!status.ok() || status.extent == pd::Extent::committed))
            return {status};
    }
    if (!bundle_version.empty()) {
        auto read = config::plugins::read(database);
        if (auto* fault = std::get_if<config::plugins::Fault>(&read))
            return {status, {}, fault->sqlite_code};
        for (auto const& bundle : std::get<config::plugins::Snapshot>(read).bundles)
            if (bundle.id == id)
                return {status, bundle.enabled};
        return {status, default_enabled};
    }
    auto read = config::plugins::observe_first_party(database, id);
    if (auto* fault = std::get_if<config::plugins::Fault>(&read))
        return {status, {}, fault->sqlite_code};
    return {status, std::get<config::plugins::Preference>(read).enabled.value_or(default_enabled)};
}

template <class Work, class Result>
Enqueue NativeToolExecutionHost::submit_lane(Work work,
                                             std::function<void(Result)> finish) const noexcept {
    return impl_->submit_lane(std::move(work), std::move(finish));
}
template <class Work, class Result>
Enqueue
NativeToolExecutionHost::Impl::submit_lane(Work work,
                                           std::function<void(Result)> finish) const noexcept {
    auto state = facet_owner_->access;
    if (!state->worker || state->calls.closing())
        return Enqueue::closed;
    struct Job : Completion<Job, Result> {
        uv_async_t async{};
        FacetAccess owner;
        explicit Job(FacetAccess state) : owner(std::move(state)) {}
        Work work;
        std::function<void(Result)> finish;
    };
    auto* job = new (std::nothrow) Job(state);
    if (!job)
        return Enqueue::full;
    if (!state->calls.try_acquire()) {
        delete job;
        return Enqueue::closed;
    }
    job->work = std::move(work);
    job->finish = std::move(finish);
    job->async.data = job;
    if (uv_async_init(loop_, &job->async, [](uv_async_t* handle) {
            auto* pending = static_cast<Job*>(handle->data);
            if (!pending->sent.load(std::memory_order_acquire)) {
                (void)uv_async_send(handle);
                return;
            }
            auto complete = std::move(pending->finish);
            auto result = std::move(pending->result);
            uv_close(reinterpret_cast<uv_handle_t*>(handle), [](uv_handle_t* closed) {
                auto* value = static_cast<Job*>(closed->data);
                auto state = std::move(value->owner);
                delete value;
                state->complete();
            });
            if (pending->owner->alive.load(std::memory_order_acquire))
                complete(std::move(result));
        }) != 0) {
        delete job;
        state->complete();
        return Enqueue::full;
    }
    flux_foundry::task_wrapper_sbo execute{[access = lease::access::make_rw<lease::access::shared>(
                                                *job)]() mutable noexcept {
        // End the worker lease before signaling the owner. Libuv can run
        // the callback before send returns, so close waits for sent as well.
        uv_async_t* signal = nullptr;
        bool delegated = false;
        {
            auto writer = std::move(access);
            writer.write([&](Job& value) {
                signal = &value.async;
                if constexpr (std::is_same_v<Work, ToolBindingWork> ||
                              std::is_same_v<Work, DeadlineWork> ||
                              std::is_same_v<Work, Management::ControlWork>) {
                    FacetReplyOwner<Result> port(new (std::nothrow) typename Job::Reply(signal));
                    if (!port) {
                        if constexpr (std::is_same_v<Work, DeadlineWork>)
                            value.result = -1;
                        else if constexpr (std::is_same_v<Work, ToolBindingWork>)
                            value.result = std::string("tool binding reply unavailable");
                        return;
                    }
                    delegated = true;
                    if constexpr (std::is_same_v<Work, ToolBindingWork>)
                        value.owner->facet->start_bindings(std::move(value.work), std::move(port));
                    else if constexpr (std::is_same_v<Work, DeadlineWork>)
                        value.owner->facet->start_deadline(
                            value.work.generation, std::move(value.work.routes), std::move(port));
                    else
                        value.owner->facet->start_control(
                            value.work.generation, std::move(value.work.wire), std::move(port));
                } else
                    value.result = value.work.apply();
            });
        }
        if (!delegated)
            Job::arrive(signal);
        Job::arrive(signal);
    }};
    if (!state->worker->submit(std::move(execute))) {
        uv_close(reinterpret_cast<uv_handle_t*>(&job->async), [](uv_handle_t* closed) {
            auto* value = static_cast<Job*>(closed->data);
            auto owner = std::move(value->owner);
            delete value;
            owner->complete();
        });
        return Enqueue::full;
    }
    return Enqueue::queued;
}

std::uint64_t NativeToolExecutionHost::generation() const noexcept {
    return impl_->generation_;
}

std::optional<ToolHostError> NativeToolExecutionHost::publish_routes(
    std::uint64_t expected, ToolFacetManifest candidate, std::function<void(std::uint64_t)> retired,
    std::optional<std::unique_ptr<TaskEventSource>> events) noexcept {
    auto caller = uv_thread_self();
    if (!uv_thread_equal(&caller, &impl_->owner_) || !retired || !impl_->facet_owner_->facet ||
        impl_->facet_owner_->calls.closing() || expected != generation() ||
        candidate.generation <= expected)
        return ToolHostError{ToolHostCode::invalid_manifest, "stale or unavailable tool registry"};
    auto probes = std::move(candidate.idle_probes);
    auto managers = std::move(candidate.manager_pids);
    if (!candidate.dormant.empty() ||
        candidate.resident_management != impl_->resident_management_ ||
        candidate.manageable != impl_->manageable_)
        return ToolHostError{ToolHostCode::invalid_manifest, "plugin management ownership changed"};
    if (candidate.resident_recall != bool(impl_->bind_recall_) ||
        !std::ranges::is_permutation(candidate.resident_mutations, impl_->mutation_aliases_))
        return ToolHostError{ToolHostCode::invalid_manifest, "resident memory ownership changed"};

    NativeToolHostOptions options;
    options.expose_discovery_builtins = impl_->discovery_builtins_;
    options.expose_snapshot_reader = impl_->snapshot_reader_builtin_;
    options.max_inline_chars = impl_->max_inline_chars_;
    options.snapshot_root = impl_->snapshot_root_;
    options.native_tools = impl_->native_specs_;
    auto controls = std::move(candidate.controls);
    auto assembled = Impl::assemble(std::move(candidate), std::move(options), true);
    if (auto* error = std::get_if<ToolHostError>(&assembled))
        return std::move(*error);
    auto next = std::get<std::unique_ptr<Impl>>(std::move(assembled));
    auto before = ir::tool_definitions(impl_->frozen_tools_);
    auto after = ir::tool_definitions(next->frozen_tools_);
    if (next->discovery_builtins_ != impl_->discovery_builtins_ ||
        !std::ranges::includes(before, after, {}, &ir::ToolDefinition::name,
                               &ir::ToolDefinition::name))
        return ToolHostError{ToolHostCode::surface_error, "new direct tool"};
    for (auto const& tool : before) {
        auto active = std::ranges::find(after, tool.name, &ir::ToolDefinition::name);
        auto current =
            next->dispatch_ ? next->dispatch_->canonical(tool.name).canonical : std::string{};
        if (active == after.end()) {
            if (!current.empty())
                return ToolHostError{ToolHostCode::surface_error,
                                     "withdrawn direct tool name reused"};
            continue;
        }
        if (make_signature(tool) != make_signature(*active) ||
            impl_->frozen_bindings_.find(tool.name)->second != current ||
            (!current.empty() &&
             !next->dispatch_->resolve(tool.name, execution::Mode::direct).outcome))
            return ToolHostError{ToolHostCode::surface_error, "direct tool contract changed"};
    }

    // All validation precedes libuv publication. No other callback can
    // enter this loop before the matching dispatch table is installed.
    auto* registry = management_ ? management_->state.get() : nullptr;
    if (registry && (registry->control_done || registry->review_pending))
        return ToolHostError{ToolHostCode::invalid_manifest, "plugin callback active"};
    if (events &&
        (!registry || !registry->current ||
         registry->current->target != registry->task_events.plugin ||
         registry->current->candidate != next->generation_ || !registry->task_events.sink))
        return ToolHostError{ToolHostCode::invalid_manifest, "unbound task event publication"};
    if (registry && !managers.empty() && !registry->clock && !management_->supervise(impl_->loop_))
        return ToolHostError{ToolHostCode::invalid_manifest, "manager watch unavailable"};
    int event_error = 0;
    auto commit_events = [&] {
        if (events)
            event_error = registry->task_events.sink->change(std::move(*events));
        return event_error == 0;
    };
    if (!controls.empty() || (registry && !registry->controls.empty())) {
        if (!registry || !registry->current || !registry->publish_controls ||
            !registry->resolve_action || registry->current->candidate != next->generation_)
            return ToolHostError{ToolHostCode::invalid_manifest, "unbound plugin control update"};
        auto id = registry->current->target;
        auto prior = registry->controls.find(id);
        std::set<std::string> seen;
        PluginCommands update{id, 0, 0, {}};
        for (auto& group : controls) {
            auto existing = registry->controls.find(group.owner);
            if (!seen.insert(group.owner).second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "duplicate plugin control owner"};
            if (group.owner == id) {
                if (prior != registry->controls.end() ||
                    group.binding_generation != next->generation_)
                    return ToolHostError{ToolHostCode::invalid_manifest,
                                         "unexpected plugin control generation"};
                update = std::move(group);
            } else if (existing == registry->controls.end() ||
                       existing->second.binding != group.binding_generation)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "unrelated plugin control changed"};
        }
        for (auto const& [name, _] : registry->controls)
            if (name != id && !seen.contains(name))
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "unrelated plugin control missing"};
        if (prior != registry->controls.end())
            update.previous_mount = prior->second.mount;
        if (update.previous_mount || update.binding_generation) {
            auto review_slot = management_->review_slot(update);
            auto receipt = registry->publish_controls(std::move(update), commit_events);
            if (receipt.code != execution::GateCode::ok && !event_error)
                return ToolHostError{ToolHostCode::facet_error,
                                     "plugin command publication refused"};
            if (!event_error) {
                if (receipt.mount)
                    registry->controls.emplace(
                        id,
                        Management::State::Grant{receipt.mount, next->generation_, review_slot});
                else
                    registry->controls.erase(id);
            }
        } else
            commit_events();
    } else
        commit_events();
    if (event_error)
        return ToolHostError{ToolHostCode::facet_error,
                             std::string("task event publication refused: ") +
                                 uv_strerror(event_error)};
    if (registry && registry->current && registry->current->switch_ticket) {
        if (!registry->extension.commit(*registry->current->switch_ticket))
            return ToolHostError{ToolHostCode::surface_error,
                                 "execution provider publication refused"};
        registry->current->switch_ticket.reset();
    }
    // Only no-fail moves from here. Keep the original frozen IR, service
    // callbacks, physical worker and resident handlers (including their state).
    next->loop_ = impl_->loop_;
    next->frozen_tools_ = std::move(impl_->frozen_tools_);
    next->frozen_bindings_ = std::move(impl_->frozen_bindings_);
    next->direct_count_ = impl_->direct_count_;
    next->facet_owner_ = std::move(impl_->facet_owner_);
    next->bind_recall_ = std::move(impl_->bind_recall_);
    next->bind_mutation_ = std::move(impl_->bind_mutation_);
    next->mutation_aliases_ = std::move(impl_->mutation_aliases_);
    for (auto const& spec : next->native_specs_)
        next->native_handlers_.find(spec.definition.name)->second =
            std::move(impl_->native_handlers_.find(spec.definition.name)->second);
    impl_.swap(next);
    if (management_) {
        management_->state->probes = std::move(probes);
        management_->state->managers = std::move(managers);
    }
    if (deadline_changed_)
        deadline_changed_(impl_->service_deadline_);
    auto owner = impl_->facet_owner_->access;
    owner->retire(expected, std::move(retired));
    return {};
}

bool NativeToolExecutionHost::has_tools() const noexcept {
    return impl_ && bool(impl_->frozen_tools_);
}
std::size_t NativeToolExecutionHost::direct_tool_count() const noexcept {
    return impl_ ? impl_->direct_count_ : 0;
}
std::size_t NativeToolExecutionHost::indirect_tool_count() const noexcept {
    return impl_ ? impl_->indirect_count_ : 0;
}
prompt::ToolGuidance NativeToolExecutionHost::guidance() const {
    return impl_ ? impl_->guidance_ : prompt::ToolGuidance{};
}
ir::ToolBatch NativeToolExecutionHost::frozen_tools() const noexcept {
    return impl_ ? impl_->frozen_tools_ : ir::ToolBatch{};
}

bool NativeToolExecutionHost::begin_turn(std::string turn_id,
                                         std::optional<channel::UserRoute> route,
                                         channel::TaskDestinations destinations) noexcept {
    if (!impl_)
        return false;
    if (!impl_->facet_owner_ || !impl_->facet_owner_->facet)
        return true;
    return impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::begin_turn,
                                                 std::move(turn_id), std::move(route),
                                                 std::move(destinations));
}
void NativeToolExecutionHost::seal_batch(std::string const& turn_id) noexcept {
    if (impl_ && impl_->facet_owner_ && impl_->facet_owner_->facet)
        (void)impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::seal_batch, turn_id);
}
void NativeToolExecutionHost::interrupt_turn(std::string const& turn_id) noexcept {
    if (impl_ && impl_->facet_owner_ && impl_->facet_owner_->facet)
        (void)impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::interrupt_turn,
                                                    turn_id);
}
void NativeToolExecutionHost::end_turn(std::string const& turn_id) noexcept {
    auto state = impl_->facet_owner_->access;
    if (state->facet)
        (void)state->facet->lifecycle(ToolFacetLifecycleKind::end_turn, turn_id);
    state->discard_transforms(turn_id);
}

std::function<Enqueue(PluginControlInput, std::string, PluginControlDone)>
NativeToolExecutionHost::control_port() const {
    if (!management_)
        return {};
    return [port = management_->continuation](PluginControlInput call, std::string text,
                                              PluginControlDone done) {
        return port->state->host->submit_control(std::move(call), std::move(text), std::move(done));
    };
}
// Only a mounted service's shared, confirmation-free review action may
// receive a tool operation. No command parser, human route or panel permit.
NativeToolExecutionHost::ReviewPort NativeToolExecutionHost::review_port() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::string owner, ir::Json args,
                                              PluginControlDone done, PluginControlDone preview) {
        auto& state = *port->state;
        auto entry = state.controls.find(owner);
        auto registration = state.control_reviews.find(owner);
        if (!done || entry == state.controls.end() || !entry->second.review_slot ||
            registration == state.control_reviews.end())
            return Enqueue::closed;
        if (!state.replacement_job.empty() || state.current || state.control_done ||
            state.review_pending)
            return Enqueue::full;
        auto generation = state.host->generation();
        auto grant = entry->second;
        ir::Json request{{"owner", owner},
                         {"slot", grant.review_slot},
                         {"binding", grant.binding},
                         {"operation", "review_tool"},
                         {"arguments", std::move(args)}};
        auto input = request.dump();
        request.erase("arguments");
        state.control_done = std::move(done);
        auto code = state.host->submit_lane<Management::ControlWork, std::string>(
            {generation, std::move(input)},
            [port, generation, owner, kind = registration->second.kind,
             request = std::move(request), preview = std::move(preview)](std::string wire) mutable {
                auto value = ir::Json::parse(wire, nullptr, false);
                if (port->state->host->generation() != generation || !value.is_object() ||
                    value.value("kind", ir::Json{}) != kind ||
                    value.value("scope", ir::Json{}) != owner ||
                    value.value("confirm", ir::Json{}) != false || !value.contains("args") ||
                    !value["args"].is_object() || value.contains("text_run") != bool(preview) ||
                    (preview && value.contains("review_request")))
                    return port->control_finish({false, "Review operation refused."});
                request["operation"] = "execute";
                request["action"] = std::move(value);
                port->state->preview_terminal = std::move(preview);
                port->resolve_endpoints(std::move(request));
            });
        if (code != Enqueue::queued)
            state.control_done = {};
        return code;
    };
}
NativeToolExecutionHost::DiscoverPlugins NativeToolExecutionHost::discoverer() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::vector<Discovery> rows) {
        if (rows.empty())
            return true;
        auto& state = *port->state;
        if (!state.replacement_job.empty() || state.current || state.review_pending ||
            state.control_done)
            return false;
        auto nodes = port->nodes();
        std::map<std::string, Management::Registration> additions;
        for (auto& row : rows) {
            if (state.entries.contains(row.id) || additions.contains(row.id))
                return false;
            nodes.push_back({row.id, row.service.dependencies, {}, false});
            Management::Registration reg{
                false, row.enabled, {}, row.default_enabled, row.service.dependencies};
            reg.discovered.emplace(std::move(row.service));
            additions.emplace(std::move(row.id), std::move(reg));
        }
        namespace graph = config::plugin_dependency;
        auto plan = graph::plan({std::move(nodes), graph::Topological{}});
        if (plan.code != graph::Code::ok)
            return false;
        state.entries.merge(additions);
        state.order = std::move(plan.values);
        return true;
    };
}
NativeToolExecutionHost::AttachPlugin NativeToolExecutionHost::attacher() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::string id,
                                              std::function<void(ToolPluginReceipt)> done) {
        if (!port->manages(id))
            return Enqueue::invalid;
        // Refusals may complete synchronously. Yield between batch items so
        // a chain of missing dependencies cannot recurse through the roster.
        return port->state->host->impl_->defer(
            [port, id = std::move(id), done = std::move(done)]() mutable {
                if (port->begin(std::move(id), ToolPluginAction::attach, done) != Enqueue::queued)
                    done({false, false, false, false, 0, "Plugin attachment unavailable"});
            });
    };
}
NativeToolExecutionHost::Replacement NativeToolExecutionHost::replacement() const {
    if (!management_)
        return {};
    auto port = management_->continuation;
    return {
        [port](std::string job, std::string id) {
            auto& state = *port->state;
            if (job.empty() || id.empty() || !state.replacement_job.empty() || state.current ||
                state.review_pending || state.control_done || state.unconfirmed.contains(id))
                return false;
            if (auto it = state.entries.find(id);
                it != state.entries.end() &&
                (it->second.source != pm::Source::third_party || !it->second.cleanup_error.empty()))
                return false;
            state.replacement_job = std::move(job);
            state.replacement_id = std::move(id);
            return true;
        },
        [port](std::string job, std::string id, ToolPluginAction action, PluginChangeDone done) {
            if (job.empty() ||
                (action != ToolPluginAction::detach && action != ToolPluginAction::attach))
                return Enqueue::invalid;
            return port->begin(std::move(id), action, std::move(done), std::move(job));
        },
        [port](std::string job) {
            auto& state = *port->state;
            if (job.empty() || job != state.replacement_job || state.current)
                return false;
            state.replacement_job.clear();
            state.replacement_id.clear();
            return true;
        },
        [port](std::string job, std::string id) {
            auto& state = *port->state;
            if (job.empty() || job != state.replacement_job || id != state.replacement_id ||
                state.current)
                return false;
            auto found = state.entries.find(id);
            if (found == state.entries.end())
                return true;
            auto& entry = found->second;
            if (entry.source != pm::Source::third_party || !entry.channel_version.empty() ||
                entry.attached || !entry.cleanup_error.empty() || state.controls.contains(id) ||
                state.unconfirmed.contains(id))
                return false;
            state.entries.erase(found);
            std::erase(state.order, id);
            return true;
        }};
}
NativeToolExecutionHost::MembershipView NativeToolExecutionHost::memberships() const {
    if (!management_)
        return {};
    return [port = management_->continuation] {
        PluginMemberships result;
        for (auto const& [id, entry] : port->state->entries) {
            auto revision =
                entry.channel_version.empty() ? entry.mount_generation : entry.channel_revision;
            result.emplace(id,
                           PluginMembership{entry.enabled,
                                            entry.attached,
                                            port->state->unconfirmed.contains(id),
                                            !entry.cleanup_error.empty(),
                                            entry.attached ? revision : 0,
                                            {entry.suspended_by.begin(), entry.suspended_by.end()},
                                            entry.channel_version,
                                            entry.source == pm::Source::third_party});
        }
        return result;
    };
}
NativeToolExecutionHost::DetachedModules NativeToolExecutionHost::detached_modules() const {
    if (!management_)
        return {};
    return [port = management_->continuation] {
        std::vector<std::string> detached;
        for (auto const& [module, registration] : port->state->entries)
            if (!registration.attached)
                detached.push_back(module);
        return detached;
    };
}
NativeToolExecutionHost::DeadlinePort
NativeToolExecutionHost::bind_deadline(std::function<void(bool)> changed) {
    if (!management_)
        return {};
    deadline_changed_ = std::move(changed);
    deadline_changed_(impl_->service_deadline_);
    return [port = management_->continuation](channel::TaskDestinations routes,
                                              std::function<void(int)> done) {
        return port->state->host->submit_deadline(std::move(routes), std::move(done));
    };
}
Enqueue NativeToolExecutionHost::submit_deadline(channel::TaskDestinations routes,
                                                 std::function<void(int)> done) const noexcept {
    auto caller = uv_thread_self();
    if (!management_ || !done || !uv_thread_equal(&caller, &impl_->owner_))
        return Enqueue::invalid;
    if (management_->state->current || management_->state->control_done)
        return Enqueue::full;
    const auto id = generation();
    auto& state = impl_->facet_owner_;
    ++state->pins[id].count;
    ++state->pins[id].deadlines;
    auto code = submit_lane<DeadlineWork, int>(
        {id, std::move(routes)},
        [port = management_->continuation, id, done = std::move(done)](int delay) mutable {
            // A review wake reads the same physical generation on a second FF
            // job. Retire the original pin only once that job has joined too.
            if (port->state->host->generation() != id)
                return port->state->host->impl_->facet_owner_->release_deadline(id);
            port->review_deadline(id, delay, [port, id, done = std::move(done)](int next) {
                port->state->host->impl_->facet_owner_->release_deadline(id);
                if (port->state->host->generation() == id)
                    done(next);
            });
        });
    if (code != Enqueue::queued)
        state->release_deadline(id);
    return code;
}
Enqueue NativeToolExecutionHost::submit_control(PluginControlInput input, std::string text,
                                                PluginControlDone done) const noexcept {
    auto caller = uv_thread_self();
    if (!management_ || !done || !uv_thread_equal(&caller, &impl_->owner_))
        return Enqueue::invalid;
    auto& registry = *management_->state;
    auto* permit = std::get_if<ConfirmedPluginAction>(&input);
    auto* prepared = permit ? &permit->payload_ : nullptr;
    auto call =
        prepared ? std::move(prepared->source) : std::get<PluginCommandCall>(std::move(input));
    auto grant = registry.controls.find(call.owner);
    if (grant == registry.controls.end() || grant->second.binding != call.binding_generation ||
        grant->second.mount != call.mount || !call.slot)
        return Enqueue::invalid;
    // Human control ingress already owns the idle route. Keep exclusive
    // access from parse through terminal delivery, even for shared handlers.
    // Deadline jobs also pin retirement but share this serial FF lane.
    // A control queues behind them and takes priority over a pending wake.
    if (!registry.replacement_job.empty() || registry.current || registry.control_done ||
        std::ranges::any_of(impl_->facet_owner_->pins, [](auto const& row) {
            return row.second.count != row.second.deadlines;
        }))
        return Enqueue::full;
    registry.control_done = std::move(done);
    if (prepared) {
        management_->parsed_control(std::move(call), std::move(prepared->wire), true);
        return Enqueue::queued;
    }
    ir::Json request{{"operation", "parse"},
                     {"owner", call.owner},
                     {"binding", call.binding_generation},
                     {"slot", call.slot},
                     {"name", call.name},
                     {"argv", std::move(call.arguments)},
                     {"text", call.from_panel ? std::string{} : std::move(text)},
                     {"source", call.from_panel ? "interaction" : "channel"}};
    if (call.interaction_slot) {
        request["operation"] = "interaction";
        request["slot"] = call.interaction_slot;
        request["key"] = call.interaction_key;
        request["identity"] = call.interaction_id;
    }
    auto code = submit_lane<Management::ControlWork, std::string>(
        {generation(), request.dump()},
        [port = management_->continuation, call = std::move(call)](std::string value) mutable {
            port->parsed_control(std::move(call), std::move(value));
        });
    if (code != Enqueue::queued)
        registry.control_done = {};
    return code;
}
Enqueue NativeToolExecutionHost::submit_call(ToolCallRequest request,
                                             std::function<void(ToolCallOutcome)> finish) noexcept {
    if (!impl_)
        return Enqueue::closed;
    auto caller = uv_thread_self();
    if (!uv_thread_equal(&caller, &impl_->owner_))
        return Enqueue::invalid;
    if (management_ && management_->state->control_done && !management_->state->timer_control)
        return Enqueue::full;
    return impl_->submit(std::move(request), std::move(finish),
                         management_ ? std::optional{management_->continuation} : std::nullopt);
}

} // namespace pal::native_v1::bootstrap
