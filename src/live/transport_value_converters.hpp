#pragma once
#include <limits>
// Mechanical Portal value conversion at the Python boundary. Body and
// observation bytes are never hex-encoded or assembled into a JSON DOM.
namespace portal {
namespace transport_py_detail {
namespace h = ::pal::native_v1::http;
namespace w = ::pal::native_v1::ws;
inline bool tuple(PyObject* value, Py_ssize_t n) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == n;
}
inline optional<std::uint64_t> bound(PyObject* value, std::uint64_t limit) {
    auto n = history_py_detail::integer(value);
    if (!n || !*n || *n > limit)
        return {};
    return n;
}
inline optional<std::string> raw(PyObject* value) {
    if (!PyBytes_CheckExact(value))
        return {};
    return optional<std::string>(
        std::string(PyBytes_AS_STRING(value), static_cast<std::size_t>(PyBytes_GET_SIZE(value))));
}
inline optional<std::vector<h::Header>> headers_from(py_backend::context_t& ctx, PyObject* value) {
    if (!PyTuple_CheckExact(value))
        return {};
    std::vector<h::Header> result;
    result.reserve(PyTuple_GET_SIZE(value));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
        auto* pair = PyTuple_GET_ITEM(value, i);
        if (!tuple(pair, 2))
            return {};
        auto name = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(pair, 0));
        auto body = raw(PyTuple_GET_ITEM(pair, 1));
        if (!name || !body)
            return {};
        result.push_back({std::move(*name), std::move(*body)});
    }
    return optional<std::vector<h::Header>>(std::move(result));
}
inline PyObject* number(std::uint64_t value) {
    return PyLong_FromUnsignedLongLong(value);
}
inline PyObject* text(py_backend::context_t& ctx, std::string const& value) {
    return py_backend::converter<std::string>::to(ctx, value);
}
inline PyObject* bytes(std::string const& value) {
    return PyBytes_FromStringAndSize(value.data(), static_cast<Py_ssize_t>(value.size()));
}
template <class... Producers> PyObject* values(Producers... producers) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(sizeof...(Producers))),
                                  py_backend::ref_policy::owned);
    Py_ssize_t i = 0;
    ((PyTuple_SET_ITEM(result.get(), i++, history_py_detail::checked(producers()))), ...);
    return result.release();
}
inline PyObject* headers_to(py_backend::context_t& ctx, std::vector<h::Header> const& headers) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(headers.size())),
                                  py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < headers.size(); ++i) {
        auto const& header = headers[i];
        PyTuple_SET_ITEM(
            result.get(), i,
            values([&] { return text(ctx, header.name); }, [&] { return bytes(header.value); }));
    }
    return result.release();
}
template <class T> PyObject* failure(T const& f) {
    return values([&] { return number(static_cast<unsigned>(f.kind)); },
                  [&] { return number(static_cast<unsigned>(f.extent)); },
                  [&] { return PyLong_FromLong(f.transport_code); });
}
template <class Producer> PyObject* tagged(std::size_t tag, Producer payload) {
    return values([tag] { return number(tag); }, std::move(payload));
}
}

template <> struct py_backend::converter<::pal::native_v1::http::Request> {
    static optional<::pal::native_v1::http::Request> from(context_t& ctx, PyObject* value) {
        using namespace transport_py_detail;
        if (!tuple(value, 8) && !tuple(value, 9))
            return {};
        auto method = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto url = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto headers = headers_from(ctx, PyTuple_GET_ITEM(value, 2));
        auto* body = PyTuple_GET_ITEM(value, 3);
        auto framing = history_py_detail::integer(PyTuple_GET_ITEM(value, 4));
        auto timeout = bound(PyTuple_GET_ITEM(value, 5), std::numeric_limits<std::uint32_t>::max());
        auto response = bound(PyTuple_GET_ITEM(value, 6), std::numeric_limits<std::size_t>::max());
        if (!method || !url || !headers || !framing || *framing > 1 || !timeout || !response)
            return {};
        auto event = bound(PyTuple_GET_ITEM(value, 7), *response);
        if (!event)
            return {};
        h::Request result;
        result.method = std::move(*method);
        result.url = std::move(*url);
        result.headers = std::move(*headers);
        if (body != Py_None) {
            auto content = raw(body);
            if (!content)
                return {};
            result.body = std::move(*content);
        }
        result.framing = *framing ? h::Framing::auto_sse : h::Framing::bytes;
        result.timeout_ms = static_cast<std::uint32_t>(*timeout);
        result.max_response_bytes = static_cast<std::size_t>(*response);
        result.max_event_bytes = static_cast<std::size_t>(*event);
        if (PyTuple_GET_SIZE(value) == 9) {
            auto mode = history_py_detail::integer(PyTuple_GET_ITEM(value, 8));
            if (!mode || *mode > 1)
                return {};
            result.timeout_mode =
                *mode ? h::TimeoutMode::network_inactivity : h::TimeoutMode::total;
        }
        return optional<h::Request>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::http::Observation> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::http::Observation const& observation) {
        using namespace transport_py_detail;
        return tagged(observation.index(), [&] {
            return std::visit(
                [&](auto const& value) -> PyObject* {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, h::Head>)
                        return values([&] { return number(value.status); },
                                      [&] { return headers_to(ctx, value.headers); },
                                      [&] { return number(static_cast<unsigned>(value.framing)); });
                    else if constexpr (std::is_same_v<T, h::Chunk>)
                        return bytes(value.bytes);
                    else if constexpr (std::is_same_v<T, h::SseEvent>)
                        return values([&] { return text(ctx, value.event); },
                                      [&] { return text(ctx, value.id); },
                                      [&] { return bytes(value.data); },
                                      [&] {
                                          return value.retry_ms ? number(*value.retry_ms)
                                                                : Py_NewRef(Py_None);
                                      });
                    else if constexpr (std::is_same_v<T, h::Failure>)
                        return failure(value);
                    else
                        return Py_NewRef(Py_None);
                },
                observation);
        });
    }
};
template <> struct py_backend::converter<::pal::native_v1::ws::Connect> {
    static optional<::pal::native_v1::ws::Connect> from(context_t& ctx, PyObject* value) {
        using namespace transport_py_detail;
        if (!tuple(value, 6))
            return {};
        auto url = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto headers = headers_from(ctx, PyTuple_GET_ITEM(value, 1));
        auto* direct = PyTuple_GET_ITEM(value, 2);
        auto* ca = PyTuple_GET_ITEM(value, 3);
        auto timeout = bound(PyTuple_GET_ITEM(value, 4), std::numeric_limits<std::uint32_t>::max());
        auto maximum = bound(PyTuple_GET_ITEM(value, 5), std::numeric_limits<std::size_t>::max());
        if (!url || !headers || !PyBool_Check(direct) || !timeout || !maximum)
            return {};
        w::Connect result;
        result.url = std::move(*url);
        result.headers = std::move(*headers);
        result.proxy = direct == Py_True ? h::ProxyPolicy::direct : h::ProxyPolicy::environment;
        if (ca != Py_None) {
            auto text = converter<std::string>::from(ctx, ca);
            if (!text)
                return {};
            result.ca_bundle = std::move(*text);
        }
        result.timeout_ms = static_cast<std::uint32_t>(*timeout);
        result.max_message_bytes = static_cast<std::size_t>(*maximum);
        return optional<w::Connect>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::ws::Action> {
    static optional<::pal::native_v1::ws::Action> from(context_t&, PyObject* value) {
        using namespace transport_py_detail;
        if (!tuple(value, 2))
            return {};
        auto tag = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* arg = PyTuple_GET_ITEM(value, 1);
        if (!tag)
            return {};
        auto limit = std::numeric_limits<std::uint32_t>::max();
        switch (*tag) {
        case 0:
            if (arg == Py_None)
                return w::Action(w::Open{});
            break;
        case 1: {
            if (!tuple(arg, 3))
                return {};
            auto* kind = PyTuple_GET_ITEM(arg, 0);
            auto data = raw(PyTuple_GET_ITEM(arg, 1));
            auto timeout = bound(PyTuple_GET_ITEM(arg, 2), limit);
            if (!PyBool_Check(kind) || !data || !timeout)
                return {};
            return w::Action(w::Send{
                {kind == Py_True ? w::MessageKind::text : w::MessageKind::binary, std::move(*data)},
                static_cast<std::uint32_t>(*timeout)});
        }
        case 2: {
            auto timeout = bound(arg, limit);
            if (!timeout)
                return {};
            return w::Action(w::Receive{static_cast<std::uint32_t>(*timeout)});
        }
        case 3:
            if (arg == Py_None)
                return w::Action(w::Probe{});
            break;
        default:
            break;
        }
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::ws::Result> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::ws::Result const& result) {
        using namespace transport_py_detail;
        return tagged(result.index(), [&] {
            return std::visit(
                [&](auto const& value) -> PyObject* {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, w::Opened>)
                        return headers_to(ctx, value.headers);
                    else if constexpr (std::is_same_v<T, w::Message>)
                        return values(
                            [&] { return PyBool_FromLong(value.kind == w::MessageKind::text); },
                            [&] { return bytes(value.bytes); });
                    else if constexpr (std::is_same_v<T, w::Available>)
                        return PyBool_FromLong(value.open);
                    else if constexpr (std::is_same_v<T, w::Closed>)
                        return values(
                            [&] { return value.code ? number(*value.code) : Py_NewRef(Py_None); },
                            [&] { return text(ctx, value.reason); });
                    else if constexpr (std::is_same_v<T, w::Rejected>)
                        return values([&] { return number(value.status); },
                                      [&] { return headers_to(ctx, value.headers); },
                                      [&] { return bytes(value.body); },
                                      [&] { return PyBool_FromLong(value.body_complete); });
                    else if constexpr (std::is_same_v<T, w::Failure>)
                        return failure(value);
                    else
                        return Py_NewRef(Py_None);
                },
                result);
        });
    }
};
}
