#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../bootstrap/builtin_service.hpp"
#include "../bootstrap/tool_failure.hpp"
#include "owner.hpp"
#include "pal_native/text_trim.hpp"
namespace pal::native_v1::bootstrap {
namespace {
using namespace checklist;
using Json = nlohmann::json;
struct ChecklistView {
    Snapshot state;
    bool same_plan(std::optional<Snapshot> const* old) const {
        if (!*old || (*old)->plan.size() != state.plan.size())
            return false;
        for (std::size_t i = 0; i < state.plan.size(); ++i)
            if ((*old)->plan[i].status != state.plan[i].status ||
                (*old)->plan[i].step != state.plan[i].step)
                return false;
        return true;
    }
    Json data() const {
        Json items = Json::array();
        for (auto item = state.plan.begin(); item != state.plan.end(); ++item)
            items.push_back({{"step", item->step}, {"status", spelling(item->status)}});
        return {{"active", state.active},
                {"done", state.done},
                {"total", state.plan.size()},
                {"plan", transfer::move(items)},
                {"markdown", state.markdown}};
    }
    static Json window(std::string_view input, Status status) {
        std::string view;
        size_t chars = 0;
        bool blank = false;
        while (!input.empty() && chars < 160) {
            if (auto width = text::space_width(input)) {
                input.remove_prefix(width);
                blank = true;
                continue;
            }
            if (blank) {
                if (++chars == 160) {
                    view += ' ';
                    break;
                }
                view += ' ';
                blank = false;
            }
            auto width = 1u;
            while (width < input.size() &&
                   (static_cast<unsigned char>(input[width]) & 0xc0) == 0x80)
                ++width;
            view.append(input.substr(0, width));
            input.remove_prefix(width);
            ++chars;
        }
        return {{"step", transfer::move(view)},
                {"clipped", !input.empty()},
                {"status", spelling(status)}};
    }
    static void cleared(Json* payload) {
        wire_json::put(payload, "channel_event",
                       {{"tag", "checklist"},
                        {"text", "Checklist cleared."},
                        {"payload", {{"action", "clear"}, {"active", false}}}});
    }
    void echo(Json* payload, std::string action, bool changed) const {
        if (!state.active)
            return cleared(payload);
        if (!changed)
            return;
        auto total = state.plan.size();
        size_t cursor = 0;
        while (cursor < total && state.plan[cursor].status == Status::completed)
            ++cursor;
        size_t first = cursor > 2 ? cursor - 2 : 0;
        Json steps = Json::array();
        for (size_t i = first; i < std::min(first + 8, total); ++i)
            steps.push_back(window(state.plan[i].step, state.plan[i].status));
        wire_json::put(payload, "echo",
                       {{"tag", "checklist"},
                        {"payload",
                         {{"action", transfer::move(action)},
                          {"active", true},
                          {"done", state.done},
                          {"total", total},
                          {"first", first},
                          {"steps", transfer::move(steps)}}}});
    }
};
ToolFacetInvokeReply receipt(std::string body, Json payload, ir::Effect effect,
                             std::string recovery) {
    bool ok = recovery.empty();
    ToolFacetInvokeReply out{.transport_ok = true,
                             .ok = ok,
                             .status = ok ? "ok" : "error",
                             .content = transfer::move(body),
                             .structured_json = payload.dump(),
                             .provider_id = "checklist",
                             .offer_success_hints = payload.value("active", false)};
    if (ok)
        out.receipt.emplace(InvocationReceipt{InvocationKind::complete, effect});
    else {
        out.receipt.emplace(
            InvocationReceipt{InvocationKind::failed, effect, execution::Retry::correct_input});
        out.model_metadata_json.assign(
            Json{{"recovery", transfer::move(recovery)}, {"code", payload["error_code"]}}.dump());
    }
    return out;
}
ToolFacetInvokeReply receipt(std::string body, Json payload, ir::Effect effect) {
    return receipt(transfer::move(body), transfer::move(payload), transfer::move(effect), {});
}

ToolFacetInvokeReply bad(std::string reason) {
    return *invocation_failure("invalid_arguments", "checklist", transfer::move(reason));
}
class ChecklistService final {
    Owner cursor_;
    ToolFacetInvokeReply run(std::string alias, Json args) noexcept {
        if (!args.is_object())
            return bad("Expected a JSON object.");
        auto previous = cursor_.show();
        if (!std::holds_alternative<std::optional<Snapshot>>(previous))
            return *invocation_failure("handler_error", "checklist",
                                       "Checklist cursor unavailable.");
        auto before = std::get<std::optional<Snapshot>>(transfer::move(previous));
        if (alias == "upsert_checklist") {
            if (args.size() != 1 || !args.contains("plan") || !args["plan"].is_array() ||
                args["plan"].empty() || args["plan"].size() > 64)
                return bad("Provide only plan, an array of 1 to 64 steps.");
            std::vector<ProposedItem> items;
            for (auto row_it = (args["plan"]).begin(); row_it != (args["plan"]).end(); ++row_it) {
                auto* row = &*row_it;
                auto path = "plan[" + std::to_string(items.size()) + "]";
                if (!row->is_object() || !row->contains("step") || !(*row)["step"].is_string())
                    return bad(path + ".step must be text.");
                if (row->size() != 1 + row->contains("status"))
                    return bad(path + " allows only step and status.");
                if (row->contains("status") && (*row)["status"] != "pending" &&
                    (*row)["status"] != "in_progress" && (*row)["status"] != "completed")
                    return bad(path + ".status must be pending, in_progress or completed.");
                items.push_back(
                    {(*row)["step"].get<std::string>(),
                     row->contains("status") ? (*row)["status"].get<std::string>() : "pending"});
            }
            auto result = cursor_.replace(transfer::move(items));
            if (auto* error = std::get_if<Failure>(&result)) {
                auto path = "plan[" + std::to_string(error->index) + "].step";
                return bad(path + (error->code == Code::duplicate
                                       ? " duplicates an existing step."
                                       : " must contain 1 to 1000 characters after trimming."));
            }
            ChecklistView view{std::get<Snapshot>(transfer::move(result))};
            auto payload = view.data();
            bool changed = !view.same_plan(&before);
            wire_json::put(&payload, "changed", changed);
            wire_json::put(&payload, "cleared", !view.state.active);
            view.echo(&payload, "upsert", changed);
            Json body = {{"changed", changed},
                         {"active", view.state.active},
                         {"done", view.state.done},
                         {"total", view.state.plan.size()},
                         {"cleared", !view.state.active}};
            return receipt("Checklist upserted:\n" + body.dump(), transfer::move(payload),
                           ir::Effect::applied);
        }
        if (alias == "complete_checklist_step") {
            if (args.size() != 1 || !args.contains("step") || !args["step"].is_string())
                return bad("Provide only step with its exact text.");
            auto step = text::strip(args["step"].get<std::string>());
            if (step.empty() || std::ranges::count_if(step, [](unsigned char c) {
                                    return (c & 0xc0) != 0x80;
                                }) > 1000)
                return bad("step must have 1 to 1000 characters.");
            auto mark = cursor_.mark(step);
            if (!std::holds_alternative<Marked>(mark))
                return bad("Check step against the current plan.");
            auto value = std::get<Marked>(transfer::move(mark));
            if (!value.snapshot)
                return receipt(
                    "No active checklist; it may already have completed and closed. Use upsert_checklist only if work remains.",
                    {{"changed", false},
                     {"step", step},
                     {"error", "no_active_checklist"},
                     {"error_code", "no_active_checklist"}},
                    ir::Effect::not_applied,
                    "The checklist may already have completed and closed. Use upsert_checklist only if work remains.");
            auto snapshot = std::exchange(value.snapshot, {});
            ChecklistView view{transfer::move(snapshot).value()};
            auto payload = view.data();
            if (!value.found) {
                Json missing = {{"changed", false},
                                {"step", step},
                                {"error", "step_not_found"},
                                {"error_code", "step_not_found"},
                                {"plan", payload["plan"]},
                                {"next_step", "Copy the exact step text from this current plan."}};
                return receipt(
                    "Checklist step not found:\n" + missing.dump(), missing,
                    ir::Effect::not_applied,
                    "Copy the exact step text from the returned current plan before retrying.");
            }
            wire_json::put(&payload, "changed", value.changed);
            wire_json::put(&payload, "step", step);
            wire_json::put(&payload, "cleared", value.cleared);
            view.echo(&payload, "check", value.changed);
            Json body = {{"changed", value.changed},
                         {"step", step},
                         {"done", view.state.done},
                         {"total", view.state.plan.size()},
                         {"cleared", value.cleared}};
            std::string title = value.cleared   ? "Checklist completed and closed"
                                : value.changed ? "Checklist step checked"
                                                : "Checklist step unchanged";
            return receipt(title + ":\n" + body.dump(), transfer::move(payload),
                           ir::Effect::applied);
        }
        if (!args.empty())
            return bad(alias + " accepts no arguments.");
        if (alias == "read_checklist") {
            if (!before)
                return receipt("No active checklist.",
                               {{"active", false},
                                {"plan", Json::array()},
                                {"done", 0},
                                {"total", 0},
                                {"markdown", ""}},
                               ir::Effect::none);
            auto payload = ChecklistView{transfer::move(before).value()}.data();
            return receipt("Checklist snapshot:\n" + payload.dump(), payload, ir::Effect::none);
        }
        if (alias != "close_checklist")
            return *invocation_failure("unknown_tool", "checklist", transfer::move(alias));
        auto result = cursor_.clear();
        auto* changed = std::get_if<bool>(&result);
        if (!changed)
            return *invocation_failure("handler_error", "checklist", "Checklist clear failed.");
        Json payload = {{"cleared", *changed}};
        std::string body =
            (*changed ? "Checklist cleared:\n" : "No active checklist:\n") + payload.dump();
        if (*changed) {
            if (before) {
                auto retired = ChecklistView{transfer::move(before).value()}.data();
                wire_json::put(&retired, "active", false);
                wire_json::put(&payload, "retired_checklist", transfer::move(retired));
            }
            ChecklistView::cleared(&payload);
        }
        return receipt(transfer::move(body), transfer::move(payload), ir::Effect::applied);
    }

  public:
    // Changes commit at invocation. A checklist issues no delivery ticket.
    void settle(std::string, ToolFacetDeliveryAction, FacetReplyOwner<int> reply) noexcept {
        reply->finish(-1);
    }
    void lifecycle(ToolFacetLifecycleKind, std::string) noexcept {}
    bool idle() const noexcept {
        return true;
    }
    void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept {
        reply->finish(
            run(std::exchange(input.alias, {}), Json::parse(input.arguments_json, nullptr, false)));
    }
};
}
port::Owner<BuiltinService> make_checklist_service() noexcept {
    return port::make<BuiltinService, ChecklistService>();
}
}
