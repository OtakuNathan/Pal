#pragma once
#include "../model/strategy/paid_terms.hpp"
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::model::HostAccessSelection> {
    using Input = ::pal::native_v1::model::HostAccessSelection;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 9)
            return {};
        std::array<std::string, 9> fields;
        for (int i = 0; i < 9; ++i) {
            auto text = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!text)
                return {};
            fields[i] = std::move(*text);
        }
        return Input{std::move(fields[0]),
                     {std::move(fields[1]), std::move(fields[2]), std::move(fields[3]),
                      std::move(fields[4]), std::move(fields[5]), std::move(fields[6]),
                      std::move(fields[7]), std::move(fields[8])}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostBindingPolicyQuery> {
    using Input = ::pal::native_v1::model::HostBindingPolicyQuery;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        namespace ir = ::pal::native_v1::ir;
        if (!PyTuple_CheckExact(value) ||
            (PyTuple_GET_SIZE(value) != 11 && PyTuple_GET_SIZE(value) != 13 &&
             PyTuple_GET_SIZE(value) != 14))
            return {};
        auto item = [value](int n) { return PyTuple_GET_ITEM(value, n); };
        std::array<std::string, 6> strings;
        for (int n = 0; n < 6; ++n) {
            auto text = converter<std::string>::from(ctx, item(n));
            if (!text)
                return {};
            strings[n] = std::move(*text);
        }
        auto minimum = history_py_detail::integer(item(6)),
             threshold = history_py_detail::integer(item(7));
        auto parsed = ir::parse_json(strings[5]);
        auto auth = converter<std::string>::from(ctx, item(8)),
             transport = converter<std::string>::from(ctx, item(9));
        auto window = history_py_detail::integer(item(10));
        if (!minimum || !threshold || !auth || !transport || !window ||
            !std::holds_alternative<ir::Json>(parsed))
            return {};
        bool strict = false;
        std::string credential;
        if (PyTuple_GET_SIZE(value) >= 13) {
            auto* flag = item(11);
            auto ref = converter<std::string>::from(ctx, item(12));
            if (!PyBool_Check(flag) || !ref)
                return {};
            strict = flag == Py_True;
            credential = std::move(*ref);
        }
        Input result{std::move(strings[0]),
                     {std::move(strings[1]), std::move(strings[2]), std::move(strings[3]),
                      std::move(strings[4]), std::move(std::get<ir::Json>(parsed)), *minimum,
                      *threshold, std::move(*auth), std::move(*transport), *window, strict,
                      std::move(credential)}};
        if (PyTuple_GET_SIZE(value) == 14) {
            auto* cold = item(13);
            if (!strict || !PyTuple_CheckExact(cold) || PyTuple_GET_SIZE(cold) != 5 ||
                !PyTuple_CheckExact(PyTuple_GET_ITEM(cold, 1)) ||
                !PyBool_Check(PyTuple_GET_ITEM(cold, 2)) ||
                !PyBool_Check(PyTuple_GET_ITEM(cold, 3)))
                return {};
            auto origin = converter<std::string>::from(ctx, PyTuple_GET_ITEM(cold, 0));
            auto attempts = history_py_detail::integer(PyTuple_GET_ITEM(cold, 4));
            if (!origin || !attempts || !*attempts)
                return {};
            std::vector<std::string> levels;
            auto* raw_levels = PyTuple_GET_ITEM(cold, 1);
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw_levels); ++i) {
                auto level = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw_levels, i));
                if (!level)
                    return {};
                levels.push_back(std::move(*level));
            }
            result.query.cold = ::pal::native_v1::model::ColdBindingRequest{
                std::move(*origin), std::move(levels), PyTuple_GET_ITEM(cold, 2) == Py_True,
                PyTuple_GET_ITEM(cold, 3) == Py_True, *attempts};
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostBindingPolicyReply> {
    static PyObject* to(context_t&, ::pal::native_v1::model::HostBindingPolicyReply value) {
        auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
        auto b = [](bool v) { return v ? Py_True : Py_False; };
        auto policy = std::move(value.value);
        auto* marker = policy.marker
                           ? history_py_detail::checked(Py_BuildValue(
                                 "(OK)", b(policy.marker->gateway), n(policy.marker->limit)))
                           : Py_NewRef(Py_None);
        auto* economic =
            policy.economic
                ? history_py_detail::checked(Py_BuildValue(
                      "(OKKddds)", b(policy.economic->gateway), n(policy.economic->minimum),
                      n(policy.economic->threshold), policy.economic->read, policy.economic->anchor,
                      policy.economic->frontier, policy.economic->generation.c_str()))
                : Py_NewRef(Py_None);
        auto wire = policy.wire_options.dump();
        return history_py_detail::checked(Py_BuildValue(
            "(iiOsssssssNNs(ssKKK))", static_cast<int>(value.status.code),
            value.status.system.value(), b(policy.valid), policy.diagnostic.c_str(),
            policy.mode.c_str(), policy.dialect.c_str(), policy.profile_id.c_str(),
            policy.strategy.c_str(), policy.affinity.c_str(), policy.affinity_profile.c_str(),
            marker, economic, wire.c_str(), policy.route.counter.c_str(),
            policy.route.compact.c_str(), n(policy.route.physical_window),
            n(policy.route.max_input), n(policy.route.standard_input)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostTypedBindingPolicyReply> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::HostTypedBindingPolicyReply value) {
        using namespace ::pal::native_v1::model;
        py_backend::object_ref allowed(
            value.effort_allowed ? catalog_py_detail::strings_to(ctx, *value.effort_allowed)
                                 : Py_NewRef(Py_None),
            py_backend::ref_policy::owned);
        py_backend::object_ref append(
            history_py_detail::checked(PyTuple_New(value.effort_append.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.effort_append.size(); ++i) {
            auto& entry = value.effort_append[i];
            PyTuple_SET_ITEM(append.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NN)", converter<std::string>::to(ctx, std::move(entry.first)),
                                 catalog_py_detail::strings_to(ctx, entry.second))));
        }
        PyObject* replay = Py_NewRef(Py_None);
        if (value.value.cold) {
            auto& cold = *value.value.cold;
            auto const& h = cold.history;
            auto b = [](bool v) { return v ? Py_True : Py_False; };
            auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
            Py_DECREF(replay);
            replay = history_py_detail::checked(Py_BuildValue(
                "(NNN(OOOOOOOO)(OOOOO)i(OKK)NO)",
                converter<std::string>::to(ctx, std::move(cold.base_url)),
                converter<std::string>::to(ctx, std::move(cold.access_profile)),
                converter<std::string>::to(ctx, std::move(cold.replay_family)), b(h.vision),
                b(h.scoped), b(h.effort), b(h.unbound_reasoning), b(h.private_recovery),
                b(h.root_instructions), b(h.manual_budget), b(h.reasoning_context),
                b(cold.instructions[0]), b(cold.instructions[1]), b(cold.instructions[2]),
                b(cold.instructions[3]), b(cold.instructions[4]),
                cold.reasoning_context ? static_cast<int>(*cold.reasoning_context) + 1 : 0,
                b(cold.recovery_enabled), n(cold.recovery_upper), n(cold.recovery_attempts),
                converter<std::string>::to(ctx, cold.mount_options.dump()),
                b(cold.mount_options.contains("compact_cache_marker_policy"))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NNNNN)",
            converter<HostBindingPolicyReply>::to(ctx, {value.status, std::move(value.value)}),
            allowed.release(), append.release(),
            converter<std::string>::to(ctx, std::move(value.diagnostic)), replay));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCacheLifetimeQuery> {
    using Input = ::pal::native_v1::model::HostCacheLifetimeQuery;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 11)
            return {};
        auto item = [value](int n) { return PyTuple_GET_ITEM(value, n); };
        std::array<std::string, 7> strings;
        for (int n = 0; n < 7; ++n) {
            auto text = converter<std::string>::from(ctx, item(n));
            if (!text)
                return {};
            strings[n] = std::move(*text);
        }
        auto* ttls = item(7);
        if (!PyTuple_CheckExact(ttls) || PyTuple_GET_SIZE(ttls) > 52 || !PyBool_Check(item(9)))
            return {};
        std::vector<std::string> requested;
        for (Py_ssize_t n = 0; n < PyTuple_GET_SIZE(ttls); ++n) {
            auto ttl = converter<std::string>::from(ctx, PyTuple_GET_ITEM(ttls, n));
            if (!ttl)
                return {};
            requested.push_back(std::move(*ttl));
        }
        std::optional<std::uint64_t> override;
        if (item(8) != Py_None) {
            auto number = history_py_detail::integer(item(8));
            if (!number || !*number)
                return {};
            override = *number;
        }
        auto wire = converter<std::string>::from(ctx, item(10));
        if (!wire)
            return {};
        auto cache = ::pal::native_v1::ir::Json::parse(*wire, nullptr, false);
        if (!cache.is_object())
            return {};
        auto terms = ::pal::native_v1::model::declared_paid_terms(&cache);
        if (!terms)
            return {};
        return Input{std::move(strings[0]),
                     {std::move(strings[1]), std::move(strings[2]), std::move(strings[3]),
                      std::move(strings[4]), std::move(strings[5]), std::move(strings[6]),
                      std::move(requested), override, item(9) == Py_True, std::move(*terms)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCacheLifetimeReply> {
    static PyObject* to(context_t&, ::pal::native_v1::model::HostCacheLifetimeReply value) {
        auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
        PyObject* terms = Py_NewRef(Py_None);
        if (value.value.paid) {
            Py_DECREF(terms);
            auto t = *value.value.paid;
            terms = history_py_detail::checked(Py_BuildValue("(ddddKK)", t.read, t.write, t.output,
                                                             t.price, n(t.ttl), n(t.output_limit)));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iiKiN)", static_cast<int>(value.status.code), value.status.system.value(),
            n(value.value.ttl), static_cast<int>(value.value.source), terms));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::reminder::Command> {
    using Input = ::pal::native_v1::model::reminder::Command;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        namespace r = ::pal::native_v1::model::reminder;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 16)
            return {};
        auto item = [value](int n) { return PyTuple_GET_ITEM(value, n); };
        auto number = [](PyObject* v) { return history_py_detail::integer(v); };
        auto real = [](PyObject* v) -> std::optional<double> {
            if (!PyFloat_CheckExact(v) && !PyLong_CheckExact(v))
                return {};
            auto x = PyFloat_AsDouble(v);
            if (PyErr_Occurred() || !std::isfinite(x))
                return {};
            return x;
        };
        auto action = number(item(0)), ttl = number(item(8)), estimate = number(item(9)),
             input = number(item(14)), maximum = number(item(15));
        auto planned = real(item(10)), now = real(item(11));
        auto utc = converter<std::string>::from(ctx, item(12));
        if (!action || *action > static_cast<unsigned>(r::Action::snapshot) || !ttl || !estimate ||
            !input || !maximum || !planned || !now || !utc || !PyBool_Check(item(13)))
            return {};
        std::array<std::string, 7> strings;
        for (int n = 0; n < 7; ++n) {
            auto text = converter<std::string>::from(ctx, item(n + 1));
            if (!text)
                return {};
            strings[n] = std::move(*text);
        }
        return Input{static_cast<r::Action>(*action),
                     {std::move(strings[0]), std::move(strings[1]), std::move(strings[2]),
                      std::move(strings[3]), std::move(strings[4]), std::move(strings[5]),
                      std::move(strings[6]), *ttl, *estimate, *planned},
                     *now,
                     std::move(*utc),
                     item(13) == Py_True,
                     *input,
                     *maximum};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::reminder::Receipt> {
    static PyObject* to(context_t&, ::pal::native_v1::model::reminder::Receipt value) {
        auto b = [](bool v) { return v ? Py_True : Py_False; };
        auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
        auto basis = std::move(value.basis);
        return history_py_detail::checked(Py_BuildValue(
            "(iOOOssssKsKds)", static_cast<int>(value.code), b(value.present), b(value.eligible),
            b(value.provider_tokens), basis.epoch.c_str(), basis.endpoint.c_str(),
            basis.model.c_str(), basis.provider.c_str(), n(basis.ttl), basis.source.c_str(),
            n(value.context_tokens), value.remaining, value.utc.c_str()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueReminderQuery> {
    using Input = ::pal::native_v1::model::HostCatalogueReminderQuery;
    static optional<Input> from(context_t&, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2)
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto clock = PyTuple_GET_ITEM(raw, 1);
        if (!generation || (!PyFloat_CheckExact(clock) && !PyLong_CheckExact(clock)))
            return {};
        auto now = PyFloat_AsDouble(clock);
        if (PyErr_Occurred() || !std::isfinite(now))
            return {};
        return Input{*generation, now};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueReminderReceipt> {
    using Value = ::pal::native_v1::model::HostCatalogueReminderReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKiN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.generation), static_cast<int>(value.reason),
            converter<::pal::native_v1::model::reminder::Receipt>::to(
                ctx, std::move(value.observation))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::keepalive::Command> {
    using Command = ::pal::native_v1::model::keepalive::Command;
    static optional<Command> from(context_t& ctx, PyObject* value) {
        namespace k = ::pal::native_v1::model::keepalive;
        if (!PyTuple_CheckExact(value) ||
            (PyTuple_GET_SIZE(value) != 11 && PyTuple_GET_SIZE(value) != 12))
            return {};
        auto item = [value](int i) { return PyTuple_GET_ITEM(value, i); };
        auto integer = [](PyObject* v) { return history_py_detail::integer(v); };
        auto real = [](PyObject* v) -> std::optional<double> {
            if (!PyFloat_CheckExact(v) && !PyLong_CheckExact(v))
                return {};
            auto number = PyFloat_AsDouble(v);
            if (PyErr_Occurred() || !std::isfinite(number))
                return {};
            return number;
        };
        auto action = integer(item(0)), id = integer(item(1));
        auto epoch = py_backend::converter<std::string>::from(ctx, item(2)),
             binding = py_backend::converter<std::string>::from(ctx, item(3));
        auto now = real(item(4)), started = real(item(5));
        auto provider = py_backend::converter<std::string>::from(ctx, item(9)),
             rejection = py_backend::converter<std::string>::from(ctx, item(10));
        auto* terms = item(6);
        auto* usage = item(7);
        if (!action || *action > static_cast<unsigned>(k::Action::retire) || !id || !epoch ||
            !binding || !now || !started || !provider || !rejection || !PyBool_Check(item(8)) ||
            !PyTuple_CheckExact(terms) || PyTuple_GET_SIZE(terms) != 6 ||
            !PyTuple_CheckExact(usage) || PyTuple_GET_SIZE(usage) != 11)
            return {};
        auto read = real(PyTuple_GET_ITEM(terms, 0)), write = real(PyTuple_GET_ITEM(terms, 1)),
             output = real(PyTuple_GET_ITEM(terms, 2)), price = real(PyTuple_GET_ITEM(terms, 3));
        auto ttl = integer(PyTuple_GET_ITEM(terms, 4)), limit = integer(PyTuple_GET_ITEM(terms, 5));
        auto in = integer(PyTuple_GET_ITEM(usage, 0)),
             uncached = integer(PyTuple_GET_ITEM(usage, 1)),
             cached = integer(PyTuple_GET_ITEM(usage, 2)),
             written = integer(PyTuple_GET_ITEM(usage, 3)),
             out = integer(PyTuple_GET_ITEM(usage, 4));
        auto cost = real(PyTuple_GET_ITEM(usage, 10));
        if (!read || !write || !output || !price || !ttl || !limit || !in || !uncached || !cached ||
            !written || !out || !cost)
            return {};
        for (int n = 5; n < 10; ++n)
            if (!PyBool_Check(PyTuple_GET_ITEM(usage, n)))
                return {};
        auto b = [usage](int n) { return PyTuple_GET_ITEM(usage, n) == Py_True; };
        auto carrier =
            PyTuple_GET_SIZE(value) == 12 ? integer(item(11)) : optional<std::uint64_t>(0);
        if (!carrier)
            return {};
        return Command{
            static_cast<k::Action>(*action),
            *id,
            std::move(*epoch),
            std::move(*binding),
            *now,
            *started,
            {*read, *write, *output, *price, *ttl, *limit},
            {*in, *uncached, *cached, *written, *out, b(5), b(6), b(7), b(8), b(9), *cost},
            item(8) == Py_True,
            std::move(*provider),
            std::move(*rejection),
            *carrier};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::keepalive::Receipt> {
    static PyObject* to(context_t&, ::pal::native_v1::model::keepalive::Receipt value) {
        auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
        auto b = [](bool v) { return v ? Py_True : Py_False; };
        auto t = value.terms;
        return history_py_detail::checked(Py_BuildValue(
            "(iOKKKKKKddd(ddddKK)isOOO)", static_cast<int>(value.code), b(value.accepted),
            n(value.id), n(value.attempts), n(value.renewals), n(value.budget), n(value.target),
            n(value.uncached), value.expires, value.spent, value.last_cost, t.read, t.write,
            t.output, t.price, n(t.ttl), n(t.output_limit), static_cast<int>(value.decision),
            value.stopped.c_str(), b(value.in_flight), b(value.claimed), b(value.release_carrier)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::DelayMilliseconds> {
    static optional<::pal::native_v1::model::DelayMilliseconds> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number || *number > 0xffffffffu)
            return {};
        return ::pal::native_v1::model::DelayMilliseconds{static_cast<std::uint32_t>(*number)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::DelayOpened> {
    static PyObject* to(context_t&, ::pal::native_v1::model::DelayOpened value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiKi)", static_cast<int>(value.status.code), value.status.system,
                          static_cast<unsigned long long>(value.id.value), value.fd));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::DelayTaken> {
    static PyObject* to(context_t&, ::pal::native_v1::model::DelayTaken value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiii)", static_cast<int>(value.status.code), value.status.system,
                          static_cast<int>(value.outcome), value.system));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::retry::Input> {
    using Input = ::pal::native_v1::model::retry::Input;
    static optional<Input> from(context_t&, PyObject* value) {
        namespace r = ::pal::native_v1::model::retry;
        namespace m = ::pal::native_v1::model;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 11)
            return {};
        auto read = [value](Py_ssize_t index) {
            return history_py_detail::integer(PyTuple_GET_ITEM(value, index));
        };
        auto reason = read(0), kind = read(1), extent = read(2), status = read(3), access = read(4),
             attempt = read(8), limit = read(9), entropy = read(10);
        auto* item = PyTuple_GET_ITEM(value, 5);
        auto* accepted = PyTuple_GET_ITEM(value, 6);
        auto* semantic = PyTuple_GET_ITEM(value, 7);
        if (!reason || *reason > static_cast<unsigned>(r::Reason::bad_request) || !kind ||
            *kind > 7 || !extent || *extent > 2 || !status || *status > 599 || !access ||
            *access > static_cast<unsigned>(r::Access::credential) || !attempt ||
            *attempt > 0xffffffffu || !limit || !*limit || *limit > 0xffffffffu || !entropy ||
            *entropy > 1000000 || !PyBool_Check(item) || !PyBool_Check(accepted) ||
            !PyBool_Check(semantic))
            return {};
        return Input{static_cast<r::Reason>(*reason),
                     *kind ? std::optional<m::FailureKind>(static_cast<m::FailureKind>(*kind - 1))
                           : std::nullopt,
                     static_cast<m::Extent>(*extent),
                     static_cast<unsigned>(*status),
                     static_cast<r::Access>(*access),
                     item == Py_True,
                     accepted == Py_True,
                     semantic == Py_True,
                     static_cast<std::uint32_t>(*attempt),
                     static_cast<std::uint32_t>(*limit),
                     static_cast<std::uint32_t>(*entropy)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::retry::Decision> {
    static PyObject* to(context_t&, ::pal::native_v1::model::retry::Decision value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iOOI)", static_cast<int>(value.reason), value.provider_started ? Py_True : Py_False,
            value.retry ? Py_True : Py_False, value.delay_ms));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery_policy::Input> {
    using Input = ::pal::native_v1::model::recovery_policy::Input;
    static optional<Input> from(context_t&, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 8)
            return {};
        for (int index = 0; index < 4; ++index)
            if (!PyBool_Check(PyTuple_GET_ITEM(value, index)))
                return {};
        auto read = [value](int index) {
            return history_py_detail::integer(PyTuple_GET_ITEM(value, index));
        };
        auto requested = read(4), endpoint_default = read(5), upper = read(6),
             continuations = read(7);
        if (!requested || !endpoint_default || !upper || !continuations)
            return {};
        Input input{PyTuple_GET_ITEM(value, 0) == Py_True,
                    PyTuple_GET_ITEM(value, 1) == Py_True,
                    PyTuple_GET_ITEM(value, 2) == Py_True,
                    PyTuple_GET_ITEM(value, 3) == Py_True,
                    *requested,
                    *endpoint_default,
                    *upper,
                    *continuations};
        if ((input.explicit_true && !input.explicit_truthy) ||
            (input.explicit_truthy && !input.explicit_present))
            return {};
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery_policy::Selection> {
    using Selection = ::pal::native_v1::model::recovery_policy::Selection;
    static optional<Selection> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::model::recovery_policy;
        if (!PyTuple_CheckExact(value))
            return {};
        if (PyTuple_GET_SIZE(value) == 8) {
            auto raw = converter<Input>::from(ctx, value);
            if (!raw)
                return {};
            return Selection{*raw};
        }
        if (PyTuple_GET_SIZE(value) != 4)
            return {};
        for (int i = 0; i < 3; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(value, i)))
                return {};
        Intent intent{PyTuple_GET_ITEM(value, 0) == Py_True,
                      PyTuple_GET_ITEM(value, 1) == Py_True,
                      PyTuple_GET_ITEM(value, 2) == Py_True,
                      {}};
        if ((intent.explicit_true && !intent.explicit_truthy) ||
            (intent.explicit_truthy && !intent.explicit_present))
            return {};
        auto* ceiling = PyTuple_GET_ITEM(value, 3);
        if (ceiling != Py_None) {
            auto parsed = history_py_detail::integer(ceiling);
            if (!parsed || !*parsed)
                return {};
            intent.authorized_ceiling = *parsed;
        }
        return Selection{intent};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery_policy::Decision> {
    static PyObject* to(context_t&, ::pal::native_v1::model::recovery_policy::Decision value) {
        return history_py_detail::checked(
            Py_BuildValue("(OKK)", value.enabled ? Py_True : Py_False,
                          static_cast<unsigned long long>(value.upper),
                          static_cast<unsigned long long>(value.continuations)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::policy::EffortSettingInput> {
    using Input = ::pal::native_v1::model::policy::EffortSettingInput;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 4)
            return {};
        auto strings = [&](PyObject* items) -> optional<std::vector<std::string>> {
            if (!PyTuple_CheckExact(items))
                return {};
            std::vector<std::string> result;
            result.reserve(PyTuple_GET_SIZE(items));
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(items); ++i) {
                auto item = converter<std::string>::from(ctx, PyTuple_GET_ITEM(items, i));
                if (!item)
                    return {};
                result.push_back(std::move(*item));
            }
            return result;
        };
        auto declared = strings(PyTuple_GET_ITEM(value, 0));
        auto* raw_allowed = PyTuple_GET_ITEM(value, 1);
        auto persisted = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
        auto default_level = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        if (!declared || !persisted || !default_level)
            return {};
        std::optional<std::vector<std::string>> allowed;
        if (raw_allowed != Py_None) {
            auto parsed = strings(raw_allowed);
            if (!parsed)
                return {};
            allowed = std::move(*parsed);
        }
        return Input{std::move(*declared), std::move(allowed), std::move(*persisted),
                     std::move(*default_level)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::policy::EffortSettingDecision> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::policy::EffortSettingDecision value) {
        auto* effective = value.effective ? converter<std::string>::to(ctx, *value.effective)
                                          : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.code),
                                                        effective,
                                                        PyBool_FromLong(value.needs_persistence)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::policy::Input> {
    using Input = ::pal::native_v1::model::policy::Input;
    static optional<Input> from(context_t&, PyObject* value) {
        namespace p = ::pal::native_v1::model::policy;
        namespace ir = ::pal::native_v1::ir;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 12)
            return {};
        auto read = [value](Py_ssize_t index) {
            return history_py_detail::integer(PyTuple_GET_ITEM(value, index));
        };
        auto mask = read(0), cap = read(1), default_context = read(4), output = read(5),
             level = read(6), budget = read(7), context = read(8), status = read(10),
             configured = read(11);
        auto* manual = PyTuple_GET_ITEM(value, 2);
        auto* reasoning = PyTuple_GET_ITEM(value, 3);
        auto* lowest = PyTuple_GET_ITEM(value, 9);
        if (!mask || *mask > 127 || !cap || !default_context || *default_context > 3 || !output ||
            !level || *level > 7 || !budget || !context || *context > 3 || !status || *status > 2 ||
            !configured || *configured > 7 || !PyBool_Check(manual) || !PyBool_Check(reasoning) ||
            !PyBool_Check(lowest))
            return {};
        auto enum_level = [](std::uint64_t number) -> std::optional<ir::Thinking> {
            if (!number)
                return {};
            return static_cast<ir::Thinking>(number - 1);
        };
        auto enum_context = [](std::uint64_t number) -> std::optional<ir::ReasoningContext> {
            if (!number)
                return {};
            return static_cast<ir::ReasoningContext>(number - 1);
        };
        return Input{{static_cast<std::uint8_t>(*mask), *cap, manual == Py_True,
                      reasoning == Py_True, enum_context(*default_context)},
                     *output,
                     enum_level(*level),
                     *budget ? std::optional{*budget} : std::nullopt,
                     enum_context(*context),
                     lowest == Py_True ? ir::ThinkingSelection::lowest_supported
                                       : ir::ThinkingSelection::configured,
                     {static_cast<p::Configured>(*status), enum_level(*configured)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::policy::Decision> {
    static PyObject* to(context_t&, ::pal::native_v1::model::policy::Decision value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKiKi)", static_cast<int>(value.code), static_cast<unsigned long long>(value.output),
            value.level ? static_cast<int>(*value.level) + 1 : 0,
            static_cast<unsigned long long>(value.budget.value_or(0)),
            value.context ? static_cast<int>(*value.context) + 1 : 0));
    }
};
namespace model_host_py_detail {
inline constexpr char resolved_policy_name[] = "pal.native.model.resolved_policy.v1";
using ResolvedPolicy = ::pal::native_v1::ir::ResolvedPolicy;
inline ResolvedPolicy const* read_resolved_policy(PyObject* item) noexcept {
    if (!PyCapsule_IsValid(item, resolved_policy_name))
        return nullptr;
    return static_cast<ResolvedPolicy const*>(PyCapsule_GetPointer(item, resolved_policy_name));
}
inline PyObject* resolved_policy_value(ResolvedPolicy value) {
    auto owned = std::unique_ptr<ResolvedPolicy>(new (std::nothrow) ResolvedPolicy(value));
    if (!owned)
        return PyErr_NoMemory();
    auto* item = PyCapsule_New(owned.get(), resolved_policy_name,
                               [](PyObject* capsule) { delete read_resolved_policy(capsule); });
    if (item)
        (void)owned.release();
    return item;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::policy::RetainedDecision> {
    static PyObject* to(context_t&, ::pal::native_v1::model::policy::RetainedDecision value) {
        auto pin = value.resolved ? model_host_py_detail::resolved_policy_value(*value.resolved)
                                  : Py_NewRef(Py_None);
        if (!pin)
            return nullptr;
        auto const& decision = value.decision;
        return history_py_detail::checked(
            Py_BuildValue("(iKiKiN)", static_cast<int>(decision.code),
                          static_cast<unsigned long long>(decision.output),
                          decision.level ? static_cast<int>(*decision.level) + 1 : 0,
                          static_cast<unsigned long long>(decision.budget.value_or(0)),
                          decision.context ? static_cast<int>(*decision.context) + 1 : 0, pin));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::FailureDisposition> {
    using Disposition = ::pal::native_v1::model::compact::FailureDisposition;
    static PyObject* to(context_t&, Disposition value) {
        if (value == Disposition::invalid) {
            PyErr_SetString(PyExc_RuntimeError,
                            "Compact admission could not settle the failed attempt");
            return nullptr;
        }
        return PyBool_FromLong(value == Disposition::premium);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::TokenCount> {
    using Count = ::pal::native_v1::model::compact::TokenCount;
    static optional<Count> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return Count{*number};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::Step> {
    static PyObject* to(context_t&, ::pal::native_v1::model::compact::Step const& value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKs)", static_cast<int>(value.action), static_cast<unsigned long long>(value.target),
            value.diagnostic.empty() ? "" : value.diagnostic.data()));
    }
};
namespace model_host_py_detail {
namespace m = ::pal::native_v1::model;
namespace ir = ::pal::native_v1::ir;
inline bool tuple(PyObject* value, Py_ssize_t size) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == size;
}
inline PyObject* text(py_backend::context_t& ctx, std::string value) {
    return py_backend::converter<std::string>::to(ctx, std::move(value));
}
inline PyObject* bytes(std::string const& value) {
    return history_py_detail::checked(PyBytes_FromStringAndSize(value.data(), value.size()));
}
inline PyObject* number(std::uint64_t value) {
    return history_py_detail::checked(PyLong_FromUnsignedLongLong(value));
}
inline PyObject* tagged(int kind, PyObject* payload) {
    return history_py_detail::checked(Py_BuildValue("(iN)", kind, payload));
}
inline PyObject* diagnostic_frames(m::DiagnosticFrames const& value) {
    py_backend::object_ref frames(history_py_detail::checked(PyTuple_New(value.frames.size())),
                                  py_backend::ref_policy::owned);
    std::size_t index = 0;
    for (auto const& frame : value.frames)
        PyTuple_SET_ITEM(frames.get(), index++,
                         history_py_detail::checked(Py_BuildValue(
                             "(NNON)", number(frame.sequence), number(frame.original_bytes),
                             frame.truncated ? Py_True : Py_False, bytes(frame.data))));
    return history_py_detail::checked(Py_BuildValue("(NNNN)", number(value.total),
                                                    number(value.dropped), number(value.truncated),
                                                    frames.release()));
}
inline ir::Json provider_evidence(m::ProviderResponseEvidence const& value) {
    ir::Json result = ir::Json::object();
    if (value.reasoning_context)
        result["reasoning_context"] = *value.reasoning_context;
    if (value.input_transformations) {
        auto items = ir::Json::array();
        for (auto const& item : *value.input_transformations) {
            ir::Json fields = ir::Json::object();
            if (item.id)
                fields["id"] = *item.id;
            if (item.action)
                fields["action"] = *item.action;
            if (item.reason)
                fields["reason"] = *item.reason;
            if (item.type)
                fields["type"] = *item.type;
            items.push_back(std::move(fields));
        }
        result["input_transformations"] = std::move(items);
    }
    if (value.output_reasoning_ids)
        result["output_reasoning_ids"] = *value.output_reasoning_ids;
    if (value.cache_diagnostics)
        result["prompt_cache_diagnostics"] = *value.cache_diagnostics;
    if (value.generation_id)
        result["provider_generation_id"] = *value.generation_id;
    if (value.returned_model)
        result["returned_model"] = *value.returned_model;
    if (value.actual_provider)
        result["actual_provider"] = *value.actual_provider;
    if (value.service_tier)
        result["service_tier"] = *value.service_tier;
    if (value.usage)
        result["usage"] = ir::encode_usage_facts(&*value.usage);
    return result;
}
inline PyObject* failure(py_backend::context_t& ctx, m::Failure const& value) {
    auto* http = value.http_status ? number(*value.http_status) : Py_NewRef(Py_None);
    auto* ir_kind =
        value.ir_error ? number(static_cast<unsigned>(*value.ir_error)) : Py_NewRef(Py_None);
    if (value.access) {
        auto const& access = *value.access;
        auto* status = access.status ? number(*access.status) : Py_NewRef(Py_None);
        auto* typed = history_py_detail::checked(
            Py_BuildValue("(NNNNNOi)", text(ctx, access.profile), text(ctx, access.code),
                          text(ctx, access.parameter), text(ctx, access.request_id), status,
                          access.retryable ? Py_True : Py_False, static_cast<int>(access.pause)));
        auto* evidence = value.evidence.empty()
                             ? Py_NewRef(Py_None)
                             : text(ctx, provider_evidence(value.evidence).dump());
        return history_py_detail::checked(
            Py_BuildValue("(iiNNNNNN)", static_cast<int>(value.kind),
                          static_cast<int>(value.extent), text(ctx, value.diagnostic), http,
                          text(ctx, value.provider_detail.dump()), ir_kind, evidence, typed));
    }
    if (!value.evidence.empty())
        return history_py_detail::checked(Py_BuildValue(
            "(iiNNNNN)", static_cast<int>(value.kind), static_cast<int>(value.extent),
            text(ctx, value.diagnostic), http, text(ctx, value.provider_detail.dump()), ir_kind,
            text(ctx, provider_evidence(value.evidence).dump())));
    return history_py_detail::checked(Py_BuildValue(
        "(iiNNNN)", static_cast<int>(value.kind), static_cast<int>(value.extent),
        text(ctx, value.diagnostic), http, text(ctx, value.provider_detail.dump()), ir_kind));
}
inline m::Failure encode_failure(ir::Error error) {
    auto result = m::host_failure(m::FailureKind::protocol, m::Extent::submitted,
                                  std::string(error.diagnostic));
    result.ir_error = error.kind;
    return result;
}
inline PyObject* compact_proposal(py_backend::context_t& ctx, m::CompactionProposal proposal,
                                  int accepted, int refused,
                                  m::replay::CompactMarkerPin marker = {},
                                  m::replay::CompactOutputPin pin = {}) {
    if (!pin.value) {
        if (marker.value || !m::replay::window_output(&proposal.output))
            return tagged(refused, failure(ctx, m::host_failure(m::FailureKind::protocol,
                                                                m::Extent::submitted,
                                                                "invalid compact output")));
        pin = m::replay::CompactOutputPin{
            flux_foundry::make_lite_ptr<const ir::Json>(std::move(proposal.output))};
    }
    py_backend::object_ref handle(
        history_py_detail::checked(
            py_backend::converter<m::replay::CompactOutputPin>::to(ctx, std::move(pin))),
        py_backend::ref_policy::owned);
    auto meta = ir::Json{{"usage", std::move(proposal.usage)},
                         {"diagnostics", std::move(proposal.diagnostics)}};
    py_backend::object_ref details(history_py_detail::checked(text(ctx, meta.dump())),
                                   py_backend::ref_policy::owned);
    if (marker.value)
        return tagged(
            accepted,
            history_py_detail::checked(Py_BuildValue(
                "(NNN)", handle.release(), details.release(),
                py_backend::converter<m::replay::CompactMarkerPin>::to(ctx, std::move(marker)))));
    return tagged(accepted, history_py_detail::checked(
                                Py_BuildValue("(NN)", handle.release(), details.release())));
}
inline PyObject* acknowledgement(py_backend::context_t& ctx, auto const& value) {
    if (auto* error = std::get_if<m::Failure>(&value))
        return tagged(1, failure(ctx, *error));
    return tagged(0, Py_NewRef(Py_None));
}
}
template <> struct py_backend::converter<::pal::native_v1::model::EndpointIds> {
    static optional<::pal::native_v1::model::EndpointIds> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::model::EndpointIds result;
        result.values.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto item = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!item)
                return {};
            result.values.push_back(std::move(*item));
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::MountInput> {
    static optional<::pal::native_v1::model::MountInput> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 12))
            return {};
        std::array<std::string, 8> strings;
        for (Py_ssize_t i = 0; i < 8; ++i) {
            auto item = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!item)
                return {};
            strings[i] = std::move(*item);
        }
        auto* headers = PyTuple_GET_ITEM(value, 8);
        auto* direct = PyTuple_GET_ITEM(value, 9);
        auto assembly = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 10));
        auto strategy = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 11));
        if (!PyTuple_CheckExact(headers) || !PyBool_Check(direct) || !assembly || !strategy)
            return {};
        std::vector<::pal::native_v1::http::Header> parsed;
        parsed.reserve(PyTuple_GET_SIZE(headers));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(headers); ++i) {
            auto* pair = PyTuple_GET_ITEM(headers, i);
            if (!tuple(pair, 2))
                return {};
            auto name = converter<std::string>::from(ctx, PyTuple_GET_ITEM(pair, 0));
            auto data = converter<std::string>::from(ctx, PyTuple_GET_ITEM(pair, 1));
            if (!name || !data)
                return {};
            parsed.push_back({std::move(*name), std::move(*data)});
        }
        return m::MountInput{std::move(strings[0]), std::move(strings[1]), std::move(strings[2]),
                             std::move(strings[3]), std::move(strings[4]), std::move(strings[5]),
                             std::move(strings[6]), std::move(strings[7]), std::move(parsed),
                             direct == Py_True,     std::move(*assembly),  std::move(*strategy)};
    }
};
namespace model_host_py_detail {
inline constexpr char mount_pin_name[] = "pal.native.model_mount.v1";
inline m::MountPin* read_mount_pin(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, mount_pin_name))
        return nullptr;
    auto* pin = static_cast<m::MountPin*>(PyCapsule_GetPointer(value, mount_pin_name));
    return pin && pin->valid() ? pin : nullptr;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::MountPin> {
    using Pin = ::pal::native_v1::model::MountPin;
    static optional<Pin> from(context_t&, PyObject* value) {
        if (auto* pin = model_host_py_detail::read_mount_pin(value))
            return *pin;
        return {};
    }
    static PyObject* to(context_t&, Pin value) {
        using namespace model_host_py_detail;
        if (!value.valid()) {
            PyErr_SetString(PyExc_ValueError, "missing model mount pin");
            return nullptr;
        }
        auto owned = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!owned)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(owned.get(), mount_pin_name,
                                      [](PyObject* item) { delete read_mount_pin(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::MountRequest> {
    static optional<::pal::native_v1::model::MountRequest> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (auto* pin = read_mount_pin(value))
            return m::MountRequest(*pin);
        auto raw = converter<m::MountInput>::from(ctx, value);
        if (!raw)
            return {};
        return m::MountRequest(std::move(*raw));
    }
};
namespace model_host_py_detail {
inline constexpr char compact_prefix_name[] = "pal.native.compact_prefix.v2";
}
template <> struct py_backend::converter<pal_live::CompactPrefixView> {
    static optional<pal_live::CompactPrefixView> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!PyCapsule_IsValid(value, compact_prefix_name))
            return {};
        auto* owned = static_cast<flux_foundry::lite_ptr<const ir::Json>*>(
            PyCapsule_GetPointer(value, compact_prefix_name));
        if (!owned || !*owned)
            return {};
        return pal_live::CompactPrefixView{*owned};
    }
};
template <> struct py_backend::converter<pal_live::CompactMarkerFacts> {
    static optional<pal_live::CompactMarkerFacts> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 6))
            return {};
        std::array<std::string, 4> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto text = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!text)
                return {};
            fields[i] = std::move(*text);
        }
        std::optional<std::string> efforts[2];
        for (std::size_t i = 0; i < 2; ++i) {
            auto* item = PyTuple_GET_ITEM(value, i + 4);
            if (item == Py_None)
                continue;
            auto text = converter<std::string>::from(ctx, item);
            if (!text)
                return {};
            efforts[i] = std::move(*text);
        }
        return pal_live::CompactMarkerFacts{std::move(fields[0]),  std::move(fields[1]),
                                            std::move(fields[2]),  std::move(fields[3]),
                                            std::move(efforts[0]), std::move(efforts[1])};
    }
};
template <> struct py_backend::converter<pal_live::CompactMarkerResult> {
    static PyObject* to(context_t& ctx, pal_live::CompactMarkerResult value) {
        using namespace model_host_py_detail;
        if (auto* error = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *error));
        return tagged(0, converter<pal_live::CompactMarkerPin>::to(
                             ctx, std::move(std::get<pal_live::CompactMarkerPin>(value))));
    }
};
namespace model_host_py_detail {
struct InlineEnvelope {
    std::string bytes;
    std::vector<m::replay::MessageSlot> slots;
    std::optional<ir::ResolvedPolicy> policy;
};
inline optional<std::vector<m::replay::MessageSlot>> read_message_slots(py_backend::context_t& ctx,
                                                                        PyObject* entries) {
    if (!PyTuple_CheckExact(entries))
        return {};
    std::vector<m::replay::MessageSlot> slots;
    slots.reserve(PyTuple_GET_SIZE(entries));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(entries); ++i) {
        auto* row = PyTuple_GET_ITEM(entries, i);
        if (!tuple(row, 3))
            return {};
        auto position = history_py_detail::integer(PyTuple_GET_ITEM(row, 0));
        auto id = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 1));
        if (!position || *position > std::numeric_limits<std::size_t>::max() || !id || id->empty())
            return {};
        auto* pins = PyTuple_GET_ITEM(row, 2);
        m::replay::MessageBodyPins body;
        auto read_response = [&](PyObject* value, ir::ResponseRef& out) {
            if (value == Py_None)
                return true;
            auto pin = py_backend::converter<ir::ResponseRef>::from(ctx, value);
            if (!pin || !*pin)
                return false;
            out = std::move(*pin);
            return true;
        };
        if (tuple(pins, 3)) {
            if (!read_response(PyTuple_GET_ITEM(pins, 0), body.parts) ||
                !read_response(PyTuple_GET_ITEM(pins, 1), body.replay))
                return {};
            pins = PyTuple_GET_ITEM(pins, 2);
        }
        if (pins != Py_None) {
            if (body.replay)
                return {};
            if (tuple(pins, 2)) {
                auto* secondary = PyTuple_GET_ITEM(pins, 1);
                if (auto sealed =
                        py_backend::converter<m::replay::CompactMarkerPin>::from(ctx, secondary))
                    body.marker = std::move(*sealed);
                else {
                    auto view =
                        py_backend::converter<pal_live::CompactPrefixView>::from(ctx, secondary);
                    if (!view)
                        return {};
                    body.prefix = std::move(view->value);
                }
                pins = PyTuple_GET_ITEM(pins, 0);
            }
            auto output = py_backend::converter<m::replay::CompactOutputPin>::from(ctx, pins);
            if (!output || !output->value)
                return {};
            body.output = std::move(*output);
        }
        if (!body.parts && !body.replay && !body.output.value)
            return {};
        slots.push_back({static_cast<std::size_t>(*position), std::move(*id), std::move(body)});
    }
    return slots;
}
inline optional<InlineEnvelope> inline_envelope(py_backend::context_t& ctx, PyObject* value) {
    PyObject* entries = nullptr;
    std::optional<ir::ResolvedPolicy> policy;
    if (tuple(value, 3)) {
        auto* resolved = read_resolved_policy(PyTuple_GET_ITEM(value, 2));
        if (!resolved)
            return {};
        policy = *resolved;
    }
    if (tuple(value, 2) || policy) {
        entries = PyTuple_GET_ITEM(value, 1);
        if (!PyTuple_CheckExact(entries) || (!policy && !PyTuple_GET_SIZE(entries)))
            return {};
        value = PyTuple_GET_ITEM(value, 0);
    }
    auto bytes = py_backend::converter<std::string>::from(ctx, value);
    if (!bytes)
        return {};
    InlineEnvelope result{std::move(*bytes), {}, policy};
    if (!entries)
        return result;
    auto slots = read_message_slots(ctx, entries);
    if (!slots)
        return {};
    result.slots = std::move(*slots);
    return result;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::HostRequest> {
    static optional<::pal::native_v1::model::HostRequest> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3) && !tuple(value, 4) && !tuple(value, 5))
            return {};
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto request = inline_envelope(ctx, PyTuple_GET_ITEM(value, 1));
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!endpoint || !request || !timeout ||
            *timeout > std::numeric_limits<std::uint32_t>::max())
            return {};
        ir::ToolBatch tools;
        if (tuple(value, 5)) {
            auto pin = converter<ir::ToolBatch>::from(ctx, PyTuple_GET_ITEM(value, 4));
            if (!pin)
                return {};
            tools = std::move(*pin);
        }
        ir::MessageBatch right;
        ir::FrozenInput frozen;
        ir::ActiveInput active;
        if (tuple(value, 4) || (tools && PyTuple_GET_ITEM(value, 3) != Py_None)) {
            auto* item = PyTuple_GET_ITEM(value, 3);
            if (auto input = converter<ir::ActiveInput>::from(ctx, item))
                active = std::move(*input);
            else if (auto prefix = converter<ir::FrozenInput>::from(ctx, item))
                frozen = std::move(*prefix);
            else if (auto batch = converter<ir::MessageBatch>::from(ctx, item))
                right = std::move(*batch);
            else
                return {};
        }
        return m::HostRequest{std::move(*endpoint),
                              std::move(request->bytes),
                              static_cast<std::uint32_t>(*timeout),
                              std::move(right),
                              std::move(tools),
                              std::move(frozen),
                              std::move(request->slots),
                              request->policy,
                              std::move(active)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::LeftAccess> {
    static optional<::pal::native_v1::model::LeftAccess> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto token = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!endpoint || !scope || !token)
            return {};
        return m::LeftAccess{{std::move(*endpoint), std::move(*scope)}, *token};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::LeftUpdate> {
    static optional<::pal::native_v1::model::LeftUpdate> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto base = converter<m::LeftAccess>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto* append = PyTuple_GET_ITEM(value, 1);
        auto segment = inline_envelope(ctx, PyTuple_GET_ITEM(value, 2));
        if (!base || !PyBool_Check(append) || !segment || segment->policy)
            return {};
        return m::LeftUpdate{std::move(*base),
                             append == Py_True ? m::LeftChange::append : m::LeftChange::replace,
                             std::move(segment->bytes), std::move(segment->slots)};
    }
};
// Keep the old tuple of batch pins as an explicit compatibility value.
template <> struct py_backend::converter<::pal::native_v1::ir::StableBatchList> {
    static optional<::pal::native_v1::ir::StableBatchList> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        ir::BatchSeries series;
        auto* leading = value;
        if (tuple(value, 2) && PyTuple_CheckExact(PyTuple_GET_ITEM(value, 0))) {
            auto parsed = converter<ir::BatchSeries>::from(ctx, PyTuple_GET_ITEM(value, 1));
            if (!parsed)
                return {};
            series = std::move(*parsed);
            leading = PyTuple_GET_ITEM(value, 0);
        }
        std::vector<ir::MessageBatch> batches;
        batches.reserve(PyTuple_GET_SIZE(leading));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(leading); ++i) {
            auto batch = converter<ir::MessageBatch>::from(ctx, PyTuple_GET_ITEM(leading, i));
            if (!batch)
                return {};
            batches.push_back(std::move(*batch));
        }
        return ir::StableBatchList(std::move(batches), std::move(series));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::LeftSync> {
    static optional<::pal::native_v1::model::LeftSync> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto base = converter<m::LeftAccess>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto preamble = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto batches = converter<ir::StableBatchList>::from(ctx, PyTuple_GET_ITEM(value, 2));
        if (!base || !preamble || !batches)
            return {};
        return m::LeftSync{std::move(*base), std::move(*preamble), std::move(*batches)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::LeftReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::LeftReceipt value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(value.code),
                                                        text(ctx, std::string(value.diagnostic)),
                                                        number(value.token), number(value.count)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::replay::Policy> {
    using Policy = ::pal::native_v1::model::replay::Policy;
    static optional<Policy> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 8) || !PyBool_Check(PyTuple_GET_ITEM(value, 7)))
            return {};
        auto read = [&](PyObject* item) -> optional<std::string> {
            if (!PyUnicode_CheckExact(item))
                return {};
            return converter<std::string>::from(ctx, item);
        };
        auto shape = read(PyTuple_GET_ITEM(value, 0)), endpoint = read(PyTuple_GET_ITEM(value, 1)),
             model = read(PyTuple_GET_ITEM(value, 2)), origin = read(PyTuple_GET_ITEM(value, 3));
        if (!shape || !endpoint || !model || !origin || shape->empty() || endpoint->empty() ||
            model->empty() || origin->empty())
            return {};
        Policy policy{{std::move(*shape), std::move(*endpoint), std::move(*model)},
                      std::move(*origin),
                      {},
                      {},
                      {},
                      PyTuple_GET_ITEM(value, 7) == Py_True};
        auto* bindings = PyTuple_GET_ITEM(value, 4);
        if (!PyTuple_CheckExact(bindings))
            return {};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bindings); ++i) {
            auto* row = PyTuple_GET_ITEM(bindings, i);
            if (!tuple(row, 3))
                return {};
            auto sh = read(PyTuple_GET_ITEM(row, 0)), ep = read(PyTuple_GET_ITEM(row, 1)),
                 mo = read(PyTuple_GET_ITEM(row, 2));
            if (!sh || !ep || !mo)
                return {};
            policy.accepted.insert({std::move(*sh), std::move(*ep), std::move(*mo)});
        }
        auto read_set = [&](PyObject* items, auto& output) {
            if (!PyTuple_CheckExact(items))
                return false;
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(items); ++i) {
                auto item = read(PyTuple_GET_ITEM(items, i));
                if (!item)
                    return false;
                output.insert(std::move(*item));
            }
            return true;
        };
        if (!read_set(PyTuple_GET_ITEM(value, 5), policy.aliases) ||
            !read_set(PyTuple_GET_ITEM(value, 6), policy.levels))
            return {};
        return policy;
    }
};
namespace model_host_py_detail {
inline constexpr char replay_policy_name[] = "pal.native.replay_policy.v1";
inline m::replay::PolicyPin* read_replay_policy(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, replay_policy_name))
        return nullptr;
    return static_cast<m::replay::PolicyPin*>(PyCapsule_GetPointer(value, replay_policy_name));
}
}
template <> struct py_backend::converter<::pal::native_v1::model::replay::PolicyPin> {
    using Pin = ::pal::native_v1::model::replay::PolicyPin;
    static PyObject* to(context_t&, Pin value) {
        using namespace model_host_py_detail;
        if (!value.valid()) {
            PyErr_SetString(PyExc_ValueError, "invalid replay policy pin");
            return nullptr;
        }
        auto owned = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!owned)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(owned.get(), replay_policy_name,
                                      [](PyObject* item) { delete read_replay_policy(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
namespace model_host_py_detail {
inline std::optional<m::replay::HistoryAdmission> read_history_admission(PyObject* fields) {
    if (!tuple(fields, 8))
        return {};
    std::array<bool, 8> flags{};
    for (std::size_t i = 0; i < flags.size(); ++i) {
        auto* item = PyTuple_GET_ITEM(fields, i);
        if (!PyBool_Check(item))
            return {};
        flags[i] = item == Py_True;
    }
    return m::replay::HistoryAdmission{flags[0], flags[1], flags[2], flags[3],
                                       flags[4], flags[5], flags[6], flags[7]};
}
}
template <> struct py_backend::converter<::pal::native_v1::model::replay::GuardRequest> {
    using Request = ::pal::native_v1::model::replay::GuardRequest;
    static optional<Request> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (tuple(value, 3) || tuple(value, 4)) {
            auto* pin = read_replay_policy(PyTuple_GET_ITEM(value, 0));
            auto* route = PyTuple_GET_ITEM(value, 1);
            auto* payload = PyTuple_GET_ITEM(value, 2);
            if (!pin || !pin->valid() || !PyBool_Check(route) || !PyBool_Check(payload))
                return {};
            std::optional<m::replay::HistoryAdmission> history;
            if (tuple(value, 4)) {
                auto* fields = PyTuple_GET_ITEM(value, 3);
                if (PyBool_Check(fields)) {
                    if (!pin->policy()->catalog || (fields == Py_True && !pin->policy()->history))
                        return {};
                    if (fields == Py_True)
                        history = pin->policy()->history;
                } else {
                    // Detached standalone fixtures may supply explicit facts.
                    // Catalogue-issued pins never accept caller-substituted facts.
                    if (pin->policy()->catalog && pin->policy()->history)
                        return {};
                    history = read_history_admission(fields);
                    if (!history)
                        return {};
                }
            }
            return Request(m::replay::GuardUse{*pin, route == Py_True, payload == Py_True,
                                               std::move(history)});
        }
        auto encoded = converter<std::string>::from(ctx, value);
        if (!encoded)
            return {};
        return Request(std::move(*encoded));
    }
};
namespace model_host_py_detail {
struct BudgetSurfaceWire {
    m::budget::Surface surface;
    std::vector<m::replay::MessageSlot> slots;
};
inline optional<BudgetSurfaceWire> read_budget_surface(py_backend::context_t& ctx,
                                                       PyObject* value) {
    if (!tuple(value, 8))
        return {};
    auto suffix = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
    auto slots = read_message_slots(ctx, PyTuple_GET_ITEM(value, 1));
    auto* supplied_policy = PyTuple_GET_ITEM(value, 2);
    auto* resolved = read_resolved_policy(supplied_policy);
    auto* temperature = PyTuple_GET_ITEM(value, 3);
    auto tool_choice = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 4));
    auto* model = PyTuple_GET_ITEM(value, 5);
    auto scope = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 6));
    auto instructions = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 7));
    if (!suffix || !slots || (!resolved && supplied_policy != Py_None) || !tool_choice || !scope ||
        !instructions)
        return {};
    std::optional<std::string> hint;
    if (model != Py_None) {
        auto text = py_backend::converter<std::string>::from(ctx, model);
        if (!text)
            return {};
        hint = std::move(*text);
    }
    std::optional<double> temp;
    if (temperature != Py_None) {
        if (!PyFloat_CheckExact(temperature) && !PyLong_CheckExact(temperature))
            return {};
        auto number = PyFloat_AsDouble(temperature);
        if (PyErr_Occurred() || !std::isfinite(number))
            return {};
        temp = number;
    }
    auto effective =
        resolved ? *resolved : ir::ResolvedPolicy{0, {}, {}, ir::ThinkingSelection::configured, {}};
    ir::Policy policy{effective.max_output_tokens, temp,
                      effective.thinking_level,    effective.thinking_budget_tokens,
                      std::move(*tool_choice),     effective.thinking_selection,
                      effective.reasoning_context};
    return BudgetSurfaceWire{{std::move(policy), std::move(hint), std::move(*scope),
                              std::move(*instructions), std::move(*suffix)},
                             std::move(*slots)};
}
}
template <> struct py_backend::converter<::pal::native_v1::model::budget::BoundarySelection> {
    using Selection = ::pal::native_v1::model::budget::BoundarySelection;
    static optional<Selection> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (tuple(value, 2)) {
            auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
            auto* configuration = PyTuple_GET_ITEM(value, 1);
            if (!generation || !PyUnicode_CheckExact(configuration))
                return {};
            auto digest = converter<std::string>::from(ctx, configuration);
            if (!digest)
                return {};
            return Selection(m::budget::BoundaryProfile{*generation, std::move(*digest)});
        }
        auto legacy = converter<std::string>::from(ctx, value);
        if (!legacy)
            return {};
        return Selection(std::move(*legacy));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::Input> {
    static optional<::pal::native_v1::model::budget::Input> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 7) && !tuple(value, 8) && !tuple(value, 9))
            return {};
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto boundary =
            converter<m::budget::BoundarySelection>::from(ctx, PyTuple_GET_ITEM(value, 2));
        auto preamble = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        auto stable = converter<ir::StableBatchList>::from(ctx, PyTuple_GET_ITEM(value, 4));
        auto* encoded = PyTuple_GET_ITEM(value, 5);
        std::optional<m::budget::Surface> surface;
        optional<InlineEnvelope> right;
        if (tuple(encoded, 8)) {
            auto typed = read_budget_surface(ctx, encoded);
            if (!typed)
                return {};
            surface = std::move(typed->surface);
            right = InlineEnvelope{"", std::move(typed->slots), {}};
        } else
            right = inline_envelope(ctx, encoded);
        auto policy = converter<m::replay::GuardRequest>::from(ctx, PyTuple_GET_ITEM(value, 6));
        if (!endpoint || !scope || !boundary || !preamble || !right || !policy || !stable)
            return {};
        ir::ToolBatch tools;
        if (tuple(value, 9)) {
            auto pin = converter<ir::ToolBatch>::from(ctx, PyTuple_GET_ITEM(value, 8));
            if (!pin)
                return {};
            tools = std::move(*pin);
        }
        ir::MessageBatch right_batch;
        ir::FrozenInput frozen;
        ir::ActiveInput active;
        if (tuple(value, 8) || (tools && PyTuple_GET_ITEM(value, 7) != Py_None)) {
            auto* item = PyTuple_GET_ITEM(value, 7);
            if (auto input = converter<ir::ActiveInput>::from(ctx, item))
                active = std::move(*input);
            else if (auto prefix = converter<ir::FrozenInput>::from(ctx, item))
                frozen = std::move(*prefix);
            else if (auto batch = converter<ir::MessageBatch>::from(ctx, item))
                right_batch = std::move(*batch);
            else
                return {};
        }
        return m::budget::Input{{std::move(*endpoint), std::move(*scope)},
                                std::move(*boundary),
                                std::move(*preamble),
                                std::move(*stable),
                                std::move(right->bytes),
                                std::move(*policy),
                                std::move(right_batch),
                                std::move(tools),
                                std::move(frozen),
                                std::move(right->slots),
                                right->policy,
                                std::move(surface),
                                std::move(active)};
    }
};
namespace model_host_py_detail {
inline constexpr char usage_name[] = "pal.native.budget.usage_prefix.v1";
inline m::budget::UsagePrefix const* read_usage(PyObject* item) noexcept {
    if (!PyCapsule_IsValid(item, usage_name))
        return nullptr;
    return static_cast<m::budget::UsagePrefix const*>(PyCapsule_GetPointer(item, usage_name));
}
inline PyObject* usage_value(m::budget::UsagePrefix prefix) {
    if (!prefix)
        return Py_NewRef(Py_None);
    auto owned = std::unique_ptr<m::budget::UsagePrefix>(
        new (std::nothrow) m::budget::UsagePrefix(std::move(prefix)));
    if (!owned)
        return PyErr_NoMemory();
    auto* item = PyCapsule_New(owned.get(), usage_name,
                               [](PyObject* capsule) { delete read_usage(capsule); });
    if (item)
        (void)owned.release();
    return item;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::budget::RememberUsage> {
    static optional<::pal::native_v1::model::budget::RememberUsage> from(context_t& ctx,
                                                                         PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 4))
            return {};
        auto* prefix = read_usage(PyTuple_GET_ITEM(value, 0));
        auto tokens = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto boundary =
            converter<m::budget::BoundarySelection>::from(ctx, PyTuple_GET_ITEM(value, 3));
        if (!prefix || !tokens || !boundary)
            return {};
        auto* source = PyTuple_GET_ITEM(value, 1);
        if (PyUnicode_Check(source)) {
            auto response = converter<std::string>::from(ctx, source);
            if (response)
                return m::budget::RememberUsage{
                    *prefix, std::move(*boundary), std::move(*response), *tokens, {}};
        } else if (auto pin = converter<ir::ResponseRef>::from(ctx, source))
            return m::budget::RememberUsage{
                *prefix, std::move(*boundary), {}, *tokens, std::move(*pin)};
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::Remember> {
    static optional<::pal::native_v1::model::budget::Remember> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto input = converter<m::budget::Input>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto tokens = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!input || !tokens)
            return {};
        auto* source = PyTuple_GET_ITEM(value, 1);
        if (PyUnicode_Check(source)) {
            auto response = converter<std::string>::from(ctx, source);
            if (!response)
                return {};
            return m::budget::Remember{std::move(*input), std::move(*response), *tokens};
        }
        auto pin = converter<ir::ResponseRef>::from(ctx, source);
        if (!pin)
            return {};
        return m::budget::Remember{std::move(*input), {}, *tokens, std::move(*pin)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::SwitchAssessment> {
    using Input = ::pal::native_v1::model::budget::SwitchAssessment;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto history = converter<m::budget::Input>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto fixed = converter<m::budget::Input>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto facts = converter<m::SwitchAdviceInput>::from(ctx, PyTuple_GET_ITEM(value, 2));
        if (!history || !fixed || !facts)
            return {};
        return Input{std::move(*history), std::move(*fixed), std::move(*facts)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::SwitchAssessmentReply> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::budget::SwitchAssessmentReply value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(iNiNNN)", static_cast<int>(value.code), text(ctx, std::string(value.diagnostic)),
            static_cast<int>(value.stage), converter<m::SwitchAdviceReceipt>::to(ctx, value.advice),
            number(value.history_prepared), number(value.fixed_prepared)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::Reply value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNNNNN)", static_cast<int>(value.code), text(ctx, std::string(value.diagnostic)),
            number(value.estimate), number(value.growth), number(value.baseline),
            PyBool_FromLong(value.matched), PyBool_FromLong(value.uncertain),
            PyBool_FromLong(value.native_window), number(value.prepared_stable)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::TerminalUsageReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::budget::TerminalUsageReceipt value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(NO)", converter<m::budget::Reply>::to(ctx, value.reply),
                          value.published ? Py_True : Py_False));
    }
};

namespace model_host_py_detail {
inline constexpr char count_terms_name[] = "pal.native.budget.count_terms.v1";
inline constexpr char count_seed_name[] = "pal.native.budget.count_seed.v1";
inline m::budget::CountSeed const* read_count_seed(PyObject* item) noexcept {
    if (!PyCapsule_IsValid(item, count_seed_name))
        return nullptr;
    return static_cast<m::budget::CountSeed const*>(PyCapsule_GetPointer(item, count_seed_name));
}
inline m::budget::CountTerms const* read_terms(PyObject* item) noexcept {
    if (auto* seed = read_count_seed(item))
        return &seed->terms;
    if (!PyCapsule_IsValid(item, count_terms_name))
        return nullptr;
    return static_cast<m::budget::CountTerms const*>(PyCapsule_GetPointer(item, count_terms_name));
}
inline PyObject* count_seed(std::optional<m::budget::CountSeed> seed) {
    if (!seed)
        return Py_NewRef(Py_None);
    auto owned = std::unique_ptr<m::budget::CountSeed>(new (std::nothrow)
                                                           m::budget::CountSeed(std::move(*seed)));
    if (!owned)
        return PyErr_NoMemory();
    auto* item = PyCapsule_New(owned.get(), count_seed_name,
                               [](PyObject* capsule) { delete read_count_seed(capsule); });
    if (item)
        (void)owned.release();
    return item;
}
inline void destroy_count_terms(PyObject* value) noexcept {
    delete static_cast<m::budget::CountTerms*>(PyCapsule_GetPointer(value, count_terms_name));
}
inline PyObject* count_terms(std::optional<m::budget::CountTerms> const& terms) {
    if (!terms)
        return Py_NewRef(Py_None);
    auto owned =
        std::unique_ptr<m::budget::CountTerms>(new (std::nothrow) m::budget::CountTerms(*terms));
    if (!owned)
        return PyErr_NoMemory();
    auto* result = PyCapsule_New(owned.get(), count_terms_name, destroy_count_terms);
    if (result)
        (void)owned.release();
    return result;
}
}
namespace model_host_py_detail {
inline optional<m::budget::Limits> read_budget_limits(PyObject* policy) {
    if (!PyTuple_Check(policy))
        return {};
    if (PyTuple_GET_SIZE(policy) == 3) {
        auto margin = history_py_detail::integer(PyTuple_GET_ITEM(policy, 0));
        auto* verify = PyTuple_GET_ITEM(policy, 1);
        auto* compact = PyTuple_GET_ITEM(policy, 2);
        if (!margin || !PyBool_Check(verify) || !PyBool_Check(compact))
            return {};
        return m::budget::Limits{
            0, 0, 0, *margin, 0, 0, verify == Py_True, false, compact == Py_True, true};
    }
    if (PyTuple_GET_SIZE(policy) != 9)
        return {};
    std::array<std::uint64_t, 6> limits{};
    for (std::size_t i = 0; i < limits.size(); ++i) {
        auto n = history_py_detail::integer(PyTuple_GET_ITEM(policy, i));
        if (!n)
            return {};
        limits[i] = *n;
    }
    for (auto i = 6; i < 9; ++i)
        if (!PyBool_Check(PyTuple_GET_ITEM(policy, i)))
            return {};
    return m::budget::Limits{limits[0],
                             limits[1],
                             limits[2],
                             limits[3],
                             limits[4],
                             limits[5],
                             PyTuple_GET_ITEM(policy, 6) == Py_True,
                             PyTuple_GET_ITEM(policy, 7) == Py_True,
                             PyTuple_GET_ITEM(policy, 8) == Py_True};
}
}
template <> struct py_backend::converter<::pal::native_v1::model::budget::PlanningInput> {
    static optional<::pal::native_v1::model::budget::PlanningInput> from(context_t& ctx,
                                                                         PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto limits = read_budget_limits(PyTuple_GET_ITEM(value, 1));
        auto request = converter<m::budget::Input>::from(ctx, PyTuple_GET_ITEM(value, 0));
        if (!request || !limits)
            return {};
        return m::budget::PlanningInput{std::move(*request), *limits};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CatalogueSuccessorOpening> {
    static optional<::pal::native_v1::model::CatalogueSuccessorOpening> from(context_t& ctx,
                                                                             PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 4) || !PyBool_Check(PyTuple_GET_ITEM(value, 3)))
            return {};
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto mount = converter<m::MountRequest>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!id || !*id || !mount || !timeout || !*timeout || *timeout > UINT32_MAX)
            return {};
        return m::CatalogueSuccessorOpening{{*id},
                                            std::move(*mount),
                                            static_cast<std::uint32_t>(*timeout),
                                            PyTuple_GET_ITEM(value, 3) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::OwnedSuccessorOpening> {
    static optional<::pal::native_v1::model::OwnedSuccessorOpening> from(context_t& ctx,
                                                                         PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 5) || !PyBool_Check(PyTuple_GET_ITEM(value, 4)))
            return {};
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto mount = converter<m::MountRequest>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto* context = PyTuple_GET_ITEM(value, 2);
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        if (!id || !*id || !mount || !tuple(context, 4) || !timeout || !*timeout ||
            *timeout > UINT32_MAX)
            return {};
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(context, 0));
        auto boundary =
            converter<m::budget::BoundarySelection>::from(ctx, PyTuple_GET_ITEM(context, 1));
        auto guard = converter<m::replay::GuardRequest>::from(ctx, PyTuple_GET_ITEM(context, 2));
        auto limits = read_budget_limits(PyTuple_GET_ITEM(context, 3));
        if (!scope || !boundary || !guard || !limits)
            return {};
        return m::OwnedSuccessorOpening{{*id},
                                        std::move(*mount),
                                        std::move(*scope),
                                        std::move(*boundary),
                                        std::move(*guard),
                                        *limits,
                                        static_cast<std::uint32_t>(*timeout),
                                        PyTuple_GET_ITEM(value, 4) == Py_True};
    }
};
namespace model_host_py_detail {
inline PyObject* admission_value(std::optional<m::budget::Admission> value) {
    if (!value)
        return Py_NewRef(Py_None);
    return history_py_detail::checked(Py_BuildValue(
        "(ONN)", value->compact_required ? Py_True : Py_False,
        number(value->basis.generation_target), number(value->basis.reserved_output)));
}
inline PyObject* planned_value(py_backend::context_t& ctx, m::budget::Planned const& value,
                               PyObject* pending) {
    auto const& p = value.policy;
    py_backend::object_ref terms(pending, py_backend::ref_policy::owned);
    if (!terms.get())
        return nullptr;
    return history_py_detail::checked(
        Py_BuildValue("(NNNiNNN)", py_backend::converter<m::budget::Reply>::to(ctx, value.measured),
                      number(p.physical), number(p.target), static_cast<int>(p.count),
                      PyBool_FromLong(p.premium), terms.release(), admission_value(p.admission)));
}
}
template <> struct py_backend::converter<::pal::native_v1::model::budget::Planned> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::Planned const& value) {
        using namespace model_host_py_detail;
        return planned_value(ctx, value, count_terms(value.policy.terms));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::CountPlan> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::CountPlan value) {
        using namespace model_host_py_detail;
        return planned_value(ctx, value.plan, count_seed(std::move(value.seed)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::GenerationBudget> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::GenerationBudget value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<m::budget::CountPlan>::to(ctx, std::move(value.count)),
                          usage_value(std::move(value.usage))));
    }
};
namespace model_host_py_detail {
inline constexpr char generation_name[] = "pal.native.model.generation_input.v3";
inline m::budget::GenerateSeed const* generation_seed(PyObject* item) noexcept {
    if (!PyCapsule_IsValid(item, generation_name))
        return nullptr;
    return static_cast<m::budget::GenerateSeed const*>(PyCapsule_GetPointer(item, generation_name));
}
inline PyObject* generation_value(std::optional<m::budget::GenerateSeed> seed) {
    if (!seed)
        return Py_NewRef(Py_None);
    auto owned = std::unique_ptr<m::budget::GenerateSeed>(
        new (std::nothrow) m::budget::GenerateSeed(std::move(*seed)));
    if (!owned)
        return PyErr_NoMemory();
    auto* item = PyCapsule_New(owned.get(), generation_name,
                               [](PyObject* cap) { delete generation_seed(cap); });
    if (item)
        (void)owned.release();
    return item;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::budget::PreparedGeneration> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::PreparedGeneration value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<m::budget::GenerationBudget>::to(ctx, std::move(value.budget)),
            generation_value(std::move(value.input))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::PrepareGeneration> {
    static optional<::pal::native_v1::model::budget::PrepareGeneration> from(context_t& ctx,
                                                                             PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2) || !PyBool_Check(PyTuple_GET_ITEM(value, 1)))
            return {};
        auto planning = converter<m::budget::PlanningInput>::from(ctx, PyTuple_GET_ITEM(value, 0));
        if (!planning)
            return {};
        return m::budget::PrepareGeneration{std::move(*planning),
                                            PyTuple_GET_ITEM(value, 1) == Py_True};
    }
};
namespace model_host_py_detail {
inline flux_foundry::lite_ptr<const m::compact::DecimalRanges> compact_decimals() {
    static const auto ranges = [] {
        m::compact::DecimalRanges out;
        for (std::uint32_t cp = 0; cp < 0x110000; ++cp) {
            if (!Py_UNICODE_ISDECIMAL(cp))
                continue;
            if (!out.empty() && out.back().second + 1 == cp)
                out.back().second = cp;
            else
                out.emplace_back(cp, cp);
        }
        return flux_foundry::make_lite_ptr<const m::compact::DecimalRanges>(std::move(out));
    }();
    return ranges;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::PrepareCompactGeneration> {
    static optional<::pal::native_v1::model::PrepareCompactGeneration> from(context_t& ctx,
                                                                            PyObject* value) {
        using namespace model_host_py_detail;
        if ((!tuple(value, 3) && !tuple(value, 4)) || !PyBool_Check(PyTuple_GET_ITEM(value, 1)) ||
            !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        auto planning = converter<m::budget::PlanningInput>::from(ctx, PyTuple_GET_ITEM(value, 0));
        if (!planning)
            return {};
        std::optional<m::compact::MarkerRoute> route;
        if (tuple(value, 4)) {
            auto* facts = PyTuple_GET_ITEM(value, 3);
            if (!tuple(facts, 3))
                return {};
            auto model = converter<std::string>::from(ctx, PyTuple_GET_ITEM(facts, 0));
            auto origin = converter<std::string>::from(ctx, PyTuple_GET_ITEM(facts, 1));
            auto adapter = converter<std::string>::from(ctx, PyTuple_GET_ITEM(facts, 2));
            if (!model || !origin || !adapter)
                return {};
            route.emplace(m::compact::MarkerRoute{std::move(*model), std::move(*origin),
                                                  std::move(*adapter), compact_decimals()});
        }
        return m::PrepareCompactGeneration{std::move(*planning),
                                           PyTuple_GET_ITEM(value, 1) == Py_True,
                                           PyTuple_GET_ITEM(value, 2) == Py_True, std::move(route)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::PreparedCompact> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::PreparedCompact value) {
        using namespace model_host_py_detail;
        if (auto* error = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *error));
        auto prepared = std::move(std::get<m::PreparedCompactGeneration>(value));
        return tagged(0, history_py_detail::checked(
                             Py_BuildValue("(NN)", number(prepared.attempt.value),
                                           converter<m::budget::PreparedGeneration>::to(
                                               ctx, std::move(prepared.prepared)))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::CountResult> {
    static optional<::pal::native_v1::model::budget::CountResult> from(context_t&,
                                                                       PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto* terms = PyTuple_GET_ITEM(value, 0);
        auto* typed = read_terms(terms);
        if (!typed)
            return {};
        auto copy = *typed;
        auto* count = PyTuple_GET_ITEM(value, 1);
        if (count == Py_None)
            return m::budget::CountResult{copy, {}};
        auto provider = history_py_detail::integer(count);
        if (!provider)
            return {};
        return m::budget::CountResult{copy, *provider};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::Decision> {
    static PyObject* to(context_t&, ::pal::native_v1::model::budget::Decision value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNN)", static_cast<int>(value.code), number(value.estimate_high),
            number(value.estimate), number(value.target), PyBool_FromLong(value.premium)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCacheScope> {
    static optional<::pal::native_v1::model::HostCacheScope> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2) && !tuple(value, 3) && !tuple(value, 4) && !tuple(value, 7))
            return {};
        auto turn = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto frontier = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!turn || !frontier)
            return {};
        bool requested = false;
        if (PyTuple_GET_SIZE(value) >= 3) {
            auto* flag = PyTuple_GET_ITEM(value, 2);
            if (!PyBool_Check(flag))
                return {};
            requested = flag == Py_True;
        }
        std::optional<m::HostNumber> token;
        if (tuple(value, 4) || (tuple(value, 7) && PyTuple_GET_ITEM(value, 3) != Py_None)) {
            auto* raw = PyTuple_GET_ITEM(value, 3);
            if (!requested || PyBool_Check(raw) || !PyLong_Check(raw))
                return {};
            auto number = PyLong_AsUnsignedLongLong(raw);
            if (PyErr_Occurred() || !number)
                return {};
            token = m::HostNumber{number};
        }
        std::optional<m::anchor::Context> anchor;
        if (tuple(value, 7)) {
            auto* transient = PyTuple_GET_ITEM(value, 4);
            auto metadata = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 5));
            if (!PyBool_Check(transient) || !metadata || !PyBool_Check(PyTuple_GET_ITEM(value, 6)))
                return {};
            auto parsed = ir::parse_json(*metadata);
            auto* object = std::get_if<ir::Json>(&parsed);
            if (!object || !object->is_object())
                return {};
            anchor.emplace(m::anchor::Context{transient == Py_True, std::move(*object),
                                              PyTuple_GET_ITEM(value, 6) == Py_True});
        }
        return m::HostCacheScope{std::move(*turn), std::move(*frontier), requested, token,
                                 std::move(anchor)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::anchor::Query> {
    static optional<::pal::native_v1::model::anchor::Query> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3) || !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!scope || !endpoint)
            return {};
        return m::anchor::Query{std::move(*scope), std::move(*endpoint),
                                PyTuple_GET_ITEM(value, 2) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::anchor::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::anchor::Reply value) {
        using namespace model_host_py_detail;
        if (auto* error = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *error));
        auto* anchor = std::get_if<m::anchor::Selection>(&value);
        if (!anchor)
            return tagged(0, Py_NewRef(Py_None));
        auto count = anchor->prefix->count;
        auto* input = history_py_detail::checked(
            converter<ir::FrozenInput>::to(ctx, std::move(anchor->prefix)));
        auto* tools = anchor->tools ? history_py_detail::checked(converter<ir::ToolBatch>::to(
                                          ctx, std::move(anchor->tools)))
                                    : Py_NewRef(Py_None);
        return tagged(0, history_py_detail::checked(Py_BuildValue(
                             "(ssssNKNOO)", anchor->shell.c_str(), anchor->message_id.c_str(),
                             anchor->dialect.c_str(), anchor->shape.c_str(), input,
                             static_cast<unsigned long long>(count), tools,
                             anchor->read_confirmed ? Py_True : Py_False,
                             anchor->compact_scope_safe ? Py_True : Py_False)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::GenerationContext> {
    static optional<::pal::native_v1::model::GenerationContext> from(context_t& ctx,
                                                                     PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto purpose = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!purpose || *purpose > 1 || !scope)
            return {};
        return m::GenerationContext{static_cast<m::GenerationPurpose>(*purpose), std::move(*scope)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RetryOptions> {
    static optional<::pal::native_v1::model::RetryOptions> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto limit = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto entropy = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!limit || !*limit || *limit > 0xffffffffu || !entropy || *entropy > 1000000)
            return {};
        return m::RetryOptions{static_cast<std::uint32_t>(*limit),
                               static_cast<std::uint32_t>(*entropy)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery::Ticket> {
    static optional<::pal::native_v1::model::recovery::Ticket> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number || !*number)
            return {};
        return ::pal::native_v1::model::recovery::Ticket{*number};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery::Step> {
    static PyObject* to(context_t&, ::pal::native_v1::model::recovery::Step value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKK)", static_cast<int>(value.action), static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.attempt),
            static_cast<unsigned long long>(value.upper)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RecoveryFragment> {
    static optional<::pal::native_v1::model::RecoveryFragment> from(context_t& ctx,
                                                                    PyObject* item) {
        using namespace model_host_py_detail;
        if (!tuple(item, 2))
            return {};
        auto pin = converter<ir::ResponseRef>::from(ctx, PyTuple_GET_ITEM(item, 0));
        auto* raw_ids = PyTuple_GET_ITEM(item, 1);
        if (!pin || !*pin || !PyTuple_CheckExact(raw_ids))
            return {};
        std::vector<std::string> ids;
        ids.reserve(PyTuple_GET_SIZE(raw_ids));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw_ids); ++i) {
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw_ids, i));
            if (!id || id->empty())
                return {};
            ids.push_back(std::move(*id));
        }
        return m::RecoveryFragment{std::move(*pin), std::move(ids)};
    }
};
inline constexpr char recovery_command_name[] = "pal_live.recovery_command.v1";
inline pal_live::RecoveryCommand* recovery_command(PyObject* value) {
    return static_cast<pal_live::RecoveryCommand*>(
        PyCapsule_GetPointer(value, recovery_command_name));
}
template <> struct py_backend::converter<pal_live::RecoveryCommand> {
    static PyObject* to(context_t&, pal_live::RecoveryCommand value) {
        if (!value.value)
            return Py_NewRef(Py_None);
        auto owned = std::make_unique<pal_live::RecoveryCommand>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), recovery_command_name,
                                      [](PyObject* item) { delete recovery_command(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
inline constexpr char recovery_binding_name[] = "pal_live.recovery_binding.v1";
inline ::pal::native_v1::model::RecoveryBindingRef* recovery_binding(PyObject* value) {
    return static_cast<::pal::native_v1::model::RecoveryBindingRef*>(
        PyCapsule_GetPointer(value, recovery_binding_name));
}
template <> struct py_backend::converter<::pal::native_v1::model::RecoveryBindingRef> {
    using Binding = ::pal::native_v1::model::RecoveryBindingRef;
    static optional<Binding> from(context_t&, PyObject* value) {
        if (value == Py_None)
            return Binding{};
        if (!PyCapsule_IsValid(value, recovery_binding_name))
            return {};
        auto* pin = recovery_binding(value);
        if (!pin || !*pin)
            return {};
        return std::exchange(*pin, Binding{});
    }
    static PyObject* to(context_t&, Binding value) {
        if (!value)
            return Py_NewRef(Py_None);
        auto owned = std::make_unique<Binding>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), recovery_binding_name,
                                      [](PyObject* item) { delete recovery_binding(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
inline constexpr char recovery_generation_name[] = "pal_live.recovery_generation.v1";
inline pal_live::RecoveryGenerationCommand* recovery_generation(PyObject* value) {
    return static_cast<pal_live::RecoveryGenerationCommand*>(
        PyCapsule_GetPointer(value, recovery_generation_name));
}
template <> struct py_backend::converter<pal_live::RecoveryGenerationCommand> {
    static PyObject* to(context_t&, pal_live::RecoveryGenerationCommand value) {
        if (!value.value)
            return Py_NewRef(Py_None);
        auto owned = std::make_unique<pal_live::RecoveryGenerationCommand>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), recovery_generation_name,
                                      [](PyObject* item) { delete recovery_generation(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RecoveryOptions> {
    static optional<::pal::native_v1::model::RecoveryOptions> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2) || !PyBool_Check(PyTuple_GET_ITEM(value, 0)))
            return {};
        bool capture = PyTuple_GET_ITEM(value, 0) == Py_True;
        auto* raw = PyTuple_GET_ITEM(value, 1);
        if (raw == Py_None)
            return m::RecoveryOptions{capture, {}};
        if (capture || !PyCapsule_IsValid(raw, recovery_generation_name))
            return {};
        auto* command = recovery_generation(raw);
        if (!command || !command->value)
            return {};
        auto permit = std::move(command->value);
        command->value.reset();
        auto binding = permit->claim ? permit->claim->lock() : m::RecoveryBindingRef{};
        if (!binding)
            return {};
        return m::RecoveryOptions{false, m::RecoveryPermit{std::move(binding), permit->ticket,
                                                           permit->attempt, permit->upper,
                                                           std::move(permit->previous)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryTransform> {
    static optional<::pal::native_v1::model::HostRecoveryTransform> from(context_t& ctx,
                                                                         PyObject* value) {
        using namespace model_host_py_detail;
        if (PyCapsule_IsValid(value, recovery_command_name)) {
            auto* command = recovery_command(value);
            if (!command || !command->value)
                return {};
            auto result = std::move(command->value);
            command->value.reset();
            if (command->bound) {
                result->binding = command->claim ? command->claim->lock() : m::RecoveryBindingRef{};
                if (!result->binding)
                    return {};
            }
            return std::move(*result);
        }
        if (!tuple(value, 4))
            return {};
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!endpoint || endpoint->empty() || !op || *op > 1)
            return {};
        auto read = [&](PyObject* raw) -> optional<std::vector<m::RecoveryFragment>> {
            if (!PyTuple_CheckExact(raw))
                return {};
            std::vector<m::RecoveryFragment> fragments;
            fragments.reserve(PyTuple_GET_SIZE(raw));
            for (Py_ssize_t index = 0; index < PyTuple_GET_SIZE(raw); ++index) {
                auto fragment =
                    converter<m::RecoveryFragment>::from(ctx, PyTuple_GET_ITEM(raw, index));
                if (!fragment)
                    return {};
                fragments.push_back(std::move(*fragment));
            }
            return fragments;
        };
        auto retained = read(PyTuple_GET_ITEM(value, 2)),
             discarded = read(PyTuple_GET_ITEM(value, 3));
        if (!retained || !discarded || retained->empty())
            return {};
        return m::HostRecoveryTransform{
            std::move(*endpoint),
            {static_cast<m::RecoveryOperation>(*op), std::move(*retained), std::move(*discarded)}};
    }
};
inline constexpr char recovery_budget_probe_name[] = "pal_live.recovery_budget_probe.v1";
inline constexpr char recovery_budget_finish_name[] = "pal_live.recovery_budget_finish.v1";
inline pal_live::RecoveryBudgetProbeCommand* recovery_budget_probe(PyObject* value) {
    return static_cast<pal_live::RecoveryBudgetProbeCommand*>(
        PyCapsule_GetPointer(value, recovery_budget_probe_name));
}
inline pal_live::RecoveryBudgetFinishCommand* recovery_budget_finish(PyObject* value) {
    return static_cast<pal_live::RecoveryBudgetFinishCommand*>(
        PyCapsule_GetPointer(value, recovery_budget_finish_name));
}
template <> struct py_backend::converter<pal_live::RecoveryBudgetProbeCommand> {
    static PyObject* to(context_t&, pal_live::RecoveryBudgetProbeCommand value) {
        if (!value.value)
            return Py_NewRef(Py_None);
        auto owned = std::make_unique<pal_live::RecoveryBudgetProbeCommand>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), recovery_budget_probe_name,
                                      [](PyObject* item) { delete recovery_budget_probe(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <> struct py_backend::converter<pal_live::RecoveryBudgetFinishCommand> {
    static PyObject* to(context_t&, pal_live::RecoveryBudgetFinishCommand value) {
        if (!value.ticket)
            return Py_NewRef(Py_None);
        auto owned = std::make_unique<pal_live::RecoveryBudgetFinishCommand>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), recovery_budget_finish_name,
                                      [](PyObject* item) { delete recovery_budget_finish(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryBudgetProbe> {
    static optional<::pal::native_v1::model::HostRecoveryBudgetProbe> from(context_t&,
                                                                           PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3) || !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto* raw = PyTuple_GET_ITEM(value, 0);
        if (!timeout || !*timeout || *timeout > 0xffffffffu ||
            !PyCapsule_IsValid(raw, recovery_budget_probe_name))
            return {};
        auto* cmd = recovery_budget_probe(raw);
        if (!cmd || !cmd->value)
            return {};
        auto payload = std::move(cmd->value);
        cmd->value.reset();
        auto binding = payload->claim ? payload->claim->lock() : m::RecoveryBindingRef{};
        if (!binding)
            return {};
        return m::HostRecoveryBudgetProbe{std::move(binding),
                                          payload->ticket,
                                          payload->attempt,
                                          payload->upper,
                                          std::move(payload->previous),
                                          static_cast<std::uint32_t>(*timeout),
                                          PyTuple_GET_ITEM(value, 2) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryBudgetFinish> {
    static optional<::pal::native_v1::model::HostRecoveryBudgetFinish> from(context_t&,
                                                                            PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2) || !PyBool_Check(PyTuple_GET_ITEM(value, 1)))
            return {};
        auto* raw = PyTuple_GET_ITEM(value, 0);
        if (!PyCapsule_IsValid(raw, recovery_budget_finish_name))
            return {};
        auto* cmd = recovery_budget_finish(raw);
        if (!cmd || !cmd->ticket)
            return {};
        auto ticket = std::exchange(cmd->ticket, 0);
        auto binding = cmd->claim ? cmd->claim->lock() : m::RecoveryBindingRef{};
        if (!binding)
            return {};
        return m::HostRecoveryBudgetFinish{std::move(binding), ticket,
                                           PyTuple_GET_ITEM(value, 1) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryGenerate> {
    static optional<::pal::native_v1::model::HostRecoveryGenerate> from(context_t& ctx,
                                                                        PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 7) || !PyBool_Check(PyTuple_GET_ITEM(value, 2)) ||
            !PyBool_Check(PyTuple_GET_ITEM(value, 4)))
            return {};
        auto permit = converter<m::RecoveryOptions>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        std::optional<m::HostCacheScope> scope;
        if (PyTuple_GET_ITEM(value, 5) != Py_None) {
            auto converted = converter<m::HostCacheScope>::from(ctx, PyTuple_GET_ITEM(value, 5));
            if (!converted)
                return {};
            scope = std::move(*converted);
        }
        auto generation = converter<m::GenerationContext>::from(ctx, PyTuple_GET_ITEM(value, 6));
        if (!permit || permit->capture || !permit->continuation || !id || id->empty() || !timeout ||
            !*timeout || *timeout > 0xffffffffu || !generation)
            return {};
        return m::HostRecoveryGenerate{std::move(*permit->continuation),
                                       std::move(*id),
                                       static_cast<std::uint32_t>(*timeout),
                                       PyTuple_GET_ITEM(value, 2) == Py_True,
                                       PyTuple_GET_ITEM(value, 4) == Py_True,
                                       std::move(scope),
                                       std::move(*generation)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerate> {
    static optional<::pal::native_v1::model::HostGenerate> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 7) && !tuple(value, 8) && !tuple(value, 9) && !tuple(value, 10) &&
            !tuple(value, 11))
            return {};
        auto request = converter<m::HostRequest>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto response = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto* stream = PyTuple_GET_ITEM(value, 2);
        auto expected = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        if (!request || !response || !expected || !PyBool_Check(stream))
            return {};
        std::optional<m::MountRequest> mount;
        auto* raw_mount = PyTuple_GET_ITEM(value, 4);
        if (raw_mount != Py_None) {
            auto parsed = converter<m::MountRequest>::from(ctx, raw_mount);
            if (!parsed)
                return {};
            mount.emplace(std::move(*parsed));
        }
        auto* poll = PyTuple_GET_ITEM(value, 5);
        if (!PyBool_Check(poll))
            return {};
        std::optional<m::LeftAccess> left;
        auto* raw_left = PyTuple_GET_ITEM(value, 6);
        if (raw_left != Py_None) {
            auto parsed = converter<m::LeftAccess>::from(ctx, raw_left);
            if (!parsed)
                return {};
            left.emplace(std::move(*parsed));
        }
        std::optional<m::HostCacheScope> scope;
        if (PyTuple_GET_SIZE(value) >= 8 && PyTuple_GET_ITEM(value, 7) != Py_None) {
            auto parsed = converter<m::HostCacheScope>::from(ctx, PyTuple_GET_ITEM(value, 7));
            if (!parsed)
                return {};
            scope.emplace(std::move(*parsed));
        }
        m::GenerationContext generation;
        if (PyTuple_GET_SIZE(value) >= 9) {
            auto parsed = converter<m::GenerationContext>::from(ctx, PyTuple_GET_ITEM(value, 8));
            if (!parsed)
                return {};
            generation = std::move(*parsed);
        }
        m::RetryOptions retry;
        if (PyTuple_GET_SIZE(value) >= 10) {
            auto parsed = converter<m::RetryOptions>::from(ctx, PyTuple_GET_ITEM(value, 9));
            if (!parsed)
                return {};
            retry = *parsed;
        }
        m::RecoveryOptions recovery;
        if (tuple(value, 11)) {
            auto parsed = converter<m::RecoveryOptions>::from(ctx, PyTuple_GET_ITEM(value, 10));
            if (!parsed)
                return {};
            recovery = std::move(*parsed);
        }
        return m::HostGenerate{std::move(*request),   std::move(*response),
                               stream == Py_True,     std::move(*expected),
                               std::move(mount),      poll == Py_True,
                               std::move(left),       std::move(scope),
                               std::move(generation), retry,
                               std::move(recovery)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostAux> {
    static optional<::pal::native_v1::model::HostAux> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 7))
            return {};
        auto request = converter<m::HostRequest>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto mode = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto target = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        auto* mount = PyTuple_GET_ITEM(value, 4);
        auto* poll = PyTuple_GET_ITEM(value, 5);
        auto* left = PyTuple_GET_ITEM(value, 6);
        if (!request || !kind || *kind > 2 || !mode || *mode > 1 || !target || !PyBool_Check(poll))
            return {};
        std::optional<m::MountRequest> mount_value;
        if (mount != Py_None) {
            auto converted = converter<m::MountRequest>::from(ctx, mount);
            if (!converted)
                return {};
            mount_value.emplace(std::move(*converted));
        }
        std::optional<m::LeftAccess> left_value;
        if (left != Py_None) {
            auto converted = converter<m::LeftAccess>::from(ctx, left);
            if (!converted)
                return {};
            left_value.emplace(std::move(*converted));
        }
        return m::HostAux{std::move(*request),
                          static_cast<m::AuxKind>(*kind),
                          static_cast<m::CountMode>(*mode),
                          *target,
                          std::move(mount_value),
                          poll == Py_True,
                          std::move(left_value)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCompact> {
    static optional<::pal::native_v1::model::HostCompact> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto request = converter<m::HostRequest>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto target = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!request || !target)
            return {};
        return m::HostCompact{std::move(*request), *target};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostNumber> {
    static optional<::pal::native_v1::model::HostNumber> from(context_t&, PyObject* value) {
        auto id = history_py_detail::integer(value);
        if (!id)
            return {};
        return ::pal::native_v1::model::HostNumber{*id};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostInit> {
    static PyObject* to(context_t&, ::pal::native_v1::model::HostInit const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(ii)", static_cast<int>(value.code), value.system));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RegistryStatus> {
    static PyObject* to(context_t&, ::pal::native_v1::model::RegistryStatus const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(ii)", static_cast<int>(value.code), value.system.value()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RegistryJoin> {
    static PyObject* to(context_t&, ::pal::native_v1::model::RegistryJoin const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiO)", static_cast<int>(value.status.code), value.status.system.value(),
                          value.joined ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::MountReply> {
    static PyObject* to(context_t&, ::pal::native_v1::model::MountReply const& value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iiii)", static_cast<int>(value.status.code), value.status.system.value(),
            static_cast<int>(value.pool.code), value.pool.system));
    }
};
namespace model_host_py_detail {
namespace ac = m::anthropic_cache;
inline PyObject* economic_span(py_backend::context_t& ctx, ac::SpanFact const& value) {
    auto path = value.target
                    ? history_py_detail::checked(Py_BuildValue(
                          "(iNN)", static_cast<int>(value.target->root), number(value.target->item),
                          value.target->block ? number(*value.target->block) : Py_NewRef(Py_None)))
                    : Py_NewRef(Py_None);
    return history_py_detail::checked(Py_BuildValue(
        "(NNNNNiOi)", text(ctx, value.message_id), text(ctx, value.fingerprint),
        number(value.tokens), number(value.position), path, static_cast<int>(value.region),
        value.complete ? Py_True : Py_False, static_cast<int>(value.parent)));
}
inline PyObject* economic_track(py_backend::context_t& ctx, ac::TrackPlan const& value) {
    auto epoch =
        value.epoch ? history_py_detail::checked(Py_BuildValue("(NN)", text(ctx, value.epoch->turn),
                                                               text(ctx, value.epoch->fingerprint)))
                    : Py_NewRef(Py_None);
    return history_py_detail::checked(
        Py_BuildValue("(iiiNNNONNNd)", static_cast<int>(value.track), static_cast<int>(value.ttl),
                      static_cast<int>(value.decision), epoch,
                      value.submitted ? economic_span(ctx, *value.submitted) : Py_NewRef(Py_None),
                      value.target ? economic_span(ctx, *value.target) : Py_NewRef(Py_None),
                      value.candidate ? Py_True : Py_False, number(value.base), number(value.delta),
                      number(value.projected), value.net));
}
inline PyObject* economic_track_observation(ac::TrackObservation const& value) {
    return history_py_detail::checked(Py_BuildValue(
        "(ONNNNN)", value.submitted ? Py_True : Py_False, number(value.submitted_tokens),
        number(value.accumulated), number(value.submitted_at_ms), number(value.submitted_sequence),
        number(value.last_recorded_sequence)));
}
inline PyObject* economic_observation(ac::LedgerObservation const& value) {
    return history_py_detail::checked(Py_BuildValue(
        "(NNNN)", number(value.observed_at_ms), number(value.last_success),
        economic_track_observation(value.anchor), economic_track_observation(value.frontier)));
}
inline PyObject* economic_settlement(py_backend::context_t& ctx,
                                     ac::SettlementEvidence const& value, std::uint64_t token) {
    return history_py_detail::checked(Py_BuildValue(
        "(NNNNiNON)", text(ctx, value.ticket.scope.logical_scope),
        text(ctx, value.ticket.scope.turn), number(value.ticket.incarnation),
        number(value.ticket.sequence), static_cast<int>(value.kind),
        value.observation ? economic_observation(*value.observation) : Py_NewRef(Py_None),
        value.keepalive_available ? Py_True : Py_False, number(token)));
}
inline PyObject* economic_evidence(py_backend::context_t& ctx, ac::Evidence const& value) {
    auto const& plan = value.plan;
    auto points =
        history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(plan.points.size())));
    std::size_t i = 0;
    for (auto const& point : plan.points)
        PyTuple_SET_ITEM(points, static_cast<Py_ssize_t>(i++),
                         history_py_detail::checked(Py_BuildValue(
                             "(iiN)", static_cast<int>(point.label), static_cast<int>(point.ttl),
                             economic_span(ctx, point.span))));
    auto applied =
        history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.applied_count)));
    for (std::size_t n = 0; n < value.applied_count; ++n)
        PyTuple_SET_ITEM(applied, static_cast<Py_ssize_t>(n), text(ctx, value.applied[n]));
    auto probes = history_py_detail::checked(Py_BuildValue("(NNN)", number(value.lookup_probes[0]),
                                                           number(value.lookup_probes[1]),
                                                           number(value.lookup_probes[2])));
    return history_py_detail::checked(
        Py_BuildValue("(NNNNNNNNNNNN)", text(ctx, plan.ticket.scope.logical_scope),
                      text(ctx, plan.ticket.scope.turn), number(plan.ticket.incarnation),
                      number(plan.ticket.sequence), economic_track(ctx, plan.anchor),
                      economic_track(ctx, plan.frontier), points,
                      number(plan.estimated_prefix_tokens), number(value.estimated_context_tokens),
                      applied, probes, economic_observation(value.observation)));
}
}
namespace model_host_py_detail {
inline PyObject* marker_evidence(py_backend::context_t& ctx,
                                 m::CacheMarkerEvidence const& markers) {
    auto points =
        history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(markers.points.size())));
    for (std::size_t i = 0; i < markers.points.size(); ++i) {
        auto const& point = markers.points[i];
        PyTuple_SET_ITEM(points, static_cast<Py_ssize_t>(i),
                         history_py_detail::checked(Py_BuildValue(
                             "(iiNNNiNNNNii)", static_cast<int>(point.label),
                             static_cast<int>(point.lane), number(point.item), number(point.block),
                             number(point.message_position), point.closed_anchor ? 1 : 0,
                             text(ctx, point.message_id), text(ctx, point.fingerprint),
                             number(point.prefix_tokens), text(ctx, point.parent_item_type),
                             point.continuity_only ? 1 : 0, static_cast<int>(point.root))));
    }
    return history_py_detail::checked(Py_BuildValue(
        "(iiNNNNiNi)", static_cast<int>(markers.mode), markers.gateway ? 1 : 0,
        number(markers.lookup_limit), text(ctx, markers.cache_key),
        number(markers.estimated_prefix_tokens), number(markers.estimated_context_tokens),
        markers.instructions_are_suffix ? 1 : 0, points, static_cast<int>(markers.root)));
}
}
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerateResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostGenerateResult const& value) {
        using namespace model_host_py_detail;
        if (auto* opened = std::get_if<m::HostOpened>(&value)) {
            if (opened->recovery_projection) {
                auto plain = *opened;
                auto facts = std::move(*plain.recovery_projection);
                plain.recovery_projection.reset();
                auto inner = to(ctx, m::HostGenerateResult(std::move(plain)));
                auto* access = facts.left_access
                                   ? history_py_detail::checked(Py_BuildValue(
                                         "(ssK)", facts.left_access->key.endpoint.c_str(),
                                         facts.left_access->key.scope.c_str(),
                                         static_cast<unsigned long long>(facts.left_access->token)))
                                   : Py_NewRef(Py_None);
                return tagged(3, history_py_detail::checked(Py_BuildValue(
                                     "(NNNON)", inner, number(facts.left), number(facts.right),
                                     facts.active_generation ? Py_True : Py_False, access)));
            }

            if (opened->retry_pending)
                return tagged(0, history_py_detail::checked(Py_BuildValue(
                                     "(NNiO)", number(opened->id.value), number(opened->wire_bytes),
                                     opened->poll_fd, Py_True)));
            if (opened->evidence.anthropic)
                return tagged(0, history_py_detail::checked(Py_BuildValue(
                                     "(NNiONN)", number(opened->id.value),
                                     number(opened->wire_bytes), opened->poll_fd, Py_None,
                                     opened->evidence.wire_description
                                         ? converter<ir::WireDescriptionRef>::to(
                                               ctx, opened->evidence.wire_description)
                                         : Py_NewRef(Py_None),
                                     economic_evidence(ctx, *opened->evidence.anthropic))));
            if (!opened->evidence.markers)
                return tagged(0, history_py_detail::checked(
                                     Py_BuildValue("(NNi)", number(opened->id.value),
                                                   number(opened->wire_bytes), opened->poll_fd)));
            auto evidence = marker_evidence(ctx, *opened->evidence.markers);
            if (opened->evidence.wire_description)
                return tagged(0, history_py_detail::checked(Py_BuildValue(
                                     "(NNiNN)", number(opened->id.value),
                                     number(opened->wire_bytes), opened->poll_fd, evidence,
                                     converter<ir::WireDescriptionRef>::to(
                                         ctx, opened->evidence.wire_description))));
            return tagged(0, history_py_detail::checked(Py_BuildValue(
                                 "(NNiN)", number(opened->id.value), number(opened->wire_bytes),
                                 opened->poll_fd, evidence)));
        }
        if (auto* refused = std::get_if<m::MountReply>(&value))
            return tagged(2, converter<m::MountReply>::to(ctx, *refused));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery::BudgetReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::recovery::BudgetReceipt value) {
        using namespace model_host_py_detail;
        auto error = value.count_failure ? failure(ctx, *value.count_failure) : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(KOKKIOiNs)", static_cast<unsigned long long>(value.ticket),
            value.admitted ? Py_True : Py_False, static_cast<unsigned long long>(value.estimate),
            static_cast<unsigned long long>(value.target), value.estimate_high,
            value.premium ? Py_True : Py_False, static_cast<int>(value.source), error,
            value.instruction_id.c_str()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::recovery::BudgetResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::recovery::BudgetResult value) {
        using namespace model_host_py_detail;
        if (auto* receipt = std::get_if<m::recovery::BudgetReceipt>(&value))
            return tagged(0, converter<m::recovery::BudgetReceipt>::to(ctx, std::move(*receipt)));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryBudgetOpening> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostRecoveryBudgetOpening value) {
        using namespace model_host_py_detail;
        if (auto* opened = std::get_if<m::HostOpened>(&value))
            return tagged(2, history_py_detail::checked(
                                 Py_BuildValue("(NNi)", number(opened->id.value),
                                               number(opened->wire_bytes), opened->poll_fd)));
        if (auto* receipt = std::get_if<m::recovery::BudgetReceipt>(&value))
            return tagged(0, converter<m::recovery::BudgetReceipt>::to(ctx, std::move(*receipt)));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostAuxResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostAuxResult const& value) {
        using namespace model_host_py_detail;
        if (auto* refused = std::get_if<m::compact::Step>(&value))
            return tagged(9, converter<m::compact::Step>::to(ctx, *refused));
        if (auto* opened = std::get_if<m::HostOpened>(&value)) {
            if (opened->compact_marker_count)
                return tagged(0, history_py_detail::checked(Py_BuildValue(
                                     "(NNiN)", number(opened->id.value), number(opened->wire_bytes),
                                     opened->poll_fd, number(*opened->compact_marker_count))));
            return tagged(0, history_py_detail::checked(
                                 Py_BuildValue("(NNi)", number(opened->id.value),
                                               number(opened->wire_bytes), opened->poll_fd)));
        }
        if (auto* refused = std::get_if<m::MountReply>(&value))
            return tagged(2, converter<m::MountReply>::to(ctx, *refused));
        if (auto* counted = std::get_if<m::Counted>(&value))
            return tagged(3, number(counted->input_tokens));
        if (auto* evidence = std::get_if<m::CompactionEvidence>(&value))
            return tagged(4, text(ctx, ir::Json{{"covered_prefix", evidence->covered_prefix},
                                                {"effective_effort",
                                                 evidence->effective_effort
                                                     ? ir::Json(*evidence->effective_effort)
                                                     : ir::Json(nullptr)}}
                                           .dump()));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
namespace model_host_py_detail {
template <class Opening, class Seed>
inline optional<Opening> read_opening(py_backend::context_t& ctx, PyObject* value,
                                      Seed const* (*read)(PyObject*) noexcept) {
    if (!tuple(value, 9))
        return {};
    auto* seed = read(PyTuple_GET_ITEM(value, 0));
    if (!seed)
        return {};
    auto mount = py_backend::converter<m::MountRequest>::from(ctx, PyTuple_GET_ITEM(value, 1));
    auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
    auto* poll = PyTuple_GET_ITEM(value, 3);
    auto* left = PyTuple_GET_ITEM(value, 4);
    auto skip = history_py_detail::integer(PyTuple_GET_ITEM(value, 5));
    auto* prefix = PyTuple_GET_ITEM(value, 6);
    auto pins = py_backend::converter<ir::StableBatchList>::from(ctx, PyTuple_GET_ITEM(value, 7));
    auto* active = PyTuple_GET_ITEM(value, 8);
    if (!mount || !timeout || *timeout > std::numeric_limits<std::uint32_t>::max() ||
        !PyBool_Check(poll) || !skip || *skip > std::numeric_limits<std::size_t>::max() || !pins)
        return {};
    std::optional<m::LeftAccess> access;
    if (left != Py_None) {
        auto converted = py_backend::converter<m::LeftAccess>::from(ctx, left);
        if (!converted)
            return {};
        access.emplace(std::move(*converted));
    }
    m::CountProjection projection;
    projection.skip = *skip;
    auto preamble = py_backend::converter<std::string>::from(ctx, prefix);
    if (!preamble)
        return {};
    projection.preamble = std::move(*preamble);
    projection.leading = std::move(*pins);
    if (active != Py_None) {
        if (auto input = py_backend::converter<ir::ActiveInput>::from(ctx, active))
            projection.active_input = std::move(*input);
        else if (auto batch = py_backend::converter<ir::MessageBatch>::from(ctx, active))
            projection.active = std::move(*batch);
        else if (auto frozen = py_backend::converter<ir::FrozenInput>::from(ctx, active))
            projection.detached = std::move(*frozen);
        else
            return {};
    }
    return Opening{*seed,
                   std::move(projection),
                   std::move(*mount),
                   std::move(access),
                   static_cast<std::uint32_t>(*timeout),
                   poll == Py_True};
}
}
template <> struct py_backend::converter<::pal::native_v1::model::RetainedCount> {
    static optional<::pal::native_v1::model::RetainedCount> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        return read_opening<m::RetainedCount>(ctx, value, read_count_seed);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::GenerateOpening> {
    static optional<::pal::native_v1::model::GenerateOpening> from(context_t& ctx,
                                                                   PyObject* value) {
        using namespace model_host_py_detail;
        return read_opening<m::GenerateOpening>(ctx, value, generation_seed);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::CompleteReplay> {
    static optional<::pal::native_v1::model::compact::CompleteReplay> from(context_t&,
                                                                           PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2) ||
            (PyTuple_GET_ITEM(value, 1) != Py_None && !PyBool_Check(PyTuple_GET_ITEM(value, 1))))
            return {};
        auto attempt = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        if (!attempt || !*attempt)
            return {};
        auto* raw = PyTuple_GET_ITEM(value, 1);
        return m::compact::CompleteReplay{
            {*attempt}, raw == Py_None ? std::nullopt : std::optional<bool>(raw == Py_True)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::CatalogueCompleted> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::compact::CatalogueCompleted value) {
        using namespace model_host_py_detail;
        if (auto* refused = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *refused));
        if (auto* step = std::get_if<m::compact::Step>(&value))
            return tagged(2, converter<m::compact::Step>::to(ctx, *step));
        auto result = std::move(std::get<m::compact::CatalogueResult>(value));
        return tagged(0,
                      history_py_detail::checked(Py_BuildValue(
                          "(NNNNNN)",
                          converter<m::replay::CompactOutputPin>::to(ctx, std::move(result.output)),
                          converter<m::replay::CompactMarkerPin>::to(ctx, std::move(result.marker)),
                          number(result.tokens), text(ctx, std::move(result.endpoint)),
                          text(ctx, std::move(result.model)), text(ctx, result.usage.dump()))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::ReplayCompleted> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::compact::ReplayCompleted value) {
        using namespace model_host_py_detail;
        if (auto* failure_value = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *failure_value));
        if (auto* step = std::get_if<m::compact::Step>(&value))
            return tagged(2, converter<m::compact::Step>::to(ctx, *step));
        return tagged(0, converter<m::replay::CompactMarkerPin>::to(
                             ctx, std::move(std::get<m::replay::CompactMarkerPin>(value))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactStart> {
    static optional<::pal::native_v1::model::CompactStart> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto* seed = generation_seed(PyTuple_GET_ITEM(value, 0));
        auto* pending = PyTuple_GET_ITEM(value, 1);
        auto* tail = PyTuple_GET_ITEM(value, 2);
        if (!seed || !PyBool_Check(pending) || !PyBool_Check(tail))
            return {};
        return m::CompactStart{*seed, pending == Py_True, tail == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactStarted> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CompactStarted value) {
        using namespace model_host_py_detail;
        if (auto* id = std::get_if<m::compact::AttemptId>(&value))
            return tagged(0, number(id->value));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactProgramAdvance> {
    static optional<::pal::native_v1::model::CompactProgramAdvance> from(context_t& ctx,
                                                                         PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 6))
            return {};
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!id || !*id || !timeout || *timeout > UINT32_MAX)
            return {};
        for (int i = 3; i < 6; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(value, i)))
                return {};
        std::optional<m::GenerateOpening> measured;
        if (auto* raw = PyTuple_GET_ITEM(value, 1); raw != Py_None) {
            auto opening = converter<m::GenerateOpening>::from(ctx, raw);
            if (!opening)
                return {};
            measured.emplace(std::move(*opening));
        }
        return m::CompactProgramAdvance{{*id},
                                        std::move(measured),
                                        static_cast<std::uint32_t>(*timeout),
                                        PyTuple_GET_ITEM(value, 3) == Py_True,
                                        PyTuple_GET_ITEM(value, 4) == Py_True,
                                        PyTuple_GET_ITEM(value, 5) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactProgramResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CompactProgramResult value) {
        using namespace model_host_py_detail;
        if (auto* result = std::get_if<m::compact::CatalogueResult>(&value))
            return converter<m::compact::CatalogueCompleted>::to(
                ctx, m::compact::CatalogueCompleted(std::move(*result)));
        if (auto* failed = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *failed));
        if (auto* step = std::get_if<m::compact::Step>(&value))
            return tagged(2, converter<m::compact::Step>::to(ctx, *step));
        if (std::holds_alternative<m::CompactNeedPending>(value))
            return tagged(3, Py_NewRef(Py_None));
        if (std::holds_alternative<m::CompactSubmitReady>(value))
            return tagged(4, Py_NewRef(Py_None));
        if (auto* opened = std::get_if<m::HostOpened>(&value)) {
            auto* markers = opened->compact_marker_count ? number(*opened->compact_marker_count)
                                                         : Py_NewRef(Py_None);
            return tagged(5, history_py_detail::checked(Py_BuildValue(
                                 "(NNiN)", number(opened->id.value), number(opened->wire_bytes),
                                 opened->poll_fd, markers)));
        }
        if (auto* mount = std::get_if<m::MountReply>(&value))
            return tagged(6, converter<m::MountReply>::to(ctx, *mount));
        return tagged(7, converter<m::budget::Reply>::to(ctx, std::get<m::budget::Reply>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::OwnedCompactPair> {
    static optional<::pal::native_v1::model::OwnedCompactPair> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto source = converter<m::GenerateOpening>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!source || !id || !*id)
            return {};
        std::optional<m::GenerateOpening> pending;
        if (auto* raw = PyTuple_GET_ITEM(value, 1); raw != Py_None) {
            auto opened = converter<m::GenerateOpening>::from(ctx, raw);
            if (!opened)
                return {};
            pending.emplace(std::move(*opened));
        }
        return m::OwnedCompactPair{std::move(*source), std::move(pending), {*id}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::OwnedCompactOpening> {
    static optional<::pal::native_v1::model::OwnedCompactOpening> from(context_t& ctx,
                                                                       PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto opening = converter<m::GenerateOpening>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto attempt = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto operation = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!opening || !attempt || !*attempt || !operation || *operation > 2)
            return {};
        return m::OwnedCompactOpening{
            std::move(*opening), {*attempt}, static_cast<m::compact::OwnedOp>(*operation)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactCountOpening> {
    static optional<::pal::native_v1::model::CompactCountOpening> from(context_t& ctx,
                                                                       PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto opening = converter<m::GenerateOpening>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto attempt = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto stage = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!opening || !attempt || !*attempt || !stage || *stage > 2)
            return {};
        return m::CompactCountOpening{
            std::move(*opening), {*attempt}, static_cast<m::compact::CountStage>(*stage)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::Control> {
    static optional<::pal::native_v1::model::compact::Control> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto attempt = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto action = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto* same = PyTuple_GET_ITEM(value, 2);
        if (!attempt || !*attempt || !action || *action > 3 || !PyBool_Check(same))
            return {};
        return m::compact::Control{
            {*attempt}, static_cast<m::compact::ControlAction>(*action), same == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::Finish> {
    static optional<::pal::native_v1::model::compact::Finish> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto attempt = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* possible = PyTuple_GET_ITEM(value, 1);
        if (!attempt || !*attempt || !PyBool_Check(possible))
            return {};
        return m::compact::Finish{{*attempt}, possible == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::compact::CountReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::compact::CountReceipt value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(NK)", converter<m::compact::Step>::to(ctx, value.step),
                          static_cast<unsigned long long>(value.input_tokens)));
    }
};
template <> struct py_backend::converter<pal_live::CompactEvidenceOpening> {
    static PyObject* to(context_t& ctx, pal_live::CompactEvidenceOpening value) {
        using namespace model_host_py_detail;
        auto* evidence = std::get_if<m::CompactionEvidence>(&value.result);
        if (!evidence)
            return converter<m::HostAuxResult>::to(ctx, value.result);
        using PrefixPin = flux_foundry::lite_ptr<const ir::Json>;
        auto owned = std::unique_ptr<PrefixPin>(new (std::nothrow) PrefixPin(
            flux_foundry::make_lite_ptr<const ir::Json>(std::move(evidence->covered_prefix))));
        if (!owned)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(owned.get(), compact_prefix_name, [](PyObject* pin) {
            delete static_cast<PrefixPin*>(PyCapsule_GetPointer(pin, compact_prefix_name));
        });
        if (!capsule)
            return nullptr;
        (void)owned.release();
        py_backend::object_ref pin(capsule, py_backend::ref_policy::owned);
        auto* effort = evidence->effective_effort
                           ? text(ctx, std::move(*evidence->effective_effort))
                           : Py_NewRef(Py_None);
        return tagged(6, history_py_detail::checked(Py_BuildValue("(NN)", pin.release(), effort)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RetainedAux> {
    static optional<::pal::native_v1::model::RetainedAux> from(context_t& ctx, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 4))
            return {};
        auto opening =
            read_opening<m::GenerateOpening>(ctx, PyTuple_GET_ITEM(value, 0), generation_seed);
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto mode = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto target = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        if (!opening || !kind || *kind > 2 || !mode || *mode > 1 || !target)
            return {};
        return m::RetainedAux{std::move(*opening), static_cast<m::AuxKind>(*kind),
                              static_cast<m::CountMode>(*mode), *target};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RetainedGenerate> {
    static optional<::pal::native_v1::model::RetainedGenerate> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace model_host_py_detail;
        if ((!tuple(value, 3) && !tuple(value, 4) && !tuple(value, 5) && !tuple(value, 6) &&
             !tuple(value, 7)) ||
            !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        auto opening =
            read_opening<m::GenerateOpening>(ctx, PyTuple_GET_ITEM(value, 0), generation_seed);
        auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!opening || !id)
            return {};
        std::optional<m::HostCacheScope> scope;
        if (PyTuple_GET_SIZE(value) >= 4 && PyTuple_GET_ITEM(value, 3) != Py_None) {
            auto parsed = converter<m::HostCacheScope>::from(ctx, PyTuple_GET_ITEM(value, 3));
            if (!parsed)
                return {};
            scope.emplace(std::move(*parsed));
        }
        m::GenerationContext generation;
        if (PyTuple_GET_SIZE(value) >= 5) {
            auto parsed = converter<m::GenerationContext>::from(ctx, PyTuple_GET_ITEM(value, 4));
            if (!parsed)
                return {};
            generation = std::move(*parsed);
        }
        m::RetryOptions retry;
        if (PyTuple_GET_SIZE(value) >= 6) {
            auto parsed = converter<m::RetryOptions>::from(ctx, PyTuple_GET_ITEM(value, 5));
            if (!parsed)
                return {};
            retry = *parsed;
        }
        m::RecoveryOptions recovery;
        if (tuple(value, 7)) {
            auto parsed = converter<m::RecoveryOptions>::from(ctx, PyTuple_GET_ITEM(value, 6));
            if (!parsed)
                return {};
            recovery = std::move(*parsed);
        }
        return m::RetainedGenerate{
            std::move(*opening), std::move(*id),        PyTuple_GET_ITEM(value, 2) == Py_True,
            std::move(scope),    std::move(generation), retry,
            std::move(recovery)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostBudgetCount> {
    static optional<::pal::native_v1::model::HostBudgetCount> from(context_t& ctx,
                                                                   PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto* terms = PyTuple_GET_ITEM(value, 1);
        auto* typed = read_terms(terms);
        if (!typed)
            return {};
        auto request = converter<m::HostAux>::from(ctx, PyTuple_GET_ITEM(value, 0));
        if (!request)
            return {};
        return m::HostBudgetCount{std::move(*request), *typed};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::budget::CountSettlement> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::budget::CountSettlement value) {
        using namespace model_host_py_detail;
        auto error = value.count_failure ? failure(ctx, *value.count_failure) : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NNOINN)", number(value.input_tokens), number(value.target),
                          value.premium ? Py_True : Py_False, value.estimate_high, error,
                          admission_value(value.admission)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostBudgetOpening> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostBudgetOpening const& value) {
        using namespace model_host_py_detail;
        return std::visit(
            [&](auto const& item) -> PyObject* {
                if constexpr (std::is_same_v<std::decay_t<decltype(item)>,
                                             m::budget::CountSettlement>)
                    return tagged(5, converter<m::budget::CountSettlement>::to(ctx, item));
                else if constexpr (std::is_same_v<std::decay_t<decltype(item)>,
                                                  m::budget::SourceTier>)
                    return tagged(7, PyBool_FromLong(item.premium));
                else if constexpr (std::is_same_v<std::decay_t<decltype(item)>,
                                                  m::compact::CountReceipt>)
                    return tagged(8, converter<m::compact::CountReceipt>::to(ctx, item));
                else
                    return converter<m::HostAuxResult>::to(ctx, m::HostAuxResult(item));
            },
            value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::OwnedSuccessorResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::OwnedSuccessorResult value) {
        using namespace model_host_py_detail;
        if (auto* reply = std::get_if<m::budget::Reply>(&value))
            return tagged(10, converter<m::budget::Reply>::to(ctx, *reply));
        return std::visit(
            [&](auto& item) -> PyObject* {
                if constexpr (std::is_same_v<std::decay_t<decltype(item)>, m::budget::Reply>)
                    return nullptr;
                else
                    return converter<m::HostBudgetOpening>::to(
                        ctx, m::HostBudgetOpening(std::move(item)));
            },
            value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostObservation> {
    static PyObject* delta_tag(context_t& ctx, int tag,
                               ::pal::native_v1::model::HostObservation const& value,
                               PyObject* view) {
        using namespace model_host_py_detail;
        py_backend::object_ref owned(history_py_detail::checked(view),
                                     py_backend::ref_policy::owned);
        if (!value.delta || !value.preview)
            return tagged(
                7, failure(ctx, m::host_failure(m::FailureKind::protocol, m::Extent::submitted,
                                                "missing assistant preview receipt")));
        return tagged(tag, history_py_detail::checked(Py_BuildValue(
                               "(NNNNNON)", owned.release(),
                               converter<ir::AssistantDeltaRef>::to(ctx, value.delta),
                               converter<ir::AssistantPreviewRef>::to(ctx, value.preview),
                               number(value.preview->sequence), number(value.preview->part_count),
                               value.preview->has_tool_calls ? Py_True : Py_False,
                               number(value.committed_count))));
    }
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostObservation value) {
        using namespace model_host_py_detail;
        m::DiagnosticFramesPin capture;
        if (auto* failed = std::get_if<m::Failure>(&value.value))
            capture = std::move(failed->diagnostic_frames);
        else if (auto* completed = std::get_if<m::Completed>(&value.value))
            capture = std::move(completed->diagnostic_frames);
        auto* encoded = std::visit(
            [&](auto& item) -> PyObject* {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, m::Activity>) {
                    if (item.first_socket_frame) {
                        if (item.http_status || !item.headers.empty() || !item.evidence.empty() ||
                            item.wire_send)
                            return tagged(
                                7, failure(ctx, m::host_failure(m::FailureKind::protocol,
                                                                m::Extent::submitted,
                                                                "mixed socket frame receipt")));
                        return tagged(0, history_py_detail::checked(Py_BuildValue("(O)", Py_True)));
                    }
                    if (!item.evidence.empty()) {
                        if (item.http_status || !item.headers.empty())
                            return tagged(
                                7, failure(ctx, m::host_failure(
                                                    m::FailureKind::protocol, m::Extent::submitted,
                                                    "mixed provider and HTTP activity evidence")));
                        return tagged(0, history_py_detail::checked(Py_BuildValue(
                                             "(ONN)", Py_None, PyTuple_New(0),
                                             text(ctx, provider_evidence(item.evidence).dump()))));
                    }
                    if (!item.http_status) {
                        if (item.wire_send)
                            return tagged(
                                0, history_py_detail::checked(Py_BuildValue(
                                       "(ONNO)", Py_None, PyTuple_New(0),
                                       number(item.wire_send->bytes),
                                       item.wire_send->previous_parent ? Py_True : Py_False)));
                        return tagged(0, Py_NewRef(Py_None));
                    }
                    py_backend::object_ref headers(
                        history_py_detail::checked(PyTuple_New(item.headers.size())),
                        py_backend::ref_policy::owned);
                    for (std::size_t i = 0; i < item.headers.size(); ++i)
                        PyTuple_SET_ITEM(headers.get(), i,
                                         history_py_detail::checked(
                                             Py_BuildValue("(NN)", bytes(item.headers[i].name),
                                                           bytes(item.headers[i].value))));
                    if (item.wire_send)
                        return tagged(0,
                                      history_py_detail::checked(Py_BuildValue(
                                          "(NNNO)", number(*item.http_status), headers.release(),
                                          number(item.wire_send->bytes),
                                          item.wire_send->previous_parent ? Py_True : Py_False)));
                    return tagged(0, history_py_detail::checked(Py_BuildValue(
                                         "(NN)", number(*item.http_status), headers.release())));
                } else if constexpr (std::is_same_v<T, m::TextDelta>)
                    return delta_tag(ctx, 10, value, text(ctx, item.text));
                else if constexpr (std::is_same_v<T, m::ReasoningDelta>)
                    return delta_tag(
                        ctx, 11, value,
                        history_py_detail::checked(Py_BuildValue(
                            "(NO)", text(ctx, item.text), item.redacted ? Py_True : Py_False)));
                else if constexpr (std::is_same_v<T, m::ToolDelta>) {
                    ir::Json call = {{"call_id", item.call.call_id},
                                     {"name", item.call.name},
                                     {"arguments", item.call.arguments}};
                    return delta_tag(ctx, 12, value, text(ctx, call.dump()));
                } else if constexpr (std::is_same_v<T, m::ItemCommitted>) {
                    auto* call =
                        item.tool_call_id ? text(ctx, *item.tool_call_id) : Py_NewRef(Py_None);
                    py_backend::object_ref identity(history_py_detail::checked(call),
                                                    py_backend::ref_policy::owned);
                    py_backend::object_ref linked(Py_NewRef(Py_None),
                                                  py_backend::ref_policy::owned);
                    if (value.linked_call) {
                        auto* prior = std::get_if<ir::ToolCall>(value.linked_call.get());
                        if (!prior || !item.tool_call_id || prior->call_id != *item.tool_call_id)
                            return tagged(
                                7, failure(ctx, m::host_failure(m::FailureKind::protocol,
                                                                m::Extent::submitted,
                                                                "invalid linked preview call")));
                        ir::Json encoded = {{"call_id", prior->call_id},
                                            {"name", prior->name},
                                            {"arguments", prior->arguments}};
                        linked = py_backend::object_ref(
                            history_py_detail::checked(text(ctx, encoded.dump())),
                            py_backend::ref_policy::owned);
                    }
                    return delta_tag(ctx, 13, value,
                                     history_py_detail::checked(
                                         Py_BuildValue("(NiNN)", text(ctx, item.item_id),
                                                       static_cast<int>(item.kind),
                                                       identity.release(), linked.release())));
                } else if constexpr (std::is_same_v<T, m::KeepaliveCompleted>) {
                    return tagged(21, text(ctx, provider_evidence(item.evidence).dump()));
                } else if constexpr (std::is_same_v<T, m::Completed>) {
                    if (!item.response)
                        return tagged(7, failure(ctx, m::host_failure(m::FailureKind::protocol,
                                                                      m::Extent::submitted)));
                    if (item.replay != m::ReplayProof::exact || !item.response->message.replay) {
                        auto encoded = ir::encode_response(item.response.get());
                        if (auto* error = std::get_if<ir::Error>(&encoded))
                            return tagged(7, failure(ctx, encode_failure(*error)));
                        auto& facts = std::get<ir::Json>(encoded);
                        if (!item.evidence.empty())
                            facts["provider_evidence"] = provider_evidence(item.evidence);
                        py_backend::object_ref payload(
                            history_py_detail::checked(text(ctx, facts.dump())),
                            py_backend::ref_policy::owned);
                        py_backend::object_ref pin(
                            history_py_detail::checked(
                                converter<ir::ResponseRef>::to(ctx, item.response)),
                            py_backend::ref_policy::owned);
                        return tagged(5, history_py_detail::checked(Py_BuildValue(
                                             "(NN)", payload.release(), pin.release())));
                    }
                    auto encoded = ir::encode_classified_terminal_index(item.response);
                    if (auto* error = std::get_if<ir::Error>(&encoded))
                        return tagged(7, failure(ctx, encode_failure(*error)));
                    auto [facts, nonblank] =
                        std::get<ir::ClassifiedTerminalIndex>(std::move(encoded));
                    if (!item.evidence.empty())
                        facts.semantic["provider_evidence"] = provider_evidence(item.evidence);
                    py_backend::object_ref payload(
                        history_py_detail::checked(text(ctx, facts.semantic.dump())),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref pin(
                        history_py_detail::checked(
                            converter<ir::ResponseRef>::to(ctx, item.response)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref shape(
                        history_py_detail::checked(text(ctx, facts.replay.shape.value)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref endpoint(
                        history_py_detail::checked(text(ctx, facts.replay.endpoint_id)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref model(
                        history_py_detail::checked(text(ctx, facts.replay.model_id)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref identity(
                        history_py_detail::checked(Py_BuildValue(
                            "(NNNO)", shape.release(), endpoint.release(), model.release(),
                            facts.replay.has_source ? Py_True : Py_False)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref calls(
                        history_py_detail::checked(PyTuple_New(facts.parts.calls.size())),
                        py_backend::ref_policy::owned);
                    for (std::size_t i = 0; i < facts.parts.calls.size(); ++i) {
                        auto const& locator = facts.parts.calls[i];
                        py_backend::object_ref call_id(
                            history_py_detail::checked(text(ctx, locator.call_id)),
                            py_backend::ref_policy::owned);
                        py_backend::object_ref position(
                            history_py_detail::checked(number(locator.part_index)),
                            py_backend::ref_policy::owned);
                        PyTuple_SET_ITEM(calls.get(), i,
                                         history_py_detail::checked(Py_BuildValue(
                                             "(NN)", call_id.release(), position.release())));
                    }
                    py_backend::object_ref count(
                        history_py_detail::checked(number(facts.parts.count)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref answer(
                        history_py_detail::checked(number(facts.parts.answer_bytes)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref reasoning(
                        history_py_detail::checked(number(facts.parts.reasoning_bytes)),
                        py_backend::ref_policy::owned);
                    py_backend::object_ref parts(
                        history_py_detail::checked(Py_BuildValue(
                            "(NNNNO)", count.release(), answer.release(), reasoning.release(),
                            calls.release(), nonblank ? Py_True : Py_False)),
                        py_backend::ref_policy::owned);
                    return tagged(15, history_py_detail::checked(
                                          Py_BuildValue("(NNNN)", payload.release(), pin.release(),
                                                        identity.release(), parts.release())));
                } else if constexpr (std::is_same_v<T, m::Cancelled>)
                    return tagged(6, Py_NewRef(Py_None));
                else if constexpr (std::is_same_v<T, m::Counted>)
                    return tagged(8, number(item.input_tokens));
                else if constexpr (std::is_same_v<T, m::CompactionProposal>)
                    return compact_proposal(ctx, std::move(item), 16, 7);
                else
                    return tagged(7, failure(ctx, item));
            },
            value.value);
        if (capture) {
            py_backend::object_ref payload(history_py_detail::checked(encoded),
                                           py_backend::ref_policy::owned);
            encoded = tagged(22, history_py_detail::checked(Py_BuildValue(
                                     "(NN)", payload.release(), diagnostic_frames(*capture))));
        }
        if (value.recovery) {
            auto terminal_kind = value.recovery->catalogue_owned() ? 26 : 25;
            py_backend::object_ref payload(history_py_detail::checked(encoded),
                                           py_backend::ref_policy::owned);
            encoded =
                tagged(terminal_kind,
                       history_py_detail::checked(Py_BuildValue(
                           "(NN)", payload.release(),
                           converter<m::RecoveryBindingRef>::to(ctx, std::move(value.recovery)))));
        }
        return encoded;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::PollKey> {
    static optional<::pal::native_v1::model::PollKey> from(context_t&, PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 2))
            return {};
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!id || !ticket)
            return {};
        return m::PollKey{{*id}, {*ticket}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::PollStatus> {
    static PyObject* to(context_t&, ::pal::native_v1::model::PollStatus value) {
        return history_py_detail::checked(
            Py_BuildValue("(ii)", static_cast<int>(value.code), value.system));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::PollAdmission> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::PollAdmission value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<m::PollStatus>::to(ctx, value.status), number(value.ticket.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::Observed> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::Observed value) {
        using namespace model_host_py_detail;
        if (auto* decision = std::get_if<m::budget::CountSettlement>(&value))
            return tagged(17, converter<m::budget::CountSettlement>::to(ctx, *decision));
        if (auto* tier = std::get_if<m::budget::SourceTier>(&value))
            return tagged(18, PyBool_FromLong(tier->premium));
        if (auto* compact = std::get_if<m::compact::CountReceipt>(&value))
            return tagged(19, converter<m::compact::CountReceipt>::to(ctx, *compact));
        if (auto* proposal = std::get_if<m::OwnedCompactProposal>(&value))
            return compact_proposal(
                ctx,
                m::CompactionProposal{ir::Json::array(), std::move(proposal->usage),
                                      std::move(proposal->diagnostics)},
                16, 7, std::move(proposal->marker), std::move(proposal->output));
        if (auto* notice = std::get_if<std::unique_ptr<m::AttemptNotice>>(&value)) {
            if (!*notice)
                return tagged(
                    7, failure(ctx, m::host_failure(m::FailureKind::protocol, m::Extent::unknown,
                                                    "missing logical retry receipt")));
            if (auto* rejected = std::get_if<m::AttemptRejected>(notice->get()))
                return tagged(23, history_py_detail::checked(Py_BuildValue(
                                      "(NNNNN)", text(ctx, std::move(rejected->response_id)),
                                      number(rejected->index), number(rejected->delay_ms),
                                      number(rejected->reason),
                                      converter<m::HostObservation>::to(
                                          ctx, m::HostObservation(std::move(rejected->failure))))));
            auto& opened = std::get<m::AttemptOpened>(**notice);
            return tagged(
                24,
                history_py_detail::checked(Py_BuildValue(
                    "(NNNNNN)", text(ctx, std::move(opened.response_id)), number(opened.index),
                    number(opened.wire_bytes),
                    opened.evidence.markers ? marker_evidence(ctx, *opened.evidence.markers)
                                            : Py_NewRef(Py_None),
                    opened.evidence.wire_description ? converter<ir::WireDescriptionRef>::to(
                                                           ctx, opened.evidence.wire_description)
                                                     : Py_NewRef(Py_None),
                    opened.evidence.anthropic ? economic_evidence(ctx, *opened.evidence.anthropic)
                                              : Py_NewRef(Py_None))));
        }
        return converter<m::HostObservation>::to(ctx,
                                                 std::move(std::get<m::HostObservation>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::ObservedPoll> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::ObservedPoll value) {
        using namespace model_host_py_detail;
        auto* item = value.value ? converter<m::Observed>::to(ctx, std::move(*value.value))
                                 : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<m::PollStatus>::to(ctx, value.status), item));
    }
};
template <> struct py_backend::converter<pal_live::PresentationPoll> {
    enum class Kind { text, reasoning, tool, committed };
    static PyObject* observation(context_t& ctx, ::pal::native_v1::model::Observed value) {
        using namespace model_host_py_detail;
        auto* host = std::get_if<m::HostObservation>(&value);
        if (!host)
            return converter<m::Observed>::to(ctx, std::move(value));
        std::optional<Kind> kind;
        std::string fragment;
        if (auto* item = std::get_if<m::TextDelta>(&host->value)) {
            kind = Kind::text;
            fragment = std::move(item->text);
        } else if (auto* item = std::get_if<m::ReasoningDelta>(&host->value)) {
            kind = Kind::reasoning;
            fragment = std::move(item->text);
        } else if (std::holds_alternative<m::ToolDelta>(host->value))
            kind = Kind::tool;
        else if (auto* item = std::get_if<m::ItemCommitted>(&host->value)) {
            kind = Kind::committed;
            if (item->kind == m::ItemKind::tool_call) {
                auto* call = host->linked_call ? std::get_if<ir::ToolCall>(host->linked_call.get())
                                               : nullptr;
                if (!call || !item->tool_call_id || call->call_id != *item->tool_call_id)
                    return tagged(
                        7,
                        failure(ctx, m::host_failure(m::FailureKind::protocol, m::Extent::submitted,
                                                     "invalid linked presentation call")));
            }
        }
        if (!kind)
            return converter<m::Observed>::to(ctx, std::move(value));
        if (!host->delta || !host->preview || host->committed_count > host->preview->sequence)
            return tagged(
                7, failure(ctx, m::host_failure(m::FailureKind::protocol, m::Extent::submitted,
                                                "missing assistant presentation receipt")));
        // No delta capsule, tool JSON or item metadata reaches this consumer.
        return tagged(20, history_py_detail::checked(Py_BuildValue(
                              "(iNNNNON)", static_cast<int>(*kind), text(ctx, std::move(fragment)),
                              converter<ir::AssistantPreviewRef>::to(ctx, host->preview),
                              number(host->preview->sequence), number(host->preview->part_count),
                              host->preview->has_tool_calls ? Py_True : Py_False,
                              number(host->committed_count))));
    }
    static PyObject* to(context_t& ctx, pal_live::PresentationPoll value) {
        using namespace model_host_py_detail;
        auto* item = value.joined.value ? observation(ctx, std::move(*value.joined.value))
                                        : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<m::PollStatus>::to(ctx, value.joined.status), item));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CancelResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CancelResult const& value) {
        return model_host_py_detail::acknowledgement(ctx, value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::AccessSelectionResult> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::AccessSelectionResult const& value) {
        using namespace model_host_py_detail;
        if (auto* error = std::get_if<m::Failure>(&value))
            return tagged(1, failure(ctx, *error));
        return tagged(0, history_py_detail::checked(PyLong_FromLong(
                             static_cast<long>(std::get<m::AccessSelectionDisposition>(value)))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CloseResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CloseResult const& value) {
        using namespace model_host_py_detail;
        if (auto* joined = std::get_if<m::Joined>(&value); joined) {
            if (joined->anthropic)
                return tagged(
                    0, economic_settlement(ctx, *joined->anthropic, joined->keepalive_token));
            if (joined->keepalive_token)
                return tagged(0, history_py_detail::checked(
                                     PyLong_FromUnsignedLongLong(joined->keepalive_token)));
        }
        return acknowledgement(ctx, value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostKeepaliveOpen> {
    static optional<::pal::native_v1::model::HostKeepaliveOpen> from(context_t& ctx,
                                                                     PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 4))
            return {};
        auto token = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto* poll = PyTuple_GET_ITEM(value, 3);
        if (!token || !*token || !endpoint || endpoint->empty() || !timeout || !*timeout ||
            *timeout > std::numeric_limits<std::uint32_t>::max() || !PyBool_Check(poll))
            return {};
        return m::HostKeepaliveOpen{
            {*token}, std::move(*endpoint), static_cast<std::uint32_t>(*timeout), poll == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostDropKeepalive> {
    static optional<::pal::native_v1::model::HostDropKeepalive> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number || !*number)
            return {};
        return ::pal::native_v1::model::HostDropKeepalive{{*number}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::security::SecretStoreSetup> {
    static optional<::pal::native_v1::security::SecretStoreSetup> from(context_t& ctx,
                                                                       PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 3))
            return {};
        auto root = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto user = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto host = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
        if (!root || !user || !host)
            return {};
        return ::pal::native_v1::security::SecretStoreSetup{std::move(*root), std::move(*user),
                                                            std::move(*host)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::RetireCacheTurn> {
    static optional<::pal::native_v1::model::RetireCacheTurn> from(context_t& ctx,
                                                                   PyObject* value) {
        auto turn = converter<std::string>::from(ctx, value);
        if (!turn || turn->empty())
            return {};
        return ::pal::native_v1::model::RetireCacheTurn{std::move(*turn)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CacheRetireResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CacheRetireResult const& value) {
        using namespace model_host_py_detail;
        if (auto* retired = std::get_if<m::CacheTurnRetired>(&value))
            return tagged(0, number(retired->scopes));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CountResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CountResult const& value) {
        using namespace model_host_py_detail;
        if (auto* measured = std::get_if<m::Counted>(&value))
            return tagged(0, number(measured->input_tokens));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::CompactResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::CompactResult value) {
        using namespace model_host_py_detail;
        if (auto* proposal = std::get_if<m::CompactionProposal>(&value))
            return compact_proposal(ctx, std::move(*proposal), 0, 1);
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryProgramStart> {
    static optional<::pal::native_v1::model::HostRecoveryProgramStart> from(context_t& ctx,
                                                                            PyObject* value) {
        using namespace model_host_py_detail;
        if ((!tuple(value, 4) && !tuple(value, 5)) || !PyBool_Check(PyTuple_GET_ITEM(value, 3)))
            return {};
        auto call = PyTuple_GET_SIZE(value) == 5
                        ? history_py_detail::integer(PyTuple_GET_ITEM(value, 4))
                        : optional<std::uint64_t>(0);
        if (!call)
            return {};
        auto intent =
            converter<m::recovery_policy::Selection>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto first = converter<m::RecoveryFragment>::from(ctx, PyTuple_GET_ITEM(value, 2));
        if (!intent || !first)
            return {};
        auto* fields = std::get_if<m::recovery_policy::Intent>(&*intent);
        if (!fields)
            return {};
        auto binding = converter<m::RecoveryBindingRef>::from(ctx, PyTuple_GET_ITEM(value, 0));
        if (!binding || !*binding)
            return {};
        return m::HostRecoveryProgramStart{
            std::move(*binding),        std::move(*first),
            fields->explicit_present,   fields->explicit_truthy,
            fields->explicit_true,      PyTuple_GET_ITEM(value, 3) == Py_True,
            fields->authorized_ceiling, m::HostNumber{*call}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerationSettlement> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostGenerationSettlement value) {
        using namespace model_host_py_detail;
        if (auto* settled = std::get_if<m::HostGenerationSettled>(&value))
            return tagged(
                0, history_py_detail::checked(Py_BuildValue(
                       "(ON)", settled->accepted ? Py_True : Py_False,
                       converter<m::budget::TerminalUsageReceipt>::to(ctx, settled->usage))));
        if (auto* id = std::get_if<m::HostNumber>(&value))
            return tagged(2, number(id->value));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryProgramStarted> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostRecoveryProgramStarted value) {
        using namespace model_host_py_detail;
        if (auto* id = std::get_if<m::HostNumber>(&value))
            return tagged(0, number(id->value));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryProgramAdvance> {
    static optional<::pal::native_v1::model::HostRecoveryProgramAdvance> from(context_t& ctx,
                                                                              PyObject* value) {
        using namespace model_host_py_detail;
        if (!tuple(value, 5) || !PyBool_Check(PyTuple_GET_ITEM(value, 2)) ||
            !PyBool_Check(PyTuple_GET_ITEM(value, 3)))
            return {};
        auto id = history_py_detail::integer(PyTuple_GET_ITEM(value, 0)),
             timeout = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        if (!id || !*id || !timeout || !*timeout ||
            *timeout > std::numeric_limits<std::uint32_t>::max())
            return {};
        std::optional<m::RecoveryFragment> submitted;
        if (auto* raw = PyTuple_GET_ITEM(value, 4); raw != Py_None) {
            auto fragment = converter<m::RecoveryFragment>::from(ctx, raw);
            if (!fragment)
                return {};
            submitted = std::move(*fragment);
        }
        return m::HostRecoveryProgramAdvance{{*id},
                                             static_cast<std::uint32_t>(*timeout),
                                             PyTuple_GET_ITEM(value, 2) == Py_True,
                                             PyTuple_GET_ITEM(value, 3) == Py_True,
                                             std::move(submitted)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostRecoveryProgramResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostRecoveryProgramResult value) {
        using namespace model_host_py_detail;
        if (auto* opened = std::get_if<m::HostOpened>(&value))
            return tagged(2, history_py_detail::checked(
                                 Py_BuildValue("(NNi)", number(opened->id.value),
                                               number(opened->wire_bytes), opened->poll_fd)));
        auto response = [&](std::optional<m::Completed> completed) {
            return completed ? converter<m::HostObservation>::to(
                                   ctx, m::HostObservation(std::move(*completed)))
                             : Py_NewRef(Py_None);
        };
        if (auto* proposed = std::get_if<m::HostRecoveryProposed>(&value)) {
            auto& permit = proposed->permit;
            auto command =
                pal_live::RecoveryGenerationCommand{pal_live::RecoveryGenerationCommand::Payload{
                    permit.claim, permit.ticket, permit.attempt, permit.upper,
                    std::move(permit.previous)}};
            return tagged(
                3, history_py_detail::checked(Py_BuildValue(
                       "(NNNNN)", number(permit.attempt), number(permit.upper),
                       text(ctx, std::move(proposed->instruction)),
                       converter<pal_live::RecoveryGenerationCommand>::to(ctx, std::move(command)),
                       response(std::move(proposed->previous)))));
        }
        if (auto* finished = std::get_if<m::HostRecoveryFinished>(&value))
            return tagged(
                4, history_py_detail::checked(Py_BuildValue(
                       "(NiONNN)", response(std::move(finished->result)),
                       static_cast<int>(finished->event), finished->escalated ? Py_True : Py_False,
                       number(finished->attempt), number(finished->upper),
                       converter<m::budget::TerminalUsageReceipt>::to(ctx, finished->usage))));
        return tagged(1, failure(ctx, std::get<m::Failure>(value)));
    }
};

template <> struct py_backend::converter<::pal::native_v1::model::GenerationCallCommand> {
    static optional<::pal::native_v1::model::GenerationCallCommand> from(context_t& ctx,
                                                                         PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 2)
            return {};
        auto read = [raw](int i) { return history_py_detail::integer(PyTuple_GET_ITEM(raw, i)); };
        auto action = read(0), id = read(1);
        if (!action || !id)
            return {};
        if (*action == 0 && PyTuple_GET_SIZE(raw) == 5) {
            std::optional<std::string> preferred;
            if (auto* item = PyTuple_GET_ITEM(raw, 2); item != Py_None) {
                auto value = converter<std::string>::from(ctx, item);
                if (!value || value->empty())
                    return {};
                preferred = std::move(*value);
            }
            auto* vision = PyTuple_GET_ITEM(raw, 3);
            auto* refresh = PyTuple_GET_ITEM(raw, 4);
            if (!PyBool_Check(vision) || !PyBool_Check(refresh))
                return {};
            return GenerationCallCommand(GenerationCallBegin{
                {*id, std::move(preferred), vision == Py_True}, refresh == Py_True});
        }
        if (*action == 1 && PyTuple_GET_SIZE(raw) == 5) {
            auto facts = converter<retry::Input>::from(ctx, PyTuple_GET_ITEM(raw, 2));
            auto* started = PyTuple_GET_ITEM(raw, 3);
            if (!facts || !PyBool_Check(started))
                return {};
            std::optional<usage::Identity> attempt;
            if (auto* item = PyTuple_GET_ITEM(raw, 4); item != Py_None) {
                if (!PyTuple_CheckExact(item) || PyTuple_GET_SIZE(item) != 3)
                    return {};
                auto ep = converter<std::string>::from(ctx, PyTuple_GET_ITEM(item, 0));
                auto model = converter<std::string>::from(ctx, PyTuple_GET_ITEM(item, 1));
                auto provider = converter<std::string>::from(ctx, PyTuple_GET_ITEM(item, 2));
                if (!ep || !model || !provider)
                    return {};
                attempt = usage::Identity{std::move(*ep), std::move(*model), std::move(*provider)};
            }
            return GenerationCallCommand(GenerationCallFailure{
                HostNumber{*id}, *facts, started == Py_True, std::move(attempt)});
        }
        if (*action == 2 && PyTuple_GET_SIZE(raw) == 3) {
            auto generation = read(2);
            if (!generation)
                return {};
            return GenerationCallCommand(GenerationCallResume{HostNumber{*id}, *generation});
        }
        if (*action == 3 && PyTuple_GET_SIZE(raw) == 2)
            return GenerationCallCommand(GenerationCallRetire{HostNumber{*id}});
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::GenerationCallReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::GenerationCallReceipt value) {
        using namespace model_host_py_detail;
        return history_py_detail::checked(Py_BuildValue(
            "(iiNNiO)", static_cast<int>(value.code), static_cast<int>(value.action),
            number(value.id.value), text(ctx, std::move(value.endpoint)),
            static_cast<int>(value.reason), value.provider_started ? Py_True : Py_False));
    }
};
}
