#pragma once
#include "output_geometry.hpp"

namespace portal::pal_live {
class ExecutionOutputRules {
    const bool supported_;

  public:
    explicit ExecutionOutputRules(unsigned version) noexcept : supported_(version == 1) {}
    int status() const noexcept {
        return supported_
                   ? 0
                   : static_cast<int>(::pal::native_v1::execution::OutputCode::invalid_request);
    }
    ::pal::native_v1::execution::PreviewPlan
    head_tail(::pal::native_v1::execution::HeadTailFacts facts) const noexcept {
        return supported_ ? ::pal::native_v1::execution::head_tail(facts)
                          : ::pal::native_v1::execution::PreviewPlan{
                                ::pal::native_v1::execution::OutputCode::invalid_request};
    }
    ::pal::native_v1::execution::SpillPlan
    spill(::pal::native_v1::execution::SpillFacts const& facts) const {
        return supported_ ? ::pal::native_v1::execution::spill(facts)
                          : ::pal::native_v1::execution::SpillPlan{
                                {::pal::native_v1::execution::OutputCode::invalid_request}};
    }
    ::pal::native_v1::execution::MetadataPlan
    project_metadata(::pal::native_v1::execution::PresentationFacts facts) const noexcept {
        return supported_ ? ::pal::native_v1::execution::metadata(facts)
                          : ::pal::native_v1::execution::MetadataPlan{
                                ::pal::native_v1::execution::OutputCode::invalid_request};
    }
};
}
