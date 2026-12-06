#pragma once
namespace portal {
namespace rank_py_detail {
using namespace ::pal::native_v1::execution::search;
using catalog_py_detail::tuple;
using catalog_py_detail::strings;
using catalog_py_detail::text;
inline optional<Policy> policy(py_backend::context_t& ctx, PyObject* value) {
    if (!tuple(value, 8))
        return {};
    std::array<Words, 7> fields;
    for (unsigned i = 0; i < fields.size(); ++i) {
        auto words = strings(ctx, PyTuple_GET_ITEM(value, i));
        if (!words)
            return {};
        fields[i] = std::move(*words);
    }
    auto* groups = PyTuple_GET_ITEM(value, 7);
    if (!PyTuple_CheckExact(groups))
        return {};
    Policy result{
        std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]),
        std::move(fields[4]), std::move(fields[5]), std::move(fields[6]), {}};
    result.fuzzy_groups.reserve(PyTuple_GET_SIZE(groups));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(groups); ++i) {
        auto words = strings(ctx, PyTuple_GET_ITEM(groups, i));
        if (!words)
            return {};
        result.fuzzy_groups.push_back(std::move(*words));
    }
    return optional<Policy>(std::move(result));
}
inline optional<Record> record(py_backend::context_t& ctx, PyObject* value) {
    if (!tuple(value, 14))
        return {};
    std::array<std::string, 3> labels;
    for (unsigned i = 0; i < labels.size(); ++i) {
        auto s = text(ctx, PyTuple_GET_ITEM(value, i));
        if (!s)
            return {};
        labels[i] = std::move(*s);
    }
    std::array<Words, 9> fields;
    for (unsigned i = 0; i < fields.size(); ++i) {
        auto words = strings(ctx, PyTuple_GET_ITEM(value, i + 3));
        if (!words)
            return {};
        fields[i] = std::move(*words);
    }
    Record result{std::move(labels[0]),
                  std::move(labels[1]),
                  std::move(labels[2]),
                  std::move(fields[0]),
                  std::move(fields[1]),
                  std::move(fields[2]),
                  std::move(fields[3]),
                  std::move(fields[4]),
                  std::move(fields[5]),
                  std::move(fields[6]),
                  std::move(fields[7]),
                  std::move(fields[8]),
                  {},
                  {}};
    auto* rules = PyTuple_GET_ITEM(value, 12);
    auto* intents = PyTuple_GET_ITEM(value, 13);
    if (!PyTuple_CheckExact(rules) || !PyTuple_CheckExact(intents))
        return {};
    result.rules.reserve(PyTuple_GET_SIZE(rules));
    result.intents.reserve(PyTuple_GET_SIZE(intents));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rules); ++i) {
        auto* entry = PyTuple_GET_ITEM(rules, i);
        if (!tuple(entry, 3))
            return {};
        auto requires_any = strings(ctx, PyTuple_GET_ITEM(entry, 0));
        auto terms = strings(ctx, PyTuple_GET_ITEM(entry, 1));
        auto domain_terms = strings(ctx, PyTuple_GET_ITEM(entry, 2));
        if (!requires_any || !terms || !domain_terms)
            return {};
        result.rules.push_back(
            {std::move(*requires_any), std::move(*terms), std::move(*domain_terms)});
    }
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(intents); ++i) {
        auto* entry = PyTuple_GET_ITEM(intents, i);
        if (!tuple(entry, 2))
            return {};
        auto words = strings(ctx, PyTuple_GET_ITEM(entry, 0));
        auto leading = strings(ctx, PyTuple_GET_ITEM(entry, 1));
        if (!words || !leading)
            return {};
        result.intents.push_back({std::move(*words), std::move(*leading)});
    }
    return optional<Record>(std::move(result));
}
inline PyObject* rows(py_backend::context_t& ctx, std::vector<Ranked> const& values) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(values.size())),
                                  py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i) {
        auto const& row = values[i];
        py_backend::object_ref alias(
            history_py_detail::checked(py_backend::converter<std::string>::to(ctx, row.alias)),
            py_backend::ref_policy::owned);
        py_backend::object_ref matched(catalog_py_detail::strings_to(ctx, row.matched),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref unmatched(catalog_py_detail::strings_to(ctx, row.unmatched),
                                         py_backend::ref_policy::owned);
        py_backend::object_ref sources(catalog_py_detail::strings_to(ctx, row.sources),
                                       py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            result.get(), i,
            history_py_detail::checked(Py_BuildValue(
                "(NKINNON)", alias.release(), static_cast<unsigned long long>(row.score), row.tier,
                matched.release(), unmatched.release(), row.show_evidence ? Py_True : Py_False,
                sources.release())));
    }
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::search::Manifest> {
    static optional<::pal::native_v1::execution::search::Manifest> from(context_t& ctx,
                                                                        PyObject* value) {
        using namespace ::pal::native_v1::execution::search;
        if (!rank_py_detail::tuple(value, 3))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto policy = rank_py_detail::policy(ctx, PyTuple_GET_ITEM(value, 1));
        auto* rows = PyTuple_GET_ITEM(value, 2);
        if (!generation || !policy || !PyTuple_CheckExact(rows))
            return {};
        Manifest result{*generation, std::move(*policy), {}};
        result.records.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto row = rank_py_detail::record(ctx, PyTuple_GET_ITEM(rows, i));
            if (!row)
                return {};
            result.records.push_back(std::move(*row));
        }
        return optional<Manifest>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::search::Query> {
    static optional<::pal::native_v1::execution::search::Query> from(context_t& ctx,
                                                                     PyObject* value) {
        using namespace ::pal::native_v1::execution::search;
        if (!rank_py_detail::tuple(value, 6))
            return {};
        std::array<std::string, 3> labels;
        std::array<Words, 3> fields;
        for (unsigned i = 0; i < 3; ++i) {
            auto s = rank_py_detail::text(ctx, PyTuple_GET_ITEM(value, i));
            auto words = rank_py_detail::strings(ctx, PyTuple_GET_ITEM(value, i + 3));
            if (!s || !words)
                return {};
            labels[i] = std::move(*s);
            fields[i] = std::move(*words);
        }
        return optional<Query>({std::move(labels[0]), std::move(labels[1]), std::move(labels[2]),
                                std::move(fields[0]), std::move(fields[1]), std::move(fields[2])});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::search::Plan> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::search::Plan const& value) {
        py_backend::object_ref rows(rank_py_detail::rows(ctx, value.rows),
                                    py_backend::ref_policy::owned);
        py_backend::object_ref matches(catalog_py_detail::strings_to(ctx, value.query_matches),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref suggestions(rank_py_detail::rows(ctx, value.suggestions),
                                           py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(value.code),
                                                        rows.release(), matches.release(),
                                                        suggestions.release()));
    }
};
}
