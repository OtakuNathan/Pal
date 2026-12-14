#pragma once
namespace portal {
namespace output_py_detail {
using namespace ::pal::native_v1::execution;
inline bool tuple(PyObject* value, Py_ssize_t size) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == size;
}
template <std::size_t N> std::optional<std::array<Position, N>> counters(PyObject* value) {
    if (!tuple(value, N))
        return {};
    std::array<Position, N> result{};
    for (std::size_t i = 0; i < N; ++i) {
        auto counter = history_py_detail::integer(PyTuple_GET_ITEM(value, i));
        if (!counter)
            return {};
        result[i] = *counter;
    }
    return result;
}
inline PyObject* segments(PreviewPlan const& p) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(p.count)),
                                  py_backend::ref_policy::owned);
    for (unsigned i = 0; i < p.count; ++i) {
        auto const& s = p.segments[i];
        PyTuple_SET_ITEM(result.get(), i,
                         history_py_detail::checked(
                             Py_BuildValue("(KKK)", static_cast<unsigned long long>(s.begin),
                                           static_cast<unsigned long long>(s.end),
                                           static_cast<unsigned long long>(s.display_begin))));
    }
    return result.release();
}
inline PyObject* spans(std::vector<Span> const& items) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(items.size())),
                                  py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < items.size(); ++i) {
        auto const& s = items[i];
        PyTuple_SET_ITEM(result.get(), i,
                         history_py_detail::checked(
                             Py_BuildValue("(KKKKKKK)", static_cast<unsigned long long>(s.begin),
                                           static_cast<unsigned long long>(s.end),
                                           static_cast<unsigned long long>(s.start_line),
                                           static_cast<unsigned long long>(s.end_line),
                                           static_cast<unsigned long long>(s.visible_begin),
                                           static_cast<unsigned long long>(s.visible_end),
                                           static_cast<unsigned long long>(s.line_length))));
    }
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::HeadTailFacts> {
    static optional<::pal::native_v1::execution::HeadTailFacts> from(context_t&, PyObject* value) {
        auto facts = output_py_detail::counters<3>(value);
        if (!facts)
            return {};
        return optional<::pal::native_v1::execution::HeadTailFacts>(
            {(*facts)[0], (*facts)[1], (*facts)[2]});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SpillFacts> {
    static optional<::pal::native_v1::execution::SpillFacts> from(context_t&, PyObject* value) {
        using namespace ::pal::native_v1::execution;
        if (!output_py_detail::tuple(value, 6))
            return {};
        std::array<Position, 5> nums{};
        for (unsigned i = 0; i < 5; ++i) {
            auto n = history_py_detail::integer(PyTuple_GET_ITEM(value, i));
            if (!n)
                return {};
            nums[i] = *n;
        }
        auto* spans = PyTuple_GET_ITEM(value, 5);
        if (!PyTuple_CheckExact(spans))
            return {};
        SpillFacts result{nums[0], nums[1], nums[2], nums[3], nums[4], {}};
        result.spans.reserve(PyTuple_GET_SIZE(spans));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(spans); ++i) {
            auto item = output_py_detail::counters<7>(PyTuple_GET_ITEM(spans, i));
            if (!item)
                return {};
            auto const& s = *item;
            result.spans.push_back({s[0], s[1], s[2], s[3], s[4], s[5], s[6]});
        }
        return optional<SpillFacts>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::PresentationFacts> {
    static optional<::pal::native_v1::execution::PresentationFacts> from(context_t&,
                                                                         PyObject* value) {
        using namespace ::pal::native_v1::execution;
        if (!output_py_detail::tuple(value, 8))
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto effect = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!kind || *kind < 1 || *kind > 3 || !effect || *effect > 4)
            return {};
        std::array<bool, 6> flags{};
        for (unsigned i = 0; i < 6; ++i) {
            auto* b = PyTuple_GET_ITEM(value, 2 + i);
            if (!PyBool_Check(b))
                return {};
            flags[i] = b == Py_True;
        }
        return optional<PresentationFacts>({static_cast<PresentationKind>(*kind),
                                            static_cast<::pal::native_v1::ir::Effect>(*effect),
                                            flags[0], flags[1], flags[2], flags[3], flags[4],
                                            flags[5]});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::PreviewPlan> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::PreviewPlan const& p) {
        return history_py_detail::checked(Py_BuildValue(
            "(iiKN)", static_cast<int>(p.code), static_cast<int>(p.kind),
            static_cast<unsigned long long>(p.characters), output_py_detail::segments(p)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SpillPlan> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::SpillPlan const& r) {
        py_backend::object_ref segments(output_py_detail::segments(r.preview),
                                        py_backend::ref_policy::owned);
        py_backend::object_ref spans(output_py_detail::spans(r.spans),
                                     py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue(
            "(iiKNiN)", static_cast<int>(r.preview.code), static_cast<int>(r.preview.kind),
            static_cast<unsigned long long>(r.preview.characters), segments.release(),
            static_cast<int>(r.proof), spans.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::MetadataPlan> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::MetadataPlan const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iI)", static_cast<int>(r.code), r.fields));
    }
};
}
