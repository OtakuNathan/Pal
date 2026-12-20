#include "../bootstrap/builtin_service.hpp"
#include "../bootstrap/tool_failure.hpp"
#include "owner.hpp"
#include "pal_native/text_trim.hpp"
namespace pal::native_v1::bootstrap {
namespace {
using namespace checklist;
using Json = nlohmann::json;
Json data(Snapshot const& snapshot) {
    Json items = Json::array();
    for (auto const& item : snapshot.plan)
        items.push_back({{"step", item.step}, {"status", spelling(item.status)}});
    return {{"active", snapshot.active},
            {"done", snapshot.done},
            {"total", snapshot.plan.size()},
            {"plan", std::move(items)},
            {"markdown", snapshot.markdown}};
}
Json window(Item const& item) {
    std::string_view input(item.step);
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
        while (width < input.size() && (static_cast<unsigned char>(input[width]) & 0xc0) == 0x80)
            ++width;
        view.append(input.substr(0, width));
        input.remove_prefix(width);
        ++chars;
    }
    return {
        {"step", std::move(view)}, {"clipped", !input.empty()}, {"status", spelling(item.status)}};
}
void cleared(Json& payload) {
    payload["channel_event"] = {{"tag", "checklist"},
                                {"text", "Checklist cleared."},
                                {"payload", {{"action", "clear"}, {"active", false}}}};
}
void echo(Json& payload, Snapshot const& snapshot, std::string action, bool changed) {
    if (!snapshot.active)
        return cleared(payload);
    if (!changed)
        return;
    auto const& items = snapshot.plan;
    auto cursor =
        std::ranges::find_if(items, [](auto const& i) { return i.status != Status::completed; }) -
        items.begin();
    size_t first = cursor > 2 ? cursor - 2 : 0;
    Json steps = Json::array();
    for (size_t i = first; i < std::min(first + 8, items.size()); ++i)
        steps.push_back(window(items[i]));
    payload["echo"] = {{"tag", "checklist"},
                       {"payload",
                        {{"action", std::move(action)},
                         {"active", true},
                         {"done", snapshot.done},
                         {"total", items.size()},
                         {"first", first},
                         {"steps", std::move(steps)}}}};
}
ToolFacetInvokeReply receipt(std::string body, Json payload, ir::Effect effect,
                             std::string recovery = {}) {
    ToolFacetInvokeReply out;
    out.transport_ok = true;
    out.provider_id = "checklist";
    out.ok = recovery.empty();
    out.status = out.ok ? "ok" : "error";
    out.content = std::move(body);
    out.structured_json = payload.dump();
    if (out.ok)
        out.receipt = InvocationReceipt{InvocationKind::complete, effect};
    else {
        out.receipt =
            InvocationReceipt{InvocationKind::failed, effect, execution::Retry::correct_input};
        out.model_metadata_json =
            Json{{"recovery", std::move(recovery)}, {"code", payload["error_code"]}}.dump();
    }
    return out;
}
ToolFacetInvokeReply bad(std::string reason) {
    return *invocation_failure("invalid_arguments", "checklist", std::move(reason));
}
class ChecklistService final : public BuiltinService {
    Owner cursor_;
    ToolFacetInvokeReply run(std::string alias, Json args) noexcept {
        if (!args.is_object())
            return bad("Expected a JSON object.");
        auto previous = cursor_.show();
        auto* before = std::get_if<std::optional<Snapshot>>(&previous);
        if (!before)
            return *invocation_failure("handler_error", "checklist",
                                       "Checklist cursor unavailable.");
        if (alias == "upsert_checklist") {
            if (args.size() != 1 || !args.contains("plan") || !args["plan"].is_array() ||
                args["plan"].empty() || args["plan"].size() > 64)
                return bad("Provide only plan, an array of 1 to 64 steps.");
            std::vector<ProposedItem> items;
            for (auto const& row : args["plan"]) {
                auto path = "plan[" + std::to_string(items.size()) + "]";
                if (!row.is_object() || !row.contains("step") || !row["step"].is_string())
                    return bad(path + ".step must be text.");
                if (row.size() != 1 + row.contains("status"))
                    return bad(path + " allows only step and status.");
                if (row.contains("status") && row["status"] != "pending" &&
                    row["status"] != "in_progress" && row["status"] != "completed")
                    return bad(path + ".status must be pending, in_progress or completed.");
                items.push_back(
                    {row["step"].get<std::string>(),
                     row.contains("status") ? row["status"].get<std::string>() : "pending"});
            }
            auto result = cursor_.replace(std::move(items));
            if (auto* error = std::get_if<Failure>(&result)) {
                auto path = "plan[" + std::to_string(error->index) + "].step";
                return bad(path + (error->code == Code::duplicate
                                       ? " duplicates an existing step."
                                       : " must contain 1 to 1000 characters after trimming."));
            }
            auto& state = std::get<Snapshot>(result);
            auto payload = data(state);
            bool changed = !*before || data(**before)["plan"] != payload["plan"];
            payload["changed"] = changed;
            payload["cleared"] = !state.active;
            echo(payload, state, "upsert", changed);
            Json body = {{"changed", changed},
                         {"active", state.active},
                         {"done", state.done},
                         {"total", state.plan.size()},
                         {"cleared", !state.active}};
            return receipt("Checklist upserted:\n" + body.dump(), std::move(payload),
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
            auto* value = std::get_if<Marked>(&mark);
            if (!value)
                return bad("Check step against the current plan.");
            if (!value->snapshot)
                return receipt(
                    "No active checklist; it may already have completed and closed. Use upsert_checklist only if work remains.",
                    {{"changed", false},
                     {"step", step},
                     {"error", "no_active_checklist"},
                     {"error_code", "no_active_checklist"}},
                    ir::Effect::not_applied,
                    "The checklist may already have completed and closed. Use upsert_checklist only if work remains.");
            auto& state = *value->snapshot;
            auto payload = data(state);
            if (!value->found) {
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
            payload["changed"] = value->changed;
            payload["step"] = step;
            payload["cleared"] = value->cleared;
            echo(payload, state, "check", value->changed);
            Json body = {{"changed", value->changed},
                         {"step", step},
                         {"done", state.done},
                         {"total", state.plan.size()},
                         {"cleared", value->cleared}};
            std::string title = value->cleared   ? "Checklist completed and closed"
                                : value->changed ? "Checklist step checked"
                                                 : "Checklist step unchanged";
            return receipt(title + ":\n" + body.dump(), std::move(payload), ir::Effect::applied);
        }
        if (!args.empty())
            return bad(alias + " accepts no arguments.");
        if (alias == "read_checklist") {
            if (!*before)
                return receipt("No active checklist.",
                               {{"active", false},
                                {"plan", Json::array()},
                                {"done", 0},
                                {"total", 0},
                                {"markdown", ""}},
                               ir::Effect::none);
            auto payload = data(**before);
            return receipt("Checklist snapshot:\n" + payload.dump(), payload, ir::Effect::none);
        }
        if (alias != "close_checklist")
            return *invocation_failure("unknown_tool", "checklist", std::move(alias));
        auto result = cursor_.clear();
        auto* changed = std::get_if<bool>(&result);
        if (!changed)
            return *invocation_failure("handler_error", "checklist", "Checklist clear failed.");
        Json payload = {{"cleared", *changed}};
        std::string body =
            (*changed ? "Checklist cleared:\n" : "No active checklist:\n") + payload.dump();
        if (*changed) {
            if (*before) {
                auto retired = data(**before);
                retired["active"] = false;
                payload["retired_checklist"] = std::move(retired);
            }
            cleared(payload);
        }
        return receipt(std::move(body), std::move(payload), ir::Effect::applied);
    }

  public:
    bool idle() const noexcept override {
        return true;
    }
    void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept override {
        reply->finish(
            run(std::move(input.alias), Json::parse(input.arguments_json, nullptr, false)));
    }
};
}
std::unique_ptr<BuiltinService> make_checklist_service() noexcept {
    return std::make_unique<ChecklistService>();
}
}
