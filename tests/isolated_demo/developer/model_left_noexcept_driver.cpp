#include "left_table.hpp"
#include "count_projection.hpp"
#include "owner_cell.hpp"
#include "turn_table.hpp"
#include <cstdlib>
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;
void check(bool value) {
    if (!value)
        std::abort();
}
ir::MessageBatch batch(std::string id, std::string value,
                       ir::Region region = ir::Region::settled_history) {
    ir::Message message;
    message.role = ir::Role::user;
    message.message_id = std::move(id);
    message.parts.emplace_back(ir::Text{std::move(value)});
    message.prompt_region = region;
    std::vector<ir::Message> messages;
    messages.push_back(std::move(message));
    auto result = ir::NativeValues::seal_messages(std::move(messages));
    check(std::holds_alternative<ir::MessageBatch>(result));
    return std::move(std::get<ir::MessageBatch>(result));
}
int main() {
    pal::native_v1::execution::OwnerCell<m::LeftTable> owner(2);
    m::LeftKey key{"endpoint", "scope"};
    auto start = batch("a", "first");
    auto first = owner.write([key, start](m::LeftTable& table) mutable {
        return table.update({key, 0}, m::LeftChange::replace, std::move(start));
    });
    check(bool(first) && first.count == 1);
    auto right = batch("r", "right", ir::Region::active_input);
    auto old = owner.read([key, first, right](m::LeftTable const& table) mutable {
        return table.resolve({key, first.token}, std::move(right));
    });
    check(std::holds_alternative<ir::FrozenLeftRef>(old));
    auto next = batch("b", "second");
    auto append = owner.write([key, first, next](m::LeftTable& table) mutable {
        return table.update({key, first.token}, m::LeftChange::append, std::move(next));
    });
    check(bool(append) && append.count == 2 && append.token != first.token);
    auto stale = owner.read([key, first, right](m::LeftTable const& table) mutable {
        return table.resolve({key, first.token}, std::move(right));
    });
    check(std::get<m::LeftReceipt>(stale).code == m::LeftCode::stale);
    auto active = std::get<ir::ActiveInput>(ir::NativeValues::seal_active_input(
        {std::get<ir::MessageSlice>(ir::MessageSlice::select(right, 0, 1))}));
    auto substituted = std::get<ir::ActiveInput>(ir::NativeValues::seal_active_input(
        {std::get<ir::MessageSlice>(ir::MessageSlice::select(right, 0, 1))}));
    m::CountProjection layout;
    layout.active_input = active;
    check(m::valid_measured_prefix(&layout, true, active));
    check(!m::valid_measured_prefix(&layout, true, substituted));
    check(!m::valid_measured_prefix(&layout, true));
    auto conflicting = std::get<ir::ActiveInput>(ir::NativeValues::seal_active_input(
        {std::get<ir::MessageSlice>(ir::MessageSlice::select(next, 0, 1))}));
    auto bad_active =
        owner.read([key, append, right, conflicting](m::LeftTable const& table) mutable {
            return table.resolve({key, append.token}, std::move(right), std::move(conflicting));
        });
    check(std::get<m::LeftReceipt>(bad_active).code == m::LeftCode::schema);
    auto tail = batch("tail", "dynamic", ir::Region::active_dynamic);
    ir::Request input{tail};
    input.policy.max_output_tokens = 128;
    auto measured = std::get<ir::RequestRef>(ir::NativeValues::seal_request(std::move(input)));
    layout.leading = ir::StableBatchList{start, next};
    auto wire = m::project_measured_input(measured, layout);
    check(std::holds_alternative<ir::RequestRef>(wire));
    auto request = std::get<ir::RequestRef>(wire);
    check(request->active_input == active && request->messages == measured->messages &&
          request->frozen_input->count == 2);
    auto payload = std::get<ir::Json>(ir::encode_request(&*request.get()));
    check(payload["messages"].size() == 4 && payload["messages"][0]["message_id"] == "a" &&
          payload["messages"][1]["message_id"] == "b" &&
          payload["messages"][2]["message_id"] == "r" &&
          payload["messages"][3]["message_id"] == "tail");
    auto duplicate = owner.write([key, append, start](m::LeftTable& table) mutable {
        return table.update({key, append.token}, m::LeftChange::append, std::move(start));
    });
    check(duplicate.code == m::LeftCode::schema);
    auto overlap = owner.read([key, append, next](m::LeftTable const& table) mutable {
        return table.resolve({key, append.token}, std::move(next));
    });
    check(std::get<m::LeftReceipt>(overlap).code == m::LeftCode::schema);
    auto current = owner.read([key, append, right](m::LeftTable const& table) mutable {
        return table.resolve({key, append.token}, std::move(right));
    });
    auto ref = std::move(std::get<ir::FrozenLeftRef>(current));
    auto parent = ref->read([](ir::FrozenLeftData const& value) { return value.parent; });
    check(parent == std::get<ir::FrozenLeftRef>(old));
    auto changed = batch("a", "changed");
    auto replacement = owner.write([key, append, changed](m::LeftTable& table) mutable {
        return table.update({key, append.token}, m::LeftChange::replace, std::move(changed));
    });
    check(bool(replacement) && replacement.count == 1);
    check(bool(owner.write([key, replacement](m::LeftTable& table) {
        return table.forget({key, replacement.token});
    })));
    // The prior immutable owner pin remains safe after replacement and forget.
    check(parent->read([](ir::FrozenLeftData const& value) { return value.message_count; }) == 1);
    check(ref->read([](ir::FrozenLeftData const& value) { return value.message_count; }) == 2);
    namespace h = pal::native_v1::history;
    pal::native_v1::execution::OwnerCell<h::TurnTable> history(h::TableNumber{});
    auto record = [](std::string text, std::uint64_t revision) {
        auto item = ir::encode_message(&((*batch("history", std::move(text)).get())[0]));
        check(std::holds_alternative<ir::Json>(item));
        ir::Json body = {{"turn_id", "turn"},
                         {"state", "settled"},
                         {"revision", revision},
                         {"metadata", ir::Json::object()},
                         {"messages", ir::Json::array({std::move(std::get<ir::Json>(item))})}};
        return body.dump();
    };
    auto publish = [&](h::TableChange change, std::string payload) {
        auto prepared =
            history.write([change, payload = std::move(payload)](h::TurnTable& table) mutable {
                return table.prepare(change, h::TurnInputs{{std::move(payload)}});
            });
        check(bool(prepared.outcome) && prepared.tokens.size() == 1);
        check(bool(history.write(
            [ticket = prepared.ticket](h::TurnTable& table) { return table.publish(ticket); })));
        return h::TableNumber{prepared.tokens.front()};
    };
    auto history_token = publish(h::TableChange::append, record("first", 1));
    auto project = [&](h::TableNumber token) {
        return history.write(
            [token](h::TurnTable& table) { return table.project_settled("turn", token); });
    };
    auto cached = [&](h::TableNumber token) {
        return history.read(
            [token](h::TurnTable const& table) { return table.cached_projection("turn", token); });
    };
    check(!cached(history_token));
    auto projected = project(history_token);
    check(bool(projected.outcome) && projected.ids.size() == 1 && projected.messages);
    auto hit = cached(history_token);
    check(hit && bool(hit->outcome) && hit->messages == projected.messages);
    auto repeated = std::move(*hit);
    check(!repeated.facts.image && !repeated.facts.native_window &&
          repeated.facts.replay_bindings.empty());
    auto synced = owner.write([key, value = projected.messages](m::LeftTable& table) mutable {
        return table.synchronize({{key, 0}, "[]", ir::StableBatchList{std::move(value)}});
    });
    check(bool(synced) && synced.count == 1);
    auto same = owner.write([key, synced, value = repeated.messages](m::LeftTable& table) mutable {
        return table.synchronize(
            {{key, synced.token}, "[]", ir::StableBatchList{std::move(value)}});
    });
    check(bool(same) && same.token == synced.token);
    auto new_history_token = publish(h::TableChange::replace, record("second", 2));
    check(project(history_token).outcome.code == h::TableCode::stale);
    check(cached(history_token)->outcome.code == h::TableCode::stale);
    check(!cached(new_history_token));
    auto newer = project(new_history_token);
    check(bool(newer.outcome) && newer.messages != projected.messages);
    auto new_recipe =
        owner.write([key, synced, value = newer.messages](m::LeftTable& table) mutable {
            return table.synchronize(
                {{key, synced.token}, "[]", ir::StableBatchList{std::move(value)}});
        });
    check(bool(new_recipe) && new_recipe.token != synced.token);
    // Holding a native batch pin across record replacement preserves the
    // original semantic value without owning any table address.
    check(std::get<ir::Text>((*projected.messages.get())[0].parts[0]).text == "first");
}
