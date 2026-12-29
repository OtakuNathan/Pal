#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_review_control.hpp"
#include "../history/review_coordinator.hpp"
#include "../history/l3_inventory.hpp"
#include "../history/review_presentation.hpp"
#include "loop_work_flow.hpp"
#include <filesystem>
#include <uv.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory review control requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
namespace {
namespace r = memory::review;
namespace c = memory::review_coordinator;
namespace s = memory::review_state;
using Json = ir::Json;
using review_work::OpenCode;
using review_work::OpenResult;
struct OpenJob {
    std::string root, timestamp;
    ReviewRequest request;
    channel::UserRoute route;
    port::Owner<ReviewProviderOperation> provider;
    port::Owner<ReviewSourceOperation> source;
    bool commit_only = false;
};
OpenResult absent(std::string batch) {
    return {OpenCode::ok,
            batch.empty() ? "No pending memory proposals." : "Memory review batch not found."};
}
bool absent_path(std::filesystem::file_status status, std::error_code error) noexcept {
    return status.type() == std::filesystem::file_type::not_found &&
           (!error || error == std::errc::no_such_file_or_directory);
}
std::optional<std::string> present_commit(s::State state) {
    auto const* result = &state.value.at("result");
    if (!s::field(result, "references", Json::value_t::array) || !result->contains("accepted") ||
        !result->at("accepted").is_number_unsigned() || !result->contains("skipped") ||
        !result->at("skipped").is_number_unsigned())
        return {};
    Json visible{{"status", "ok"},
                 {"references", result->at("references")},
                 {"accepted", result->at("accepted")},
                 {"skipped", result->at("skipped")}};
    auto const* refs = &visible.at("references");
    if (!read_range::all(refs->begin(), refs->end(),
                         [](Json const* ref) { return ref->is_string(); }))
        return {};
    if (state.provider_result_json) {
        auto provider = s::parsed(*state.provider_result_json);
        if (!provider || !provider->is_object() || provider->value("status", Json{}) != "ok" ||
            !s::field(&*provider, "results", Json::value_t::array))
            return {};
        auto render = [](Json item, std::string action) -> std::optional<std::string> {
            if (!item.is_object() || item.value("status", Json{}) != "ok")
                return {};
            std::string text = "Memory " + action + " result:\nstatus: ok";
            if (action == "commit") {
                if (!s::field(&item, "document_id", Json::value_t::string))
                    return {};
                text += "\nmem_ref: " + item.at("document_id").get<std::string>();
            }
            if (s::field(&item, "metadata", Json::value_t::object)) {
                auto const* meta = &item.at("metadata");
                for (auto key :
                     {"replayed", "deduplicated", "deleted", "forgotten", "changed", "no_changes"})
                    if (meta->contains(key))
                        text += "\n" + std::string(key) + ": " +
                                (memory::proposal::truthy(&meta->at(key)) ? "True" : "False");
            }
            return text;
        };
        auto batch = render(*provider, "batch");
        if (!batch)
            return {};
        wire_json::put(&visible, "provider_receipt", *transfer::move(batch));
        wire_json::put(&visible, "item_receipts", Json::array());
        for (auto item_it = (provider->at("results")).begin();
             item_it != (provider->at("results")).end(); ++item_it) {
            auto* item = &*item_it;
            auto text = render(*item, "commit");
            if (!text)
                return {};
            visible["item_receipts"].push_back(*transfer::move(text));
        }
        if (s::field(&*provider, "metadata", Json::value_t::object) &&
            provider->at("metadata").value("projection_failed", Json{}) == true)
            wire_json::put(
                &visible, "warning",
                "Durable write succeeded; the in-context memory projection needs refresh.");
    }
    return visible.dump();
}
OpenResult open_review(OpenJob job) {
    auto parsed = ir::parse_json(job.route.reply_target);
    if (!job.commit_only) {
        auto* target = std::get_if<Json>(&parsed);
        if (!target || !target->is_object() || job.route.endpoint.empty() ||
            job.route.scope.empty())
            return {OpenCode::refused, "Native review route unavailable."};
        // A private native socket is scoped to its runtime owner. External
        // conversational adapters must provide the already-authenticated
        // chat/user identity of the existing Review owner contract.
        if (job.route.channel != "socket") {
            auto owner = target->find("user_id"), chat = target->find("chat_id");
            if (owner == target->end() || chat == target->end() ||
                !memory::proposal::truthy(&*owner) || !memory::proposal::truthy(&*chat))
                return {OpenCode::refused,
                        "Memory review requires an authenticated conversation route."};
        }
    }
    namespace fs = std::filesystem;
    auto memory = fs::path(job.root) / "memory";
    std::error_code error;
    auto directory = fs::symlink_status(memory, error);
    if (absent_path(directory, error))
        return job.request.stage
                   ? OpenResult{OpenCode::storage, "Native memory proposal storage unavailable."}
                   : absent(std::exchange(job.request.batch, {}));
    if (error || !fs::is_directory(directory))
        return {OpenCode::storage, "Native memory review directory unavailable."};
    auto catalog = memory / "archive.sqlite3";
    auto observed = fs::symlink_status(catalog, error);
    if (absent_path(observed, error))
        return job.request.stage
                   ? OpenResult{OpenCode::storage, "Native memory proposal catalog unavailable."}
                   : absent(std::exchange(job.request.batch, {}));
    if (error || !fs::is_regular_file(observed))
        return {OpenCode::storage, "Native memory review catalog unavailable."};

    // The coordinator executes unchanged on this FF work receipt's
    // storage-owner thread. No foreign DB object or synchronous secondary
    // lane is constructed on the resident owner.
    std::string stage_provider;
    if (job.request.stage) {
        // Observe the actual selected provider on the FF storage worker;
        // the committed review source never chooses its own provider.
        namespace l3 = memory::l3_inventory;
        auto observed = l3::providers(
            job.root, persistence::Descriptor(::pal::native_v1::posix::open_file(
                          job.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        auto* selected = std::get_if<l3::ProviderSnapshot>(&observed);
        if (!selected)
            return {OpenCode::storage,
                    "Native memory proposal has no admitted committed provider."};
        stage_provider.assign(std::exchange(selected->provider, {}));
    }
    r::Store store;
    auto initialized =
        store.configure({catalog.string(), false, false, true, bool(job.request.stage)});
    if (initialized.code == r::Code::missing)
        return absent(std::exchange(job.request.batch, {}));
    if (!initialized.ok())
        return {OpenCode::storage, "Native memory review catalog refused."};
    bool unavailable = false, commit_invoked = false, commit_refused = false;
    auto facet = [job = &job, unavailable = &unavailable, commit_invoked = &commit_invoked,
                  commit_refused = &commit_refused](c::FacetRequest request) {
        if (!job->provider) {
            *unavailable = true;
            return c::FacetReply{c::FacetCode::unavailable,
                                 {},
                                 {},
                                 {},
                                 {},
                                 "Memory review provider receipt unavailable."};
        }
        if (request.kind == c::FacetKind::validate_source) {
            // A stored source cannot select an arbitrary producer/module. Only
            // the cold-admitted Bunshin verifier may observe this exact kind.
            auto source = s::source_record(request.source);
            if (!job->source || !source || source->policy.value("source_kind", Json()) != "bunshin")
                return c::FacetReply{c::FacetCode::refused,
                                     {},
                                     {},
                                     {},
                                     {},
                                     "Memory proposal source verification unavailable."};
            auto result = job->source->invoke(std::exchange(request.source, {}));
            return c::FacetReply{result.code, {}, {}, {}, {}, transfer::move(result).diagnostic};
        }
        const bool commit = request.kind == c::FacetKind::commit;
        if (commit)
            *commit_invoked = true;
        auto result = job->provider->invoke(transfer::move(request));
        if (commit)
            *commit_refused = result.code == c::FacetCode::refused;
        return result;
    };
    if (job.commit_only) {
        auto reply = [](CommitCode code, std::string text) {
            return OpenResult{OpenCode::ok, {}, {}, {}, CommitReply{code, transfer::move(text)}};
        };
        auto uncertain = [reply] {
            return reply(CommitCode::uncertain,
                         "Memory batch outcome unconfirmed. Open /memory_review before retrying.");
        };
        auto receipt = c::run(&store,
                              c::Command{c::Kind::commit,
                                         std::exchange(job.request.batch, {}),
                                         {},
                                         {},
                                         {},
                                         {},
                                         std::exchange(job.timestamp, {}),
                                         "native-authorized-commit"},
                              facet);
        auto closed = store.apply(r::Close{});
        if (!closed.status.ok() || !receipt.cleanup.ok() || !receipt.storage.ok())
            return uncertain();
        if (receipt.domain.code != s::Code::ok) {
            if (commit_invoked && !commit_refused)
                return uncertain();
            if (receipt.domain.code != s::Code::refused || unavailable)
                return reply(CommitCode::unavailable,
                             "Memory review or provider receipt unavailable.");
            return reply(CommitCode::rejected, commit_invoked
                                                   ? "Memory provider refused submission."
                                                   : "ValueError: " + receipt.domain.diagnostic);
        }
        auto state = s::decode(transfer::move(receipt).domain.state);
        if (!state || state->phase != s::S::Completed)
            return uncertain();
        auto visible = present_commit(*transfer::move(state));
        if (!visible)
            return uncertain();
        return reply(CommitCode::complete, *transfer::move(visible));
    }
    auto route = Json{
        {"endpoint_id", job.route.endpoint},
        {"channel_kind", job.route.channel},
        {"reply_target", std::get<Json>(transfer::move(parsed))},
        {"control_scope_key", job.route.scope},
        {"correlation_id", job.route.correlation ? Json(*job.route.correlation) : Json(nullptr)}};
    const bool opening = !job.request.action;
    std::string view = "overview", candidate, field;
    bool submit = false;
    c::Command command{job.request.stage ? c::Kind::stage
                       : opening         ? c::Kind::get
                                         : c::Kind::apply,
                       std::exchange(job.request.batch, {}),
                       {},
                       {},
                       route.dump(),
                       {},
                       std::exchange(job.timestamp, {}),
                       job.route.correlation.value_or("native-review-open"),
                       opening};
    if (job.request.stage && std::holds_alternative<TaskProposal>(*job.request.stage)) {
        auto proposal = std::get<TaskProposal>(std::exchange(*job.request.stage, {}));
        auto source = s::parsed(proposal.source);
        if (proposal.batch != command.batch || stage_provider.empty() || !source ||
            !source->is_object() || source->value("source_kind", Json{}) != "bunshin" ||
            !s::field(&*source, "source_dependencies", Json::value_t::object) ||
            !s::field(&*source, "task_id", Json::value_t::string) ||
            !s::field(&*source, "workflow_id", Json::value_t::string) ||
            source->at("task_id") == "" || source->at("workflow_id") == "")
            return {OpenCode::malformed, "Task memory proposal source unavailable."};
        command.provider.assign(transfer::move(stage_provider));
        command.candidates.assign(std::exchange(proposal.candidates, {}));
        command.source.assign(transfer::move(proposal).source);
        command.flag = false;
    } else if (job.request.stage) {
        auto proposal = std::get<CompactProposalDraft>(std::exchange(*job.request.stage, {}));
        auto diagnostics = s::parsed(proposal.diagnostics);
        if (proposal.batch != command.batch || stage_provider.empty() || !diagnostics ||
            !diagnostics->is_array())
            return {OpenCode::malformed, "Native memory proposal source unavailable."};
        command.provider.assign(transfer::move(stage_provider));
        command.candidates.assign(std::exchange(proposal.candidates, {}));
        command.source.assign(Json{{"source_kind", "pal_compact"},
                                   {"source_ref", proposal.batch},
                                   {"source_label", "Pal compact"},
                                   {"normalization_diagnostics", *transfer::move(diagnostics)}}
                                  .dump());
        command.flag = false; // not a legacy all-at-once authorization
    }
    if (job.request.action) {
        auto action = *std::exchange(job.request.action, {});
        submit = action.decision == "submit" || action.decision == "retry";
        view.assign(action.decision == "save" ? "view"
                    : action.decision == "edit" || action.decision == "field" ||
                            action.decision == "view"
                        ? action.decision
                        : "overview");
        candidate.assign(action.candidate);
        field.assign(action.field);
        lease::access::make_rw(command.action)
            .assign(s::Action{std::exchange(action.revision, {}),
                              std::exchange(action.decision, {}),
                              std::exchange(action.candidate, {}), std::exchange(action.field, {}),
                              std::exchange(action.input, {})});
    }
    const auto timestamp = command.timestamp;
    const auto correlation = command.correlation;
    auto receipt = c::run(&store, transfer::move(command), facet);
    bool approval_saved = false;
    if (receipt.ok() && submit && job.provider) {
        auto state = s::decode(receipt.domain.state);
        if (state && state->phase == s::S::Authorized) {
            // The exact human action first durably authorized this batch.
            // The coordinator now owns receipt reconciliation, verified
            // authorization and the single provider submission transaction.
            approval_saved = true;
            c::Command commit{c::Kind::commit,
                              state->value.at("batch_id").get<std::string>(),
                              {},
                              {},
                              {},
                              {},
                              timestamp,
                              correlation + ":submit"};
            lease::access::make_rw(receipt).assign(c::run(&store, transfer::move(commit), facet));
        }
    }
    auto closed = store.apply(r::Close{});
    if (!closed.status.ok() || !receipt.cleanup.ok())
        return {
            OpenCode::storage,
            commit_invoked
                ? "Memory review provider outcome or settlement unconfirmed; reopen before retrying."
                : "Native memory review cleanup or settlement unconfirmed."};
    if (unavailable)
        return {
            OpenCode::unavailable,
            "Memory review provider receipt unavailable; no proposal submission was attempted."};
    if (!receipt.storage.ok()) {
        if (receipt.storage.code == r::Code::missing && !approval_saved && !job.request.stage)
            return absent("specified");
        return {
            OpenCode::storage,
            approval_saved
                ? "Final review approval was saved; submission settlement unconfirmed. Reopen before retrying."
                : "Native memory review transaction refused."};
    }
    if (receipt.domain.code != s::Code::ok) {
        auto diagnostic = std::exchange(receipt.domain.diagnostic, {});
        if (approval_saved)
            diagnostic.assign(
                "Final review approval was saved. " + diagnostic +
                (commit_refused ? " Provider refused submission."
                 : commit_invoked
                     ? " Provider submission outcome is unconfirmed; reopen before retrying."
                     : " No proposal submission was attempted."));
        return {OpenCode::refused, transfer::move(diagnostic)};
    }
    auto state = s::decode(receipt.domain.state);
    if (!state)
        return {OpenCode::malformed, "Invalid durable memory review state."};
    auto const* source = &state->value.at("source");
    // The domain decoder deliberately retains non-decision source fields
    // as opaque lexemes. Inspect only the requested display member here.
    std::optional<std::string> label = std::string{};
    auto members = ir::split_json_object_strict(state->source_json);
    if (auto* fields = std::get_if<ir::JsonObjectMembers>(&members)) {
        for (auto member = (*fields).cbegin(); member != (*fields).cend(); ++member)
            if (member->key == "source_label") {
                auto fact = s::parsed(member->value);
                auto decoded = fact ? c::string_fact(*transfer::move(fact))
                                    : persistence::legacy_display::display(member->value);
                if (decoded)
                    label.emplace(*transfer::move(decoded));
                else
                    label.reset();
                break;
            }
    } else
        label.reset();
    auto task = c::string_fact(source->value("task_id", Json(nullptr)));
    if (!label || !task)
        return {OpenCode::malformed, "Invalid durable memory review source."};
    bool authorized = state->phase == s::S::Authorized && !job.provider;
    std::string notice =
        authorized
            ? "Final review approval was saved. Provider submission is unavailable; no proposal submission was attempted."
            : "";
    if (state->phase == s::S::Failed) {
        // The provider owns the sanitized diagnostic, not its raw result.
        notice.assign(
            "Submission did not complete. Your review decisions are saved; inspect the provider result before retrying.");
        if (!receipt.result.empty() && state->value.at("error").is_string() &&
            !state->value.at("error").get_ptr<const std::string*>()->empty())
            notice.assign(state->value.at("error").get<std::string>());
    }
    bool append_notice = !notice.empty();
    auto panel =
        s::project_panel(transfer::move(receipt).domain.state,
                         {transfer::move(view), transfer::move(candidate), transfer::move(field),
                          *transfer::move(label), *transfer::move(task), transfer::move(notice),
                          append_notice, opening});
    if (panel.code != s::Code::ok)
        return {OpenCode::malformed, "Native memory review presentation refused."};
    auto body = ir::parse_json(panel.state);
    auto* value = std::get_if<Json>(&body);
    if (!value || !value->is_object() || !s::field(&*value, "text", Json::value_t::string) ||
        !s::field(&*value, "items", Json::value_t::array))
        return {OpenCode::malformed, "Native memory review presentation malformed."};
    auto text = value->at("text").get<std::string>();
    if (!job.request.interactive) {
        for (auto item_it = (value->at("items")).begin(); item_it != (value->at("items")).end();
             ++item_it) {
            auto* item = &*item_it;
            if (!item->is_object() || !s::field(item, "title", Json::value_t::string) ||
                !s::field(item, "text", Json::value_t::string))
                return {OpenCode::malformed, "Native memory review item malformed."};
            text += "\n\n" + item->at("title").get<std::string>() + "\n" +
                    item->at("text").get<std::string>();
        }
        if (state->phase != s::S::Completed)
            text += "\n\nThis physical adapter does not yet support review interactions.";
        return {OpenCode::ok, transfer::move(text)};
    }
    if (!s::field(&*value, "batch_id", Json::value_t::string) ||
        !s::field(&*value, "revision", Json::value_t::string) ||
        !s::field(&*value, "mode", Json::value_t::string) ||
        !s::field(&*value, "buttons", Json::value_t::array) ||
        !s::field(&*value, "inputs", Json::value_t::array))
        return {OpenCode::malformed, "Native memory review presentation malformed."};
    ReviewBinding binding{value->at("batch_id").get<std::string>(), {}};
    auto revision = value->at("revision").get<std::string>();
    auto mode = value->at("mode").get<std::string>();
    if (mode == "reply")
        return {OpenCode::ok, transfer::move(text), {}, transfer::move(binding)};
    auto digest = persistence::sha256_text(revision);
    if (!digest.failure.ok())
        return {OpenCode::storage, "Native review token preparation refused."};
    auto prefix = "r" + persistence::hex(digest.value).substr(0, 12) + "b";
    auto button = [binding = &binding, prefix = transfer::move(prefix), revision](Json* entry,
                                                                                  bool input) {
        if (!entry->is_object() || !s::field(entry, "label", Json::value_t::string) ||
            !s::field(entry, "decision", Json::value_t::string) ||
            !s::field(entry, "candidate", Json::value_t::string) ||
            !s::field(entry, "field", Json::value_t::string) || binding->actions.size() >= 512)
            return false;
        auto token = prefix + std::to_string(binding->actions.size());
        binding->actions.emplace_back(
            token, ReviewAction{revision, entry->at("decision").get<std::string>(),
                                entry->at("candidate").get<std::string>(),
                                entry->at("field").get<std::string>(), input});
        wire_json::replace(entry, Json{{"label", entry->at("label").get<std::string>()},
                                       {"token", transfer::move(token)}});
        return true;
    };
    auto rows = [button](Json* list) {
        if (!list->is_array())
            return false;
        for (auto row = list->begin(); row != list->end(); ++row) {
            if (!row->is_array())
                return false;
            for (auto entry = row->begin(); entry != row->end(); ++entry)
                if (!button(&*entry, false))
                    return false;
        }
        return true;
    };
    if (!rows(&value->at("buttons")))
        return {OpenCode::malformed, "Native memory review buttons malformed."};
    auto* items = &value->at("items");
    for (auto item = items->begin(); item != items->end(); ++item)
        if (!item->is_object() || !s::field(&*item, "buttons", Json::value_t::array) ||
            !rows(&item->at("buttons")))
            return {OpenCode::malformed, "Native memory review item buttons malformed."};
    auto* inputs = &value->at("inputs");
    for (auto input = inputs->begin(); input != inputs->end(); ++input) {
        if (!input->is_object() || !s::field(&*input, "input_id", Json::value_t::string) ||
            input->at("input_id") != "value" ||
            !s::field(&*input, "submit", Json::value_t::object) ||
            !button(&input->at("submit"), true))
            return {OpenCode::malformed, "Native memory review input malformed."};
        wire_json::put(&*input, "multiline", true);
    }
    auto kind = mode == "interactive_open"     ? channel::InteractionMode::open
                : mode == "interactive_update" ? channel::InteractionMode::update
                                               : channel::InteractionMode::resolve;
    auto projection = Json{{"interaction_id", binding.batch},
                           {"interaction_kind", "memory_candidate_approval"},
                           {"text", transfer::move(text)},
                           {"revision", transfer::move(revision)},
                           {"expires_at", nullptr},
                           {"buttons", std::exchange(value->at("buttons"), {})},
                           {"items", std::exchange(value->at("items"), {})},
                           {"inputs", std::exchange(value->at("inputs"), {})}}
                          .dump();
    if (projection.size() > 1024 * 1024)
        return {OpenCode::storage,
                "Native memory review card exceeds physical presentation limit."};
    return {OpenCode::ok,
            {},
            channel::InteractiveCard{kind, transfer::move(projection)},
            transfer::move(binding)};
}

struct ReviewWork {
    using Result = OpenResult;
    OpenJob job;
    Result apply() {
        return open_review(std::exchange(job, {}));
    }
};
Enqueue enqueue(loop_work::QueuePort queue, review_work::Port port, OpenJob job,
                std::function<void(OpenResult)> done) noexcept {
    return loop_work::run<ReviewWork>(
        {transfer::move(queue), {transfer::move(job)}}, transfer::move(port),
        [done = transfer::move(done)](std::variant<OpenResult, int> result) {
            if (std::holds_alternative<int>(result))
                done({OpenCode::storage, "Native memory review work receipt unavailable."});
            else
                done(std::get<OpenResult>(transfer::move(result)));
        });
}
}
Enqueue run_authorized_commit(loop_work::QueuePort queue, review_work::Port port, std::string root,
                              std::string batch, port::Owner<ReviewProviderOperation> provider,
                              port::Owner<ReviewSourceOperation> source, CommitDone done) noexcept {
    auto now = dialogue_timestamp();
    if (!now || !done || root.empty() || batch.empty() || batch.size() > 256 ||
        batch.find('\0') != batch.npos)
        return Enqueue::invalid;
    return enqueue(
        transfer::move(queue), transfer::move(port),
        OpenJob{transfer::move(root),
                *transfer::move(now),
                ReviewRequest{transfer::move(batch), {}, false, {}},
                {},
                transfer::move(provider),
                transfer::move(source),
                true},
        [done = transfer::move(done)](OpenResult value) {
            if (value.commit)
                done(*transfer::move(value).commit);
            else
                done({value.code == OpenCode::ok ? CommitCode::rejected : CommitCode::unavailable,
                      std::exchange(value.text, {})});
        });
}
Enqueue run_memory_review(loop_work::QueuePort queue, review_work::Port port, std::string root,
                          ReviewRequest request, channel::UserRoute route,
                          port::Owner<ReviewProviderOperation> provider,
                          port::Owner<ReviewSourceOperation> source,
                          LocalReviewDone done) noexcept {
    auto now = dialogue_timestamp();
    if (!now || !done || root.empty() || request.batch.size() > 256 ||
        request.batch.find('\0') != request.batch.npos ||
        (request.action && request.batch.empty()) ||
        (request.stage && (request.action || request.batch.empty())))
        return Enqueue::invalid;
    return enqueue(
        transfer::move(queue), transfer::move(port),
        OpenJob{transfer::move(root), *transfer::move(now), transfer::move(request),
                transfer::move(route), transfer::move(provider), transfer::move(source)},
        [callback = transfer::move(done)](OpenResult value) {
            channel::HumanFrames frames;
            if (value.code == OpenCode::ok) {
                if (value.card)
                    frames.emplace_back(*std::exchange(value.card, {}));
                else
                    frames.emplace_back(channel::TextDelta{std::exchange(value.text, {})});
                frames.emplace_back(channel::Completed{channel::CompletionKind::control,
                                                       channel::FinishReason::stop});
            } else
                frames.emplace_back(channel::PresentationFailure{channel::FailureKind::terminal,
                                                                 std::exchange(value.text, {})});
            callback(ReviewResponse{transfer::move(frames), std::exchange(value.binding, {}),
                                    value.code == OpenCode::ok});
        });
}
}
