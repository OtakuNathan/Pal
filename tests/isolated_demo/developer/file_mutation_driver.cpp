#include "file_helper_intents.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
namespace mutation = pal::native_v1::execution::file_mutation;
namespace logical = pal::native_v1::execution::logical;
namespace text = pal::native_v1::execution::file_text;
using pal::native_v1::execution::OwnerCell;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "mutation %d: %s\n", __LINE__, #x);                               \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
int main() {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    uv_fs_t temporary{};
    auto pattern = (std::filesystem::temp_directory_path() / "pal-mutation-XXXXXX").string();
    CHECK(uv_fs_mkdtemp(nullptr, &temporary, pattern.c_str(), nullptr) == 0);
    const std::filesystem::path root(temporary.path);
    uv_fs_req_cleanup(&temporary);
    const auto path = (root / "source").string();
    OwnerCell<logical::Store> owner;
    CHECK(owner.write([](logical::Store& s) { return s.begin({"scope", "input", 5}); }).code ==
          logical::Code::ok);
    auto request = [&](std::string after, bool edit = false) {
        return mutation::Request{{1},
                                 {{"scope", path, std::string(64, '0')}, {}},
                                 {{path}, 0},
                                 {edit ? 1u : 0u, path, {}, {std::move(after)}},
                                 {{path}, {(root / "locks").string()}, 2, {}, {}, false}};
    };
    auto run = [&](mutation::Request q, int race = 0, bool cancelled = false) {
        auto control = pal::native_v1::execution::file_cancellation::make();
        CHECK(control);
        if (cancelled)
            control->cancel();
        logical::Receipt<mutation::Result> output{logical::Code::missing};
        bool done = false;
        // Fixture owners live until uv_run joins every owning job. Each callback
        // takes a scoped Lease loan; no loan escapes the callback.
        mutation::start(
            &loop, std::move(q),
            [&](mutation::Context* v) {
                return owner.read(
                    [&](logical::Store const& s) { return mutation::authorize(&s, v); });
            },
            [&](mutation::Context* v) {
                if (race == 1)
                    CHECK(owner
                              .write([](logical::Store& s) {
                                  return s.begin({"scope", "changed", 5});
                              })
                              .code == logical::Code::ok);
                return owner.read([&](logical::Store const& s) { return mutation::admit(&s, v); });
            },
            [&](mutation::Context* v) {
                if (race == 2)
                    return logical::Status{logical::Code::allocation_failed};
                return owner.write([&](logical::Store& s) { return mutation::publish(&s, v); });
            },
            [&](logical::Receipt<mutation::Result> result) noexcept {
                output = std::move(result);
                done = true;
            },
            control);
        uv_run(&loop, UV_RUN_DEFAULT);
        CHECK(done && output.code == logical::Code::ok);
        return std::move(output.value);
    };
    auto result = run(request("a\nb\n"));
    CHECK(result.context && result.context->failure == mutation::Failure::none &&
          result.context->created && result.context->effect.applied);
    CHECK(text::view(&result.context->plan.content) == "a\nb\n");
    CHECK(result.context->flow.state() == mutation::Flow::State::Published);
    auto digest = std::string(result.context->plan.after_digest.data(), 64);
    CHECK(
        owner
            .read([&](logical::Store const& s) { return s.file_snapshot({"scope", path, digest}); })
            .value);
    // A snapshot alone grants no overwrite permission; only actual delivery ACK.
    result = run(request("unauthorized"));
    CHECK(result.context->failure == mutation::Failure::not_read &&
          !result.context->effect.work_started);
    auto acknowledge = [&](std::string const& bytes, bool full = true) {
        auto digest = text::digest(bytes);
        text::Lines lines;
        CHECK(lines.build(bytes));
        logical::Delivery delivery{"read",
                                   path,
                                   std::string(digest.data(), 64),
                                   static_cast<logical::Line>(lines.values.size),
                                   {},
                                   bytes.empty(),
                                   full};
        if (!bytes.empty())
            delivery.spans.push_back(
                {1, full ? static_cast<logical::Line>(lines.values.size) : 1, 0, 1, 1});
        CHECK(owner.write([&](logical::Store& s) { return s.record({"scope", delivery}); }).code ==
              logical::Code::ok);
    };
    acknowledge("a\nb\n");
    result = run(request("revision must refuse"), 1);
    CHECK(result.context->failure == mutation::Failure::owner &&
          result.context->owner_code == logical::Code::stale &&
          !result.context->effect.work_started);
    acknowledge("a\nb\n");
    auto edit = request("", true);
    edit.text.edits = {{{"b"}, {"new"}, false, true}};
    result = run(std::move(edit));
    CHECK(result.context->failure == mutation::Failure::none && result.context->effect.applied &&
          text::view(&result.context->plan.content) == "a\nnew\n");
    acknowledge("a\nnew\n");
    result = run(request("retained on publication failure"), 2);
    CHECK(result.context->failure == mutation::Failure::owner &&
          result.context->owner_code == logical::Code::allocation_failed);
    CHECK(result.context->effect.applied && result.context->effect.directory_synced &&
          result.context->effect.work_started);
    std::ifstream current(path);
    std::string content((std::istreambuf_iterator<char>(current)), {});
    CHECK(content == "retained on publication failure");
    result = run(request("cancelled"), 0, true);
    CHECK(!result.context &&
          result.cancellation != pal::native_v1::execution::file_cancellation::Kind::none);
    OwnerCell<mutation::Intents> intents;
    auto helper_request = [&](std::string name) {
        auto q = request("helper payload\n");
        auto path = (root / std::move(name)).string();
        q.authority.file.file = path;
        q.observation.path.value = path;
        q.text.path = path;
        q.commit.path.value = path;
        return q;
    };
    auto prepare_helper = [&](mutation::Request q, auto control) {
        logical::Receipt<mutation::Prepared> prepared{logical::Code::missing};
        mutation::prepare(
            &loop, std::move(q),
            [&](mutation::Context* v) {
                return owner.read(
                    [&](logical::Store const& store) { return mutation::authorize(&store, v); });
            },
            [&](mutation::Context* v) {
                return owner.read(
                    [&](logical::Store const& store) { return mutation::admit(&store, v); });
            },
            [&](logical::Receipt<mutation::Result> input) noexcept {
                CHECK(input.code == logical::Code::ok);
                prepared = intents.write([&](mutation::Intents& pool) {
                    return pool.hold(std::move(input.value), control);
                });
            },
            control);
        uv_run(&loop, UV_RUN_DEFAULT);
        return prepared;
    };
    auto claim = [&](std::uint64_t token, auto control) {
        return intents.write([&](mutation::Intents& pool) {
            return pool.claim(token, &control, [&](mutation::Context* v) {
                return owner.read(
                    [&](logical::Store const& store) { return mutation::admit(&store, v); });
            });
        });
    };
    auto finish_helper = [&](std::uint64_t token, auto control, std::uint64_t kind = 0,
                             bool synced = false) {
        return intents.write(
            [&](mutation::Intents& pool) { return pool.finish({token, kind, synced}, &control); });
    };
    auto control = pal::native_v1::execution::file_cancellation::make();
    CHECK(control);
    auto other = pal::native_v1::execution::file_cancellation::make();
    CHECK(other);
    auto prepared = prepare_helper(helper_request("helper"), control);
    CHECK(prepared.code == logical::Code::ok && prepared.value.intent && !prepared.value.expected);
    CHECK(text::view(&prepared.value.plan.content) == "helper payload\n" &&
          !std::filesystem::exists(root / "helper"));
    auto token = prepared.value.intent;
    CHECK(finish_helper(token, control).code == logical::Code::invalid);
    CHECK(claim(token, other).code == logical::Code::invalid);
    CHECK(claim(token, control).value.accepted);
    CHECK(claim(token, control).code == logical::Code::invalid);
    CHECK(finish_helper(token, other).code == logical::Code::invalid);
    namespace cas = pal::native_v1::execution::file_commit;
    cas::Request physical_request{
        {(root / "helper").string()}, {(root / "locks").string()}, 3, {}, {}, true};
    physical_request.native_payload = true;
    physical_request.planned = std::move(prepared.value.plan.content);
    cas::State physical(std::move(physical_request));
    cas::Operation::queue(&physical);
    cas::Operation::perform(&physical);
    cas::Operation::joined(&physical, 0);
    CHECK(physical.result.applied);
    auto completed = finish_helper(token, control, 0, physical.result.directory_synced);
    CHECK(completed.code == logical::Code::ok && completed.value.context->effect.applied);
    mutation::finalize(&completed.value, [&](mutation::Context* v) {
        return owner.write([&](logical::Store& store) { return mutation::publish(&store, v); });
    });
    CHECK(completed.value.context->flow.state() == mutation::Flow::State::Published);
    auto helper_snapshot = owner.read([&](logical::Store const& store) {
        return store.file_snapshot({"scope", (root / "helper").string(), ""});
    });
    CHECK(helper_snapshot.value && helper_snapshot.value->total_lines == 1);
    CHECK(helper_snapshot.value->digest ==
          std::string(prepared.value.plan.after_digest.data(), 64));
    CHECK(finish_helper(token, control).code == logical::Code::stale);
    prepared = prepare_helper(helper_request("cancel-before-host"), control);
    token = prepared.value.intent;
    control->cancel();
    auto cancelled_claim = claim(token, control);
    CHECK(cancelled_claim.code == logical::Code::ok && !cancelled_claim.value.accepted);
    CHECK(cancelled_claim.value.refusal->context->failure == mutation::Failure::cancelled);
    CHECK(!cancelled_claim.value.refusal->context->effect.work_started &&
          !std::filesystem::exists(root / "cancel-before-host"));
    control = pal::native_v1::execution::file_cancellation::make();
    CHECK(control);
    prepared = prepare_helper(helper_request("stale-before-host"), control);
    token = prepared.value.intent;
    CHECK(
        owner.write([](logical::Store& store) { return store.begin({"scope", "before-host", 5}); })
            .code == logical::Code::ok);
    auto stale_claim = claim(token, control);
    CHECK(stale_claim.code == logical::Code::ok && !stale_claim.value.accepted &&
          stale_claim.value.refusal->context->owner_code == logical::Code::stale);
    prepared = prepare_helper(helper_request("cancel-after-host"), control);
    token = prepared.value.intent;
    CHECK(claim(token, control).value.accepted);
    control->cancel();
    completed = finish_helper(token, control, 0, true);
    CHECK(completed.value.context->effect.applied &&
          completed.value.context->effect.directory_synced);
    CHECK(completed.value.context->failure == mutation::Failure::cancelled);
    control = pal::native_v1::execution::file_cancellation::make();
    CHECK(control);
    prepared = prepare_helper(helper_request("explicit-not-started"), control);
    token = prepared.value.intent;
    CHECK(claim(token, control).value.accepted);
    completed = finish_helper(token, control, 2);
    CHECK(!completed.value.context->effect.work_started &&
          !completed.value.context->effect.applied);
    prepared = prepare_helper(helper_request("abandoned"), control);
    CHECK(claim(prepared.value.intent, control).value.accepted);
    CHECK(intents.write([&](mutation::Intents& pool) {
        return pool.release(&control, [](mutation::Context const* v) {
            CHECK(v->failure == mutation::Failure::commit && v->effect.work_started &&
                  !v->effect.applied && v->flow.state() == mutation::Flow::State::Refused);
        });
    }) == 1);
    CHECK(finish_helper(prepared.value.intent, control).code == logical::Code::stale);
    CHECK(uv_loop_close(&loop) == 0);
    std::error_code cleanup;
    std::filesystem::remove_all(root, cleanup);
    CHECK(!cleanup);
}
