#include "memory_review_control.hpp"
#include "../history/review_coordinator.hpp"
#include "../history/l3_inventory.hpp"
#include "../history/review_presentation.hpp"
#include "pal_native/static_flow.hpp"
#include <filesystem>
#include <uv.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory review control requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
struct ReviewOpenError {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::ReviewOpenError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::ReviewOpenError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::ReviewOpenError> {
    static auto make(int status) noexcept {
        return pal::native_v1::bootstrap::ReviewOpenError{status};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::ReviewOpenError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::ReviewOpenError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap {
namespace {
namespace r = memory::review;
namespace c = memory::review_coordinator;
namespace s = memory::review_state;
using Json = ir::Json;
enum class OpenCode { ok, unavailable, refused, storage, malformed };
struct OpenResult {
    OpenCode code;
    std::string text;
    std::optional<channel::InteractiveCard> card{};
    std::optional<ReviewBinding> binding{};
    std::optional<CommitReply> commit{};
};
struct OpenJob {
    uv_loop_t* loop;
    std::string root, timestamp;
    ReviewRequest request;
    channel::UserRoute route;
    std::unique_ptr<ReviewProviderOperation> provider;
    std::unique_ptr<ReviewSourceOperation> source;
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
    auto const& result = state.value.at("result");
    if (!s::field(result, "references", Json::value_t::array) || !result.contains("accepted") ||
        !result.at("accepted").is_number_unsigned() || !result.contains("skipped") ||
        !result.at("skipped").is_number_unsigned())
        return {};
    Json visible{{"status", "ok"},
                 {"references", result.at("references")},
                 {"accepted", result.at("accepted")},
                 {"skipped", result.at("skipped")}};
    for (auto const& ref : visible.at("references"))
        if (!ref.is_string())
            return {};
    if (state.provider_result_json) {
        auto provider = s::parsed(*state.provider_result_json);
        if (!provider || !provider->is_object() || provider->value("status", Json{}) != "ok" ||
            !s::field(*provider, "results", Json::value_t::array))
            return {};
        auto render = [](Json item, std::string action) -> std::optional<std::string> {
            if (!item.is_object() || item.value("status", Json{}) != "ok")
                return {};
            std::string text = "Memory " + action + " result:\nstatus: ok";
            if (action == "commit") {
                if (!s::field(item, "document_id", Json::value_t::string))
                    return {};
                text += "\nmem_ref: " + item.at("document_id").get<std::string>();
            }
            if (s::field(item, "metadata", Json::value_t::object)) {
                auto const& meta = item.at("metadata");
                for (auto key :
                     {"replayed", "deduplicated", "deleted", "forgotten", "changed", "no_changes"})
                    if (meta.contains(key))
                        text += "\n" + std::string(key) + ": " +
                                (memory::proposal::truthy(meta.at(key)) ? "True" : "False");
            }
            return text;
        };
        auto batch = render(*provider, "batch");
        if (!batch)
            return {};
        visible["provider_receipt"] = std::move(*batch);
        visible["item_receipts"] = Json::array();
        for (auto const& item : provider->at("results")) {
            auto text = render(item, "commit");
            if (!text)
                return {};
            visible["item_receipts"].push_back(std::move(*text));
        }
        if (s::field(*provider, "metadata", Json::value_t::object) &&
            provider->at("metadata").value("projection_failed", Json{}) == true)
            visible["warning"] =
                "Durable write succeeded; the in-context memory projection needs refresh.";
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
                !memory::proposal::truthy(*owner) || !memory::proposal::truthy(*chat))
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
                   : absent(std::move(job.request.batch));
    if (error || !fs::is_directory(directory))
        return {OpenCode::storage, "Native memory review directory unavailable."};
    auto catalog = memory / "archive.sqlite3";
    auto observed = fs::symlink_status(catalog, error);
    if (absent_path(observed, error))
        return job.request.stage
                   ? OpenResult{OpenCode::storage, "Native memory proposal catalog unavailable."}
                   : absent(std::move(job.request.batch));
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
            job.root, persistence::Descriptor(::open(
                          job.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        auto* selected = std::get_if<l3::ProviderSnapshot>(&observed);
        if (!selected)
            return {OpenCode::storage,
                    "Native memory proposal has no admitted committed provider."};
        stage_provider = std::move(selected->provider);
    }
    r::Store store;
    auto initialized =
        store.configure({catalog.string(), false, false, true, bool(job.request.stage)});
    if (initialized.code == r::Code::missing)
        return absent(std::move(job.request.batch));
    if (!initialized.ok())
        return {OpenCode::storage, "Native memory review catalog refused."};
    bool unavailable = false, commit_invoked = false, commit_refused = false;
    auto facet = [&](c::FacetRequest request) {
        if (!job.provider) {
            unavailable = true;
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
            if (!job.source || !source || source->policy.value("source_kind", Json()) != "bunshin")
                return c::FacetReply{c::FacetCode::refused,
                                     {},
                                     {},
                                     {},
                                     {},
                                     "Memory proposal source verification unavailable."};
            auto result = job.source->invoke(std::move(request.source));
            return c::FacetReply{result.code, {}, {}, {}, {}, std::move(result.diagnostic)};
        }
        const bool commit = request.kind == c::FacetKind::commit;
        if (commit)
            commit_invoked = true;
        auto result = job.provider->invoke(std::move(request));
        if (commit)
            commit_refused = result.code == c::FacetCode::refused;
        return result;
    };
    if (job.commit_only) {
        auto reply = [](CommitCode code, std::string text) {
            return OpenResult{OpenCode::ok, {}, {}, {}, CommitReply{code, std::move(text)}};
        };
        auto uncertain = [&] {
            return reply(CommitCode::uncertain,
                         "Memory batch outcome unconfirmed. Open /memory_review before retrying.");
        };
        auto receipt = c::run(store,
                              c::Command{c::Kind::commit,
                                         std::move(job.request.batch),
                                         {},
                                         {},
                                         {},
                                         {},
                                         std::move(job.timestamp),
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
        auto state = s::decode(std::move(receipt.domain.state));
        if (!state || state->phase != s::S::Completed)
            return uncertain();
        auto visible = present_commit(std::move(*state));
        if (!visible)
            return uncertain();
        return reply(CommitCode::complete, std::move(*visible));
    }
    auto* target = std::get_if<Json>(&parsed);
    auto route = Json{
        {"endpoint_id", job.route.endpoint},
        {"channel_kind", job.route.channel},
        {"reply_target", std::move(*target)},
        {"control_scope_key", job.route.scope},
        {"correlation_id", job.route.correlation ? Json(*job.route.correlation) : Json(nullptr)}};
    const bool opening = !job.request.action;
    std::string view = "overview", candidate, field;
    bool submit = false;
    c::Command command{job.request.stage ? c::Kind::stage
                       : opening         ? c::Kind::get
                                         : c::Kind::apply,
                       std::move(job.request.batch),
                       {},
                       {},
                       route.dump(),
                       {},
                       std::move(job.timestamp),
                       job.route.correlation.value_or("native-review-open"),
                       opening};
    if (job.request.stage && std::holds_alternative<TaskProposal>(*job.request.stage)) {
        auto proposal = std::get<TaskProposal>(std::move(*job.request.stage));
        auto source = s::parsed(proposal.source);
        if (proposal.batch != command.batch || stage_provider.empty() || !source ||
            !source->is_object() || source->value("source_kind", Json{}) != "bunshin" ||
            !s::field(*source, "source_dependencies", Json::value_t::object) ||
            !s::field(*source, "task_id", Json::value_t::string) ||
            !s::field(*source, "workflow_id", Json::value_t::string) ||
            source->at("task_id") == "" || source->at("workflow_id") == "")
            return {OpenCode::malformed, "Task memory proposal source unavailable."};
        command.provider = std::move(stage_provider);
        command.candidates = std::move(proposal.candidates);
        command.source = std::move(proposal.source);
        command.flag = false;
    } else if (job.request.stage) {
        auto proposal = std::get<CompactProposalDraft>(std::move(*job.request.stage));
        auto diagnostics = s::parsed(proposal.diagnostics);
        if (proposal.batch != command.batch || stage_provider.empty() || !diagnostics ||
            !diagnostics->is_array())
            return {OpenCode::malformed, "Native memory proposal source unavailable."};
        command.provider = std::move(stage_provider);
        command.candidates = std::move(proposal.candidates);
        command.source = Json{{"source_kind", "pal_compact"},
                              {"source_ref", proposal.batch},
                              {"source_label", "Pal compact"},
                              {"normalization_diagnostics", std::move(*diagnostics)}}
                             .dump();
        command.flag = false; // not a legacy all-at-once authorization
    }
    if (job.request.action) {
        auto action = std::move(*job.request.action);
        submit = action.decision == "submit" || action.decision == "retry";
        view =
            action.decision == "save" ? "view"
            : action.decision == "edit" || action.decision == "field" || action.decision == "view"
                ? action.decision
                : "overview";
        candidate = action.candidate;
        field = action.field;
        command.action = {std::move(action.revision), std::move(action.decision),
                          std::move(action.candidate), std::move(action.field),
                          std::move(action.input)};
    }
    const auto timestamp = command.timestamp;
    const auto correlation = command.correlation;
    auto receipt = c::run(store, std::move(command), facet);
    bool approval_saved = false;
    if (c::ok(receipt) && submit && job.provider) {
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
            receipt = c::run(store, std::move(commit), facet);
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
        auto diagnostic = std::move(receipt.domain.diagnostic);
        if (approval_saved)
            diagnostic =
                "Final review approval was saved. " + diagnostic +
                (commit_refused ? " Provider refused submission."
                 : commit_invoked
                     ? " Provider submission outcome is unconfirmed; reopen before retrying."
                     : " No proposal submission was attempted.");
        return {OpenCode::refused, std::move(diagnostic)};
    }
    auto state = s::decode(receipt.domain.state);
    if (!state)
        return {OpenCode::malformed, "Invalid durable memory review state."};
    auto const& source = state->value.at("source");
    // The domain decoder deliberately retains non-decision source fields
    // as opaque lexemes. Inspect only the requested display member here.
    std::optional<std::string> label = std::string{};
    auto members = ir::split_json_object_strict(state->source_json);
    if (auto* fields = std::get_if<ir::JsonObjectMembers>(&members)) {
        for (auto const& member : *fields)
            if (member.key == "source_label") {
                auto fact = s::parsed(member.value);
                label = fact ? c::string_fact(*fact)
                             : persistence::legacy_display::display(member.value);
                break;
            }
    } else
        label.reset();
    auto task = c::string_fact(source.value("task_id", Json(nullptr)));
    if (!label || !task)
        return {OpenCode::malformed, "Invalid durable memory review source."};
    bool authorized = state->phase == s::S::Authorized && !job.provider;
    std::string notice =
        authorized
            ? "Final review approval was saved. Provider submission is unavailable; no proposal submission was attempted."
            : "";
    if (state->phase == s::S::Failed) {
        // The provider owns the sanitized diagnostic, not its raw result.
        notice =
            "Submission did not complete. Your review decisions are saved; inspect the provider result before retrying.";
        if (!receipt.result.empty() && state->value.at("error").is_string() &&
            !state->value.at("error").get_ref<std::string const&>().empty())
            notice = state->value.at("error").get<std::string>();
    }
    bool append_notice = !notice.empty();
    auto panel = s::project_panel(std::move(receipt.domain.state),
                                  {std::move(view), std::move(candidate), std::move(field),
                                   std::move(*label), std::move(*task), std::move(notice),
                                   append_notice, opening});
    if (panel.code != s::Code::ok)
        return {OpenCode::malformed, "Native memory review presentation refused."};
    auto body = ir::parse_json(panel.state);
    auto* value = std::get_if<Json>(&body);
    if (!value || !value->is_object() || !s::field(*value, "text", Json::value_t::string) ||
        !s::field(*value, "items", Json::value_t::array))
        return {OpenCode::malformed, "Native memory review presentation malformed."};
    auto text = value->at("text").get<std::string>();
    if (!job.request.interactive) {
        for (auto const& item : value->at("items")) {
            if (!item.is_object() || !s::field(item, "title", Json::value_t::string) ||
                !s::field(item, "text", Json::value_t::string))
                return {OpenCode::malformed, "Native memory review item malformed."};
            text += "\n\n" + item.at("title").get<std::string>() + "\n" +
                    item.at("text").get<std::string>();
        }
        if (state->phase != s::S::Completed)
            text += "\n\nThis physical adapter does not yet support review interactions.";
        return {OpenCode::ok, std::move(text)};
    }
    if (!s::field(*value, "batch_id", Json::value_t::string) ||
        !s::field(*value, "revision", Json::value_t::string) ||
        !s::field(*value, "mode", Json::value_t::string) ||
        !s::field(*value, "buttons", Json::value_t::array) ||
        !s::field(*value, "inputs", Json::value_t::array))
        return {OpenCode::malformed, "Native memory review presentation malformed."};
    ReviewBinding binding{value->at("batch_id").get<std::string>(), {}};
    auto revision = value->at("revision").get<std::string>();
    auto mode = value->at("mode").get<std::string>();
    if (mode == "reply")
        return {OpenCode::ok, std::move(text), {}, std::move(binding)};
    auto digest = persistence::sha256(
        {reinterpret_cast<unsigned char const*>(revision.data()), revision.size()});
    if (!digest.failure.ok())
        return {OpenCode::storage, "Native review token preparation refused."};
    auto prefix = "r" + persistence::hex(digest.value).substr(0, 12) + "b";
    auto button = [&](Json& entry, bool input) {
        if (!entry.is_object() || !s::field(entry, "label", Json::value_t::string) ||
            !s::field(entry, "decision", Json::value_t::string) ||
            !s::field(entry, "candidate", Json::value_t::string) ||
            !s::field(entry, "field", Json::value_t::string) || binding.actions.size() >= 512)
            return false;
        auto token = prefix + std::to_string(binding.actions.size());
        binding.actions.emplace_back(token,
                                     ReviewAction{revision, entry.at("decision").get<std::string>(),
                                                  entry.at("candidate").get<std::string>(),
                                                  entry.at("field").get<std::string>(), input});
        entry = Json{{"label", entry.at("label").get<std::string>()}, {"token", std::move(token)}};
        return true;
    };
    auto rows = [&](Json& list) {
        if (!list.is_array())
            return false;
        for (auto& row : list) {
            if (!row.is_array())
                return false;
            for (auto& entry : row)
                if (!button(entry, false))
                    return false;
        }
        return true;
    };
    if (!rows(value->at("buttons")))
        return {OpenCode::malformed, "Native memory review buttons malformed."};
    for (auto& item : value->at("items"))
        if (!item.is_object() || !s::field(item, "buttons", Json::value_t::array) ||
            !rows(item.at("buttons")))
            return {OpenCode::malformed, "Native memory review item buttons malformed."};
    for (auto& input : value->at("inputs")) {
        if (!input.is_object() || !s::field(input, "input_id", Json::value_t::string) ||
            input.at("input_id") != "value" || !s::field(input, "submit", Json::value_t::object) ||
            !button(input.at("submit"), true))
            return {OpenCode::malformed, "Native memory review input malformed."};
        input["multiline"] = true;
    }
    auto kind = mode == "interactive_open"     ? channel::InteractionMode::open
                : mode == "interactive_update" ? channel::InteractionMode::update
                                               : channel::InteractionMode::resolve;
    auto projection = Json{{"interaction_id", binding.batch},
                           {"interaction_kind", "memory_candidate_approval"},
                           {"text", std::move(text)},
                           {"revision", std::move(revision)},
                           {"expires_at", nullptr},
                           {"buttons", std::move(value->at("buttons"))},
                           {"items", std::move(value->at("items"))},
                           {"inputs", std::move(value->at("inputs"))}}
                          .dump();
    if (projection.size() > 1024 * 1024)
        return {OpenCode::storage,
                "Native memory review card exceeds physical presentation limit."};
    return {OpenCode::ok,
            {},
            channel::InteractiveCard{kind, std::move(projection)},
            std::move(binding)};
}

class ReviewAwaitable final
    : public flux_foundry::fast_awaitable_base<ReviewAwaitable, OpenResult, ReviewOpenError> {
    std::optional<OpenJob> job_;
    std::optional<OpenResult> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<ReviewAwaitable*>(request->data);
        self->result_.emplace(open_review(std::move(*self->job_)));
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<ReviewAwaitable*>(request->data);
        self->job_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           ReviewOpenError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<OpenResult, ReviewOpenError>;
    explicit ReviewAwaitable(flux_foundry::result_t<OpenJob, ReviewOpenError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        work_.data = this;
        auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, ReviewOpenError{status}));
        }
        return 0;
    }
};
using Completion = std::function<void(OpenResult)>;
struct ReviewReceiver {
    using value_type = ReviewAwaitable::async_result_type;
    Completion* completion; // exact FF callback cell; consumed once on the owner lane
    void emplace(value_type&& result) noexcept {
        auto done = std::unique_ptr<Completion>(completion);
        OpenResult value =
            result.has_value()
                ? std::move(result.value())
                : OpenResult{OpenCode::storage, "Native memory review work receipt unavailable."};
        (*done)(std::move(value));
    }
};
Enqueue enqueue(OpenJob job, Completion done) noexcept {
    static constexpr auto blueprint = flux_foundry::make_blueprint<OpenJob, ReviewOpenError>() |
                                      ff_static::await_inline<ReviewAwaitable>() |
                                      flux_foundry::end();
    auto completion = std::unique_ptr<Completion>(new (std::nothrow) Completion(std::move(done)));
    if (!completion)
        return Enqueue::full;
    ReviewReceiver receiver{completion.get()};
    auto runner = flux_foundry::make_runner_view(blueprint, receiver);
    // The FF receiver is nothrow-copyable, but one accepted terminal owns
    // this unique completion cell. A non-admitted runner returns it here.
    auto* transferred = completion.release();
    if (!runner(std::move(job))) {
        delete transferred;
        return Enqueue::full;
    }
    return Enqueue::queued;
}
}
Enqueue run_authorized_commit(uv_loop_s& loop, std::string root, std::string batch,
                              std::unique_ptr<ReviewProviderOperation> provider,
                              std::unique_ptr<ReviewSourceOperation> source,
                              CommitDone done) noexcept {
    auto now = dialogue_timestamp();
    if (!now || !done || root.empty() || batch.empty() || batch.size() > 256 ||
        batch.find('\0') != batch.npos)
        return Enqueue::invalid;
    return enqueue(
        OpenJob{&loop,
                std::move(root),
                std::move(*now),
                ReviewRequest{std::move(batch), {}, false, {}},
                {},
                std::move(provider),
                std::move(source),
                true},
        [done = std::move(done)](OpenResult value) {
            if (value.commit)
                done(std::move(*value.commit));
            else
                done({value.code == OpenCode::ok ? CommitCode::rejected : CommitCode::unavailable,
                      std::move(value.text)});
        });
}
Enqueue run_memory_review(uv_loop_s& loop, std::string root, ReviewRequest request,
                          channel::UserRoute route,
                          std::unique_ptr<ReviewProviderOperation> provider,
                          std::unique_ptr<ReviewSourceOperation> source,
                          LocalReviewDone done) noexcept {
    auto now = dialogue_timestamp();
    if (!now || !done || root.empty() || request.batch.size() > 256 ||
        request.batch.find('\0') != request.batch.npos ||
        (request.action && request.batch.empty()) ||
        (request.stage && (request.action || request.batch.empty())))
        return Enqueue::invalid;
    return enqueue(OpenJob{&loop, std::move(root), std::move(*now), std::move(request),
                           std::move(route), std::move(provider), std::move(source)},
                   [callback = std::move(done)](OpenResult value) {
                       channel::HumanFrames frames;
                       if (value.code == OpenCode::ok) {
                           if (value.card)
                               frames.emplace_back(std::move(*value.card));
                           else
                               frames.emplace_back(channel::TextDelta{std::move(value.text)});
                           frames.emplace_back(channel::Completed{channel::CompletionKind::control,
                                                                  channel::FinishReason::stop});
                       } else
                           frames.emplace_back(channel::PresentationFailure{
                               channel::FailureKind::terminal, std::move(value.text)});
                       callback(ReviewResponse{std::move(frames), std::move(value.binding),
                                               value.code == OpenCode::ok});
                   });
}
}
