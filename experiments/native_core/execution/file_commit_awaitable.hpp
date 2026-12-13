#pragma once
#include "file_commit.hpp"
#include "file_backend_awaitable.hpp"
namespace pal::native_v1::execution::file_commit {
struct Operation {
    using State = file_commit::State;
    using Request = file_commit::Request;
    using Result = file_commit::Result;
    static std::unique_ptr<State> prepare(Request request) {
        return std::make_unique<State>(std::move(request));
    }
    static void queue(State& state) noexcept {
        require(state.phase.dispatch<Phase::Event::Queue>());
    }
    static void perform(State& state) {
        file_commit::perform(state);
    }
    static void allocation_failed(State& state) noexcept {
        error(state, Stage::allocation, UV_ENOMEM);
        if (state.phase.state() != Phase::State::Ready)
            require(state.phase.dispatch<Phase::Event::Fail>());
    }
    static void joined(State& state, int status) noexcept {
        if (state.phase.state() == Phase::State::Queued) {
            error(state, Stage::backend, status ? status : UV_ECANCELED);
            require(state.phase.dispatch<Phase::Event::Fail>());
        } else if (status)
            error(state, Stage::backend, status);
        require(state.phase.state() == Phase::State::Ready);
        require(state.phase.dispatch<Phase::Event::Join>());
    }
    static void refused(State& state, int code) noexcept {
        error(state, Stage::submission, code);
        require(state.phase.dispatch<Phase::Event::Fail>());
        require(state.phase.dispatch<Phase::Event::Join>());
    }
    static void cancelled(State& state, file_cancellation::Kind kind) noexcept {
        state.result.cancellation = kind;
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        Result result;
        result.stage = Stage::cancelled;
        result.uv_error = UV_ECANCELED;
        result.cancellation = kind;
        return result;
    }
    static Result consume(State& state) noexcept {
        require(state.phase.state() == Phase::State::Joined);
        return state.result;
    }
};
template <class Receiver> void start(uv_loop_t* loop, Request request, Receiver receiver) noexcept {
    file_backend::start<Operation>(loop, std::move(request), std::move(receiver));
}
template <class Sink> using Receiver = file_backend::Receiver<Operation, Sink>;
}
