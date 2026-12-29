#pragma once
#include <utility>
#include <span>
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include "review_state.hpp"

namespace pal::native_v1::memory::review_state {
// Presentation-only facts from the language edge. Notice has already passed
// the existing external-diagnostic redaction policy.
struct PanelFacts {
    std::string view, candidate, field, source_label, source_task, notice;
    bool append_notice, opening;
};
inline std::string_view field_label(std::string_view key) noexcept {
    static constexpr std::pair<std::string_view, std::string_view> labels[]{
        {"title", "Title"},   {"summary", "Body"},        {"search_text", "Search text"},
        {"topics", "Topics"}, {"situation", "Situation"}, {"task", "Task"},
        {"action", "Action"}, {"result", "Result"}};
    for (auto it = std::begin(labels); it != std::end(labels); ++it)
        if (it->first == key)
            return it->second;
    return {};
}
inline std::span<const std::string_view> panel_fields(bool is_case) {
    static_assert(proposal::star_fields.size() == 4);
    static constexpr std::string_view keys[]{"title",
                                             "summary",
                                             "search_text",
                                             "topics",
                                             proposal::star_fields[0],
                                             proposal::star_fields[1],
                                             proposal::star_fields[2],
                                             proposal::star_fields[3]};
    return std::span{keys}.first(is_case ? std::size(keys) : 4);
}
inline Json panel_button(std::string label, std::string decision, std::string candidate,
                         std::string field) {
    return Json{{"label", transfer::move(label)},
                {"decision", transfer::move(decision)},
                {"candidate", transfer::move(candidate)},
                {"field", transfer::move(field)}};
}
inline Json panel_button(std::string label, std::string decision, std::string candidate) {
    return panel_button(transfer::move(label), transfer::move(decision), transfer::move(candidate),
                        {});
}

inline std::string join_topics(Json const* values, std::string_view separator) {
    std::string result;
    bool first = true;
    for (auto value = (*values).cbegin(); value != (*values).cend(); ++value) {
        if (!first)
            result += separator;
        first = false;
        result += value->get<std::string>();
    }
    return result;
}
inline Reply project_panel(std::string raw, PanelFacts facts) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    auto batch = state->value.at("batch_id").get<std::string>();
    std::string body, mode;
    Json rows = Json::array(), items = Json::array(), inputs = Json::array();
    auto diagnostics = state->value.at("diagnostics").size();
    auto append_diagnostics = [body = &body, diagnostics] {
        if (diagnostics)
            *body += "\nExtraction normalized or skipped " + std::to_string(diagnostics) +
                     " format issues.";
    };
    auto const* result = &state->value.at("result");
    if (state->phase == S::Completed) {
        auto invalid = result->find("invalidated");
        if (invalid != result->end() && proposal::truthy(&*invalid))
            body.assign(
                "This proposal was invalidated by explicit forgetting; it was not submitted.");
        else {
            std::string accepted = "0", skipped = "0";
            for (auto [key, out] :
                 {std::pair{"accepted", &accepted}, std::pair{"skipped", &skipped}}) {
                auto it = result->find(key);
                if (it != result->end()) {
                    if (!it->is_number_integer())
                        return malformed();
                    out->assign(it->dump());
                }
            }
            body.assign("Memory review complete: " + accepted + " accepted, " + skipped +
                        " skipped.");
        }
        append_diagnostics();
        mode.assign(facts.opening ? "reply" : "interactive_resolve");
    } else {
        auto pending = count(&*state, "pending"), accepted = count(&*state, "accepted"),
             skipped = count(&*state, "skipped");
        auto const* drafts = &state->value.at("drafts");
        body.assign(
            "Memory proposals: " + std::to_string(pending) + " pending · " +
            std::to_string(accepted) + " accepted · " + std::to_string(skipped) +
            " rejected\nReview one candidate at a time. Nothing is saved until final submission.");
        body += "\nBatch: " + batch + "\nReopen: /memory_review " + batch;
        if (!facts.source_label.empty())
            body += "\nSource: " + facts.source_label;
        append_diagnostics();
        if (facts.append_notice)
            body += "\n" + facts.notice;
        bool editing = facts.view == "edit" || facts.view == "field";
        auto requested = editing || facts.view == "view"
                             ? read_range::first(drafts->begin(), drafts->end(),
                                                 [candidate = std::string_view(facts.candidate)](
                                                     Json const* item) {
                                                     return item->at("candidate_id") == candidate;
                                                 })
                             : drafts->end();
        auto selected = requested == drafts->end()
                            ? read_range::first(drafts->begin(), drafts->end(),
                                                [](Json const* item) {
                                                    return item->at("decision") == "pending";
                                                })
                            : requested;
        if (selected != drafts->end()) {
            body += "\nCandidate " + std::to_string(std::distance(drafts->begin(), selected) + 1) +
                    " of " + std::to_string(drafts->size());
            auto const* content = &selected->at("content");
            auto title = content->at("title").get<std::string>();
            auto cid = selected->at("candidate_id").get<std::string>();
            auto fields = panel_fields(content->at("kind") == "case");
            if (editing) {
                if (facts.view == "field" &&
                    std::ranges::find(fields, facts.field) != fields.end()) {
                    std::string value;
                    if (facts.field == "topics")
                        value.assign(join_topics(&content->at("topics"), "\n"));
                    else if (std::ranges::any_of(proposal::star_fields,
                                                 [field = std::string_view(facts.field)](auto key) {
                                                     return field == key;
                                                 }))
                        value.assign(content->at("star").at(facts.field).get<std::string>());
                    else
                        value.assign(content->at(facts.field).get<std::string>());
                    inputs.push_back(Json{{"input_id", "value"},
                                          {"label", field_label(facts.field)},
                                          {"value", transfer::move(value)},
                                          {"submit", panel_button("Save changes", "save",
                                                                  facts.candidate, facts.field)}});
                } else {
                    for (auto key : fields)
                        rows.push_back(
                            Json::array({panel_button(std::string(field_label(key)), "field",
                                                      facts.candidate, std::string(key))}));
                }
                rows.push_back(Json::array({panel_button("Back", "view", facts.candidate)}));
                body += "\nEditing: " + title;
            } else {
                auto decision = selected->at("decision").get<std::string>();
                std::string label = decision == "pending"    ? "Pending"
                                    : decision == "accepted" ? "Accepted"
                                                             : "Rejected";
                if (selected->at("edited").get<bool>())
                    label += " · Edited";
                auto task = std::exchange(facts.source_task, {});
                if (task.empty()) {
                    auto found = content->find("task_id");
                    if (found != content->end() && proposal::truthy(&*found)) {
                        if (!found->is_string())
                            return malformed();
                        task.assign(found->get<std::string>());
                    }
                }
                std::string detail = task.empty() ? "Scope: system" : "Scope: task · " + task;
                detail += "\n\n" + content->at("summary").get<std::string>() +
                          "\n\nTopics: " + join_topics(&content->at("topics"), ", ");
                if (auto star = content->find("star");
                    star != content->end() && proposal::truthy(&*star)) {
                    if (!star->is_object())
                        return malformed();
                    for (auto it = star->begin(); it != star->end(); ++it) {
                        auto caption = field_label(it.key());
                        if (caption.empty() || !it->is_string())
                            return malformed();
                        detail += "\n\n" + std::string(caption) + ":\n" + it->get<std::string>();
                    }
                }
                if (auto why = content->find("why_durable");
                    why != content->end() && proposal::truthy(&*why)) {
                    if (!why->is_string())
                        return malformed();
                    detail += "\n\nReason to retain: " + why->get<std::string>();
                }
                detail += "\n\nSearch text:\n" + content->at("search_text").get<std::string>() +
                          "\n\nSource excerpt / retrieval context:\n" +
                          content->at("source_excerpt").get<std::string>();
                items.push_back(Json{
                    {"item_id", cid},
                    {"title", cid + " · " + content->at("kind").get<std::string>() + " · " + title},
                    {"text", transfer::move(detail)},
                    {"state", transfer::move(label)},
                    {"buttons", Json::array({Json::array({panel_button("Accept", "accept", cid),
                                                          panel_button("Reject", "skip", cid),
                                                          panel_button("Edit", "edit", cid)})})}});
                if (!pending)
                    rows.push_back(
                        Json::array({panel_button("Back to final review", "overview", {}, {})}));
            }
        } else {
            body +=
                "\n\nFinal review — submit the accepted items together, or revisit a candidate.";
            rows.push_back(Json::array({panel_button(
                accepted ? "Submit accepted items" : "Finish without saving", "submit", {}, {})}));
            for (auto draft = (*drafts).cbegin(); draft != (*drafts).cend(); ++draft) {
                auto cid = draft->at("candidate_id").get<std::string>();
                body += "\n" + cid + " · " +
                        (draft->at("decision") == "accepted" ? "Accepted" : "Rejected") + " · " +
                        draft->at("content").at("title").get<std::string>();
                rows.push_back(Json::array({panel_button("Review " + cid, "view", cid)}));
            }
        }
        mode.assign(facts.opening ? "interactive_open" : "interactive_update");
    }
    Json panel{{"batch_id", transfer::move(batch)}, {"revision", std::to_string(state->revision)},
               {"mode", transfer::move(mode)},      {"text", transfer::move(body)},
               {"buttons", transfer::move(rows)},   {"items", transfer::move(items)},
               {"inputs", transfer::move(inputs)}};
    return {Code::ok, {}, panel.dump()};
}
}
