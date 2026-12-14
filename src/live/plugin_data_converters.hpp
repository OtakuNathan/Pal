#pragma once
namespace portal {
namespace plugin_data = ::pal::native_v1::config::plugin_data;
namespace plugin_attach = ::pal::native_v1::config::plugin_attach;
template <> struct py_backend::converter<plugin_attach::Number> {
    static optional<plugin_attach::Number> from(context_t&, PyObject* raw) {
        auto value = history_py_detail::integer(raw);
        if (!value)
            return {};
        return plugin_attach::Number{*value};
    }
    static PyObject* to(context_t&, plugin_attach::Number value) {
        return history_py_detail::checked(
            PyLong_FromUnsignedLongLong(static_cast<unsigned long long>(value.value)));
    }
};

inline optional<std::vector<std::string>> plugin_attach_names(py_backend::context_t& ctx,
                                                              PyObject* raw) {
    if (!PyTuple_CheckExact(raw))
        return {};
    std::vector<std::string> result;
    result.reserve(PyTuple_GET_SIZE(raw));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
        auto item = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i));
        if (!item)
            return {};
        result.push_back(std::move(*item));
    }
    return result;
}
template <> struct py_backend::converter<plugin_attach::Begin> {
    static optional<plugin_attach::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        for (int i = 2; i <= 4; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, i)))
                return {};
        auto names = plugin_attach_names(ctx, PyTuple_GET_ITEM(raw, 5));
        if (!correlation || !id || !names)
            return {};
        return plugin_attach::Begin{*correlation,
                                    std::move(*id),
                                    PyTuple_GET_ITEM(raw, 2) == Py_True,
                                    PyTuple_GET_ITEM(raw, 3) == Py_True,
                                    PyTuple_GET_ITEM(raw, 4) == Py_True,
                                    std::move(*names)};
    }
};
template <> struct py_backend::converter<plugin_attach::Settle> {
    static optional<plugin_attach::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace plugin_attach;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             sequence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !sequence || !action || !name || *action == 0 || *action > 8)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::probe_dependency || kind == Action::probe_restore) {
            int n = kind == Action::probe_dependency ? 4 : 2;
            if (!catalog_py_detail::tuple(facts, n))
                return {};
            for (int i = 0; i < n; ++i)
                if (!PyBool_Check(PyTuple_GET_ITEM(facts, i)))
                    return {};
            bool exists = PyTuple_GET_ITEM(facts, 0) == Py_True,
                 enabled = PyTuple_GET_ITEM(facts, 1) == Py_True;
            if (n == 4)
                payload = DependencyFacts{exists, enabled, PyTuple_GET_ITEM(facts, 2) == Py_True,
                                          PyTuple_GET_ITEM(facts, 3) == Py_True};
            else
                payload = RestoreFacts{exists, enabled};
        } else if (kind == Action::blockers || kind == Action::list_restore) {
            auto names = plugin_attach_names(ctx, facts);
            if (!names)
                return {};
            payload = Names{std::move(*names)};
        } else if (kind == Action::clear_suspension) {
            if (!PyBool_Check(facts))
                return {};
            payload = Cleared{facts == Py_True};
        } else {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload = CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        }
        return Settle{*ticket, *sequence, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<plugin_attach::Step> {
    static PyObject* to(context_t& ctx, plugin_attach::Step value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNiiN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status), static_cast<int>(value.update),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};

namespace plugin_cleanup = ::pal::native_v1::config::plugin_cleanup;
template <> struct py_backend::converter<plugin_cleanup::Command> {
    static optional<plugin_cleanup::Command> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3) || !PyBool_Check(PyTuple_GET_ITEM(raw, 2)))
            return {};
        auto event = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto* errors = PyTuple_GET_ITEM(raw, 1);
        if (!event || *event > static_cast<unsigned>(plugin_cleanup::Event::Release) ||
            !PyTuple_CheckExact(errors))
            return {};
        std::vector<std::string> converted;
        converted.reserve(PyTuple_GET_SIZE(errors));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(errors); ++i) {
            auto value = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(errors, i));
            if (!value)
                return {};
            converted.push_back(std::move(*value));
        }
        return plugin_cleanup::Command{static_cast<plugin_cleanup::Event>(*event),
                                       std::move(converted), PyTuple_GET_ITEM(raw, 2) == Py_True};
    }
};
template <> struct py_backend::converter<plugin_cleanup::Receipt> {
    static PyObject* to(context_t& ctx, plugin_cleanup::Receipt value) {
        py_backend::object_ref errors(history_py_detail::checked(PyTuple_New(value.errors.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.errors.size(); ++i)
            PyTuple_SET_ITEM(errors.get(), i,
                             converter<std::string>::to(ctx, std::move(value.errors[i])));
        return history_py_detail::checked(Py_BuildValue(
            "(iiNNN)", static_cast<int>(value.code), static_cast<int>(value.state),
            PyBool_FromLong(value.started), PyBool_FromLong(value.released), errors.release()));
    }
};

namespace plugin_membership = ::pal::native_v1::config::plugin_membership;
template <> struct py_backend::converter<plugin_membership::Claim> {
    static optional<plugin_membership::Claim> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             payload = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!id || !kind || *kind < 1 || *kind > 2 || !payload)
            return {};
        return plugin_membership::Claim{std::move(*id), static_cast<plugin_membership::Kind>(*kind),
                                        *payload};
    }
};
template <> struct py_backend::converter<plugin_membership::Release> {
    static optional<plugin_membership::Release> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4) || !PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
            return {};
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!id || !kind || *kind < 1 || *kind > 2 || !ticket)
            return {};
        return plugin_membership::Release{std::move(*id),
                                          static_cast<plugin_membership::Kind>(*kind), *ticket,
                                          PyTuple_GET_ITEM(raw, 3) == Py_True};
    }
};
template <> struct py_backend::converter<plugin_membership::Receipt> {
    static PyObject* to(context_t&, plugin_membership::Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiKKK)", static_cast<int>(value.code), static_cast<int>(value.kind),
                          static_cast<unsigned long long>(value.ticket),
                          static_cast<unsigned long long>(value.generation),
                          static_cast<unsigned long long>(value.payload)));
    }
};
template <> struct py_backend::converter<plugin_membership::View> {
    static PyObject* to(context_t& ctx, plugin_membership::View value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto row = std::move(value.rows[i]);
            PyTuple_SET_ITEM(
                rows.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NiKKK)", converter<std::string>::to(ctx, std::move(row.id)),
                    static_cast<int>(row.kind), static_cast<unsigned long long>(row.ticket),
                    static_cast<unsigned long long>(row.generation),
                    static_cast<unsigned long long>(row.payload))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};

namespace plugin_registration = ::pal::native_v1::config::plugin_registration;
template <> struct py_backend::converter<plugin_registration::Advance> {
    static optional<plugin_registration::Advance> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2) || !PyBool_Check(PyTuple_GET_ITEM(raw, 1)))
            return {};
        auto event = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!event || *event > static_cast<unsigned>(plugin_registration::Event::Close))
            return {};
        return plugin_registration::Advance{static_cast<plugin_registration::Event>(*event),
                                            PyTuple_GET_ITEM(raw, 1) == Py_True};
    }
};
template <> struct py_backend::converter<plugin_registration::Receipt> {
    static PyObject* to(context_t&, plugin_registration::Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiNi)", static_cast<int>(value.code), static_cast<int>(value.phase),
                          PyBool_FromLong(value.publishing),
                          value.attempted ? static_cast<int>(*value.attempted) : -1));
    }
};

namespace plugin_graph = ::pal::native_v1::config::plugin_dependency;
inline optional<std::vector<plugin_graph::Node>> plugin_graph_nodes(py_backend::context_t& ctx,
                                                                    PyObject* rows) {
    if (!PyTuple_CheckExact(rows))
        return {};
    std::vector<plugin_graph::Node> result;
    result.reserve(PyTuple_GET_SIZE(rows));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
        auto* row = PyTuple_GET_ITEM(rows, i);
        if (!catalog_py_detail::tuple(row, 4) || !PyBool_Check(PyTuple_GET_ITEM(row, 3)))
            return {};
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0));
        auto dependencies = plugin_attach_names(ctx, PyTuple_GET_ITEM(row, 1));
        auto required_ports = plugin_attach_names(ctx, PyTuple_GET_ITEM(row, 2));
        if (!id || !dependencies || !required_ports)
            return {};
        result.push_back({std::move(*id), std::move(*dependencies), std::move(*required_ports),
                          PyTuple_GET_ITEM(row, 3) == Py_True});
    }
    return result;
}
namespace plugin_batch = ::pal::native_v1::config::plugin_batch;
template <> struct py_backend::converter<plugin_batch::Begin> {
    static optional<plugin_batch::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             mode = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* exists = PyTuple_GET_ITEM(raw, 3);
        auto nodes = plugin_graph_nodes(ctx, PyTuple_GET_ITEM(raw, 4));
        if (!correlation || !mode || *mode > 2 || !id || !PyBool_Check(exists) || !nodes)
            return {};
        return plugin_batch::Begin{*correlation, static_cast<plugin_batch::Mode>(*mode),
                                   std::move(*id), exists == Py_True, std::move(*nodes)};
    }
};
template <> struct py_backend::converter<plugin_batch::Settle> {
    static optional<plugin_batch::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace plugin_batch;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !seq || !action || !name || *action == 0 || *action > 5)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::probe_enabled || kind == Action::verify_empty) {
            if (!PyBool_Check(facts))
                return {};
            payload = Fact{facts == Py_True};
        } else if (kind == Action::suspend) {
            if (facts != Py_None)
                return {};
            payload = Completed{};
        } else {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload =
                plugin_attach::CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        }
        return Settle{*ticket, *seq, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<plugin_batch::Step> {
    static PyObject* to(context_t& ctx, plugin_batch::Step value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNiNN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status),
            converter<std::string>::to(ctx, std::move(value.blocked_by)),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};

namespace plugin_management = ::pal::native_v1::config::plugin_management;
template <> struct py_backend::converter<plugin_management::Begin> {
    static optional<plugin_management::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             mode = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* facts = PyTuple_GET_ITEM(raw, 3);
        if (!correlation || !mode || *mode > 3 || !id || !catalog_py_detail::tuple(facts, 7))
            return {};
        auto source = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
        if (!source || *source > 2)
            return {};
        for (int i = 1; i < 7; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(facts, i)))
                return {};
        auto flag = [facts](int i) { return PyTuple_GET_ITEM(facts, i) == Py_True; };
        return plugin_management::Begin{*correlation,
                                        static_cast<plugin_management::Mode>(*mode),
                                        std::move(*id),
                                        {static_cast<plugin_management::Source>(*source), flag(1),
                                         flag(2), flag(3), flag(4), flag(5), flag(6)}};
    }
};
template <> struct py_backend::converter<plugin_management::Settle> {
    static optional<plugin_management::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace plugin_management;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !seq || !action || *action == 0 || *action > 7 || !name)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::detach || kind == Action::attach) {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload =
                plugin_attach::CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        } else {
            if (!PyBool_Check(facts))
                return {};
            payload = Fact{facts == Py_True};
        }
        return Settle{*ticket, *seq, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<plugin_management::Step> {
    static PyObject* to(context_t& ctx, plugin_management::Step value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNi(iNNi)N)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status), static_cast<int>(value.detail.source),
            PyBool_FromLong(value.detail.previous_enabled),
            PyBool_FromLong(value.detail.previously_disabled),
            static_cast<int>(value.detail.result),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};

namespace plugin_retirement = ::pal::native_v1::config::plugin_retirement;
template <> struct py_backend::converter<plugin_retirement::Begin> {
    static optional<plugin_retirement::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             member = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2)),
             membership = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!correlation || !member || *member > 2 || !membership || !id ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 4)) || !PyBool_Check(PyTuple_GET_ITEM(raw, 5)))
            return {};
        return plugin_retirement::Begin{*correlation,
                                        std::move(*id),
                                        static_cast<plugin_retirement::Member>(*member),
                                        *membership,
                                        PyTuple_GET_ITEM(raw, 4) == Py_True,
                                        PyTuple_GET_ITEM(raw, 5) == Py_True};
    }
};
template <> struct py_backend::converter<plugin_retirement::Settle> {
    static optional<plugin_retirement::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace plugin_retirement;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !seq || !action || *action == 0 || *action > 10 || !name)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::cleanup && PyTuple_CheckExact(facts) &&
            (PyTuple_GET_SIZE(facts) == 0 || PyUnicode_Check(PyTuple_GET_ITEM(facts, 0)))) {
            auto errors = plugin_attach_names(ctx, facts);
            if (!errors)
                return {};
            payload = Errors{std::move(*errors)};
        } else {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload =
                plugin_attach::CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        }
        return Settle{*ticket, *seq, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<plugin_retirement::Step> {
    static PyObject* to(context_t& ctx, plugin_retirement::Step value) {
        py_backend::object_ref errors(
            history_py_detail::checked(PyTuple_New(value.detail.errors.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.detail.errors.size(); ++i)
            PyTuple_SET_ITEM(errors.get(), i,
                             converter<std::string>::to(ctx, std::move(value.detail.errors[i])));
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNi(iKiN)N)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status), static_cast<int>(value.detail.member),
            static_cast<unsigned long long>(value.detail.membership),
            static_cast<int>(value.detail.result), errors.release(),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};

namespace scope_cleanup = ::pal::native_v1::config::plugin_scope_cleanup;
template <> struct py_backend::converter<scope_cleanup::Claim> {
    static optional<scope_cleanup::Claim> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             token = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!ticket || !token || !seq)
            return {};
        return scope_cleanup::Claim{*ticket, *token, *seq};
    }
};
template <> struct py_backend::converter<scope_cleanup::Settlement> {
    static optional<scope_cleanup::Settlement> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             token = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2)),
             outcome = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto diagnostic = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
        if (!ticket || !token || !seq || !outcome || *outcome > 2 || !diagnostic)
            return {};
        return scope_cleanup::Settlement{{*ticket, *token, *seq},
                                         static_cast<scope_cleanup::Outcome>(*outcome),
                                         std::move(*diagnostic)};
    }
};
template <> struct py_backend::converter<scope_cleanup::Slot> {
    static PyObject* to(context_t& ctx, scope_cleanup::Slot value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKKiN)", static_cast<int>(value.code), static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.token),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.state),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};
template <> struct py_backend::converter<scope_cleanup::View> {
    static PyObject* to(context_t&, scope_cleanup::View value) {
        py_backend::object_ref tokens(history_py_detail::checked(PyTuple_New(value.tokens.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.tokens.size(); ++i)
            PyTuple_SET_ITEM(tokens.get(), i,
                             history_py_detail::checked(PyLong_FromUnsignedLongLong(
                                 static_cast<unsigned long long>(value.tokens[i]))));
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), tokens.release()));
    }
};

namespace scope_rollback = ::pal::native_v1::config::plugin_scope_rollback;
template <> struct py_backend::converter<scope_rollback::Begin> {
    static optional<scope_rollback::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!correlation || !id || !PyBool_Check(PyTuple_GET_ITEM(raw, 2)) ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
            return {};
        return scope_rollback::Begin{*correlation, std::move(*id),
                                     PyTuple_GET_ITEM(raw, 2) == Py_True,
                                     PyTuple_GET_ITEM(raw, 3) == Py_True};
    }
};
template <> struct py_backend::converter<scope_rollback::Settle> {
    static optional<scope_rollback::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace scope_rollback;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !seq || !action || *action == 0 || *action > 11 || !name)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::begin_retirement || kind == Action::inspect_registration) {
            if (!catalog_py_detail::tuple(facts, 3))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0)),
                 phase = history_py_detail::integer(PyTuple_GET_ITEM(facts, 1));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 2));
            if (!status || *status > 8 || !phase || *phase > 6 || !detail)
                return {};
            payload = PhaseReceipt{static_cast<Status>(*status), static_cast<Registration>(*phase),
                                   std::move(*detail)};
        } else if (kind == Action::close_stack && PyTuple_CheckExact(facts) &&
                   (PyTuple_GET_SIZE(facts) == 0 || PyUnicode_Check(PyTuple_GET_ITEM(facts, 0)))) {
            auto errors = plugin_attach_names(ctx, facts);
            if (!errors)
                return {};
            payload = Errors{std::move(*errors)};
        } else {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload =
                plugin_attach::CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        }
        return Settle{*ticket, *seq, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<scope_rollback::Step> {
    static PyObject* to(context_t& ctx, scope_rollback::Step value) {
        py_backend::object_ref errors(
            history_py_detail::checked(PyTuple_New(value.detail.errors.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.detail.errors.size(); ++i)
            PyTuple_SET_ITEM(errors.get(), i,
                             converter<std::string>::to(ctx, std::move(value.detail.errors[i])));
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNi(iN)N)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status), static_cast<int>(value.detail.result), errors.release(),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};
namespace publication = ::pal::native_v1::config::plugin_publication;
template <> struct py_backend::converter<publication::Begin> {
    static optional<publication::Begin> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 8))
            return {};
        auto correlation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto module = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!correlation || !id || !module)
            return {};
        for (int i = 3; i < 8; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, i)))
                return {};
        return publication::Begin{*correlation,
                                  std::move(*id),
                                  std::move(*module),
                                  PyTuple_GET_ITEM(raw, 3) == Py_True,
                                  PyTuple_GET_ITEM(raw, 4) == Py_True,
                                  PyTuple_GET_ITEM(raw, 5) == Py_True,
                                  PyTuple_GET_ITEM(raw, 6) == Py_True,
                                  PyTuple_GET_ITEM(raw, 7) == Py_True};
    }
};
template <> struct py_backend::converter<publication::Settle> {
    static optional<publication::Settle> from(context_t& ctx, PyObject* raw) {
        using namespace publication;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             seq = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!ticket || !seq || !action || !*action || *action > 27 || !name)
            return {};
        auto kind = static_cast<Action>(*action);
        auto* facts = PyTuple_GET_ITEM(raw, 4);
        Payload payload;
        if (kind == Action::bind_generation) {
            if (!catalog_py_detail::tuple(facts, 3))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0)),
                 member = history_py_detail::integer(PyTuple_GET_ITEM(facts, 1));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 2));
            if (!status || *status > 8 || !member || !detail)
                return {};
            payload = Bound{static_cast<Status>(*status), *member, std::move(*detail)};
        } else if (kind == Action::rollback && catalog_py_detail::tuple(facts, 2) &&
                   PyTuple_CheckExact(PyTuple_GET_ITEM(facts, 0))) {
            auto errors = plugin_attach_names(ctx, PyTuple_GET_ITEM(facts, 0));
            auto member = history_py_detail::integer(PyTuple_GET_ITEM(facts, 1));
            if (!errors || !member)
                return {};
            payload = RollbackReceipt{std::move(*errors), *member};
        } else {
            if (!catalog_py_detail::tuple(facts, 2))
                return {};
            auto status = history_py_detail::integer(PyTuple_GET_ITEM(facts, 0));
            auto detail = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
            if (!status || *status > 8 || !detail)
                return {};
            payload =
                plugin_attach::CallbackReceipt{static_cast<Status>(*status), std::move(*detail)};
        }
        return Settle{*ticket, *seq, kind, std::move(*name), std::move(payload)};
    }
};
template <> struct py_backend::converter<publication::Step> {
    static PyObject* to(context_t& ctx, publication::Step value) {
        py_backend::object_ref errors(
            history_py_detail::checked(PyTuple_New(value.detail.errors.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.detail.errors.size(); ++i)
            PyTuple_SET_ITEM(errors.get(), i,
                             converter<std::string>::to(ctx, std::move(value.detail.errors[i])));
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiNi(iKiN)N)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.sequence), static_cast<int>(value.action),
            converter<std::string>::to(ctx, std::move(value.target)),
            static_cast<int>(value.status), static_cast<int>(value.detail.result),
            static_cast<unsigned long long>(value.detail.membership),
            static_cast<int>(value.detail.record_state), errors.release(),
            converter<std::string>::to(ctx, std::move(value.diagnostic))));
    }
};

template <> struct py_backend::converter<plugin_graph::Query> {
    static optional<plugin_graph::Query> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto* transitive = PyTuple_GET_ITEM(raw, 2);
        auto* attached = PyTuple_GET_ITEM(raw, 3);
        auto* rows = PyTuple_GET_ITEM(raw, 4);
        if (!kind || *kind > 2 || !target || !PyBool_Check(transitive) || !PyBool_Check(attached) ||
            !PyTuple_CheckExact(rows))
            return {};
        auto ports = plugin_attach_names(ctx, PyTuple_GET_ITEM(raw, 5));
        if (!ports)
            return {};
        plugin_graph::Query query;
        if (*kind == 0)
            query.action = plugin_graph::Topological{attached == Py_True};
        else if (*kind == 1)
            query.action = plugin_graph::Dependents{std::move(*target), transitive == Py_True,
                                                    attached == Py_True};
        else
            query.action = plugin_graph::Blocked{std::move(*target), std::move(*ports)};
        auto nodes = plugin_graph_nodes(ctx, rows);
        if (!nodes)
            return {};
        query.nodes = std::move(*nodes);
        return query;
    }
};
template <> struct py_backend::converter<plugin_graph::Reply> {
    static PyObject* to(context_t& ctx, plugin_graph::Reply value) {
        auto str = [&](std::string item) {
            return converter<std::string>::to(ctx, std::move(item));
        };
        py_backend::object_ref values(history_py_detail::checked(PyTuple_New(value.values.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.values.size(); ++i)
            PyTuple_SET_ITEM(values.get(), i, str(std::move(value.values[i])));
        py_backend::object_ref missing(
            history_py_detail::checked(PyTuple_New(value.missing.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.missing.size(); ++i) {
            auto item = std::move(value.missing[i]);
            PyTuple_SET_ITEM(
                missing.get(), i,
                history_py_detail::checked(Py_BuildValue("(NN)", str(std::move(item.plugin)),
                                                         str(std::move(item.dependency)))));
        }
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(value.code),
                                                        str(std::move(value.diagnostic)),
                                                        values.release(), missing.release()));
    }
};

template <> struct py_backend::converter<plugin_data::Command> {
    static optional<plugin_data::Command> from(context_t& ctx, PyObject* raw) {
        using namespace plugin_data;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 2)
            return {};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!op || *op > 10)
            return {};
        if (*op == 1) {
            if (PyTuple_GET_SIZE(raw) != 2 || !PyBool_Check(PyTuple_GET_ITEM(raw, 1)))
                return {};
            return Command{List{PyTuple_GET_ITEM(raw, 1) == Py_True}};
        }
        auto field = [&](int i) { return catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i)); };
        auto id = field(1);
        if (!id)
            return {};
        if (*op == 0 || *op == 3 || *op == 8 || *op == 10) {
            if (PyTuple_GET_SIZE(raw) != 2)
                return {};
            if (*op == 0)
                return Command{Get{std::move(*id)}};
            if (*op == 3)
                return Command{Remove{std::move(*id)}};
            if (*op == 8)
                return Command{PreferenceGet{std::move(*id)}};
            return Command{PreferenceDelete{std::move(*id)}};
        }
        constexpr int sizes[]{2, 2, 7, 2, 4, 4, 5, 4, 2, 4, 2};
        if (PyTuple_GET_SIZE(raw) != sizes[*op])
            return {};
        auto stamp = field(2);
        if (!stamp)
            return {};
        if (*op == 2) {
            auto entry = field(3), version = field(4), path = field(5);
            if (!entry || !version || !path || !PyBool_Check(PyTuple_GET_ITEM(raw, 6)))
                return {};
            return Command{Discover{std::move(*id), std::move(*entry), std::move(*version),
                                    std::move(*path), std::move(*stamp),
                                    PyTuple_GET_ITEM(raw, 6) == Py_True}};
        }
        if (*op == 4 || *op == 5) {
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
                return {};
            bool value = PyTuple_GET_ITEM(raw, 3) == Py_True;
            if (*op == 4)
                return Command{Enabled{std::move(*id), std::move(*stamp), value}};
            return Command{Attached{std::move(*id), std::move(*stamp), value}};
        }
        auto value = field(3);
        if (!value)
            return {};
        if (*op == 7)
            return Command{Config{std::move(*id), std::move(*stamp), std::move(*value)}};
        if (*op == 9)
            return Command{PreferenceSet{std::move(*id), std::move(*stamp), std::move(*value)}};
        std::optional<std::string> error;
        if (PyTuple_GET_ITEM(raw, 4) != Py_None) {
            auto converted = field(4);
            if (!converted)
                return {};
            error = std::move(*converted);
        }
        return Command{
            LoadStatus{std::move(*id), std::move(*stamp), std::move(*value), std::move(error)}};
    }
};
template <> struct py_backend::converter<plugin_data::Status> {
    static PyObject* to(context_t&, plugin_data::Status value) {
        return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code),
                                                        value.system, value.cleanup,
                                                        static_cast<int>(value.extent)));
    }
};
template <> struct py_backend::converter<plugin_data::Reply> {
    static PyObject* to(context_t& ctx, plugin_data::Reply value) {
        auto text = [&](std::string item) {
            return converter<std::string>::to(ctx, std::move(item));
        };
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto row = std::move(value.rows[i]);
            PyTuple_SET_ITEM(
                rows.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NNNNOONNNNN)", text(std::move(row.id)), text(std::move(row.entrypoint)),
                    text(std::move(row.version)), text(std::move(row.path)),
                    row.enabled ? Py_True : Py_False, row.attached ? Py_True : Py_False,
                    text(std::move(row.config)), text(std::move(row.load_status)),
                    row.error ? text(std::move(*row.error)) : Py_NewRef(Py_None),
                    text(std::move(row.created)), text(std::move(row.updated)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NNN)", converter<plugin_data::Status>::to(ctx, value.status), rows.release(),
            value.preference ? text(std::move(*value.preference)) : Py_NewRef(Py_None)));
    }
};
}
