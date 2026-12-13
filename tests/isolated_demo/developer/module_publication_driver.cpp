#include "module_publication.hpp"
#include <cassert>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Module publication driver requires exception-disabled compilation
#endif

using namespace pal::native_v1::kernel::publication;
static bool terminal(Plan value, Code code = Code::ok) {
    return value.code == code && value.kind == PlanKind::terminal && !value.ticket &&
           value.steps.empty();
}
static Settlement accept(Plan const& plan) {
    Settlement result{plan.ticket, {}};
    for (auto const& step : plan.steps)
        result.rows.push_back({step.id, step.effects.size(), false});
    return result;
}

int main() {
    ResidentOwner owner;
    assert(terminal(owner.begin({Command::subscribe, "first", 11, 12})));
    assert(terminal(owner.begin({Command::subscribe, "second", 13, 14})));
    auto original = owner.begin({Command::publish, "module", 21, 22});
    assert(original.kind == PlanKind::apply && original.steps.size() == 2 &&
           owner.read().handles.empty());
    auto stale = accept(original);
    ++stale.ticket;
    assert(terminal(owner.settle(stale), Code::stale));
    auto invalid = accept(original);
    invalid.rows[0].failed = true;
    assert(terminal(owner.settle(invalid), Code::stale));
    assert(terminal(owner.begin({Command::withdraw, "module", 21, 0}), Code::busy));
    assert(owner.read().handles.empty());
    assert(terminal(owner.settle(accept(original))));
    assert(owner.read().handles[0].handle == 21);

    auto candidate = owner.begin({Command::publish, "module", 31, 32});
    assert(candidate.kind == PlanKind::apply && candidate.steps.size() == 2);
    auto failed = accept(candidate);
    failed.rows[1].completed = 0;
    failed.rows[1].failed = true;
    auto cleanup = owner.settle(failed);
    assert(cleanup.kind == PlanKind::cleanup && cleanup.steps.size() == 2);
    assert(cleanup.steps[0].observer_owner == 13 && cleanup.steps[0].effects.size() == 2);
    assert(cleanup.steps[0].effects[0].kind == EffectKind::withdraw &&
           cleanup.steps[0].effects[0].handle == 31);
    assert(cleanup.steps[0].effects[1].kind == EffectKind::publish &&
           cleanup.steps[0].effects[1].handle == 21);
    auto partial = accept(cleanup);
    partial.rows[0].completed = 1;
    partial.rows[0].failed = true;
    assert(terminal(owner.settle(partial), Code::callback_failed));
    assert(owner.read().handles[0].handle == 21 && owner.read().pending_publications.size() == 1);
    assert(terminal(owner.begin({Command::publish, "module", 41, 42}), Code::publication_foreign));
    assert(terminal(owner.begin({Command::withdraw, "module", 21, 0}), Code::publication_pending));
    auto retry = owner.begin({Command::withdraw, "module", 31, 0});
    assert(retry.kind == PlanKind::retry && retry.steps.size() == 1 &&
           retry.steps[0].effects.size() == 1);
    assert(retry.steps[0].effects[0].kind == EffectKind::publish &&
           retry.steps[0].effects[0].handle == 21);
    assert(terminal(owner.settle(accept(retry))));
    assert(owner.read().pending_publications.empty() && owner.read().handles[0].handle == 21);

    // A failed refresh of the same handle must discard restoration when the
    // actual owner is withdrawing, not publish the retiring handle again.
    auto refresh = owner.begin({Command::publish, "module", 21, 23});
    auto refresh_cleanup = owner.settle({refresh.ticket, {{refresh.steps[0].id, 0, true}}});
    assert(refresh_cleanup.kind == PlanKind::cleanup && refresh_cleanup.steps.size() == 1);
    assert(
        terminal(owner.settle({refresh_cleanup.ticket, {{refresh_cleanup.steps[0].id, 1, true}}}),
                 Code::callback_failed));
    auto retiring = owner.begin({Command::withdraw, "module", 21, 0});
    assert(retiring.kind == PlanKind::retry && retiring.steps[0].effects.size() == 1);
    assert(retiring.steps[0].effects[0].kind == EffectKind::withdraw &&
           retiring.steps[0].effects[0].handle == 21);
    auto withdrawal = owner.settle(accept(retiring));
    assert(withdrawal.kind == PlanKind::apply && withdrawal.steps.size() == 2);
    assert(terminal(owner.settle(accept(withdrawal))));
    assert(owner.read().handles.empty() && owner.read().pending_publications.empty());

    bool refused = false;
    std::thread foreign([&] {
        refused = owner.begin({Command::publish, "bad", 51, 52}).code == Code::foreign_owner;
    });
    foreign.join();
    assert(refused);
    assert(terminal(owner.begin({Command::unsubscribe, "first", 11, 0})));
    assert(terminal(owner.begin({Command::unsubscribe, "second", 13, 0})));
    assert(owner.read().retained.empty());
}
