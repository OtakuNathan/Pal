#pragma once
#include "../include/pal_native/transfer.hpp"
#include "file_read.hpp"
#include "file_backend_awaitable.hpp"
namespace pal::native_v1::execution::file_read {
struct SourceState {
    file_io::Phase phase;
    Source value;
    explicit SourceState(Request request) noexcept : value(transfer::move(request)) {}
    ~SourceState() {
        if (phase.state() == file_io::Phase::State::Prepared &&
            value.flow.state() == Flow::State::Reading)
            require(value.flow.dispatch<Flow::Event::Fail>());
    }
};
struct SourceOperation {
    using State = SourceState;
    using Request = file_read::Request;
    using Result = Source;
    static void queue(State* state) noexcept {
        require(state->phase.dispatch<file_io::Phase::Event::Queue>());
    }
    static void perform(State* state) {
        require(state->phase.dispatch<file_io::Phase::Event::Start>());
        observe(&state->value);
        require(state->phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void allocation_failed(State* state) noexcept {
        fail(&state->value, Failure::allocation, file_io::Stage::allocation, UV_ENOMEM);
        if (state->phase.state() == file_io::Phase::State::Working)
            require(state->phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void joined(State* state, int status) noexcept {
        if (state->phase.state() == file_io::Phase::State::Queued) {
            fail(&state->value, Failure::io, file_io::Stage::backend,
                 status ? status : UV_ECANCELED);
            require(state->phase.dispatch<file_io::Phase::Event::Refuse>());
        } else if (status)
            fail(&state->value, Failure::io, file_io::Stage::backend, status);
        require(state->phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void refused(State* state, int code) noexcept {
        fail(&state->value, Failure::io, file_io::Stage::submission, code);
        require(state->phase.dispatch<file_io::Phase::Event::Refuse>());
        require(state->phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void cancelled(State* state, file_cancellation::Kind kind) noexcept {
        if (state->value.failure == Failure::none)
            fail(&state->value, Failure::cancelled, state->value.io.stage, state->value.io.error);
        state->value.io.data.clear();
        state->value.io.cancellation = kind;
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        Result result;
        fail(&result, Failure::cancelled, file_io::Stage::cancelled, UV_ECANCELED);
        result.io.cancellation = kind;
        return result;
    }
    static Result consume(State* state) noexcept {
        require(state->phase.state() == file_io::Phase::State::Joined);
        if (state->value.failure == Failure::none && !state->value.deferred_to_invoke)
            require(state->value.flow.dispatch<Flow::Event::Observe>());
        return std::exchange(state->value, {});
    }
};
struct RenderState {
    file_io::Phase phase;
    Result value;
    explicit RenderState(RenderRequest request) noexcept : value(transfer::move(request)) {}
    ~RenderState() {
        if (phase.state() == file_io::Phase::State::Prepared &&
            value.source.flow.state() == Flow::State::Authorized)
            require(value.source.flow.dispatch<Flow::Event::Fail>());
    }
};
struct RenderOperation {
    using State = RenderState;
    using Request = RenderRequest;
    using Result = file_read::Result;
    static void unallocated(Request* pending) noexcept {
        require(pending->source.flow.dispatch<Flow::Event::Fail>());
    }
    static void queue(State* state) noexcept {
        require(state->phase.dispatch<file_io::Phase::Event::Queue>());
    }
    static void perform(State* state) noexcept {
        require(state->phase.dispatch<file_io::Phase::Event::Start>());
        require(state->value.source.flow.dispatch<Flow::Event::Render>());
        if (!render(&state->value))
            allocation_failed(state);
        if (state->phase.state() == file_io::Phase::State::Working)
            require(state->phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void allocation_failed(State* state) noexcept {
        fail(&state->value.source, Failure::allocation, file_io::Stage::allocation, UV_ENOMEM);
        state->value.text.clear();
        state->value.spans.clear();
        if (state->phase.state() == file_io::Phase::State::Working)
            require(state->phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void joined(State* state, int status) noexcept {
        if (state->phase.state() == file_io::Phase::State::Queued) {
            fail(&state->value.source, Failure::io, file_io::Stage::backend,
                 status ? status : UV_ECANCELED);
            require(state->phase.dispatch<file_io::Phase::Event::Refuse>());
        } else if (status) {
            fail(&state->value.source, Failure::io, file_io::Stage::backend, status);
            state->value.text.clear();
            state->value.spans.clear();
        }
        require(state->phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void refused(State* state, int code) noexcept {
        fail(&state->value.source, Failure::io, file_io::Stage::submission, code);
        require(state->phase.dispatch<file_io::Phase::Event::Refuse>());
        require(state->phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void cancelled(State* state, file_cancellation::Kind kind) noexcept {
        if (state->value.source.failure == Failure::none)
            fail(&state->value.source, Failure::cancelled, state->value.source.io.stage,
                 state->value.source.io.error);
        state->value.source.io.data.clear();
        state->value.source.io.cancellation = kind;
        state->value.text.clear();
        state->value.spans.clear();
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        Result result;
        fail(&result.source, Failure::cancelled, file_io::Stage::cancelled, UV_ECANCELED);
        result.source.io.cancellation = kind;
        return result;
    }
    static Result consume(State* state) noexcept {
        require(state->phase.state() == file_io::Phase::State::Joined);
        if (state->value.source.failure == Failure::none) {
            require(state->value.source.flow.dispatch<Flow::Event::Complete>());
            state->value.source.io.data.clear();
            state->value.source.lines.clear();
        }
        return std::exchange(state->value, {});
    }
};
// Preflight, authorization and publication execute synchronously on the real
// FF owner. Their closures contain only the pinned host route; every Store
// loan is scoped inside that call. Only owning Source/Result crosses work.
template <class Preflight, class Authorize, class Publish, class Sink>
void start(uv_loop_t* loop, Request request, Preflight preflight, Authorize authorization,
           Publish publication, Sink sink, file_cancellation::Control supplied,
           std::optional<logical::Receipt<Source>> joined) noexcept {
    using R = logical::Receipt<Result>;
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    try {
#endif
        auto control = supplied ? transfer::move(supplied) : file_cancellation::make();
        if (!control) {
            sink(R{logical::Code::allocation_failed});
            return;
        }
        if (auto code = preflight(&request); code != logical::Code::ok) {
            sink(R{code});
            return;
        }
        auto observed = [loop, control, authorization = transfer::move(authorization),
                         publication = transfer::move(publication),
                         sink](logical::Receipt<Source> input) noexcept {
            if (input.code != logical::Code::ok) {
                sink(R{input.code});
                return;
            }
            auto source = transfer::move(input).value;
            if (source.failure != Failure::none) {
                sink(R{logical::Code::ok, Result({{}, transfer::move(source)})});
                return;
            }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
            try {
#endif

                auto authority = authorization(&source);
                if (authority.code != logical::Code::ok) {
                    require(source.flow.dispatch<Flow::Event::Fail>());
                    sink(R{authority.code});
                    return;
                }
                require(source.flow.dispatch<Flow::Event::Authorize>());
                auto rendered = [publication, sink](R output) noexcept {
                    if (output.code != logical::Code::ok ||
                        output.value.source.failure != Failure::none) {
                        sink(transfer::move(output));
                        return;
                    }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
                    try {
#endif
                        const auto status = publication(&output.value);
                        const auto code = status.code == logical::Code::ok && !status.value
                                              ? logical::Code::indeterminate
                                              : status.code;
                        require(code == logical::Code::ok
                                    ? output.value.source.flow.dispatch<Flow::Event::Publish>()
                                    : output.value.source.flow.dispatch<Flow::Event::Fail>());
                        if (code == logical::Code::ok)
                            sink(transfer::move(output));
                        else
                            sink(R{code});
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
                    } catch (...) {
                        require(output.value.source.flow.dispatch<Flow::Event::Fail>());
                        sink(R{logical::Code::allocation_failed});
                    }
#endif
                };
                auto admitted = transfer::move(authority).value;
                file_backend::start<RenderOperation>(
                    loop, RenderRequest{transfer::move(admitted), transfer::move(source)},
                    file_backend::Receiver<RenderOperation, decltype(rendered)>{
                        transfer::move(rendered)},
                    control);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
            } catch (...) {
                require(source.flow.dispatch<Flow::Event::Fail>());
                sink(R{logical::Code::allocation_failed});
            }
#endif
        };
        if (joined) {
            auto code = joined->code;
            observed({code, Source(transfer::move(request), (*transfer::move(joined)).value)});
            return;
        }
        file_backend::start<SourceOperation>(
            loop, transfer::move(request),
            file_backend::Receiver<SourceOperation, decltype(observed)>{transfer::move(observed)},
            control);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    } catch (...) {
        sink(R{logical::Code::allocation_failed});
    }
#endif
}
template <class Preflight, class Authorize, class Publish, class Sink>
void start(uv_loop_t* loop, Request request, Preflight preflight, Authorize authorization,
           Publish publication, Sink sink) noexcept {
    return start(loop, transfer::move(request), transfer::move(preflight),
                 transfer::move(authorization), transfer::move(publication), transfer::move(sink),
                 {}, {});
}

template <class Preflight, class Authorize, class Publish, class Sink>
void start(uv_loop_t* loop, Request request, Preflight preflight, Authorize authorization,
           Publish publication, Sink sink, file_cancellation::Control supplied) noexcept {
    return start(loop, transfer::move(request), transfer::move(preflight),
                 transfer::move(authorization), transfer::move(publication), transfer::move(sink),
                 transfer::move(supplied), {});
}

inline logical::Code preflight(logical::Store const* store, Request const* request) noexcept {
    return store->file_session_live(request->session) ? logical::Code::ok : logical::Code::retired;
}
}
