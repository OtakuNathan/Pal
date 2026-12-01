#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::execution::GateTicketNumber> {
  static optional<::pal::native_v1::execution::GateTicketNumber> from(context_t&, PyObject* value) {
    auto number = history_py_detail::integer(value);
    if(!number) return {};
    return optional<::pal::native_v1::execution::GateTicketNumber>({*number});
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::GateSubmission> {
  static PyObject* to(context_t&, ::pal::native_v1::execution::GateSubmission const& r) {
    return history_py_detail::checked(Py_BuildValue("(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.ticket.value)));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::GateSnapshot> {
  static PyObject* to(context_t&, ::pal::native_v1::execution::GateSnapshot const& r) {
    return history_py_detail::checked(Py_BuildValue("(iKOKKK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.readers),
                                                    r.writer ? Py_True : Py_False, static_cast<unsigned long long>(r.waiting_readers),
                                                    static_cast<unsigned long long>(r.waiting_writers), static_cast<unsigned long long>(r.lost_receivers)));
  }
};
}
