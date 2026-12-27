#pragma once
#include "../checklist/owner.hpp"
#include <Python.h>
#include <lease/lease.hpp>

namespace portal::pal_live {
namespace checklist = ::pal::native_v1::checklist;
class ResidentChecklist {
    using Value = checklist::SerializedAdapterOwner;
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit ResidentChecklist(unsigned)
        : access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    checklist::Outcome<checklist::Snapshot> replace(std::vector<checklist::ProposedItem> plan) {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        return access_->replace(::pal::native_v1::transfer::move(plan));
    }
    checklist::Outcome<checklist::Marked> mark(std::string step) {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        return access_->mark(::pal::native_v1::transfer::move(step));
    }
    checklist::Outcome<std::optional<checklist::Snapshot>> show() const {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        auto access = access_.borrow_ro();
        return access->show();
    }
    checklist::Outcome<bool> clear() {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        return access_->clear();
    }
    checklist::Outcome<checklist::Prepared>
    prepare(::pal::native_v1::persistence::ModuleContribution input) const {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        return Value::prepare_restore(::pal::native_v1::transfer::move(input));
    }
    checklist::Outcome<bool> install(checklist::Prepared prepared) {
        if (!caller())
            return checklist::Failure{checklist::Code::wrong_owner};
        return access_->install(::pal::native_v1::transfer::move(prepared));
    }
};
}
