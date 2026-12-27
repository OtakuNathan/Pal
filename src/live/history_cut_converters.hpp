#pragma once
#include "history_py_checked.hpp"
// Included after the pinned Portal Python backend declares converter<T>.
// Mechanical tuple conversion at the compatibility edge only.
namespace portal {
using HistoryStamp = ::pal::native_v1::history::OwnerStamp;
using HistoryTicket = ::pal::native_v1::history::Ticket;
using HistoryReadReceipt = ::pal::native_v1::history::ReadReceipt;
using HistoryPrepareReceipt = ::pal::native_v1::history::PrepareReceipt;
namespace history_py_detail {
inline optional<std::uint64_t> integer(PyObject* value) {
    if (!PyLong_CheckExact(value))
        return {};
    auto n = PyLong_AsUnsignedLongLong(value);
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return {};
    }
    return optional<std::uint64_t>(n);
}
}
template <> struct py_backend::converter<HistoryStamp> {
    static optional<HistoryStamp> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 6)
            return {};
        auto inc = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto cut = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!inc || !cut)
            return {};
        std::uint64_t n[4];
        for (unsigned i = 0; i < 4; ++i) {
            auto parsed = history_py_detail::integer(PyTuple_GET_ITEM(value, i + 2));
            if (!parsed)
                return {};
            n[i] = *parsed;
        }
        return optional<HistoryStamp>(
            HistoryStamp{std::move(*inc), std::move(*cut), n[0], n[1], n[2], n[3]});
    }
    static PyObject* to(context_t& ctx, HistoryStamp const& s) {
        py_backend::object_ref tuple(history_py_detail::checked(PyTuple_New(6)),
                                     py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(tuple.get(), 0, converter<std::string>::to(ctx, s.incarnation));
        PyTuple_SET_ITEM(tuple.get(), 1, converter<std::string>::to(ctx, s.cut_id));
        const std::uint64_t n[] = {s.whole, s.intra, s.revision, s.generation};
        for (unsigned i = 0; i < 4; ++i)
            PyTuple_SET_ITEM(tuple.get(), i + 2,
                             history_py_detail::checked(PyLong_FromUnsignedLongLong(n[i])));
        return tuple.release();
    }
};
template <> struct py_backend::converter<HistoryTicket> {
    static optional<HistoryTicket> from(context_t&, PyObject* value) {
        auto ticket = history_py_detail::integer(value);
        if (!ticket)
            return {};
        return optional<HistoryTicket>(HistoryTicket{*ticket});
    }
};
template <> struct py_backend::converter<HistoryReadReceipt> {
    static PyObject* to(context_t& ctx, HistoryReadReceipt const& result) {
        auto* stamp =
            result.stamp ? converter<HistoryStamp>::to(ctx, *result.stamp) : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(result.status), stamp));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::CheckpointFacts> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::CheckpointFacts const& result) {
        py_backend::object_ref stamp(result.stamp ? converter<HistoryStamp>::to(ctx, *result.stamp)
                                                  : Py_NewRef(Py_None),
                                     py_backend::ref_policy::owned);
        py_backend::object_ref run(
            result.abandoned
                ? history_py_detail::checked(Py_BuildValue(
                      "(Ni)", converter<std::string>::to(ctx, result.abandoned->run_id),
                      static_cast<int>(result.abandoned->phase)))
                : Py_NewRef(Py_None),
            py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(result.status),
                                                        stamp.release(), run.release()));
    }
};
template <> struct py_backend::converter<HistoryPrepareReceipt> {
    static PyObject* to(context_t&, HistoryPrepareReceipt const& result) {
        return history_py_detail::checked(
            Py_BuildValue("(iK)", static_cast<int>(result.status),
                          static_cast<unsigned long long>(result.ticket.value)));
    }
};
namespace history_py_detail {
inline PyObject* run_view(py_backend::context_t& ctx,
                          std::optional<::pal::native_v1::history::RunView> const& view) {
    if (!view)
        return Py_NewRef(Py_None);
    py_backend::object_ref tuple(checked(PyTuple_New(3)), py_backend::ref_policy::owned);
    PyTuple_SET_ITEM(tuple.get(), 0, checked(PyLong_FromLong(static_cast<int>(view->phase))));
    PyTuple_SET_ITEM(tuple.get(), 1,
                     py_backend::converter<std::string>::to(ctx, view->candidate_id));
    PyTuple_SET_ITEM(tuple.get(), 2,
                     checked(PyLong_FromUnsignedLongLong(view->committed_revision)));
    return tuple.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::RunReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::RunReceipt const& result) {
        return history_py_detail::checked(Py_BuildValue(
            "(iN)", static_cast<int>(result.status), history_py_detail::run_view(ctx, result.run)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::PublishReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::PublishReceipt const& result) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(result.status),
                          history_py_detail::run_view(ctx, result.reset_run)));
    }
};
}
