#include "anthropic_cache_book.hpp"
#include "anthropic_cache_test_support.hpp"
#include "ir_test_support.hpp"
#include <iostream>
#include <iterator>
#include <source_location>

using namespace pal::native_v1;
namespace ac = model::shapes::anthropic_cache;
using Json = ir::Json;
void check(bool value, std::source_location loc = std::source_location::current()) {
    if (!value) {
        std::cerr << "check failed " << loc.line() << '\n';
        std::abort();
    }
}
struct FixtureIndex {
    std::vector<ac::SpanFact> spans;
    bool refused = false;
    std::string refused_id;
    std::size_t id_reads = 0, fingerprint_reads = 0, target_reads = 0;
    ac::Lookup by_id(std::string_view id) {
        ++id_reads;
        if (refused || (!refused_id.empty() && id == refused_id))
            return model::shapes::failure(model::FailureKind::unavailable,
                                          model::Extent::not_submitted, "fixture span refusal");
        auto it = std::find_if(spans.begin(), spans.end(),
                               [&](auto const& f) { return f.message_id == id; });
        return it == spans.end() ? ac::Fact{} : ac::Fact(*it);
    }
    ac::Lookup first_fingerprint(std::string_view fingerprint) {
        ++fingerprint_reads;
        auto it = std::find_if(spans.begin(), spans.end(),
                               [&](auto const& f) { return f.fingerprint == fingerprint; });
        return it == spans.end() ? ac::Fact{} : ac::Fact(*it);
    }
    ac::Lookup latest(ir::Region region, bool complete) {
        ++target_reads;
        if (refused)
            return model::shapes::failure(model::FailureKind::unavailable,
                                          model::Extent::not_submitted, "fixture span refusal");
        for (auto it = spans.rbegin(); it != spans.rend(); ++it)
            if (it->region == region && (!complete || it->complete) && it->cacheable())
                return ac::Fact(*it);
        return ac::Fact{};
    }
};
using anthropic_test::id;
using anthropic_test::fingerprint;
using anthropic_test::epoch;
using anthropic_test::plan_json;
constexpr std::string_view settlements[] = {"accepted", "stale", "wrong_phase", "invalid_receipt"};
Json state(ac::TrackState const& value) {
    return {{"submitted_message_id", id(value.submitted)},
            {"submitted_fingerprint", fingerprint(value.submitted)},
            {"submitted_prefix_tokens", ac::tokens(value.submitted)},
            {"submitted_sequence", value.submitted_sequence},
            {"last_recorded_sequence", value.last_recorded_sequence},
            {"accumulated_reprocessed_tokens", value.accumulated}};
}
Json snapshot(std::optional<ac::Snapshot> value) {
    if (!value)
        return nullptr;
    return {{"incarnation", value->incarnation},
            {"sequence", value->sequence},
            {"last_success", value->last_success},
            {"anchor", state(value->data.anchor)},
            {"frontier", state(value->data.frontier)},
            {"anchor_base_fingerprint", value->data.anchor_base},
            {"frontier_epoch", epoch(value->data.frontier_epoch)}};
}
Json run(Json input) {
    ac::Book book(input.value("maximum", 256u), input.value("ttl_ms", 1800000u));
    std::map<std::string, ac::Ticket> tickets;
    Json output = Json::array();
    for (auto const& step : input.at("steps")) {
        auto action = step.at("action").get<std::string>();
        ac::ScopeKey key{step.value("scope", std::string("resident")),
                         step.value("turn", std::string("turn"))};
        auto now = step.value("now", std::uint64_t{1});
        Json row = Json::object();
        if (action == "prepare") {
            FixtureIndex index;
            index.refused = step.value("refuse", false);
            index.refused_id = step.value("refuse_id", std::string{});
            for (auto const& data : step.at("spans")) {
                ac::SpanFact fact;
                fact.message_id = data.at("message_id").get<std::string>();
                fact.fingerprint = data.at("fingerprint").get<std::string>();
                fact.tokens = data.at("tokens").get<std::uint64_t>();
                fact.position = data.at("position").get<std::uint64_t>();
                fact.region = static_cast<ir::Region>(data.at("region").get<unsigned>());
                fact.complete = data.at("complete").get<bool>();
                if (data.contains("path") && !data.at("path").is_null()) {
                    auto const& path = data.at("path");
                    fact.target =
                        ac::Path{path[0] == "system" ? ac::Root::system : ac::Root::messages,
                                 path[1].get<std::uint64_t>(),
                                 path.size() == 4 ? std::optional(path[3].get<std::uint64_t>())
                                                  : std::nullopt};
                }
                index.spans.push_back(std::move(fact));
            }
            auto options = step.value("economics", Json::object());
            ac::Economics policy{options.value("minimum", 1024u), options.value("threshold", 1024u),
                                 options.value("read", .10), options.value("anchor_write", 2.),
                                 options.value("frontier_write", 1.25)};
            auto result =
                book.prepare(key, step.value("frontier_turn", key.turn), policy, index, now);
            if (auto* error = std::get_if<model::Failure>(&result))
                row["failure"] = error->diagnostic;
            else {
                auto const& plan = std::get<0>(result);
                tickets.insert_or_assign(step.at("ticket").get<std::string>(), plan.ticket);
                row["plan"] = plan_json(plan);
            }
            row["lookups"] = {index.id_reads, index.fingerprint_reads, index.target_reads};
        } else if (action == "retire")
            row["retired"] = book.retire(key);
        else if (action == "snapshot") {
        } else {
            auto const& ticket = tickets.at(step.at("ticket").get<std::string>());
            key = ticket.scope;
            if (action == "admit")
                row["settlement"] = settlements[static_cast<unsigned>(book.admit(ticket))];
            else if (action == "join")
                row["settlement"] = settlements[static_cast<unsigned>(book.join(ticket))];
            else if (action == "fail")
                row["settlement"] = settlements[static_cast<unsigned>(book.fail(ticket))];
            else if (action == "success" || action == "accept") {
                auto applied = step.at("applied").get<std::vector<std::string>>();
                // Existing combined oracle action models a joined, accepted
                // response. Separate join/accept actions exercise the new fence.
                auto joined = action == "success" ? book.join(ticket) : ac::Settlement::accepted;
                auto result = joined == ac::Settlement::accepted
                                  ? book.succeed(ticket, applied, now)
                                  : model::shapes::ShapeResult<ac::Settlement>(joined);
                if (auto* error = std::get_if<model::Failure>(&result))
                    row["failure"] = error->diagnostic;
                else
                    row["settlement"] = settlements[static_cast<unsigned>(std::get<0>(result))];
            } else
                check(false);
        }
        row["snapshot"] = snapshot(book.snapshot(key));
        row["scope_count"] = book.size();
        output.push_back(std::move(row));
    }
    return output;
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
        ac::Book book(1, 50);
        FixtureIndex index;
        index.spans.push_back({"stable", std::string(64, 'a'), 2000, 0,
                               ac::Path{ac::Root::system, 0, {}}, ir::Region::stable_system, true});
        index.spans.push_back({"anchor", std::string(64, 'b'), 5000, 1,
                               ac::Path{ac::Root::messages, 0, 0}, ir::Region::active_input, true});
        ac::Economics options{100, 0, .1, 1., 1.25};
        auto first = book.prepare({"s", "t"}, "t", options, index, 1);
        check(std::holds_alternative<ac::Plan>(first));
        auto ticket = std::get<0>(first).ticket;
        check(book.admit(ticket) == ac::Settlement::accepted);
        auto second = book.prepare({"s", "t"}, "t", options, index, 2);
        check(std::holds_alternative<ac::Plan>(second));
        auto latest = std::get<0>(second).ticket;
        auto prepared_observation = book.observe(latest, 2);
        check(prepared_observation && prepared_observation->last_success == 0 &&
              !prepared_observation->anchor.submitted);
        check(!book.observe(ticket, 2) && !book.observe(latest, 1));
        std::vector<std::string> applied{"stable", "anchor"};
        check(std::get<0>(book.succeed(ticket, applied, 3)) == ac::Settlement::stale);
        check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::wrong_phase);
        check(book.admit(latest) == ac::Settlement::accepted);
        check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::wrong_phase);
        check(book.join(latest) == ac::Settlement::accepted);
        check(!book.snapshot({"s", "t"})->data.anchor.submitted);
        check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::accepted);
        check(book.snapshot({"s", "t"})->data.anchor.submitted->message_id == "anchor");
        auto accepted_observation = book.observe(latest, 3);
        check(accepted_observation && accepted_observation->last_success == latest.sequence &&
              accepted_observation->anchor.submitted &&
              accepted_observation->anchor.submitted_tokens == 5000 &&
              accepted_observation->anchor.accumulated == 0 &&
              accepted_observation->anchor.submitted_at_ms == 3 &&
              accepted_observation->anchor.submitted_sequence == latest.sequence);
        check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::stale);
        check(book.retire({"s", "t"}));
        check(!book.observe(latest, 4));
        auto reused = std::get<0>(book.prepare({"s", "t"}, "t", options, index, 4)).ticket;
        check(reused.incarnation != latest.incarnation && reused.sequence == 1);
        check(book.admit(latest) == ac::Settlement::stale);
        check(book.fail(reused) == ac::Settlement::accepted);
        ac::Book turns(4, 50);
        auto one =
            std::get<0>(turns.prepare({"one", "closing"}, "closing", options, index, 1)).ticket;
        auto two =
            std::get<0>(turns.prepare({"two", "closing"}, "closing", options, index, 2)).ticket;
        auto keep = std::get<0>(turns.prepare({"one", "stays"}, "stays", options, index, 3)).ticket;
        auto unscoped = std::get<0>(turns.prepare({"unscoped", ""}, "", options, index, 4)).ticket;
        check(turns.admit(one) == ac::Settlement::accepted &&
              turns.join(one) == ac::Settlement::accepted);
        check(turns.admit(two) == ac::Settlement::accepted);
        check(turns.retire_turn("") == 0);
        check(turns.retire_turn("closing") == 2 && turns.size() == 2);
        check(turns.retire_turn("closing") == 0);
        check(std::get<0>(turns.succeed(one, applied, 5)) == ac::Settlement::stale);
        check(turns.join(two) == ac::Settlement::stale);
        check(turns.admit(keep) == ac::Settlement::accepted);
        check(turns.admit(unscoped) == ac::Settlement::accepted);
        // A fresh incarnation cannot accept an old receipt, even after the
        // cold host tombstone eventually ages out.
        auto fresh =
            std::get<0>(turns.prepare({"one", "closing"}, "closing", options, index, 6)).ticket;
        check(fresh.sequence == 1 && fresh.incarnation != one.incarnation);
        check(turns.join(one) == ac::Settlement::stale);
        return 0;
    }
    auto raw = std::string(std::istreambuf_iterator<char>(std::cin), {});
    auto input = ir_test::take(ir::parse_json(raw));
    std::cout << run(std::move(input)).dump() << '\n';
}
