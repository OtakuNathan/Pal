#pragma once
#include "file_text.hpp"
#include "file_backend_awaitable.hpp"
namespace pal::native_v1::execution::file_text {
struct State {
    file_io::Phase phase;
    Request request;
    Result result;
    explicit State(Request value) noexcept : request(std::move(value)) {}
};
// Pure CPU work shares the generated physical-job relation used by file I/O.
// No file effects or authority grants are performed by the text planner.
struct Operation {
    using State = file_text::State;
    using Request = file_text::Request;
    using Result = file_text::Result;
    static std::unique_ptr<State> prepare(Request value) noexcept {
        return std::unique_ptr<State>(new (std::nothrow) State(std::move(value)));
    }
    static void queue(State& state) noexcept {
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Queue>());
    }
    static void failure(State& state, file_io::Stage stage, int code) noexcept {
        state.result = {};
        state.result.stage = stage;
        state.result.error = code;
    }
    static void perform(State& state) noexcept {
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Start>());
        if (!compute(state.request, state.result))
            failure(state, file_io::Stage::allocation, UV_ENOMEM);
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void allocation_failed(State& state) noexcept {
        failure(state, file_io::Stage::allocation, UV_ENOMEM);
        if (state.phase.state() == file_io::Phase::State::Working)
            file_commit::require(state.phase.dispatch<file_io::Phase::Event::Finish>());
    }
    static void joined(State& state, int status) noexcept {
        if (state.phase.state() == file_io::Phase::State::Queued) {
            failure(state, file_io::Stage::backend, status ? status : UV_ECANCELED);
            file_commit::require(state.phase.dispatch<file_io::Phase::Event::Refuse>());
        } else if (status)
            failure(state, file_io::Stage::backend, status);
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void refused(State& state, int code) noexcept {
        failure(state, file_io::Stage::submission, code);
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Refuse>());
        file_commit::require(state.phase.dispatch<file_io::Phase::Event::Join>());
    }
    static void cancelled(State& state, file_cancellation::Kind kind) noexcept {
        const auto stage = state.result.stage;
        const auto error = state.result.error;
        state.result = {};
        state.result.stage = stage;
        state.result.error = error;
        state.result.cancellation = kind;
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        Result result;
        result.stage = file_io::Stage::cancelled;
        result.error = UV_ECANCELED;
        result.cancellation = kind;
        return result;
    }
    static Result consume(State& state) noexcept {
        file_commit::require(state.phase.state() == file_io::Phase::State::Joined);
        return std::move(state.result);
    }
};
}
