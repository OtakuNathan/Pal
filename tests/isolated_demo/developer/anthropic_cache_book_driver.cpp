#include "anthropic_cache_book.hpp"
#include "ir_test_support.hpp"
#include <iostream>
#include <iterator>
#include <source_location>

using namespace pal::native_v1;
namespace ac = model::shapes::anthropic_cache;
using Json = ir::Json;
void check(bool value, std::source_location loc = std::source_location::current()) {
  if(!value) {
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
    if(refused || (!refused_id.empty() && id == refused_id))
      return model::shapes::failure(model::FailureKind::unavailable, model::Extent::not_submitted, "fixture span refusal");
    auto it = std::find_if(spans.begin(), spans.end(), [&](auto const& f) { return f.message_id == id; });
    return it == spans.end() ? ac::Fact{} : ac::Fact(*it);
  }
  ac::Lookup first_fingerprint(std::string_view fingerprint) {
    ++fingerprint_reads;
    auto it = std::find_if(spans.begin(), spans.end(), [&](auto const& f) { return f.fingerprint == fingerprint; });
    return it == spans.end() ? ac::Fact{} : ac::Fact(*it);
  }
  ac::Lookup latest(ir::Region region, bool complete) {
    ++target_reads;
    if(refused) return model::shapes::failure(model::FailureKind::unavailable, model::Extent::not_submitted, "fixture span refusal");
    for(auto it = spans.rbegin(); it != spans.rend(); ++it)
      if(it->region == region && (!complete || it->complete) && it->cacheable()) return ac::Fact(*it);
    return ac::Fact{};
  }
};
constexpr std::string_view decisions[] = {"unavailable",       "submitted_reuse",    "below_provider_minimum", "economic_advance",
                                          "economic_batching", "target_unavailable", "slot_deferred"};
constexpr std::string_view labels[] = {"stable", "anchor_submitted", "frontier_submitted", "anchor_candidate", "frontier_candidate"};
constexpr std::string_view settlements[] = {"accepted", "stale", "wrong_phase", "invalid_receipt"};
std::string_view ttl(ac::Ttl value) { return value == ac::Ttl::hour ? "1h" : "5m"; }
std::string id(ac::Fact const& value) { return value ? value->message_id : ""; }
std::string fingerprint(ac::Fact const& value) { return value ? value->fingerprint : ""; }
std::string epoch(std::optional<ac::Epoch> const& value) { return value ? value->turn + ':' + value->fingerprint : ""; }
Json track(ac::TrackPlan const& value) {
  return {{"name", value.track == ac::Track::anchor ? "anchor" : "frontier"},
          {"ttl", ttl(value.ttl)},
          {"decision", decisions[static_cast<unsigned>(value.decision)]},
          {"epoch_key", epoch(value.epoch)},
          {"submitted_message_id", id(value.submitted)},
          {"submitted_fingerprint", fingerprint(value.submitted)},
          {"submitted_prefix_tokens", ac::tokens(value.submitted)},
          {"target_message_id", id(value.target)},
          {"target_fingerprint", fingerprint(value.target)},
          {"target_prefix_tokens", ac::tokens(value.target)},
          {"candidate_message_id", value.candidate ? id(value.target) : ""},
          {"planning_base_tokens", value.base},
          {"reprocessed_delta_tokens", value.delta},
          {"projected_reprocessed_tokens", value.projected},
          {"estimated_net_tokens", value.net}};
}
Json plan_json(ac::Plan const& value) {
  Json points = Json::array();
  for(auto const& point : value.points)
    points.push_back({{"label", labels[static_cast<unsigned>(point.label)]},
                      {"message_id", point.span.message_id},
                      {"ttl", ttl(point.ttl)},
                      {"prefix_tokens", point.span.tokens}});
  return {{"sequence", value.ticket.sequence}, {"incarnation", value.ticket.incarnation}, {"estimated_prefix_tokens", value.estimated_prefix_tokens},
          {"anchor", track(value.anchor)},     {"frontier", track(value.frontier)},       {"points", std::move(points)}};
}
Json state(ac::TrackState const& value) {
  return {{"submitted_message_id", id(value.submitted)},
          {"submitted_fingerprint", fingerprint(value.submitted)},
          {"submitted_prefix_tokens", ac::tokens(value.submitted)},
          {"submitted_sequence", value.submitted_sequence},
          {"last_recorded_sequence", value.last_recorded_sequence},
          {"accumulated_reprocessed_tokens", value.accumulated}};
}
Json snapshot(std::optional<ac::Snapshot> value) {
  if(!value) return nullptr;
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
  for(auto const& step : input.at("steps")) {
    auto action = step.at("action").get<std::string>();
    ac::ScopeKey key{step.value("scope", std::string("resident")), step.value("turn", std::string("turn"))};
    auto now = step.value("now", std::uint64_t{1});
    Json row = Json::object();
    if(action == "prepare") {
      FixtureIndex index;
      index.refused = step.value("refuse", false);
      index.refused_id = step.value("refuse_id", std::string{});
      for(auto const& data : step.at("spans")) {
        ac::SpanFact fact;
        fact.message_id = data.at("message_id").get<std::string>();
        fact.fingerprint = data.at("fingerprint").get<std::string>();
        fact.tokens = data.at("tokens").get<std::uint64_t>();
        fact.position = data.at("position").get<std::uint64_t>();
        fact.region = static_cast<ir::Region>(data.at("region").get<unsigned>());
        fact.complete = data.at("complete").get<bool>();
        if(data.contains("path") && !data.at("path").is_null()) {
          auto const& path = data.at("path");
          fact.target = ac::Path{path[0] == "system" ? ac::Root::system : ac::Root::messages, path[1].get<std::uint64_t>(),
                                 path.size() == 4 ? std::optional(path[3].get<std::uint64_t>()) : std::nullopt};
        }
        index.spans.push_back(std::move(fact));
      }
      auto options = step.value("economics", Json::object());
      ac::Economics policy{options.value("minimum", 1024u), options.value("threshold", 1024u), options.value("read", .10), options.value("anchor_write", 2.),
                           options.value("frontier_write", 1.25)};
      auto result = book.prepare(key, step.value("frontier_turn", key.turn), policy, index, now);
      if(auto* error = std::get_if<model::Failure>(&result)) row["failure"] = error->diagnostic;
      else {
        auto const& plan = std::get<0>(result);
        tickets.insert_or_assign(step.at("ticket").get<std::string>(), plan.ticket);
        row["plan"] = plan_json(plan);
      }
      row["lookups"] = {index.id_reads, index.fingerprint_reads, index.target_reads};
    } else if(action == "retire") row["retired"] = book.retire(key);
    else if(action == "snapshot") {
    } else {
      auto const& ticket = tickets.at(step.at("ticket").get<std::string>());
      key = ticket.scope;
      if(action == "admit") row["settlement"] = settlements[static_cast<unsigned>(book.admit(ticket))];
      else if(action == "fail") row["settlement"] = settlements[static_cast<unsigned>(book.fail(ticket))];
      else if(action == "success") {
        auto applied = step.at("applied").get<std::vector<std::string>>();
        auto result = book.succeed(ticket, applied, now);
        if(auto* error = std::get_if<model::Failure>(&result)) row["failure"] = error->diagnostic;
        else row["settlement"] = settlements[static_cast<unsigned>(std::get<0>(result))];
      } else check(false);
    }
    row["snapshot"] = snapshot(book.snapshot(key));
    row["scope_count"] = book.size();
    output.push_back(std::move(row));
  }
  return output;
}
int main(int argc, char** argv) {
  if(argc == 2 && std::string_view(argv[1]) == "--self-test") {
    ac::Book book(1, 50);
    FixtureIndex index;
    index.spans.push_back({"stable", std::string(64, 'a'), 2000, 0, ac::Path{ac::Root::system, 0, {}}, ir::Region::stable_system, true});
    index.spans.push_back({"anchor", std::string(64, 'b'), 5000, 1, ac::Path{ac::Root::messages, 0, 0}, ir::Region::active_input, true});
    ac::Economics options{100, 0, .1, 1., 1.25};
    auto first = book.prepare({"s", "t"}, "t", options, index, 1);
    check(std::holds_alternative<ac::Plan>(first));
    auto ticket = std::get<0>(first).ticket;
    check(book.admit(ticket) == ac::Settlement::accepted);
    auto second = book.prepare({"s", "t"}, "t", options, index, 2);
    check(std::holds_alternative<ac::Plan>(second));
    auto latest = std::get<0>(second).ticket;
    std::vector<std::string> applied{"stable", "anchor"};
    check(std::get<0>(book.succeed(ticket, applied, 3)) == ac::Settlement::stale);
    check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::wrong_phase);
    check(book.admit(latest) == ac::Settlement::accepted);
    check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::accepted);
    check(book.snapshot({"s", "t"})->data.anchor.submitted->message_id == "anchor");
    check(std::get<0>(book.succeed(latest, applied, 3)) == ac::Settlement::stale);
    check(book.retire({"s", "t"}));
    auto reused = std::get<0>(book.prepare({"s", "t"}, "t", options, index, 4)).ticket;
    check(reused.incarnation != latest.incarnation && reused.sequence == 1);
    check(book.admit(latest) == ac::Settlement::stale);
    check(book.fail(reused) == ac::Settlement::accepted);
    return 0;
  }
  auto raw = std::string(std::istreambuf_iterator<char>(std::cin), {});
  auto input = ir_test::take(ir::parse_json(raw));
  std::cout << run(std::move(input)).dump() << '\n';
}
