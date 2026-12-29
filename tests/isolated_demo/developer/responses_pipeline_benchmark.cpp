// Isolated ceiling experiment. Dedicated hot consumer, no libuv or network.
// Never run a waiting producer on the resident's model lane.
#include "responses_event_parser.hpp"
#include <utility/concurrent_queues.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include "abi/pipeline/pipeline_thread.hpp"
#include <iostream>
#include <iomanip>
namespace transfer = pal::native_v1::transfer;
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
    std::variant<std::uint64_t, std::int64_t, double> number;
    std::string text;
    bool deliver(rw::Sink* sink) {
        switch (op) {
        case Op::nil:
            return sink->null();
        case Op::boolean:
            return sink->boolean(std::get<std::uint64_t>(number));
        case Op::integer:
            return sink->number_integer(std::get<std::int64_t>(number));
        case Op::positive:
            return sink->number_unsigned(std::get<std::uint64_t>(number));
        case Op::real:
            return sink->number_float(std::get<double>(number), text);
        case Op::string:
            return sink->string(text);
        case Op::key:
            return sink->key(text);
        case Op::array:
            return sink->start_array(std::get<std::uint64_t>(number));
        case Op::object:
            return sink->start_object(std::get<std::uint64_t>(number));
        case Op::end_array:
            return sink->end_array();
        case Op::end_object:
            return sink->end_object();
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
Pin take(Queue* queue) {
    flux_foundry::backoff_strategy<32, 8> pause;
    for (;; pause.yield()) {
        auto item = queue->try_pop();
        if (item.has_value())
            return std::exchange(item.get(), {});
    }
}
struct Consumer final {
    Queue ready, returned;
    pthread_t worker{};
    Consumer() {
        if (pipeline_test::start(&worker, this)) {
            std::fputs("worker creation failed\n", stderr);
            std::exit(2);
        }
    }
    Consumer(Consumer const&) = delete;
    ~Consumer() {
        ready.wait_and_emplace(Pin{});
        if (pthread_join(worker, nullptr))
            std::abort();
    }
    void consume() {
        for (;;) {
            rw::Sink sink;
            ir::Status rejected;
            for (;;) {
                auto pin = take(&ready);
                if (!pin)
                    return;
                // Drain queued work on a schema refusal. The earlier sink error
                // wins even when the scanner later encounters malformed syntax.
                if (!rejected)
                    for (auto token = pin->tokens.begin(); token != pin->tokens.end(); ++token)
                        if (!token->deliver(&sink)) {
                            rejected.emplace(
                                sink.error().value_or(rw::syntax("invalid canonical IR JSON")));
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
                        pin->answer.emplace(transfer::move(sink).finish());
                    returned.wait_and_emplace(transfer::move(pin));
                    break;
                }
                returned.wait_and_emplace(transfer::move(pin));
            }
        }
    }
};
struct Pipe final {
    Consumer* worker;
    std::array<Pin, 2> free{std::make_unique<Batch>(), std::make_unique<Batch>()};
    size_t count = 2;
    const size_t limit;
    explicit Pipe(Consumer* consumer, size_t n) : worker(consumer), limit(n) {
        for (auto pin = free.begin(); pin != free.end(); ++pin)
            (*pin)->tokens.reserve(n);
    }
    void refill() {
        if (std::exchange(free[count++], take(&worker->returned)))
            std::abort();
    }
    Token* add(Op op) {
        if (free[count - 1]->tokens.size() == limit) {
            worker->ready.wait_and_emplace(std::exchange(free[--count], {}));
            if (!count)
                refill();
        }
        auto* item = &free[count - 1]->tokens.emplace_back();
        item->op = op;
        return item;
    }
    bool null() {
        add(Op::nil);
        return true;
    }
    bool boolean(bool x) {
        add(Op::boolean)->number.emplace<std::uint64_t>(x);
        return true;
    }
    bool number_integer(std::int64_t x) {
        add(Op::integer)->number.emplace<std::int64_t>(x);
        return true;
    }
    bool number_unsigned(std::uint64_t x) {
        add(Op::positive)->number.emplace<std::uint64_t>(x);
        return true;
    }
    bool number_float(double x, std::string_view value) {
        auto* t = add(Op::real);
        t->number.emplace<double>(x);
        t->text.assign(value);
        return true;
    }
    bool string(std::string x) {
        add(Op::string)->text.assign(transfer::move(x));
        return true;
    }
    bool key(std::string x) {
        add(Op::key)->text.assign(transfer::move(x));
        return true;
    }
    bool start_object(size_t n) {
        add(Op::object)->number.emplace<std::uint64_t>(n);
        return true;
    }
    bool start_array(size_t n) {
        add(Op::array)->number.emplace<std::uint64_t>(n);
        return true;
    }
    bool end_object() {
        add(Op::end_object);
        return true;
    }
    bool end_array() {
        add(Op::end_array);
        return true;
    }
    ir::Status error() const noexcept {
        return {};
    }
    Result parse(std::string_view wire) {
        auto error =
            ir::scan_json(wire, lease::access::make_rw(*this), ir::JsonScanMode::automatic);
        auto final = std::exchange(free[--count], {});
        final->last = true;
        if (error)
            final->syntax.emplace(*error);
        else
            final->syntax.reset();
        worker->ready.wait_and_emplace(transfer::move(final));
        while (count < 2)
            refill();
        auto last = free.back().get();
        last->last = false;
        auto answer = std::exchange(last->answer, {});
        return transfer::move(answer).value();
    }
};

auto fields(rw::Event const* e) {
    return std::tie(e->kind, e->name, e->sequence, e->item_id, e->output, e->content, e->summary,
                    e->annotation_index, e->delta, e->text, e->refusal, e->arguments, e->logprobs,
                    e->payload, e->evidence);
}
bool equal(Result const* a, Result b) {
    if (a->index() != b.index())
        return false;
    if (auto* x = std::get_if<ir::Error>(a)) {
        auto y = std::get<ir::Error>(b);
        return x->kind == y.kind && x->diagnostic == y.diagnostic;
    }
    return fields(std::get_if<rw::Event>(a)) == fields(std::get_if<rw::Event>(&b));
}
using Samples = std::vector<std::pair<std::string, std::string>>;
Samples fixtures() {
    Samples cases;
    auto delta = [out = &cases](std::string name, std::string text) {
        out->emplace_back(name, ir::Json{{"type", "response.output_text.delta"},
                                         {"sequence_number", 13},
                                         {"item_id", "msg_1234567890"},
                                         {"output_index", 0},
                                         {"content_index", 0},
                                         {"delta", transfer::move(text)},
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
                           {"output", transfer::move(output)},
                           {"usage", {{"input_tokens", 1000}, {"output_tokens", 50}}}}}}
                    .dump());
        }
    }
    return cases;
}
bool verify(std::span<Samples::value_type const> cases) {
    for (size_t size : {1u, 16u, 64u, 256u}) {
        Consumer worker;
        Pipe pipe(&worker, size);
        auto check = [consumer = &pipe](std::string_view wire) {
            auto expected = rw::parse(wire);
            return equal(&expected, consumer->parse(wire)) &&
                   equal(&expected, rw::parse(wire, ir::JsonScanMode::scalar));
        };
        for (auto sample = cases.begin(); sample != cases.end(); ++sample) {
            std::string_view wire = sample->second;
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
void measure(int run, std::string_view name, std::string_view wire, int batch) {
    std::optional<Consumer> worker;
    std::optional<Pipe> pipe;
    if (batch > 0)
        pipe.emplace(&worker.emplace(), static_cast<size_t>(batch));
    auto invoke = [wire, batch, pipe = pipe ? &*pipe : nullptr] {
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
    double cost =
        1e6 * static_cast<double>(std::clock() - cpu) / CLOCKS_PER_SEC / static_cast<double>(n);
    std::sort(times.begin(), times.end());
    std::cout << run << ',' << name << ',' << wire.size() << ',' << batch << ',' << n << ','
              << std::fixed << std::setprecision(3) << times[n / 2] << ',' << times[n * 95 / 100]
              << ',' << cost << '\n';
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
        for (auto sample = cases.begin(); sample != cases.end(); ++sample)
            for (auto batch : sizes)
                if (!direct || batch <= 0)
                    measure(run, sample->first, sample->second, batch);
        std::rotate(sizes.begin(), sizes.begin() + 1, sizes.end());
    }
}
