#pragma once
#include "result_policy.hpp"
namespace portal::pal_live {
class ExecutionResultPolicy {
    using Policy = ::pal::native_v1::execution::ResultPolicy;
    const Policy policy_;

  public:
    explicit ExecutionResultPolicy(::pal::native_v1::execution::ResultPolicyFacts facts) noexcept
        : policy_(facts) {}
    int status() const noexcept {
        return static_cast<int>(policy_.status());
    }
    ::pal::native_v1::execution::ResultPlan
    decide(::pal::native_v1::execution::ResultFacts const& facts) const noexcept {
        return policy_.decide(facts);
    }
};
}
