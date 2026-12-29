#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_commit = ::pal::native_v1::execution::file_commit;
template <> struct Reader<file_commit::Bytes> {
    static std::optional<file_commit::Bytes> from(ContextT&, PyObject* value) {
        if (!PyBytes_CheckExact(value))
            return {};
        return file_commit::Bytes{std::string(PyBytes_AS_STRING(value),
                                              static_cast<std::size_t>(PyBytes_GET_SIZE(value)))};
    }
};
template <> struct Reader<file_commit::Request> {
    static std::optional<file_commit::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_commit::Request, file_commit::Bytes, file_commit::Bytes,
                         std::uint64_t, std::optional<file_commit::Bytes>, file_commit::Bytes,
                         bool>(ctx, value);
    }
};
template <> struct Writer<file_commit::Result> {
    static PyObject* to(ContextT& ctx, file_commit::Result const& value) {
        return pack(
            ctx, static_cast<std::uint64_t>(value.stage), static_cast<std::int64_t>(value.uv_error),
            static_cast<std::int64_t>(value.system_error), value.applied, value.directory_synced,
            static_cast<std::uint64_t>(value.cancellation), value.work_started,
            value.uv_error ? std::string(uv_err_name(value.uv_error)) : std::string{});
    }
};
}
template <> struct py_backend::converter<::pal::native_v1::execution::file_commit::Request> {
    static optional<::pal::native_v1::execution::file_commit::Request> from(context_t& ctx,
                                                                            PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_commit::Request>(ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_commit::Request>(std::move(*result));
    }
};
}
