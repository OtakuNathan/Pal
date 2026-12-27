// Private benchmark only. The event loop and Batch outlive every borrowed
// callback. All slot updates and store operations run on the loop owner.
#include "file_read_service.hpp"
#include "read_window.hpp"
#include <coroutine>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <random>
namespace ex = pal::native_v1::execution;
namespace rd = ex::file_read;
namespace fb = ex::file_backend;
namespace lo = ex::logical;
using Code = lo::Code;
namespace rw = ex::read_window;
template <class T> using Reply = lo::Receipt<T>;
void check(bool ok, int line) {
    if (!ok) {
        fprintf(stderr, "check failed at %d\n", line);
        std::exit(2);
    }
}
#define CHECK(x) check((x), __LINE__)
struct Task {
    struct promise_type {
        Task get_return_object() {
            return {};
        }
        std::suspend_never initial_suspend() noexcept {
            return {};
        }
        std::suspend_never final_suspend() noexcept {
            return {};
        }
        void unhandled_exception() noexcept {
            std::abort();
        }
        void return_void() noexcept {}
    };
};
struct Delayed : rd::SourceOperation {
    static void perform(State* s) noexcept {
        uv_sleep(2);
        rd::SourceOperation::perform(s);
    }
};
enum class Mode { Serial, Split };
struct Batch {
    uv_loop_t* loop;
    std::array<std::string, 8> paths;
    ex::OwnerCell<lo::Store> store{};
    std::array<rd::Source, 8> sources{};
    std::array<rd::Result, 8> outputs{};
    std::array<bool, 8> received{};
    std::optional<rw::Window> gate{};
    bool done = false;
    unsigned size{}, window{};
    Mode mode{};
    bool delay{}, mix{};
    rd::Request request(unsigned i) const {
        return {{1}, {paths[i]}, paths[i], "scope", "1", {}, {}, {{"1", "2000"}}, false, true};
    }
    auto authorize(const rd::Source& s) {
        return store.read([&](const lo::Store& v) { return rd::authorize(&v, &s); });
    }
    auto preflight(const rd::Request& q) {
        return store.read([&](const lo::Store& v) { return rd::preflight(&v, &q); });
    }
    auto publish(const rd::Result& r) {
        return store.write([&](lo::Store& v) { return rd::publish(&v, &r); });
    }
    void receive(unsigned i, Reply<rd::Result> r) {
        CHECK(!received[i]);
        received[i] = true;
        CHECK(r.code == Code::ok && r.value.source.failure == rd::Failure::none);
        outputs[i] = std::move(r.value);
    }
    struct Group {
        Batch* owner;
        unsigned first, n;
        bool render;
        std::coroutine_handle<> next{};
        unsigned remaining{};
        bool await_ready() const noexcept {
            return false;
        }
        void finish() {
            if (!--remaining)
                next.resume();
        }
        bool await_suspend(std::coroutine_handle<> h) noexcept {
            next = h;
            // Hold one submission credit until even inline refusals have returned.
            remaining = n + 1;
            for (unsigned i = first; i < first + n; ++i) {
                auto& b = *owner;
                if (render) {
                    auto& src = b.sources[i];
                    auto a = b.authorize(src);
                    CHECK(a.code == Code::ok && src.flow.dispatch<rd::Flow::Event::Authorize>());
                    auto sink = [this, i](Reply<rd::Result> r) {
                        CHECK(r.code == Code::ok && r.value.source.failure == rd::Failure::none);
                        auto status = owner->publish(r.value);
                        CHECK(status.code == Code::ok && status.value &&
                              r.value.source.flow.dispatch<rd::Flow::Event::Publish>());
                        owner->receive(i, std::move(r));
                        finish();
                    };
                    using Op = rd::RenderOperation;
                    fb::start<Op>(b.loop, {std::move(a.value), std::move(src)},
                                  fb::Receiver<Op, decltype(sink)>{sink});
                } else if (b.mode == Mode::Split) {
                    auto q = b.request(i);
                    CHECK(b.preflight(q) == Code::ok);
                    auto sink = [this, i](Reply<rd::Source> r) {
                        CHECK(r.code == Code::ok && r.value.failure == rd::Failure::none);
                        owner->sources[i] = std::move(r.value);
                        const auto outcome = owner->gate->receive(i - first, rw::Outcome::success);
                        CHECK(outcome == rw::Receipt::stored || outcome == rw::Receipt::joined);
                        finish();
                    };
                    if (b.delay)
                        fb::start<Delayed>(b.loop, std::move(q),
                                           fb::Receiver<Delayed, decltype(sink)>{sink});
                    else
                        fb::start<rd::SourceOperation>(
                            b.loop, std::move(q),
                            fb::Receiver<rd::SourceOperation, decltype(sink)>{sink});
                } else {
                    rd::start(
                        b.loop, b.request(i),
                        [this](auto const* q) { return owner->preflight(*q); },
                        [this](auto const* s) { return owner->authorize(*s); },
                        [this](auto const* r) { return owner->publish(*r); },
                        [this, i](Reply<rd::Result> r) {
                            owner->receive(i, std::move(r));
                            finish();
                        });
                }
            }
            return --remaining != 0;
        }
        void await_resume() const noexcept {}
    };
    Task run() {
        for (unsigned i = 0; i < size;) {
            if (mix && i == 4) {
                for (unsigned k = 0; k < 4; k++)
                    CHECK(received[k]);
                std::ofstream file(paths[4], std::ios::binary | std::ios::trunc);
                file << "changed\n";
                file.close();
                CHECK(file.good());
            }
            auto n = std::min(window, size - i);
            std::array<rw::Candidate, 8> jobs;
            jobs.fill({ex::EffectKind::local_read, rw::Isolation::detached});
            if (mix && i < 4 && i + n > 4)
                jobs[4 - i] = {ex::EffectKind::local_write, rw::Isolation::exclusive};
            auto plan = rw::Window::plan(std::span(jobs).first(n));
            CHECK(plan.has_value());
            n = plan->size();
            if (mix && i < 4)
                CHECK(i + n <= 4);
            if (mode == Mode::Split)
                gate.emplace(*plan);
            co_await Group{this, i, n, false};
            if (mode == Mode::Split) {
                for (unsigned j = i; j < i + n; ++j) {
                    auto claim = gate->claim();
                    CHECK(claim && claim->index == j - i && claim->outcome == rw::Outcome::success);
                    co_await Group{this, j, 1, true};
                    CHECK(gate->settle(j - i, rw::Delivery::committed) ==
                          rw::Settlement::success_committed);
                }
                CHECK(gate->settled());
            }
            i += n;
        }
        done = true;
    }
};
int main(int argc, char** argv) {
    const bool smoke = argc == 2 && std::string_view(argv[1]) == "--smoke";
    CHECK(smoke || argc == 1);
    std::error_code ec;
    auto pattern = (std::filesystem::temp_directory_path(ec) / "pal-window-XXXXXX").string();
    CHECK(!ec);
    uv_fs_t dir{};
    CHECK(uv_fs_mkdtemp(nullptr, &dir, pattern.c_str(), nullptr) == 0);
    std::filesystem::path root(dir.path);
    uv_fs_req_cleanup(&dir);
    puts("bytes,reads,window,samples,median_us,p95_us");
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    std::mt19937 rng(42);
    for (auto bytes : {128, 4096, 65536, 1048576, -1, -2}) {
        if (smoke && bytes != 4096 && bytes != -2)
            continue;
        auto delayed = bytes == -1, mix = bytes == -2;
        unsigned len = bytes > 0 ? bytes : (mix ? 65536 : 128);
        std::array<std::string, 8> paths;
        std::array<std::string, 8> expected;
        std::array<std::array<char, 64>, 8> digest{};
        for (unsigned i = 0; i < 8; i++) {
            paths[i] = (root / std::to_string(i)).string();
            std::string s(len, char('a' + i));
            for (unsigned j = 63; j < len; j += 64)
                s[j] = '\n';
            std::ofstream f(paths[i]);
            f << s;
            f.close();
            CHECK(f.good());
        }
        for (unsigned count : {2u, 4u, 8u}) {
            if (mix && count != 8)
                continue;
            if (smoke && count != 8)
                continue;
            unsigned repeats = smoke            ? 1
                               : delayed        ? 35
                               : len >= 1048576 ? 25
                               : len >= 65536   ? 61
                                                : 151;
            std::vector<unsigned> widths{1, 2};
            if (count >= 4)
                widths.push_back(4);
            if (count >= 8)
                widths.push_back(8);
            // Widths 1, 2 and 4 land exactly on the write. Include a partial
            // window as well as one whose initial plan would straddle the write.
            if (mix)
                widths.push_back(3);
            std::array<std::vector<double>, 9> times;
            auto sample = [&](Mode mode, unsigned width, bool record) {
                if (mix) {
                    std::ofstream f(paths[4]);
                    f << "unchanged\n";
                    f.close();
                    CHECK(f.good());
                }
                Batch b{&loop, paths};
                b.window = width;
                b.size = count;
                b.mode = mode;
                b.mix = mix;
                b.delay = delayed;

                CHECK(b.store.write([](lo::Store& s) { return s.begin({"scope", "input", 5}); })
                          .code == Code::ok);
                // Deferred reads must invalidate obsolete entries without racing on
                // the shared Store revision. Exercise both clean and dirty scopes.
                if (smoke && !mix) {
                    for (unsigned i = 0; i < count; ++i) {
                        auto seed = b.store.write([&](lo::Store& store) {
                            return store.publish_read(store.revision(),
                                                      {"scope", paths[i], std::string(64, '0')}, 64,
                                                      false, true);
                        });
                        CHECK(seed.code == Code::ok && seed.value);
                    }
                }
                auto t = uv_hrtime();
                b.run();
                CHECK(uv_run(&loop, UV_RUN_DEFAULT) == 0);
                auto elapsed = uv_hrtime() - t;
                CHECK(b.done);
                for (unsigned i = 0; i < count; i++) {
                    CHECK(b.received[i]);
                    auto& r = b.outputs[i];
                    CHECK(r.source.request.file_key == paths[i]);
                    std::string_view text(r.text.bytes.get(), r.text.size);
                    if (expected[i].empty()) {
                        expected[i] = text;
                        digest[i] = r.source.digest;
                    }
                    CHECK(!text.empty() && expected[i] == text && digest[i] == r.source.digest);
                    if (mix && i == 4)
                        CHECK(text == "     1\tchanged");
                    auto snapshot = b.store.read([&](lo::Store const& s) {
                        return s.file_snapshot({"scope", paths[i], ""});
                    });
                    CHECK(snapshot.code == Code::ok && !snapshot.value);
                }
                if (record)
                    times[width].push_back(elapsed / 1000.);
            };
            for (unsigned j = 0; j < repeats + 5; j++) {
                if (j)
                    std::shuffle(widths.begin(), widths.end(), rng);
                for (auto w : widths) {
                    sample(w == 1 && !delayed ? Mode::Serial : Mode::Split, w, j >= 5);
                }
            }
            for (auto w : {1, 2, 3, 4, 8}) {
                auto& v = times[w];
                if (v.empty())
                    continue;
                std::sort(v.begin(), v.end());
                printf("%d,%u,%d,%zu,%.2f,%.2f\n", bytes, count, w, v.size(), v[v.size() / 2],
                       v[(v.size() * 95 + 99) / 100 - 1]);
                fflush(stdout);
            }
        }
    }
    CHECK(uv_loop_close(&loop) == 0);
    std::filesystem::remove_all(root, ec);
    CHECK(!ec);
}
