#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "basic_tools.hpp"
#include "read_window.hpp"
#include "file_read_service.hpp"
#include "file_mutation_service.hpp"
#include "output_geometry.hpp"
#include <openssl/sha.h>
#include "pal_native/interop/octets/character.hpp"
#include <filesystem>
namespace pal::native_v1::bootstrap::basic_tools {
namespace fs = std::filesystem;
namespace logical = execution::logical;
namespace read = execution::file_read;
namespace mutate = execution::file_mutation;
namespace rw = execution::read_window;
namespace plan = execution::file_text;
namespace cancel = execution::file_cancellation;
using execution::file_buffer::view;
using Code = logical::Code;
namespace {
constexpr char scope[] = "resident";
using Line = logical::Line;
struct Job {
    std::string turn, call;
    ToolReplyOwner reply;
    cancel::Control cancellation;
    std::optional<CancelPort> process{};
};
struct Reservation {
    logical::Delivery delivery;
    bool changed{};
};
void add_spans(logical::Delivery* grant, read::Result const* result, std::string_view text) {
    auto count = static_cast<Id>(
        std::ranges::count_if(text, [](unsigned char c) { return (c & 0xc0) != 0x80; }));
    auto shown = execution::head_tail(
        {count, execution::default_inline_chars, execution::inline_truncation_marker.size()});
    for (std::size_t i = 0; i < result->spans.size; ++i) {
        auto const* row = &result->spans.data[i];
        for (unsigned part = 0; part < shown.count; ++part) {
            auto segment = shown.segments[part];
            auto start = std::max<Line>((*row)[0], static_cast<Line>(segment.begin)),
                 end = std::min<Line>((*row)[1], static_cast<Line>(segment.end));
            if (start >= end)
                continue;
            grant->spans.push_back({(*row)[2], (*row)[3], (*row)[4] + start - (*row)[0],
                                    (*row)[4] + end - (*row)[0], (*row)[6]});
        }
    }
}
auto file_problem(std::string key, std::string error, std::string detail) {
    return reject(transfer::move(error), transfer::move(detail),
                  "Read the current file and verify the path and line ranges before retrying.",
                  Effect::not_started, Retry::correct_input, {{"file_path", transfer::move(key)}});
}
ToolFacetInvokeReply read_failed(read::Source const* source) {
    auto const* path = &source->request.path.value;
    using enum read::Failure;
    switch (source->failure) {
    case missing:
        return file_problem(*path, "FILE_NOT_FOUND",
                            "File not found: " + *path + ". Check the path.");
    case kind:
        return file_problem(*path, "NOT_A_FILE", "Not a regular file: " + *path);
    case invalid:
        return basic_tools::invalid(
            "Check file_path and provide positive line offsets and limits.");
    case cancelled:
        return reject("FILE_CANCELLED", "File read cancelled.", "Repeat the read if still needed.",
                      Effect::not_started, Retry::safe);
    case io:
        if (source->io.stage == execution::file_io::Stage::encoding)
            return file_problem(*path, "UNSUPPORTED_TEXT_ENCODING",
                                "File is not UTF-8 text. Inspect its encoding before reading it.");
        break;
    default:
        break;
    }
    return file_problem(*path, "READ_FAILED",
                        "File read failed at stage " +
                            std::to_string(static_cast<int>(source->io.stage)) + " (" +
                            std::to_string(source->io.error) + "). Check path and file access.");
}
Json edit_errors(mutate::Context const* value) {
    Json errors = Json::array();
    for (size_t i = 0; i < value->plan.failures.size; ++i) {
        auto const* entry = &value->plan.failures.data[i];
        if (entry->error == execution::file_text::Error::none)
            continue;
        std::string reason;
        switch (entry->error) {
        case execution::file_text::Error::not_found:
            reason.assign("old_string not found. Read the current lines and copy the exact text.");
            break;
        case execution::file_text::Error::multiple:
            reason.assign(
                "old_string has multiple matches. Provide unique surrounding text or explicitly set replace_all.");
            break;
        case execution::file_text::Error::partial:
            reason.assign("PARTIAL_READ. Read the full affected range with read_file.");
            break;
        case execution::file_text::Error::overlap:
            reason.assign("edits overlap. Combine them into one change.");
            break;
        case execution::file_text::Error::no_change:
            reason.assign("replacement does not change the file.");
            break;
        default:
            reason.assign("invalid edit");
            break;
        }
        auto hint = value->request.text.edits[i].line_hint;
        if (hint && (entry->error == execution::file_text::Error::not_found ||
                     entry->error == execution::file_text::Error::multiple))
            reason += " Check around line " + std::to_string(hint) +
                      " with read_file and include unique context.";
        errors.push_back(
            {{"index", i}, {"reason", transfer::move(reason)}, {"matches", entry->match_count}});
    }
    return errors;
}
auto mutation_failed(mutate::Context const* value) {
    auto const* key = &value->request.authority.file.file;
    if (value->effect.applied)
        return reject("FILE_PUBLICATION_FAILED",
                      "File replacement was applied, but completion was not confirmed.",
                      "Read the current file before further changes. Do not replay the mutation.",
                      Effect::applied, Retry::reconcile_first, {{"file_path", *key}});
    using Stage = execution::file_commit::Stage;
    if (value->effect.stage == Stage::changed || value->effect.stage == Stage::disappeared ||
        value->effect.stage == Stage::appeared)
        return file_problem(
            *key, "STALE_FILE",
            "File changed during the operation. Nothing was replaced. Inspect the current source and re-plan.");
    using enum mutate::Failure;
    switch (value->failure) {
    case not_read:
        return file_problem(*key, "NOT_READ",
                            "Read the complete file before overwriting it with write_file.");
    case stale:
        return file_problem(
            *key, "STALE_FILE",
            "File changed since the last read. Inspect the current file before overwriting it.");
    case partial:
        return file_problem(
            *key, "PARTIAL_READ",
            "Only part of the file was read. Read the complete file before overwriting it.");
    case invalid:
        return basic_tools::invalid("Check file_path, edits and content.");
    case io:
        if (value->created && value->request.text.mode)
            return file_problem(
                *key, "FILE_NOT_FOUND",
                "No existing file to edit. Check the path or create it with write_file.");
        return file_problem(
            *key, "READ_FAILED",
            "Could not read the current file. Check the path and access permissions.");
    case cancelled:
        return reject("FILE_CANCELLED", "Mutation was cancelled.",
                      "Check current file contents before retrying.", Effect::not_applied,
                      Retry::safe);
    case plan: {
        auto errors = edit_errors(value);
        return file_problem(*key, "EDIT_FAILED",
                            "No changes applied. Inspect edits and current file contents. " +
                                errors.dump());
    }
    default:
        return reject("WRITE_FAILED",
                      "File mutation failed at commit stage " +
                          std::to_string(static_cast<int>(value->effect.stage)) + " (" +
                          std::to_string(value->effect.system_error) + ").",
                      "Inspect the file and parent directory permissions before retrying.",
                      value->effect.work_started ? Effect::unknown : Effect::not_started,
                      Retry::reconcile_first, {{"file_path", *key}});
    }
}
bool bounds(Json const* value, read::Bounds* out) {
    if (!value->is_object())
        return false;
    auto set = [value](std::string key, Id initial, std::string* field) {
        if (!value->contains(key) || (*value)[key].is_null())
            field->assign(std::to_string(initial));
        else if (number(value, key, 1, INT64_MAX))
            field->assign(std::to_string((*value)[key].get<Id>()));
        else
            return false;
        return true;
    };
    return set("offset", 1, &out->offset) && set("limit", 2000, &out->limit);
}
class Basic final : public BuiltinService {
    Loop loop_;
    fs::path snapshots_;
    mutable logical::Store store_;
    mutable std::map<Id, Job> jobs_;
    mutable std::map<std::string, Reservation> pending_;
    mutable std::set<std::string> turns_;
    lease::access::shared_access<Basic const> port_ = lease::access::make_ro(std::as_const(*this));
    void finish(Id id, ToolFacetInvokeReply result) const noexcept {
        auto work = jobs_.extract(id);
        if (work.empty()) {
            std::fputs("duplicate basic execution completion\n", stderr);
            return;
        }
        work.mapped().reply->finish(transfer::move(result));
    }
    void reserve(Id id, logical::Delivery delivery, ToolFacetInvokeReply out,
                 bool changed) const noexcept {
        auto key = std::to_string(id);
        delivery.result_id.assign("builtin/" + key);
        if (!pending_.emplace(key, Reservation{transfer::move(delivery), changed}).second)
            return finish(id, reject("delivery_conflict", "File result publication conflict.",
                                     "Read the file before further changes.",
                                     changed ? Effect::applied : Effect::not_applied,
                                     Retry::reconcile_first));
        out.delivery_token.emplace("local:execution:" + key);
        finish(id, transfer::move(out));
    }
    void read_done(Id id, logical::Receipt<read::Result> result) const noexcept {
        if (result.code != Code::ok)
            return finish(id,
                          reject("FILE_CONTEXT_CHANGED", "The file context changed while reading.",
                                 "Repeat the read in the current context.", Effect::not_applied,
                                 Retry::safe));
        auto* value = &result.value;
        auto* src = &value->source;
        if (src->failure != read::Failure::none)
            return finish(id, read_failed(src));
        auto const* key = &src->request.file_key;
        std::string text(view(&value->text));
        std::string digest(src->digest.begin(), src->digest.end());
        Json facts = {
            {"file_path", *key},         {"digest", digest},
            {"total_lines", src->total}, {"truncated", value->truncated},
            {"full_view", src->full},    {"unchanged", value->view == read::View::unchanged},
            {"encoding", "utf-8"},       {"utf8_bom", src->bom}};
        if (value->view == read::View::unchanged || value->view == read::View::beyond)
            return finish(id, receipt(transfer::move(text), transfer::move(facts)));
        logical::Delivery grant{
            {}, *key, digest, src->total, {}, value->view == read::View::empty, false, "read"};
        add_spans(&grant, value, text);
        reserve(id, transfer::move(grant), receipt(transfer::move(text), transfer::move(facts)),
                false);
    }
    void mutate_done(Id id, logical::Receipt<mutate::Result> result) const noexcept {
        if (!result.value.context)
            return finish(id, reject("FILE_UNAVAILABLE", "The file mutation did not return a plan.",
                                     "Verify the file before retrying.", Effect::unknown,
                                     Retry::reconcile_first));
        auto* value = &*result.value.context;
        if (result.code != Code::ok || value->failure != mutate::Failure::none)
            return finish(id, mutation_failed(value));
        auto* plan = &value->plan;
        bool edit = value->request.text.mode != 0;
        auto* key = &value->request.authority.file.file;
        logical::Delivery delivered{{},
                                    *key,
                                    {plan->after_digest.begin(), plan->after_digest.end()},
                                    plan->total,
                                    {},
                                    !plan->total,
                                    !edit,
                                    edit ? "edit" : "write",
                                    {plan->before_digest.begin(), plan->before_digest.end()}};
        if (edit) {
            for (size_t i = 0; i < plan->standalone.size; ++i) {
                auto [a, b] = plan->standalone.items()[i];
                delivered.spans.push_back({a, b, 0, 1, 1});
            }
            for (size_t i = 0; i < plan->inherited.size; ++i)
                delivered.inherited.push_back(plan->inherited.items()[i]);
            if (value->grant)
                delivered.parents.assign(value->grant->result_ids.begin(),
                                         value->grant->result_ids.end());
        }
        std::string patch(view(&plan->patch));
        std::string title = edit ? "File edited" : value->created ? "File created" : "File written";
        std::string body = title + ": " + *key + (patch.empty() ? "" : "\n" + patch);
        Json facts = {{"file_path", *key},
                      {"created", value->created},
                      {"patch", transfer::move(patch)},
                      {"digest", delivered.digest},
                      {"total_lines", plan->total}};
        if (edit) {
            auto errors = edit_errors(value);
            if (!errors.empty()) {
                wire_json::put(&facts, "failed_edits", errors);
                body.assign("Some edits failed. Retry only the failed indices: " + errors.dump() +
                            "\n" + body);
            }
        }
        reserve(id, transfer::move(delivered),
                receipt(transfer::move(body), transfer::move(facts), Effect::applied), true);
    }
    using SourceReceipt = logical::Receipt<read::Source>;
    struct Lookahead {
        struct Slot {
            read::Request request;
            Json args;
            cancel::Control control;
            std::optional<SourceReceipt> receipt;
        };
        Id generation, round, first;
        std::vector<Slot> slots;
        rw::Window order;
        Lookahead(ToolFacetInvokeRequest const* input, std::vector<Slot> items,
                  rw::Window::Plan plan)
            : generation(input->generation), round(input->round_index), first(input->call_index),
              slots(transfer::move(items)), order(plan) {}
    };
    mutable std::map<std::string, Lookahead> windows_;
    static std::variant<Lookahead::Slot, std::string> parse_read(std::string key, Json arguments,
                                                                 cancel::Control control) {
        auto const* args = &arguments;
        auto extra = unexpected(args, {"file_path", "target", "offset", "limit", "ranges"});
        if (!extra.empty())
            return extra;
        read::Bounds first;
        if (!bounds(args, &first))
            return std::string("offset and limit must be positive integers.");
        read::Request request{{1}, {key}, key, scope, first.offset, {}, {}, {}};
        request.defer = true;
        if (args->contains("ranges") && !(*args)["ranges"].is_null()) {
            auto* blocks = &(*args)["ranges"];
            if (!blocks->is_array() || blocks->empty() || blocks->size() > 256)
                return std::string("ranges must be a nonempty array of line ranges.");
            request.multi = true;
            for (auto item = (*blocks).cbegin(); item != (*blocks).cend(); ++item) {
                read::Bounds range;
                if (!bounds(&*item, &range) || !unexpected(&*item, {"offset", "limit"}).empty())
                    return std::string(
                        "Each range accepts only positive integer offset and limit.");
                request.blocks.push_back(transfer::move(range));
            }
        } else
            request.blocks.push_back(first);
        return Lookahead::Slot{
            transfer::move(request), transfer::move(arguments), transfer::move(control), {}};
    }
    void claim_read(Id id, std::string turn, size_t n) const noexcept {
        auto* w = &windows_.at(turn);
        auto claim = w->order.claim();
        if (!claim || claim->index != n)
            return finish(id, invalid("file window claim mismatch"));
        auto* slot = &w->slots[n];
        auto joined = std::exchange(slot->receipt, {});
        auto request = std::exchange(slot->request, {});
        if (w->order.settle(n, rw::Delivery::committed) == rw::Settlement::invalid)
            return finish(id, invalid("file window transfer failed"));
        if (w->order.settled())
            windows_.erase(turn);
        if (joined->value.deferred_to_invoke)
            joined.reset();
        consume_read(id, transfer::move(request), transfer::move(joined));
    }
    void launch_read(Id id, std::string key, Json args,
                     ToolFacetInvokeRequest input) const noexcept {
        auto parsed = parse_read(key, transfer::move(args), jobs_.at(id).cancellation);
        if (auto error = std::get_if<std::string>(&parsed))
            return finish(id, invalid(*error));
        auto first = std::get<Lookahead::Slot>(transfer::move(parsed));
        auto turn = input.turn_id;
        if (auto it = windows_.find(turn); it != windows_.end()) {
            auto* w = &it->second;
            auto n = input.call_index - w->first;
            if (w->generation == input.generation && w->round == input.round_index &&
                n < w->slots.size() && w->slots[n].args == first.args &&
                w->slots[n].request.file_key == key)
                return claim_read(id, turn, n);
            windows_.erase(it);
        }
        if (input.source_hints.empty() || input.source_hints == "[]")
            return consume_read(id, transfer::move(first).request);
        auto hints = Json::parse(input.source_hints, nullptr, false);
        if (!hints.is_array() || hints.size() > 3)
            return consume_read(id, transfer::move(first).request);
        std::vector<Lookahead::Slot> slots;
        slots.push_back(transfer::move(first));
        for (auto hint = hints.begin(); hint != hints.end(); ++hint) {
            if (!hint->is_object() || !hint->contains("file_path") ||
                !(*hint)["file_path"].is_string() ||
                (hint->contains("target") &&
                 (!(*hint)["target"].is_number_integer() || (*hint)["target"] != 0)))
                break;
            auto path = (*hint)["file_path"].get<std::string>();
            if (path.empty() || path.starts_with("~/") || path.find(char(0)) != path.npos)
                break;
            std::error_code ec;
            auto absolute = fs::absolute(path, ec);
            if (ec)
                break;
            auto resolved = fs::weakly_canonical(absolute, ec);
            if (ec || !resolved.is_absolute())
                break;
            auto control = cancel::make();
            if (!control)
                break;
            auto next =
                parse_read(resolved.string(), std::exchange(*hint, {}), transfer::move(control));
            if (!std::holds_alternative<Lookahead::Slot>(next))
                break;
            slots.push_back(std::get<Lookahead::Slot>(transfer::move(next)));
        }
        auto count = slots.size();
        if (count == 1)
            return consume_read(id, std::exchange(slots.front().request, {}));
        auto* w = &windows_
                       .try_emplace(turn, &input, transfer::move(slots),
                                    *rw::Window::admitted_group(count))
                       .first->second;
        for (size_t n = 0; n < count; ++n) {
            auto source = w->slots[n].request;
            source.speculative = n != 0;
            auto sink = [self = port_, id, n](SourceReceipt out) {
                auto const* turn = &self->jobs_.at(id).turn;
                auto* window = &self->windows_.at(*turn);
                bool good = out.code == Code::ok && out.value.failure == read::Failure::none &&
                            !out.value.deferred_to_invoke;
                window->slots[n].receipt.emplace(transfer::move(out));
                if (window->order.receive(n, good ? rw::Outcome::success : rw::Outcome::failed) ==
                    rw::Receipt::joined)
                    self->claim_read(id, *turn, 0);
            };
            using Op = read::SourceOperation;
            loop_->submit(
                [](uv_loop_t* loop, read::Request source, auto sink,
                   cancel::Control control) noexcept {
                    execution::file_backend::start<Op>(
                        loop, transfer::move(source),
                        execution::file_backend::Receiver<Op, decltype(sink)>{transfer::move(sink)},
                        transfer::move(control));
                },
                transfer::move(source), transfer::move(sink), w->slots[n].control);
        }
    }
    auto authorize(read::Source const* source) const {
        return read::authorize(&store_, source);
    }
    auto publish(read::Result const* result) const {
        return read::publish(&store_, result);
    }
    auto authorize(mutate::Context* value) const {
        return mutate::authorize(&store_, value);
    }
    auto admit(mutate::Context* value) const noexcept {
        return mutate::admit(&store_, value);
    }
    auto publish(mutate::Context* value) const {
        return mutate::publish(&store_, value);
    }
    void consume_read(Id id, read::Request request,
                      std::optional<SourceReceipt> joined = {}) const noexcept {
        loop_->submit(
            [self = port_, id](uv_loop_t* loop, read::Request request,
                               std::optional<SourceReceipt> joined,
                               cancel::Control control) noexcept {
                read::start(
                    loop, transfer::move(request), [](read::Request const*) { return Code::ok; },
                    [self](read::Source const* source) { return self->authorize(source); },
                    [self](read::Result const* result) { return self->publish(result); },
                    [self, id](logical::Receipt<read::Result> result) noexcept {
                        self->read_done(id, transfer::move(result));
                    },
                    transfer::move(control), transfer::move(joined));
            },
            transfer::move(request), transfer::move(joined), jobs_.find(id)->second.cancellation);
    }
    void launch_mutation(Id id, std::string path, Json args, bool edit) const noexcept {
        auto extra = unexpected(&args, {"file_path", "target", edit ? "edits" : "content"});
        if (!extra.empty())
            return finish(id, invalid(transfer::move(extra)));
        plan::Request text;
        text.path.assign(path);
        text.mode = edit ? 1 : 0;
        if (edit) {
            if (!args.contains("edits") || !args["edits"].is_array() || args["edits"].empty())
                return finish(id, invalid("edits must be a nonempty array."));
            for (auto entry_it = (args["edits"]).begin(); entry_it != (args["edits"]).end();
                 ++entry_it) {
                auto* entry = &*entry_it;
                std::string where = "edits[" + std::to_string(text.edits.size()) + "]";
                if (!entry->is_object())
                    return finish(id, invalid(where + " must be an object."));
                auto unknown =
                    unexpected(entry, {"old_string", "new_string", "replace_all", "line_hint"});
                if (!unknown.empty())
                    return finish(id, invalid(where + ": " + unknown));
                for (auto key : {"old_string", "new_string"})
                    if (!entry->contains(key) || !(*entry)[key].is_string() ||
                        (*entry)[key].get_ref<std::string const&>().find('\0') != std::string::npos)
                        return finish(id,
                                      invalid(where + "." + key + " must be text without NUL."));
                if ((*entry)["old_string"].get_ptr<const std::string*>()->empty())
                    return finish(id, invalid(where + ".old_string may not be empty."));
                if (entry->contains("replace_all") && !(*entry)["replace_all"].is_boolean())
                    return finish(id, invalid(where + ".replace_all must be boolean."));
                if (entry->contains("line_hint") && !(*entry)["line_hint"].is_null() &&
                    !number(entry, "line_hint", 1, INT64_MAX))
                    return finish(id,
                                  invalid(where + ".line_hint must be a positive line number."));
                text.edits.push_back({{(*entry)["old_string"].get<std::string>()},
                                      {(*entry)["new_string"].get<std::string>()},
                                      entry->value("replace_all", false),
                                      true});
                if (entry->contains("line_hint") && !(*entry)["line_hint"].is_null())
                    text.edits.back().line_hint = (*entry)["line_hint"].get<Line>();
            }
        } else {
            if (!args.contains("content") || !args["content"].is_string())
                return finish(id, invalid("content must be a string."));
            text.after.value.assign(std::exchange(*args["content"].get_ptr<std::string*>(), {}));
            if (text.after.value.size() > 1000000 ||
                text.after.value.find('\0') != std::string::npos)
                return finish(
                    id, invalid("content must be UTF-8 text up to 1000000 bytes without NUL."));
        }
        std::error_code ec;
        auto locks = fs::temp_directory_path(ec) / "pal-file-locks";
        if (ec)
            return finish(id, reject("temporary_directory_unavailable",
                                     "Temporary directory unavailable.",
                                     "Check the host temporary directory before retrying.",
                                     Effect::not_started, Retry::safe));
        unsigned char digest[SHA256_DIGEST_LENGTH];
        if (!::SHA256(interop::octets(path.data()), path.size(), digest))
            return finish(id, reject("lock_unavailable", "File lock key unavailable.",
                                     "Inspect the local file service.", Effect::not_started,
                                     Retry::safe));
        mutate::Request request{{1},
                                {{scope, path, std::string(64, '0')}, {}},
                                {{path}, 0},
                                transfer::move(text),
                                {{path}, {locks.string()}, digest[7], {}, {}, false}};
        loop_->submit(
            [self = port_, id](uv_loop_t* loop, mutate::Request request,
                               cancel::Control control) noexcept {
                mutate::start(
                    loop, transfer::move(request),
                    [self](mutate::Context* value) { return self->authorize(value); },
                    [self](mutate::Context* value) { return self->admit(value); },
                    [self](mutate::Context* value) { return self->publish(value); },
                    [self, id](logical::Receipt<mutate::Result> result) noexcept {
                        self->mutate_done(id, transfer::move(result));
                    },
                    transfer::move(control));
            },
            transfer::move(request), jobs_.find(id)->second.cancellation);
    }

  public:
    Basic(Loop loop, std::string root)
        : loop_(transfer::move(loop)), snapshots_(fs::path(root) / "data/result-snapshots") {}
    ~Basic() override {
        if (store_.close() != Code::ok)
            std::fputs("logical file scope retirement failed\n", stderr);
    }
    bool idle() const noexcept override {
        return jobs_.empty() && pending_.empty();
    }
    void lifecycle(ToolFacetLifecycleKind kind, std::string turn) noexcept override {
        if (kind == ToolFacetLifecycleKind::begin_turn) {
            if (turns_.insert(turn).second && store_.begin({scope, turn, 5}).code != Code::ok)
                turns_.erase(turn);
        }
        if (kind == ToolFacetLifecycleKind::seal_batch || kind == ToolFacetLifecycleKind::end_turn)
            windows_.erase(turn);
        if (kind == ToolFacetLifecycleKind::end_turn)
            turns_.erase(turn);
        if (kind == ToolFacetLifecycleKind::interrupt_turn)
            if (auto it = windows_.find(turn); it != windows_.end())
                for (auto slot = it->second.slots.begin(); slot != it->second.slots.end(); ++slot)
                    slot->control->cancel();
        if (kind == ToolFacetLifecycleKind::interrupt_turn)
            for (auto job = jobs_.begin(); job != jobs_.end(); ++job)
                if (job->second.turn == turn) {
                    if (job->second.process)
                        (*job->second.process)->cancel();
                    if (job->second.cancellation)
                        job->second.cancellation->cancel();
                }
    }
    void settle(std::string key, ToolFacetDeliveryAction action,
                FacetReplyOwner<int> reply) noexcept override {
        auto it = pending_.find(key);
        if (it == pending_.end())
            return reply->finish(-1);
        auto* grant = &it->second;
        if (action == ToolFacetDeliveryAction::commit) {
            auto result = store_.record({scope, grant->delivery});
            return reply->finish(result.code == Code::ok ? 0 : -1);
        }
        bool ok = true;
        if (action == ToolFacetDeliveryAction::abort && grant->changed)
            ok = store_.invalidate_file(scope, grant->delivery.file_key).code == Code::ok;
        pending_.erase(it);
        reply->finish(ok ? 0 : -1);
    }
    void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept override {
        if (!turns_.contains(input.turn_id))
            return reply->finish(reject("missing_execution_lifetime",
                                        "File and shell tools require an active turn.",
                                        "Issue the request in an active conversation.",
                                        Effect::not_started, Retry::do_not_retry));
        auto args = Json::parse(input.arguments_json, nullptr, false);
        if (!args.is_object())
            return reply->finish(invalid("Expected an object of named arguments."));
        auto id = loop_->issue();
        auto control = cancel::make();
        if (!id || !control)
            return reply->finish(reject("execution_unavailable", "Execution resource unavailable.",
                                        "Retry when capacity is available.", Effect::not_started,
                                        Retry::safe));
        jobs_.emplace(id, Job{input.turn_id, input.call_id, transfer::move(reply), control});
        if (input.alias == "run_shell") {
            auto port = run_shell(loop_, transfer::move(args),
                                  Done{[self = port_, id](ToolFacetInvokeReply result) {
                                      self->finish(id, transfer::move(result));
                                  }});
            if (auto at = jobs_.find(id); at != jobs_.end() && port)
                at->second.process.emplace(*transfer::move(port));
            return;
        }
        if (args.contains("target") && args["target"] != 0)
            return finish(
                id,
                invalid(
                    "The built-in file tools only support target=0. Attach pal-shell-native to select another target."));
        if (!args.contains("file_path") || !args["file_path"].is_string())
            return finish(id, invalid("file_path must be a nonempty path."));
        auto path = args["file_path"].get<std::string>();
        if (path.empty() || path.find('\0') != path.npos)
            return finish(id, invalid("file_path must be nonempty and cannot contain NUL."));
        if (path.starts_with("~/")) {
            auto* home = std::getenv("HOME");
            if (!home)
                return finish(id, invalid("Use an absolute path. HOME is unavailable."));
            path.replace(0, 1, home);
        }
        std::error_code ec;
        auto resolved = fs::weakly_canonical(fs::absolute(path, ec), ec);
        if (ec || !resolved.is_absolute())
            return finish(
                id,
                invalid(
                    "file_path could not be resolved. Check the working directory and use an absolute path."));
        if (input.alias == "read_file")
            return launch_read(id, resolved.string(), transfer::move(args), transfer::move(input));
        auto snapshots = fs::weakly_canonical(snapshots_, ec);
        if (ec)
            return finish(
                id,
                invalid(
                    "Could not resolve the result snapshot directory. Check runtime permissions."));
        auto relative = resolved.lexically_relative(snapshots);
        if (!relative.empty() && *relative.begin() != "..")
            return finish(
                id,
                file_problem(
                    resolved.string(), "immutable_result_snapshot",
                    "Managed result snapshots are read-only. Edit the original source instead."));
        if (input.alias == "write_file" || input.alias == "edit_file")
            return launch_mutation(id, resolved.string(), transfer::move(args),
                                   input.alias == "edit_file");
        finish(id, *invocation_failure("unknown_tool", "execution", input.alias));
    }
};
}
}
namespace pal::native_v1::bootstrap {
std::unique_ptr<BuiltinService> make_execution_service(sidecar_host::Loop loop,
                                                       std::string root) noexcept {
    return std::make_unique<basic_tools::Basic>(transfer::move(loop), transfer::move(root));
}
}
