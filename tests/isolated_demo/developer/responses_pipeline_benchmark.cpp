// Isolated ceiling experiment. Dedicated hot consumer, no libuv or network.
// Never run a waiting producer on the resident's model lane.
#include "responses_event_parser.hpp"
#include <utility/concurrent_queues.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <tuple>

namespace ir = pal::native_v1::ir;
namespace rw = pal::native_v1::model::shapes::responses_wire;
using Result = ir::Result<rw::Event>;
using Clock = std::chrono::steady_clock;

namespace {
enum class Op {
    nil,
    boolean,
    integer,
    positive,
    real,
    string,
    key,
    array,
    object,
    end_array,
    end_object
};
struct Token {
    Op op;
    union {
        std::int64_t i;
        std::uint64_t u;
        double f;
    };
    std::string text;
    bool deliver(rw::Sink& sink) {
        switch (op) {
        case Op::nil:
            return sink.null();
        case Op::boolean:
            return sink.boolean(u);
        case Op::integer:
            return sink.number_integer(i);
        case Op::positive:
            return sink.number_unsigned(u);
        case Op::real:
            return sink.number_float(f, text);
        case Op::string:
            return sink.string(text);
        case Op::key:
            return sink.key(text);
        case Op::array:
            return sink.start_array(u);
        case Op::object:
            return sink.start_object(u);
        case Op::end_array:
            return sink.end_array();
        case Op::end_object:
            return sink.end_object();
        }
        std::abort();
    }
};
struct Batch {
    std::vector<Token> tokens;
    bool last = false;
    ir::Status syntax;
    std::optional<Result> answer;
};
using Pin = std::unique_ptr<Batch>;
using Queue = flux_foundry::spsc_queue<Pin, 2>;
Pin take(Queue& queue) {
    flux_foundry::backoff_strategy<32, 8> pause;
    for (;; pause.yield()) {
        auto item = queue.try_pop();
        if (item.has_value())
            return std::move(item.get());
    }
}
struct Pipe final : ir::JsonTokenSink {
    Queue ready, returned;
    std::array<Pin, 2> free;
    size_t count = 2;
    const size_t limit;
    pthread_t worker{};
    explicit Pipe(size_t n) : limit(n) {
        for (auto& pin : free) {
            pin = std::make_unique<Batch>();
            pin->tokens.reserve(n);
        }
        if (pthread_create(
                &worker, nullptr,
                [](void* ctx) -> void* {
                    static_cast<Pipe*>(ctx)->consume();
                    return nullptr;
                },
                this)) {
            std::fputs("worker creation failed\n", stderr);
            std::exit(2);
        }
    }
    ~Pipe() {
        ready.wait_and_emplace(Pin{});
        if (pthread_join(worker, nullptr))
            std::abort();
    }
    void consume() {
        for (;;) {
            rw::Sink sink;
            ir::Status rejected;
            for (;;) {
                auto pin = take(ready);
                if (!pin)
                    return;
                // Drain queued work on a schema refusal. The earlier sink error
                // wins even when the scanner later encounters malformed syntax.
                if (!rejected)
                    for (auto& token : pin->tokens)
                        if (!token.deliver(sink)) {
                            rejected =
                                sink.error().value_or(rw::syntax("invalid canonical IR JSON"));
                            break;
                        }
                pin->tokens.clear();
                bool done = pin->last;
                if (done) {
                    if (rejected)
                        pin->answer.emplace(*rejected);
                    else if (pin->syntax)
                        pin->answer.emplace(*pin->syntax);
                    else
                        pin->answer.emplace(std::move(sink).finish());
                }
                returned.wait_and_emplace(std::move(pin));
                if (done)
                    break;
            }
        }
    }
    Token& add(Op op) {
        if (free[count - 1]->tokens.size() == limit) {
            ready.wait_and_emplace(std::move(free[--count]));
            if (!count)
                free[count++] = take(returned);
        }
        auto& item = free[count - 1]->tokens.emplace_back();
        item.op = op;
        return item;
    }
    bool null() override {
        add(Op::nil);
        return true;
    }
    bool boolean(bool x) override {
        add(Op::boolean).u = x;
        return true;
    }
    bool number_integer(number_integer_t x) override {
        add(Op::integer).i = x;
        return true;
    }
    bool number_unsigned(number_unsigned_t x) override {
        add(Op::positive).u = x;
        return true;
    }
    bool number_float(double x, std::string_view value) override {
        auto& t = add(Op::real);
        t.f = x;
        t.text = value;
        return true;
    }
    bool string(string_t x) override {
        add(Op::string).text = std::move(x);
        return true;
    }
    bool key(string_t x) override {
        add(Op::key).text = std::move(x);
        return true;
    }
    bool start_object(size_t n) override {
        add(Op::object).u = n;
        return true;
    }
    bool start_array(size_t n) override {
        add(Op::array).u = n;
        return true;
    }
    bool end_object() override {
        add(Op::end_object);
        return true;
    }
    bool end_array() override {
        add(Op::end_array);
        return true;
    }
    ir::Status error() const noexcept override {
        return {};
    }
    Result parse(std::string_view wire) {
        auto error = ir::scan_json(wire, writer(), ir::JsonScanMode::automatic);
        auto final = std::move(free[--count]);
        final->last = true;
        final->syntax = error;
        ready.wait_and_emplace(std::move(final));
        while (count < 2)
            free[count++] = take(returned);
        auto& last = *free.back();
        last.last = false;
        auto answer = std::move(*last.answer);
        last.answer.reset();
        return answer;
    }
};

auto fields(rw::Event const& e) {
    return std::tie(e.kind, e.name, e.sequence, e.item_id, e.output, e.content, e.summary,
                    e.annotation_index, e.delta, e.text, e.refusal, e.arguments, e.logprobs,
                    e.payload, e.evidence);
}
bool equal(Result const& a, Result const& b) {
    if (a.index() != b.index())
        return false;
    if (auto* x = std::get_if<ir::Error>(&a)) {
        auto& y = std::get<ir::Error>(b);
        return x->kind == y.kind && x->diagnostic == y.diagnostic;
    }
    return fields(std::get<rw::Event>(a)) == fields(std::get<rw::Event>(b));
}
using Samples = std::vector<std::pair<std::string, std::string>>;
Samples fixtures() {
    Samples cases;
    auto delta = [&](std::string name, std::string text) {
        cases.emplace_back(name, ir::Json{{"type", "response.output_text.delta"},
                                          {"sequence_number", 13},
                                          {"item_id", "msg_1234567890"},
                                          {"output_index", 0},
                                          {"content_index", 0},
                                          {"delta", std::move(text)},
                                          {"logprobs", ir::Json::array()}}
                                     .dump());
    };
    delta("delta", "你好");
    for (bool chinese : {false, true}) {
        std::string text;
        while (text.size() < 131072)
            text += chinese ? "中文测试" : "abcdefghijkl";
        delta(chinese ? "long_zh" : "long_en", text);
        // Similar wire sizes with radically different numbers of tokens.
        for (int items : {1, 32, 128, 1024}) {
            size_t width = items == 1 ? text.size() : items == 128 ? 1536 : 96;
            ir::Json output = ir::Json::array();
            for (int i = 0; i < items; ++i)
                output.push_back(
                    {{"type", "message"},
                     {"id", "msg_" + std::to_string(i)},
                     {"role", "assistant"},
                     {"status", "completed"},
                     {"content", ir::Json::array({{{"type", "output_text"},
                                                   {"text", text.substr(0, width)},
                                                   {"annotations", ir::Json::array()}}})}});
            cases.emplace_back(
                std::string(chinese ? "items_zh_" : "items_en_") + std::to_string(items),
                ir::Json{{"type", "response.completed"},
                         {"sequence_number", 88},
                         {"response",
                          {{"id", "resp_1"},
                           {"output", std::move(output)},
                           {"usage", {{"input_tokens", 1000}, {"output_tokens", 50}}}}}}
                    .dump());
        }
    }
    return cases;
}
bool verify(Samples const& cases) {
    for (size_t size : {1, 16, 64, 256}) {
        Pipe pipe(size);
        auto check = [&](std::string_view wire) {
            auto expected = rw::parse(wire);
            return equal(expected, pipe.parse(wire)) &&
                   equal(expected, rw::parse(wire, ir::JsonScanMode::scalar));
        };
        for (auto& [name, wire] : cases) {
            if (rw::parse(wire).index() != 0 || !check(wire) ||
                !check(std::string_view(wire).substr(0, wire.size() - 1)))
                return false;
        }
        for (
            auto wire :
            {"", "{", "[]", R"({"type":"no.such.event"})",
             R"({"type":"keepalive","type":"keepalive","bad":})",
             R"({"response":{"values":[null,true,false,-15,18446744073709551615,0.125,1e2,"\u4e2d\n"]}})",
             R"({"type":"response.completed","response":{"x":1,"x":2}})", "\"\xff\""})
            if (!check(wire))
                return false;
        if (!check(cases.front().second))
            return false;
    }
    return true;
}
void measure(int run, std::string const& name, std::string const& wire, int batch) {
    std::unique_ptr<Pipe> pipe;
    if (batch > 0)
        pipe = std::make_unique<Pipe>(batch);
    auto invoke = [&] {
        auto r = pipe ? pipe->parse(wire)
                      : rw::parse(wire, batch < 0 ? ir::JsonScanMode::scalar
                                                  : ir::JsonScanMode::automatic);
        if (r.index() != 0)
            std::abort();
    };
    for (int i = 0; i < 8; ++i)
        invoke();
    size_t n = std::clamp<size_t>(8000000 / wire.size(), 50, 25000);
    std::vector<double> times;
    times.reserve(n);
    auto cpu = std::clock();
    for (size_t i = 0; i < n; ++i) {
        auto start = Clock::now();
        invoke();
        times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
    double cost = 1e6 * (std::clock() - cpu) / CLOCKS_PER_SEC / n;
    std::sort(times.begin(), times.end());
    std::printf("%d,%s,%zu,%d,%zu,%.3f,%.3f,%.3f\n", run, name.c_str(), wire.size(), batch, n,
                times[n / 2], times[n * 95 / 100], cost);
    std::fflush(stdout);
}
}
int main(int argc, char** argv) {
    auto cases = fixtures();
    if (!verify(cases)) {
        std::fputs("pipeline differential failed\n", stderr);
        return 1;
    }
    if (argc == 1)
        return 0;
    bool direct = std::string_view(argv[1]) == "--direct";
    if (argc != 2 || (!direct && std::string_view(argv[1]) != "--benchmark"))
        return 2;
    std::puts("run,case,bytes,batch,iterations,p50_us,p95_us,cpu_us");
    // -1 is direct scalar, 0 is direct automatic, positive values are tokens per buffer.
    std::array<int, 5> sizes{-1, 0, 16, 64, 256};
    for (int run = 1; run <= 5; ++run) {
        for (auto& [name, wire] : cases)
            for (auto batch : sizes)
                if (!direct || batch <= 0)
                    measure(run, name, wire, batch);
        std::rotate(sizes.begin(), sizes.begin() + 1, sizes.end());
    }
}
