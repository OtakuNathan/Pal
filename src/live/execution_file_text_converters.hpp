#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_text = ::pal::native_v1::execution::file_text;
template <> struct Reader<file_text::Edit> {
    static std::optional<file_text::Edit> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_text::Edit, file_commit::Bytes, file_commit::Bytes, bool, bool>(
            ctx, value);
    }
};
template <> struct Reader<file_text::Request> {
    static std::optional<file_text::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_text::Request, std::uint64_t, std::string, file_commit::Bytes,
                         file_commit::Bytes, bool, Ranges, std::vector<file_text::Edit>>(ctx,
                                                                                         value);
    }
};
template <class T> struct Writer<file_text::List<T>> {
    static PyObject* to(ContextT& ctx, file_text::List<T> const& values) {
        py_backend::object_ref result(checked(PyTuple_New(values.size)),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < values.size; ++i)
            PyTuple_SET_ITEM(result.get(), i, checked(write(ctx, values.items()[i])));
        return result.release();
    }
};
template <> struct Writer<file_text::EditFailure> {
    static PyObject* to(ContextT& ctx, file_text::EditFailure const& value) {
        return pack(ctx, static_cast<std::uint64_t>(value.error),
                    static_cast<std::uint64_t>(value.match_count), value.required, value.current,
                    value.conflicts);
    }
};
template <> struct Writer<file_read::Array<file_text::EditFailure>> {
    static PyObject* to(ContextT& ctx, file_read::Array<file_text::EditFailure> const& values) {
        py_backend::object_ref result(checked(PyTuple_New(values.size)),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < values.size; ++i)
            PyTuple_SET_ITEM(result.get(), i, checked(write(ctx, values.data[i])));
        return result.release();
    }
};
template <> struct Writer<file_text::Result> {
    static PyObject* to(ContextT& ctx, file_text::Result const& value) {
        return pack(
            ctx, static_cast<std::uint64_t>(value.stage), static_cast<std::int64_t>(value.error),
            value.content, value.patch, std::string(value.before_digest.data(), 64),
            std::string(value.after_digest.data(), 64), value.total,
            static_cast<std::uint64_t>(value.match_count), value.applied, value.failures,
            value.standalone, value.inherited, static_cast<std::uint64_t>(value.cancellation));
    }
};
namespace file_mutation = ::pal::native_v1::execution::file_mutation;
template <> struct Reader<file_mutation::Request> {
    static std::optional<file_mutation::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_mutation::Request, StoreNumber, GrantQuery, file_io::Request,
                         file_text::Request, file_commit::Request>(ctx, value);
    }
};
template <> struct Reader<file_mutation::HelperClaim> {
    static std::optional<file_mutation::HelperClaim> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_mutation::HelperClaim, std::uint64_t>(ctx, value);
    }
};
template <> struct Reader<file_mutation::HelperCompletion> {
    static std::optional<file_mutation::HelperCompletion> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_mutation::HelperCompletion, std::uint64_t, std::uint64_t, bool>(
            ctx, value);
    }
};
template <> struct Writer<file_mutation::Result> {
    static PyObject* to(ContextT& ctx, file_mutation::Result const& value) {
        if (!value.context)
            return pack(ctx, static_cast<std::uint64_t>(file_mutation::Failure::cancelled),
                        std::uint64_t{0}, false,
                        file_commit::Result{file_commit::Stage::cancelled, UV_ECANCELED, 0, false,
                                            false, value.cancellation},
                        file_text::Result{}, Ranges{}, std::vector<std::string>{}, std::uint64_t{0},
                        std::int64_t{0});
        auto const& result = *value.context;
        static const std::vector<std::string> empty;
        auto const& parents = result.grant ? result.grant->result_ids : empty;
        return pack(ctx, static_cast<std::uint64_t>(result.failure),
                    static_cast<std::uint64_t>(result.owner_code), result.created, result.effect,
                    result.plan, *result.coverage(), parents,
                    static_cast<std::uint64_t>(result.observation.stage),
                    static_cast<std::int64_t>(result.observation.error));
    }
};

template <> struct Writer<file_mutation::Claimed> {
    static PyObject* to(ContextT& ctx, file_mutation::Claimed const& value) {
        return pack(ctx, value.accepted, value.refusal);
    }
};
template <> struct Writer<file_mutation::Prepared> {
    static PyObject* to(ContextT& ctx, file_mutation::Prepared const& value) {
        return pack(ctx, value.intent, value.expected, value.before, value.plan, value.covered,
                    value.parents, value.refusal);
    }
};

}
template <> struct py_backend::converter<::pal::native_v1::execution::file_text::Request> {
    static optional<::pal::native_v1::execution::file_text::Request> from(context_t& ctx,
                                                                          PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_text::Request>(ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_text::Request>(std::move(*result));
    }
};
}

namespace portal {
template <> struct py_backend::converter<::pal::native_v1::execution::file_mutation::Request> {
    static optional<::pal::native_v1::execution::file_mutation::Request> from(context_t& ctx,
                                                                              PyObject* value) {
        auto result = logical_py_detail::read<::pal::native_v1::execution::file_mutation::Request>(
            ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_mutation::Request>(std::move(*result));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::file_mutation::HelperCompletion> {
    static optional<::pal::native_v1::execution::file_mutation::HelperCompletion>
    from(context_t& ctx, PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_mutation::HelperCompletion>(
                ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_mutation::HelperCompletion>(
            std::move(*result));
    }
};

template <> struct py_backend::converter<::pal::native_v1::execution::file_mutation::HelperClaim> {
    static optional<::pal::native_v1::execution::file_mutation::HelperClaim> from(context_t& ctx,
                                                                                  PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_mutation::HelperClaim>(ctx,
                                                                                             value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_mutation::HelperClaim>(
            std::move(*result));
    }
};

}
