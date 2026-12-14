#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_io = ::pal::native_v1::execution::file_io;
template <> struct Reader<file_io::Request> {
    static std::optional<file_io::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_io::Request, file_commit::Bytes, std::uint64_t>(ctx, value);
    }
};
template <> struct Writer<file_io::Buffer> {
    static PyObject* to(ContextT&, file_io::Buffer const& value) {
        return PyBytes_FromStringAndSize(value.bytes.get(), static_cast<Py_ssize_t>(value.size));
    }
};
template <> struct Writer<file_io::Result> {
    static PyObject* to(ContextT& ctx, file_io::Result const& value) {
        return pack(ctx, static_cast<std::uint64_t>(value.stage),
                    static_cast<std::int64_t>(value.error), static_cast<std::uint64_t>(value.kind),
                    value.mtime_ns, value.file_size, value.data,
                    static_cast<std::uint64_t>(value.cancellation), value.work_started,
                    value.error ? std::string(uv_err_name(value.error)) : std::string{});
    }
};
}
template <> struct py_backend::converter<::pal::native_v1::execution::file_io::Request> {
    static optional<::pal::native_v1::execution::file_io::Request> from(context_t& ctx,
                                                                        PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_io::Request>(ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_io::Request>(std::move(*result));
    }
};
}
