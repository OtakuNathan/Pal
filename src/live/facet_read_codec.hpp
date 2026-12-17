#pragma once
namespace portal::image {
namespace read_view = pal_live::read_view;
template <> struct Codec<files::StoreNumber> {
    static optional<files::StoreNumber> from(PyObject* row) noexcept {
        auto number = Codec<files::Turn>::from(row);
        if (!number)
            return {};
        return files::StoreNumber{*number};
    }
};
template <> struct Codec<pal_live::exec::file_commit::Bytes> {
    static optional<pal_live::exec::file_commit::Bytes> from(PyObject* row) noexcept {
        if (!PyBytes_CheckExact(row))
            return {};
        return pal_live::exec::file_commit::Bytes{
            std::string(PyBytes_AS_STRING(row), PyBytes_GET_SIZE(row))};
    }
};
template <>
struct Codec<read_view::Bounds> : Record<read_view::Bounds, std::string, std::string> {};
template <>
struct Codec<read_view::Request>
    : Record<read_view::Request, files::StoreNumber, pal_live::exec::file_commit::Bytes,
             std::string, std::string, std::string, pal_live::Visible, pal_live::Visible,
             std::vector<read_view::Bounds>, bool, bool> {};
template <> struct Codec<pal_live::SourceTicket> {
    static Object to(pal_live::SourceTicket ticket) noexcept {
        return receipt(static_cast<unsigned>(ticket.code), ticket.id, ticket.fd, ticket.windowed);
    }
};
template <> struct Codec<pal_live::FileTicket> {
    static Object to(pal_live::FileTicket ticket) noexcept {
        return receipt(static_cast<unsigned>(ticket.code), ticket.id, ticket.fd);
    }
};
template <> struct Codec<pal_live::exec::file_io::Buffer> {
    static Object to(pal_live::exec::file_io::Buffer value) noexcept {
        if (value.size > static_cast<std::size_t>(PY_SSIZE_T_MAX))
            return Object(PyErr_NoMemory());
        return Object(
            PyBytes_FromStringAndSize(value.bytes.get(), static_cast<Py_ssize_t>(value.size)));
    }
};
template <> struct Codec<read_view::Result> {
    static Object to(read_view::Result result) noexcept {
        auto& source = result.source;
        auto blocks = sequence(source.blocks.size, [&](std::size_t i) {
            auto const& b = source.blocks[i];
            return b.beyond ? receipt(source.request.blocks[b.request_index].offset, b.end,
                                      b.truncated, b.unchanged, true)
                            : receipt(b.start, b.end, b.truncated, b.unchanged, false);
        });
        if (!blocks)
            return {};
        auto spans = sequence(result.spans.size, [&](std::size_t i) {
            return std::apply([](auto... fields) { return receipt(fields...); }, result.spans[i]);
        });
        if (!spans)
            return {};
        const bool empty = result.view == read_view::View::empty;
        auto first = empty               ? Codec<L>::to(1)
                     : source.normalized ? Codec<L>::to(source.blocks[0].start)
                                         : Codec<std::string>::to(source.request.default_offset);
        if (!first)
            return {};
        const auto end = empty               ? 0
                         : source.normalized ? source.blocks[source.normalized - 1].end
                                             : source.total;
        const bool show = result.view == read_view::View::beyond ||
                          (result.view == read_view::View::rendered &&
                           (source.request.multi || source.normalized > 1));
        return receipt(static_cast<unsigned>(source.failure),
                       static_cast<unsigned>(source.io.stage), source.io.error,
                       source.io.error ? std::string(uv_err_name(source.io.error)) : std::string{},
                       std::move(source.io.data), static_cast<unsigned>(result.view),
                       std::string(source.digest.data(), source.digest.size()), source.total,
                       std::move(first), end, source.bom, source.full, result.truncated, show,
                       std::move(result.text), std::move(blocks), std::move(spans),
                       static_cast<unsigned>(source.io.cancellation));
    }
};
template <> struct Codec<pal_live::ReadPoll> {
    static Object to(pal_live::ReadPoll poll) noexcept {
        return poll.result ? Codec<pal_live::ReadReceipt>::to(std::move(*poll.result))
                           : Object(Py_NewRef(Py_None));
    }
};
}
