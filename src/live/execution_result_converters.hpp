#pragma once
namespace portal {
namespace execution_result_py_detail {
template <class E> optional<E> exact_enum(PyObject* value, unsigned first, unsigned last) {
    auto number = history_py_detail::integer(value);
    if (!number || *number < first || *number > last)
        return {};
    return optional<E>(static_cast<E>(*number));
}
inline bool tuple(PyObject* value, Py_ssize_t count) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == count;
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::ResultPolicyFacts> {
    static optional<::pal::native_v1::execution::ResultPolicyFacts> from(context_t&,
                                                                         PyObject* value) {
        using namespace ::pal::native_v1::execution;
        using namespace execution_result_py_detail;
        if (!tuple(value, 4))
            return {};
        auto kind = exact_enum<EffectKind>(PyTuple_GET_ITEM(value, 0), 0, 5);
        auto idempotency = exact_enum<Idempotency>(PyTuple_GET_ITEM(value, 1), 0, 2);
        auto retry = exact_enum<RetryPolicy>(PyTuple_GET_ITEM(value, 2), 0, 2);
        auto* required = PyTuple_GET_ITEM(value, 3);
        if (!kind || !idempotency || !retry || !PyBool_Check(required))
            return {};
        return optional<ResultPolicyFacts>({*kind, *idempotency, *retry, required == Py_True});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::ResultFacts> {
    static optional<::pal::native_v1::execution::ResultFacts> from(context_t&, PyObject* value) {
        using namespace ::pal::native_v1::execution;
        using namespace execution_result_py_detail;
        if (!tuple(value, 4))
            return {};
        auto source = exact_enum<ResultSource>(PyTuple_GET_ITEM(value, 0), 1, 5);
        auto* raw_effect = PyTuple_GET_ITEM(value, 1);
        auto* rejection = PyTuple_GET_ITEM(value, 2);
        auto* raw_retry = PyTuple_GET_ITEM(value, 3);
        if (!source || !PyBool_Check(rejection))
            return {};
        ResultFacts result{*source, {}, rejection == Py_True, {}};
        if (raw_effect != Py_None) {
            auto effect = exact_enum<Effect>(raw_effect, 0, 4);
            if (!effect)
                return {};
            result.receipt = *effect;
        }
        if (raw_retry != Py_None) {
            auto retry = exact_enum<Retry>(raw_retry, 0, 3);
            if (!retry)
                return {};
            result.explicit_retry = *retry;
        }
        return optional<ResultFacts>(result);
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::ResultPlan> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::ResultPlan const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iiiiiO)", static_cast<int>(r.code), static_cast<int>(r.route),
                          static_cast<int>(r.effect), static_cast<int>(r.validation_failure_effect),
                          static_cast<int>(r.failure_retry), r.report_effect ? Py_True : Py_False));
    }
};
}
