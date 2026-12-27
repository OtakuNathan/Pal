#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "responses_usage.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes {

// Provider reporting is independent of semantic/replay admission. A
// malformed response can still have observed billable provider facts.
// Shape code supplies the frame's identity-object and terminal predicates;
// this owner retains only normalized counters and bounded diagnostics.
class ProviderReporting {
    ResponsesUsage usage_;
    ProviderResponseEvidence evidence_;
    std::optional<std::uint64_t> sequence_;
    bool changed_ = false;

    void identity_fact(std::string_view value, std::optional<std::string>* slot) {
        auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first == value.npos)
            return;
        value.remove_suffix(value.size() - value.find_last_not_of(" \t\r\n\v\f") - 1);
        value.remove_prefix(first);
        if (!*slot || **slot != value) {
            slot->emplace(std::string(value));
            changed_ = true;
        }
    }

  public:
    bool admit(JsonRead input) noexcept {

        std::uint64_t number;
        if (input->is_number_unsigned())
            number = input->get<std::uint64_t>();
        else if (input->is_number_integer()) {
            auto signed_number = input->get<std::int64_t>();
            if (signed_number < 0)
                return false;
            number = static_cast<std::uint64_t>(signed_number);
        } else if (input->is_boolean())
            number = input->get<bool>() ? 1 : 0;
        else
            return true;
        if (sequence_ && number <= *sequence_)
            return false;
        sequence_.emplace(number);
        return true;
    }
    void begin_frame() noexcept {
        changed_ = false;
    }
    bool changed() const noexcept {
        return changed_;
    }
    void identity(lease::access::shared_access<ProviderIdentity const> input) {

        identity_fact(input->generation, &evidence_.generation_id);
        identity_fact(input->model, &evidence_.returned_model);
        identity_fact(input->provider, &evidence_.actual_provider);
        identity_fact(input->tier, &evidence_.service_tier);
    }
    void observe_usage(JsonRead counters, bool terminal) {
        if (counters->is_object()) {
            (void)usage_.observe(transfer::move(counters), terminal);
            evidence_.usage.emplace(usage_.snapshot());
            changed_ = true;
        }
    }
    void observe_diagnostics(JsonRead input) {

        if (!input->is_object())
            return;
        ir::Json safe = ir::Json::object();
        for (auto key : {"type", "reason", "comparison_response_id"})
            if (auto found = input->find(key); found != input->end())
                wire_json::put(&safe, key, *found);
        evidence_.cache_diagnostics.emplace(transfer::move(safe));
        changed_ = true;
    }
    void report(JsonRead counters, JsonRead diagnostics, bool terminal) {
        observe_usage(transfer::move(counters), terminal);
        observe_diagnostics(transfer::move(diagnostics));
    }
    void object(JsonRead input, bool terminal, bool identity_object) {

        if (!input->is_object())
            return;
        if (identity_object) {
            auto read = [this, input](char const* key, std::optional<std::string>* slot) {
                if (auto field = input->find(key); field != input->end() && field->is_string())
                    identity_fact(field->get_ref<std::string const&>(), slot);
            };
            read("id", &evidence_.generation_id);
            read("model", &evidence_.returned_model);
            read("provider", &evidence_.actual_provider);
            read("service_tier", &evidence_.service_tier);
        }
        // Missing objects are absent facts, not two aliases of a static JSON
        // sentinel (which would mint independent simultaneous read roots).
        if (auto usage = input->find("usage"); usage != input->end())
            observe_usage(lease::access::make_ro(*usage), terminal);
        if (auto diagnostics = input->find("prompt_cache_diagnostics"); diagnostics != input->end())
            observe_diagnostics(lease::access::make_ro(*diagnostics));
    }
    ProviderIdentity reported_identity() const {
        return {evidence_.generation_id.value_or(""), evidence_.returned_model.value_or(""),
                evidence_.service_tier.value_or(""), evidence_.actual_provider.value_or("")};
    }
    ir::Usage usage() const {
        return usage_.snapshot();
    }
    ProviderResponseEvidence facts() const {
        return evidence_;
    }
    ProviderResponseEvidence take() noexcept {
        return std::exchange(evidence_, {});
    }
    Failure failed(Failure error) {
        return reported_failure(transfer::move(error), take());
    }
};
} // namespace pal::native_v1::model::shapes
