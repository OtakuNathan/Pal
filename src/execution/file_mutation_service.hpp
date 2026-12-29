#pragma once
#include "../include/pal_native/bind_once.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "file_text.hpp"
#include "file_commit_awaitable.hpp"
#define SM_DEF "file_mutation_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::execution::file_mutation {
using file_commit::require;
struct Flow final : jacquard::FileMutationPhase::Machine<Flow> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Flow::validate_rulebook());
// All strings enter as owning Portal values. Observed bytes never visit Python.
struct Request {
    logical::StoreNumber store;
    logical::GrantQuery authority;
    file_io::Request observation;
    file_text::Request text;
    file_commit::Request commit;
};
enum class Failure : std::uint64_t {
    none,
    invalid,
    io,
    not_read,
    stale,
    partial,
    plan,
    commit,
    owner,
    cancelled
};
struct Context {
    Request request;
    Flow flow;
    Failure failure = Failure::none;
    logical::Code owner_code = logical::Code::ok;
    file_io::Result observation;
    file_text::Result plan;
    std::optional<logical::Grant> grant;
    std::uint64_t revision = 0;
    bool created = false;
    file_commit::Result effect;
    std::unique_ptr<file_commit::State> physical;
    // The grant owns each range through planning and delivery.
    logical::Ranges const* coverage() const noexcept {
        return grant ? &grant->covered : &request.text.covered;
    }
    logical::Ranges take_coverage() noexcept {
        return grant ? std::exchange(grant->covered, {}) : std::exchange(request.text.covered, {});
    }
    void collect_effect() noexcept {
        auto [stage, uv_error, system_error, applied, synced, cancellation, started] =
            physical->result;
        effect.stage = stage;
        effect.uv_error = uv_error;
        effect.system_error = system_error;
        effect.applied = applied;
        effect.directory_synced = synced;
        effect.cancellation = cancellation;
        effect.work_started = started;
    }
    explicit Context(Request value) noexcept : request(transfer::move(value)) {}
};
struct Result {
    std::unique_ptr<Context> context;
    file_cancellation::Kind cancellation = file_cancellation::Kind::none;
};
inline void fail(Context* value, Failure failure) noexcept {
    value->failure = failure;
    if (value->flow.state() != Flow::State::Refused)
        require(value->flow.dispatch<Flow::Event::Fail>());
}
inline bool absolute(std::string const* path) noexcept {
#ifdef _WIN32
    return (!path->empty() && ((*path)[0] == '/' || (*path)[0] == '\\')) ||
           (path->size() >= 3 &&
            (((*path)[0] >= 'A' && (*path)[0] <= 'Z') ||
             ((*path)[0] >= 'a' && (*path)[0] <= 'z')) &&
            (*path)[1] == ':' && ((*path)[2] == '/' || (*path)[2] == '\\'));
#else
    return !path->empty() && (*path)[0] == '/';
#endif
}
inline bool valid(Request const* q) noexcept {
    auto const* path = &q->commit.path.value;
    return q->store.value && !q->authority.file.session.empty() &&
           q->authority.file.file == *path && q->text.path == *path &&
           q->observation.path.value == *path && !path->empty() && absolute(path) &&
           path->find('\0') == std::string::npos && q->authority.file.digest.size() == 64 &&
           q->text.mode <= 1 && file_text::utf8(q->text.after.value) &&
           (q->text.mode || (q->text.after.value.size() <= 1000000 &&
                             q->text.after.value.find('\0') == std::string::npos));
}
inline void observe(Context* value) noexcept {
    auto* q = &value->request;
    // No authority or caller-supplied preimage/coverage is accepted on this route.
    q->text.before.value.clear();
    q->text.observed.clear();
    q->text.native_preimage = true;
    q->text.covered.clear();
    q->text.full = false;
    q->commit.expected.reset();
    q->commit.observed.clear();
    q->commit.planned.clear();
    q->commit.native_payload = true;
    file_io::read(&q->observation.path.value, &value->observation);
    if (value->observation.stage == file_io::Stage::open &&
        (value->observation.error == UV_ENOENT || value->observation.error == UV_ENOTDIR)) {
        value->created = true;
    } else if (value->observation.stage != file_io::Stage::none) {
        fail(value, Failure::io);
        return;
    }
    auto digest = file_text::digest(file_buffer::view(&value->observation.data));
    std::copy(digest.begin(), digest.end(), q->authority.file.digest.begin());
    require(value->flow.dispatch<Flow::Event::Observe>());
}
inline logical::Status authorize(logical::Store const* store, Context* value) {
    auto* q = &value->request;
    if (!store->file_session_live(q->authority.file.session))
        return {logical::Code::retired};
    value->revision = store->revision();
    if (value->created && q->text.mode == 0) {
        require(value->flow.dispatch<Flow::Event::Authorize>());
        return {logical::Code::ok, true};
    }
    if (value->created) {
        // Only write_file may create a missing file.
        fail(value, Failure::io);
        return {logical::Code::ok, false};
    }
    auto selected = store->file_grant(q->authority);
    if (selected.code != logical::Code::ok)
        return {selected.code};
    // A matching grant carries forward prior visibility. Exact edits are
    // conditional on the observed bytes and do not require a read grant.
    if (!selected.value && q->text.mode == 1) {
        require(value->flow.dispatch<Flow::Event::Authorize>());
        return {logical::Code::ok, true};
    }
    if (!selected.value) {
        // Reuse the boundary-owned query buffer; absence of an exact grant is
        // distinguished from a previously seen, now stale version on the owner.
        q->authority.file.digest.clear();
        auto previous = store->file_grant(q->authority);
        fail(value, previous.value ? Failure::stale : Failure::not_read);
        return {previous.code, false};
    }
    value->grant.emplace(*transfer::move(selected).value);
    q->text.full = value->grant->empty_file ||
                   logical::complete(&value->grant->covered, value->grant->total_lines);
    if (q->text.mode == 0 && !q->text.full) {
        value->grant->covered.clear();
        fail(value, Failure::partial);
        return {logical::Code::ok, false};
    }
    require(value->flow.dispatch<Flow::Event::Authorize>());
    return {logical::Code::ok, true};
}
inline void plan(Context* value) noexcept {
    auto* q = &value->request;
    q->text.observed.take(&value->observation.data);
    if (!file_text::compute(&q->text, &value->plan, value->coverage())) {
        value->plan.stage = file_io::Stage::allocation;
        value->plan.error = UV_ENOMEM;
    }
    if (value->plan.stage != file_io::Stage::none || (q->text.mode && !value->plan.match_count)) {
        fail(value, Failure::plan);
        return;
    }
    require(value->flow.dispatch<Flow::Event::Plan>());
}
inline logical::Status admit(logical::Store const* store, Context* value) noexcept {
    if (!store->file_session_live(value->request.authority.file.session))
        return {logical::Code::retired};
    if (store->revision() != value->revision)
        return {logical::Code::stale};
    return {logical::Code::ok, true};
}
inline void prepare_commit(Context* value) {
    auto* q = &value->request;
    if (value->created)
        q->commit.expected.reset();
    else
        q->commit.expected.emplace();
    q->commit.create_parents = value->created;
    q->commit.observed.take(&q->text.observed);
    q->commit.planned.take(&value->plan.content);
    // Existing filesystem path preparation remains a guarded legacy boundary;
    // all its allocation happens before submission or filesystem effects.
    value->physical.reset(
        storage::try_construct<file_commit::State>(std::exchange(q->commit, {})).release());
    if (!value->physical) {
        value->owner_code = logical::Code::allocation_failed;
        fail(value, Failure::owner);
        return;
    }
    require(value->flow.dispatch<Flow::Event::Admit>());
}
inline void commit(Context* value) {
    auto* state = &*value->physical;
    file_commit::Operation::queue(state);
    file_commit::Operation::perform(state);
    file_commit::Operation::joined(state, 0);
    value->collect_effect();
    value->plan.content.take(&state->request.planned);
    // Keep the exact observation alive until physical join. No extra string copy.
    value->request.text.observed.take(&state->request.observed);
    value->physical.reset();
}
inline logical::Status publish(logical::Store* store, Context* value) {
    // Publication failure must never replace the already collected effect.
    if (value->failure != Failure::none) {
        auto stage = value->effect.stage;
        if (value->request.text.mode == 1 || stage == file_commit::Stage::appeared ||
            stage == file_commit::Stage::disappeared || stage == file_commit::Stage::unreadable ||
            stage == file_commit::Stage::changed)
            return store->invalidate_file(value->request.authority.file.session,
                                          value->request.authority.file.file);
        return {logical::Code::ok, true};
    }
    auto* query = &value->request.authority.file;
    std::copy(value->plan.after_digest.begin(), value->plan.after_digest.end(),
              query->digest.begin());
    return store->publish_read(value->revision, *query, value->plan.total, false, true);
}
enum class Step { observe, plan, commit };
template <Step Action> struct Operation {
    struct State {
        file_io::Phase phase;
        std::unique_ptr<Context> context;
        explicit State(std::unique_ptr<Context> value) noexcept : context(transfer::move(value)) {}
    };
    using Request = std::unique_ptr<Context>;
    using Result = file_mutation::Result;
    static void queue(State* s) noexcept {
        require(s->phase.template dispatch<file_io::Phase::Event::Queue>());
    }
    static void perform(State* s) {
        require(s->phase.template dispatch<file_io::Phase::Event::Start>());
        if constexpr (Action == Step::observe)
            observe(s->context.get());
        else if constexpr (Action == Step::plan)
            plan(s->context.get());
        else
            commit(s->context.get());
        require(s->phase.template dispatch<file_io::Phase::Event::Finish>());
    }
    static void allocation_failed(State* s) noexcept {
        auto* value = &*s->context;
        if (value->physical) {
            // Legacy CAS allocation can fail after parent creation; retain exact
            // physical facts, including a completed replacement or fsync.
            value->collect_effect();
            if (value->effect.stage == file_commit::Stage::none) {
                value->effect.stage = file_commit::Stage::allocation;
                value->effect.uv_error = UV_ENOMEM;
            }
            value->plan.content.take(&value->physical->request.planned);
            value->physical.reset();
        }
        value->owner_code = logical::Code::allocation_failed;
        fail(value, Failure::owner);
        if (s->phase.state() == file_io::Phase::State::Working)
            require(s->phase.template dispatch<file_io::Phase::Event::Finish>());
    }
    static void joined(State* s, int code) noexcept {
        if (s->phase.state() == file_io::Phase::State::Queued) {
            s->context->observation.stage = file_io::Stage::backend;
            s->context->observation.error = code ? code : UV_ECANCELED;
            fail(s->context.get(), Failure::io);
            require(s->phase.template dispatch<file_io::Phase::Event::Refuse>());
        } else if (code) {
            s->context->observation.error = code;
            fail(s->context.get(), Failure::io);
        }
        require(s->phase.template dispatch<file_io::Phase::Event::Join>());
    }
    static void refused(State* s, int code) noexcept {
        joined(s, code);
    }
    static void cancelled(State* s, file_cancellation::Kind kind) noexcept {
        s->context->effect.cancellation = kind;
        fail(s->context.get(), Failure::cancelled);
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        return {{}, kind};
    }
    static Result consume(State* s) noexcept {
        require(s->phase.state() == file_io::Phase::State::Joined);
        if constexpr (Action == Step::commit) {
            if (s->context->flow.state() == Flow::State::Admitted) {
                require(s->context->flow.template dispatch<Flow::Event::Join>());
                if (s->context->effect.stage != file_commit::Stage::none)
                    fail(s->context.get(), Failure::commit);
            }
        }
        return {std::exchange(s->context, {})};
    }
};
template <class Hook> logical::Status guard(Hook hook, Context* value) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    try {
#endif
        return hook(value);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    } catch (...) {
        return {logical::Code::allocation_failed};
    }
#endif
}
// Owner finalization is shared by local CAS and the protected host boundary.
// Every physical fact is collected before publication can fail.
template <class Publish> void finalize(Result* output, Publish publication) noexcept {
    if (!output->context)
        return;
    auto* value = &*output->context;
    if (value->failure != Failure::none) {
        if (value->effect.work_started) {
            auto finalized = guard(publication, value);
            if (finalized.code != logical::Code::ok)
                value->owner_code = finalized.code;
        }
        return;
    }
    auto published = guard(publication, value);
    if (published.code != logical::Code::ok || !published.value) {
        value->owner_code = published.code;
        fail(value, Failure::owner);
    } else
        require(value->flow.dispatch<Flow::Event::Publish>());
}
// The prepare continuation receives ownership only after exact authorization,
// native planning and a fresh revision/liveness check on the real FF owner.
// No Store/Context loan escapes an owner callback.
template <class Authorize, class Admit, class Sink>
void prepare(uv_loop_t* loop, Request request, Authorize authorization, Admit admission, Sink sink,
             file_cancellation::Control control) noexcept {
    using R = logical::Receipt<Result>;
    auto context = storage::try_owner<Context>(transfer::move(request));
    if (!context) {
        sink(R{logical::Code::allocation_failed});
        return;
    }
    if (!valid(&context->request)) {
        fail(&*context, Failure::invalid);
        sink(R{logical::Code::ok, {transfer::move(context)}});
        return;
    }
    auto observed = ff_static::bind_once(
        [loop, authorization, admission, control](Sink completion, R input) noexcept {
            if (input.code != logical::Code::ok || !input.value.context ||
                input.value.context->failure != Failure::none) {
                completion(transfer::move(input));
                return;
            }
            auto* value = &*input.value.context;
            auto auth = guard(authorization, value);
            if (auth.code != logical::Code::ok || !auth.value) {
                if (value->failure == Failure::none) {
                    value->owner_code = auth.code;
                    fail(value, Failure::owner);
                }
                completion(transfer::move(input));
                return;
            }
            auto planned = ff_static::bind_once(
                [admission](Sink deliver, R input) noexcept {
                    if (input.code == logical::Code::ok && input.value.context &&
                        input.value.context->failure == Failure::none) {
                        auto* value = &*input.value.context;
                        auto admitted = guard(admission, value);
                        if (admitted.code != logical::Code::ok || !admitted.value) {
                            value->owner_code = admitted.code;
                            fail(value, Failure::owner);
                        }
                    }
                    deliver(transfer::move(input));
                },
                transfer::move(completion));
            using Op = Operation<Step::plan>;
            file_backend::start<Op>(
                loop, transfer::move(input).value.context,
                file_backend::Receiver<Op, decltype(planned)>{transfer::move(planned)}, control);
        },
        transfer::move(sink));
    using Op = Operation<Step::observe>;
    file_backend::start<Op>(
        loop, transfer::move(context),
        file_backend::Receiver<Op, decltype(observed)>{transfer::move(observed)}, control);
}
template <class Authorize, class Admit, class Publish, class Sink>
void start(uv_loop_t* loop, Request request, Authorize authorization, Admit admission,
           Publish publication, Sink sink, file_cancellation::Control control) noexcept {
    using R = logical::Receipt<Result>;
    auto prepared = [loop, publication, sink, control](R input) noexcept {
        if (input.code != logical::Code::ok || !input.value.context ||
            input.value.context->failure != Failure::none) {
            sink(transfer::move(input));
            return;
        }
        auto* value = &*input.value.context;
        auto status = guard(
            [](Context* v) {
                prepare_commit(v);
                return logical::Status{logical::Code::ok, v->failure == Failure::none};
            },
            value);
        if (status.code != logical::Code::ok || !status.value) {
            value->owner_code = status.code;
            if (value->failure == Failure::none)
                fail(value, Failure::owner);
            sink(transfer::move(input));
            return;
        }
        auto committed = [publication, sink](R output) noexcept {
            if (output.code == logical::Code::ok)
                finalize(&output.value, publication);
            sink(transfer::move(output));
        };
        using Op = Operation<Step::commit>;
        file_backend::start<Op>(
            loop, transfer::move(input).value.context,
            file_backend::Receiver<Op, decltype(committed)>{transfer::move(committed)}, control);
    };
    prepare(loop, transfer::move(request), transfer::move(authorization), transfer::move(admission),
            transfer::move(prepared), transfer::move(control));
}
}
