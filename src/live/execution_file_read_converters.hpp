#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_read = ::pal::native_v1::execution::file_read;
template <> struct Reader<file_read::Bounds> {
    static std::optional<file_read::Bounds> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_read::Bounds, std::string, std::string>(ctx, value);
    }
};
template <> struct Reader<file_read::Request> {
    static std::optional<file_read::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_read::Request, StoreNumber, file_commit::Bytes, std::string,
                         std::string, std::string,
                         std::optional<std::set<std::string, std::less<>>>,
                         std::optional<std::set<std::string, std::less<>>>,
                         std::vector<file_read::Bounds>, bool, bool>(ctx, value);
    }
};
struct FileReadObject {
    PyObject* value;
};
template <> struct Writer<FileReadObject> {
    static PyObject* to(ContextT&, FileReadObject value) {
        return Py_NewRef(value.value);
    }
};
template <> struct Writer<file_read::Result> {
    static PyObject* to(ContextT& ctx, file_read::Result const& result) {
        auto const& source = result.source;
        py_backend::object_ref blocks(checked(PyTuple_New(source.blocks.size)),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < source.blocks.size; ++i) {
            auto const& block = source.blocks.data[i];
            auto* value =
                block.beyond
                    ? pack(ctx, source.request.blocks[block.request_index].offset, block.end,
                           block.truncated, block.unchanged, true)
                    : pack(ctx, block.start, block.end, block.truncated, block.unchanged, false);
            PyTuple_SET_ITEM(blocks.get(), i, checked(value));
        }
        py_backend::object_ref spans(checked(PyTuple_New(result.spans.size)),
                                     py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < result.spans.size; ++i) {
            auto const& s = result.spans.data[i];
            PyTuple_SET_ITEM(spans.get(), i,
                             checked(pack(ctx, s[0], s[1], s[2], s[3], s[4], s[5], s[6])));
        }
        auto* first = source.normalized ? write(ctx, source.blocks.data[0].start)
                                        : write(ctx, source.request.default_offset);
        if (result.view == file_read::View::empty) {
            Py_XDECREF(first);
            first = write(ctx, std::int64_t{1});
        }
        py_backend::object_ref start(checked(first), py_backend::ref_policy::owned);
        const auto end = result.view == file_read::View::empty ? 0
                         : source.normalized ? source.blocks.data[source.normalized - 1].end
                                             : source.total;
        const bool show = result.view == file_read::View::beyond ||
                          (result.view == file_read::View::rendered &&
                           (source.request.multi || source.normalized > 1));
        return pack(
            ctx, static_cast<std::uint64_t>(source.failure),
            static_cast<std::uint64_t>(source.io.stage), static_cast<std::int64_t>(source.io.error),
            source.io.error ? std::string(uv_err_name(source.io.error)) : std::string{},
            source.io.data, static_cast<std::uint64_t>(result.view),
            std::string(source.digest.data(), source.digest.size()), source.total,
            FileReadObject{start.get()}, static_cast<std::int64_t>(end), source.bom, source.full,
            result.truncated, show, result.text, FileReadObject{blocks.get()},
            FileReadObject{spans.get()}, static_cast<std::uint64_t>(source.io.cancellation));
    }
};
}
template <> struct py_backend::converter<::pal::native_v1::execution::file_read::Request> {
    static optional<::pal::native_v1::execution::file_read::Request> from(context_t& ctx,
                                                                          PyObject* value) {
        auto result =
            logical_py_detail::read<::pal::native_v1::execution::file_read::Request>(ctx, value);
        if (!result)
            return {};
        return optional<::pal::native_v1::execution::file_read::Request>(std::move(*result));
    }
};
}
