#pragma once
#include "file_io.hpp"
#include "file_backend_awaitable.hpp"
namespace pal::native_v1::execution::file_io {
struct Operation {
    using State = file_io::State;
    using Request = file_io::Request;
    using Result = file_io::Result;
    static std::unique_ptr<State> prepare(Request request) noexcept {
        return std::unique_ptr<State>(new (std::nothrow) State(std::move(request)));
    }
    static void queue(State& state) noexcept {
        require(state.phase.dispatch<Phase::Event::Queue>());
    }
    static void perform(State& state) {
        state.result.work_started = true;
        file_io::perform(state);
    }
    static void allocation_failed(State& state) noexcept {
        fail(state, Stage::allocation, UV_ENOMEM);
        if (state.phase.state() == Phase::State::Working)
            require(state.phase.dispatch<Phase::Event::Finish>());
    }
    static void joined(State& state, int status) noexcept {
        if (state.phase.state() == Phase::State::Queued) {
            fail(state, Stage::backend, status ? status : UV_ECANCELED);
            require(state.phase.dispatch<Phase::Event::Refuse>());
        } else if (status)
            fail(state, Stage::backend, status);
        require(state.phase.state() == Phase::State::Ready);
        require(state.phase.dispatch<Phase::Event::Join>());
    }
    static void refused(State& state, int code) noexcept {
        fail(state, Stage::submission, code);
        require(state.phase.dispatch<Phase::Event::Refuse>());
        require(state.phase.dispatch<Phase::Event::Join>());
    }
    static void cancelled(State& state, file_cancellation::Kind kind) noexcept {
        state.result.cancellation = kind;
        state.result.data = {};
    }
    static Result cancelled_result(file_cancellation::Kind kind) noexcept {
        Result result;
        result.stage = Stage::cancelled;
        result.error = UV_ECANCELED;
        result.cancellation = kind;
        return result;
    }
    static Result consume(State& state) noexcept {
        require(state.phase.state() == Phase::State::Joined);
        return std::move(state.result);
    }
};
}
