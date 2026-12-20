#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::model::settings::Command> {
    using Value = ::pal::native_v1::model::settings::Command;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::model::settings;
        using catalog_py_detail::text;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) < 2)
            return {};
        auto code = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        if (!code)
            return {};
        auto count = PyTuple_GET_SIZE(value);
        if (*code == 0 && count == 2) {
            auto path = text(ctx, PyTuple_GET_ITEM(value, 1));
            if (!path)
                return {};
            return Value(Configure{std::move(*path)});
        }
        if ((*code == 1 && count == 3) || (*code == 2 && count == 5)) {
            auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
            auto endpoint = text(ctx, PyTuple_GET_ITEM(value, 2));
            if (!kind || *kind > 2 || !endpoint)
                return {};
            Key key{static_cast<Kind>(*kind), std::move(*endpoint)};
            if (*code == 1)
                return Value(Read{std::move(key)});
            auto setting = text(ctx, PyTuple_GET_ITEM(value, 3));
            auto stamp = text(ctx, PyTuple_GET_ITEM(value, 4));
            if (!setting || !stamp)
                return {};
            return Value(Write{std::move(key), std::move(*setting), std::move(*stamp)});
        }
        if (*code == 3 && count == 5) {
            std::optional<std::string> expected;
            if (auto* raw = PyTuple_GET_ITEM(value, 1); raw != Py_None) {
                auto parsed = text(ctx, raw);
                if (!parsed)
                    return {};
                expected.emplace(std::move(*parsed));
            }
            auto target = text(ctx, PyTuple_GET_ITEM(value, 2));
            auto effort = text(ctx, PyTuple_GET_ITEM(value, 3));
            auto stamp = text(ctx, PyTuple_GET_ITEM(value, 4));
            if (!target || !effort || !stamp)
                return {};
            return Value(Commit{std::move(expected), std::move(*target), std::move(*effort),
                                std::move(*stamp)});
        }
        if (*code == 4 && count == 4) {
            auto* reads = PyTuple_GET_ITEM(value, 1);
            auto* writes = PyTuple_GET_ITEM(value, 2);
            auto stamp = text(ctx, PyTuple_GET_ITEM(value, 3));
            if (!PyTuple_CheckExact(reads) || !PyTuple_CheckExact(writes) || !stamp)
                return {};
            Batch batch{{}, {}, std::move(*stamp)};
            batch.expected.reserve(PyTuple_GET_SIZE(reads));
            batch.writes.reserve(PyTuple_GET_SIZE(writes));
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(reads); ++i) {
                auto* pair = PyTuple_GET_ITEM(reads, i);
                if (!catalog_py_detail::tuple(pair, 2))
                    return {};
                auto key = text(ctx, PyTuple_GET_ITEM(pair, 0));
                if (!key)
                    return {};
                std::optional<std::string> expected;
                if (auto* raw = PyTuple_GET_ITEM(pair, 1); raw != Py_None) {
                    auto parsed = text(ctx, raw);
                    if (!parsed)
                        return {};
                    expected.emplace(std::move(*parsed));
                }
                batch.expected.push_back({std::move(*key), std::move(expected)});
            }
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(writes); ++i) {
                auto* pair = PyTuple_GET_ITEM(writes, i);
                if (!catalog_py_detail::tuple(pair, 2))
                    return {};
                auto key = text(ctx, PyTuple_GET_ITEM(pair, 0));
                auto setting = text(ctx, PyTuple_GET_ITEM(pair, 1));
                if (!key || !setting)
                    return {};
                batch.writes.push_back({std::move(*key), std::move(*setting)});
            }
            return Value(std::move(batch));
        }
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::settings::Reply value) {
        auto* setting = value.value ? history_py_detail::checked(
                                          converter<std::string>::to(ctx, std::move(*value.value)))
                                    : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue("(iiiiN)", static_cast<int>(value.code),
                                                        value.sqlite_code, value.cleanup_code,
                                                        static_cast<int>(value.extent), setting));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::SnapshotCommand> {
    using Value = ::pal::native_v1::model::settings::SnapshotCommand;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto keys = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* rows = PyTuple_GET_ITEM(raw, 1);
        auto stamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!keys || !PyTuple_CheckExact(rows) || !stamp)
            return {};
        Value value{std::move(*keys), {}, std::move(*stamp)};
        value.writes.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!catalog_py_detail::tuple(row, 2))
                return {};
            auto key = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0));
            auto entry = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
            if (!key || !entry)
                return {};
            value.writes.push_back({std::move(*key), std::move(*entry)});
        }
        return value;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::SnapshotReceipt> {
    using Value = ::pal::native_v1::model::settings::SnapshotReceipt;
    using Rows = std::vector<::pal::native_v1::model::settings::Expectation>;
    static PyObject* rows_to(context_t& ctx, Rows rows) {
        py_backend::object_ref result(history_py_detail::checked(PyTuple_New(rows.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto row = std::move(rows[i]);
            auto* entry = row.value ? history_py_detail::checked(
                                          converter<std::string>::to(ctx, std::move(*row.value)))
                                    : Py_NewRef(Py_None);
            PyTuple_SET_ITEM(
                result.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NN)", converter<std::string>::to(ctx, std::move(row.key)), entry)));
        }
        return result.release();
    }
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(NNN)",
            converter<::pal::native_v1::model::settings::Reply>::to(ctx, std::move(value.storage)),
            rows_to(ctx, std::move(value.previous)), rows_to(ctx, std::move(value.current))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::cache_configuration::Command> {
    using Value = ::pal::native_v1::model::cache_configuration::Command;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model::cache_configuration;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        Patch patch;
        if (auto* mode = PyTuple_GET_ITEM(raw, 0); mode != Py_None) {
            auto text = catalog_py_detail::text(ctx, mode);
            if (!text)
                return {};
            if (*text == "reminder")
                patch.mode = Mode::reminder;
            else if (*text == "keep-alive")
                patch.mode = Mode::keep_alive;
            else
                return {};
        }
        if (auto* enabled = PyTuple_GET_ITEM(raw, 1); enabled != Py_None) {
            if (!PyBool_Check(enabled))
                return {};
            patch.enabled = enabled == Py_True;
        }
        for (unsigned i = 2; i < 4; ++i) {
            if (auto* field = PyTuple_GET_ITEM(raw, i); field != Py_None) {
                auto value = catalog_py_detail::text(ctx, field);
                if (!value)
                    return {};
                (i == 2 ? patch.lead_seconds : patch.min_prefix_tokens) = std::move(*value);
            }
        }
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
        if (!timestamp || (patch.empty() != timestamp->empty()))
            return {};
        return Value{std::move(patch), std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::cache_configuration::Receipt> {
    using Value = ::pal::native_v1::model::cache_configuration::Receipt;
    using View = ::pal::native_v1::model::cache_configuration::View;
    static PyObject* view_to(context_t& ctx, std::optional<View> view) {
        if (!view)
            return Py_NewRef(Py_None);
        using Mode = ::pal::native_v1::model::cache_configuration::Mode;
        return history_py_detail::checked(
            Py_BuildValue("(sONN)", view->mode == Mode::keep_alive ? "keep-alive" : "reminder",
                          view->enabled ? Py_True : Py_False,
                          converter<std::string>::to(ctx, std::move(view->lead_seconds)),
                          converter<std::string>::to(ctx, std::move(view->min_prefix_tokens))));
    }
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(NNN)",
            converter<::pal::native_v1::model::settings::Reply>::to(ctx, std::move(value.storage)),
            view_to(ctx, std::move(value.previous)), view_to(ctx, std::move(value.current))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::EffortQuery> {
    using Value = ::pal::native_v1::model::settings::EffortQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto declared = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 1));
        std::optional<std::vector<std::string>> allowed;
        if (auto* value = PyTuple_GET_ITEM(raw, 2); value != Py_None) {
            auto parsed = catalog_py_detail::strings(ctx, value);
            if (!parsed)
                return {};
            allowed.emplace(std::move(*parsed));
        }
        auto fallback = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto* persist = PyTuple_GET_ITEM(raw, 4);
        auto stamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 5));
        if (!endpoint || !declared || !fallback || !PyBool_Check(persist) || !stamp)
            return {};
        return Value{std::move(*endpoint), std::move(*declared), std::move(allowed),
                     std::move(*fallback), persist == Py_True,   std::move(*stamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::EffortResolution> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::settings::EffortResolution value) {
        using namespace ::pal::native_v1::model::settings;
        auto* effective = value.effective ? history_py_detail::checked(converter<std::string>::to(
                                                ctx, std::move(*value.effective)))
                                          : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NONO)", converter<Reply>::to(ctx, std::move(value.storage)),
                          value.declaration_valid ? Py_True : Py_False, effective,
                          value.needs_persistence ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::EffortBatchQuery> {
    using Value = ::pal::native_v1::model::settings::EffortBatchQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model::settings;
        if (!PyTuple_CheckExact(raw))
            return {};
        Value result;
        result.entries.reserve(PyTuple_GET_SIZE(raw));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto item = converter<EffortQuery>::from(ctx, PyTuple_GET_ITEM(raw, i));
            if (!item)
                return {};
            result.entries.push_back(std::move(*item));
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::EffortBatchResolution> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::settings::EffortBatchResolution value) {
        using namespace ::pal::native_v1::model::settings;
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.entries.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.entries.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(converter<EffortResolution>::to(
                                 ctx, std::move(value.entries[i]))));
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<Reply>::to(ctx, std::move(value.dispatch)), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::SelectionCommand> {
    using Value = ::pal::native_v1::model::settings::SelectionCommand;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model::settings;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 1)
            return {};
        auto code = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!code)
            return {};
        if (*code < 2 && catalog_py_detail::tuple(raw, 2)) {
            auto entries = converter<EffortBatchQuery>::from(ctx, PyTuple_GET_ITEM(raw, 1));
            if (!entries)
                return {};
            return Value(SelectionCapture{*code == 1, std::move(entries->entries)});
        }
        if ((*code == 2 || *code == 3) && catalog_py_detail::tuple(raw, 3)) {
            auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
            auto effort = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
            if (!endpoint || !effort)
                return {};
            return Value(
                SelectionPublication{*code == 2, std::move(*endpoint), std::move(*effort)});
        }
        if (*code == 5 && catalog_py_detail::tuple(raw, 4)) {
            auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
            auto effort = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
            auto stamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
            if (!target || !effort || !stamp)
                return {};
            return Value(
                Write{{Kind::effort, std::move(*target)}, std::move(*effort), std::move(*stamp)});
        }
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::SelectionReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::settings::SelectionReceipt value) {
        using namespace ::pal::native_v1::model::settings;
        auto optional_text = [&](std::optional<std::string> text) {
            return text ? history_py_detail::checked(
                              converter<std::string>::to(ctx, std::move(*text)))
                        : Py_NewRef(Py_None);
        };
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.levels.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.levels.size(); ++i) {
            auto& row = value.levels[i];
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NN)", converter<std::string>::to(ctx, std::move(row.key)),
                                 converter<std::string>::to(ctx, std::move(row.value)))));
        }
        auto* view = value.view
                         ? history_py_detail::checked(Py_BuildValue(
                               "(NNN)", optional_text(std::move(value.view->active)),
                               optional_text(std::move(value.view->observed)),
                               converter<std::string>::to(ctx, std::move(value.view->effort))))
                         : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NNNN)", converter<Reply>::to(ctx, std::move(value.storage)), view,
                          optional_text(std::move(value.rejected_declaration)), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostSelectionPrepare> {
    using Value = ::pal::native_v1::model::HostSelectionPrepare;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto access = converter<HostAccessSelection>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        std::optional<std::string> observed;
        if (auto* value = PyTuple_GET_ITEM(raw, 1); value != Py_None) {
            auto text = catalog_py_detail::text(ctx, value);
            if (!text)
                return {};
            observed = std::move(*text);
        }
        auto level = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4));
        if (!access || !level || !digest || !generation)
            return {};
        return Value{std::move(*access), std::move(observed), std::move(*level), std::move(*digest),
                     *generation};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostSelectionCommit> {
    using Value = ::pal::native_v1::model::HostSelectionCommit;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto input = converter<HostSelectionPrepare>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!input || !timestamp)
            return {};
        return Value{std::move(*input), std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostSelectionFinish> {
    using Value = ::pal::native_v1::model::HostSelectionFinish;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto* abort = PyTuple_GET_ITEM(raw, 4);
        if (!ticket || !digest || !timestamp || !generation || !PyBool_Check(abort))
            return {};
        return Value{*ticket, std::move(*digest), std::move(*timestamp), *generation,
                     abort == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostSelectionReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostSelectionReceipt value) {
        using namespace ::pal::native_v1::model;
        auto* failure =
            value.failure ? model_host_py_detail::failure(ctx, *value.failure) : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iKOOOOOONN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.ticket),
            value.access_settled ? Py_True : Py_False, value.access_rearmed ? Py_True : Py_False,
            value.keepalive_cleared ? Py_True : Py_False,
            value.transport_retired ? Py_True : Py_False,
            value.settings_committed ? Py_True : Py_False, value.published ? Py_True : Py_False,
            converter<settings::SelectionReceipt>::to(ctx, std::move(value.setting)), failure));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerationRules> {
    using Value = ::pal::native_v1::model::HostGenerationRules;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1;
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto cap = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto context = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        std::optional<std::vector<std::string>> allowed;
        if (auto* value = PyTuple_GET_ITEM(raw, 2); value != Py_None) {
            auto parsed = catalog_py_detail::strings(ctx, value);
            if (!parsed)
                return {};
            allowed = std::move(*parsed);
        }
        auto fallback = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!cap || !context || *context > 3 || !fallback)
            return {};
        return Value{*cap,
                     *context ? std::optional(static_cast<ir::ReasoningContext>(*context - 1))
                              : std::nullopt,
                     std::move(allowed), std::move(*fallback)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::policy::Request> {
    using Value = ::pal::native_v1::model::policy::Request;
    static optional<Value> from(context_t&, PyObject* raw) {
        namespace p = ::pal::native_v1::model::policy;
        namespace ir = ::pal::native_v1::ir;
        if (!catalog_py_detail::tuple(raw, 7))
            return {};
        auto read = [raw](Py_ssize_t index) {
            return history_py_detail::integer(PyTuple_GET_ITEM(raw, index));
        };
        auto output = read(0), level = read(1), budget = read(2), context = read(3),
             status = read(5), configured = read(6);
        auto* lowest = PyTuple_GET_ITEM(raw, 4);
        if (!output || !level || *level > 7 || !budget || !context || *context > 3 || !status ||
            *status > 2 || !configured || *configured > 7 || !PyBool_Check(lowest))
            return {};
        auto enum_level = [](std::uint64_t number) -> std::optional<ir::Thinking> {
            return number ? std::optional(static_cast<ir::Thinking>(number - 1)) : std::nullopt;
        };
        return Value{*output,
                     enum_level(*level),
                     *budget ? std::optional(*budget) : std::nullopt,
                     *context ? std::optional(static_cast<ir::ReasoningContext>(*context - 1))
                              : std::nullopt,
                     lowest == Py_True ? ir::ThinkingSelection::lowest_supported
                                       : ir::ThinkingSelection::configured,
                     {static_cast<p::Configured>(*status), enum_level(*configured)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerationPolicyQuery> {
    using Value = ::pal::native_v1::model::HostGenerationPolicyQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 7) && !catalog_py_detail::tuple(raw, 8))
            return {};
        auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto request = converter<policy::Request>::from(ctx, PyTuple_GET_ITEM(raw, 3));
        std::optional<std::uint64_t> ceiling;
        if (auto* value = PyTuple_GET_ITEM(raw, 4); value != Py_None) {
            auto parsed = history_py_detail::integer(value);
            if (!parsed || !*parsed)
                return {};
            ceiling = *parsed;
        }
        auto* persist = PyTuple_GET_ITEM(raw, 5);
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 6));
        if (!endpoint || !digest || !generation || !request || !PyBool_Check(persist) || !timestamp)
            return {};
        std::optional<bool> effort;
        if (PyTuple_GET_SIZE(raw) == 8) {
            auto* value = PyTuple_GET_ITEM(raw, 7);
            if (value != Py_None) {
                if (!PyBool_Check(value))
                    return {};
                effort = value == Py_True;
            }
        }
        return Value{
            std::move(*endpoint), std::move(*digest),    *generation, std::move(*request), ceiling,
            persist == Py_True,   std::move(*timestamp), effort};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostGenerationPolicyReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::HostGenerationPolicyReceipt value) {
        using namespace ::pal::native_v1::model;
        auto* pin = value.replay_pin
                        ? converter<replay::PolicyPin>::to(ctx, std::move(*value.replay_pin))
                        : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iNNN)", static_cast<int>(value.code),
            converter<settings::Reply>::to(ctx, std::move(value.storage)),
            converter<policy::RetainedDecision>::to(ctx, std::move(value.result)), pin));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueSwitchQuery> {
    using Value = ::pal::native_v1::model::HostCatalogueSwitchQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto policy = converter<HostGenerationPolicyQuery>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto history = converter<budget::PlanningInput>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        std::optional<budget::Input> fixed;
        if (auto* value = PyTuple_GET_ITEM(raw, 2); value != Py_None) {
            auto parsed = converter<budget::Input>::from(ctx, value);
            if (!parsed)
                return {};
            fixed = std::move(*parsed);
        }
        auto* handoff = PyTuple_GET_ITEM(raw, 3);
        auto* incompatible = PyTuple_GET_ITEM(raw, 4);
        if (!policy || !history || !PyBool_Check(handoff) || !PyBool_Check(incompatible))
            return {};
        return Value{std::move(*policy), std::move(*history), std::move(fixed), handoff == Py_True,
                     incompatible == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueSwitchReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCatalogueSwitchReceipt value) {
        using namespace ::pal::native_v1::model;
        auto* admission =
            converter<HostGenerationPolicyReceipt>::to(ctx, std::move(value.admission));
        auto* assessment =
            value.assessment
                ? converter<budget::SwitchAssessmentReply>::to(ctx, std::move(*value.assessment))
                : Py_NewRef(Py_None);
        if (!admission || !assessment) {
            Py_XDECREF(admission);
            Py_XDECREF(assessment);
            return nullptr;
        }
        return history_py_detail::checked(Py_BuildValue("(NN)", admission, assessment));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCataloguePreparation> {
    using Value = ::pal::native_v1::model::HostCataloguePreparation;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 7) && !catalog_py_detail::tuple(raw, 8))
            return {};
        auto call = PyTuple_GET_SIZE(raw) == 8
                        ? history_py_detail::integer(PyTuple_GET_ITEM(raw, 7))
                        : optional<std::uint64_t>(0);
        if (!call)
            return {};
        auto policy = converter<HostGenerationPolicyQuery>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto plan = converter<budget::PlanningInput>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!policy || !plan)
            return {};
        for (int i = 2; i < 6; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, i)))
                return {};
        std::optional<CatalogueCompactIntent> intent;
        if (auto* value = PyTuple_GET_ITEM(raw, 6); value != Py_None) {
            if (!catalog_py_detail::tuple(value, 3))
                return {};
            auto* pending = PyTuple_GET_ITEM(value, 0);
            auto* tail = PyTuple_GET_ITEM(value, 1);
            if (!PyBool_Check(pending) || !PyBool_Check(tail))
                return {};
            std::optional<compact::MarkerRoute> route;
            if (auto* facts = PyTuple_GET_ITEM(value, 2); facts != Py_None) {
                if (!catalog_py_detail::tuple(facts, 3))
                    return {};
                auto model = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 0));
                auto origin = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 1));
                auto adapter = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(facts, 2));
                if (!model || !origin || !adapter)
                    return {};
                route.emplace(compact::MarkerRoute{std::move(*model), std::move(*origin),
                                                   std::move(*adapter),
                                                   model_host_py_detail::compact_decimals()});
            }
            intent.emplace(
                CatalogueCompactIntent{pending == Py_True, tail == Py_True, std::move(route)});
        }
        return Value{std::move(*policy),
                     std::move(*plan),
                     PyTuple_GET_ITEM(raw, 2) == Py_True,
                     PyTuple_GET_ITEM(raw, 3) == Py_True,
                     PyTuple_GET_ITEM(raw, 4) == Py_True,
                     PyTuple_GET_ITEM(raw, 5) == Py_True,
                     std::move(intent),
                     HostNumber{*call}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCataloguePrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCataloguePrepared value) {
        using namespace ::pal::native_v1::model;
        auto* plan =
            value.prepared
                ? converter<budget::PreparedGeneration>::to(ctx, std::move(*value.prepared))
                : Py_NewRef(Py_None);
        auto* failure =
            value.failure ? model_host_py_detail::failure(ctx, *value.failure) : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(NNKN)", converter<HostGenerationPolicyReceipt>::to(ctx, std::move(value.admission)),
            plan, static_cast<unsigned long long>(value.attempt.value), failure));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogUpdate> {
    using Value = ::pal::native_v1::model::HostCatalogUpdate;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::model;
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto* entries = PyTuple_GET_ITEM(raw, 1);
        if (!generation || !PyTuple_CheckExact(entries))
            return {};
        Value result{*generation};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(entries); ++i) {
            auto* row = PyTuple_GET_ITEM(entries, i);
            if (catalog_py_detail::tuple(row, 2)) {
                auto tag = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0));
                if (!tag || *tag != "native-cold.v1")
                    return {};
                auto decoded =
                    converter<catalogue_facts::Input>::from(ctx, PyTuple_GET_ITEM(row, 1));
                auto endpoint = decoded ? decoded->declaration.endpoint : std::string{};
                auto compiled = decoded ? catalogue_facts::compile(std::move(*decoded))
                                        : catalogue_facts::Receipt{};
                if (compiled.code != catalogue_facts::Code::ok || !compiled.facts) {
                    result.endpoints.clear();
                    result.compile_refusal.emplace(
                        HostCatalogueCompileRefusal{compiled.code == catalogue_facts::Code::digest
                                                        ? HostCatalogueCompileCode::digest
                                                        : HostCatalogueCompileCode::invalid,
                                                    std::move(endpoint)});
                    return result;
                }
                result.endpoints.push_back(std::move(*compiled.facts));
                continue;
            }
            if (!catalog_py_detail::tuple(row, 8) && !catalog_py_detail::tuple(row, 9) &&
                !catalog_py_detail::tuple(row, 10) && !catalog_py_detail::tuple(row, 11) &&
                !catalog_py_detail::tuple(row, 12) && !catalog_py_detail::tuple(row, 13) &&
                !catalog_py_detail::tuple(row, 14) && !catalog_py_detail::tuple(row, 15) &&
                !catalog_py_detail::tuple(row, 16))
                return {};
            auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0));
            auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
            auto origin = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 2));
            auto* stub = PyTuple_GET_ITEM(row, 3);
            auto* updates = PyTuple_GET_ITEM(row, 4);
            auto* portable = PyTuple_GET_ITEM(row, 5);
            auto* relation = PyTuple_GET_ITEM(row, 6);
            auto levels = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(row, 7));
            if (!endpoint || !digest || !origin || !PyBool_Check(stub) || !PyBool_Check(updates) ||
                !PyBool_Check(portable) || !PyTuple_CheckExact(relation) || !levels)
                return {};
            HostEndpointFacts facts{std::move(*endpoint),
                                    std::move(*digest),
                                    std::move(*origin),
                                    stub == Py_True,
                                    updates == Py_True,
                                    portable == Py_True,
                                    {},
                                    std::move(*levels)};
            for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(relation); ++j) {
                auto* edge = PyTuple_GET_ITEM(relation, j);
                if (!catalog_py_detail::tuple(edge, 2))
                    return {};
                auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(edge, 0));
                auto sources = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(edge, 1));
                if (!target || !sources)
                    return {};
                facts.effort_append.emplace_back(std::move(*target), std::move(*sources));
            }
            if (PyTuple_GET_SIZE(row) >= 9) {
                auto policy = converter<replay::Policy>::from(ctx, PyTuple_GET_ITEM(row, 8));
                if (!policy)
                    return {};
                facts.replay_policy = std::move(*policy);
            }
            if (PyTuple_GET_SIZE(row) >= 10) {
                auto rules = converter<HostGenerationRules>::from(ctx, PyTuple_GET_ITEM(row, 9));
                if (!rules)
                    return {};
                facts.generation_rules = std::move(*rules);
            }
            if (PyTuple_GET_SIZE(row) >= 11) {
                auto* raw = PyTuple_GET_ITEM(row, 10);
                if (!catalog_py_detail::tuple(raw, 5))
                    return {};
                auto read = [raw](auto i) {
                    return history_py_detail::integer(PyTuple_GET_ITEM(raw, i));
                };
                auto window = read(0), maximum = read(1), standard = read(2), watermark = read(3);
                auto* counter = PyTuple_GET_ITEM(raw, 4);
                if (!window || !maximum || !standard || !watermark || !PyBool_Check(counter))
                    return {};
                facts.budget_rules =
                    HostBudgetRules{*window, *maximum, *standard, *watermark, counter == Py_True};
            }
            if (PyTuple_GET_SIZE(row) >= 12) {
                auto history =
                    model_host_py_detail::read_history_admission(PyTuple_GET_ITEM(row, 11));
                if (!history || !facts.replay_policy)
                    return {};
                facts.replay_policy->history = std::move(history);
            }
            if (PyTuple_GET_SIZE(row) >= 13) {
                auto* vision = PyTuple_GET_ITEM(row, 12);
                if (!PyBool_Check(vision))
                    return {};
                facts.supports_vision = vision == Py_True;
            }
            if (PyTuple_GET_SIZE(row) >= 14) {
                auto* raw = PyTuple_GET_ITEM(row, 13);
                if (!catalog_py_detail::tuple(raw, 4) || !PyBool_Check(PyTuple_GET_ITEM(raw, 0)))
                    return {};
                auto endpoint_default = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
                auto upper = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
                auto continuations = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
                if (!endpoint_default || !upper || !continuations)
                    return {};
                facts.recovery_rules = HostRecoveryRules{PyTuple_GET_ITEM(raw, 0) == Py_True,
                                                         *endpoint_default, *upper, *continuations};
            }
            if (PyTuple_GET_SIZE(row) >= 15) {
                auto* raw = PyTuple_GET_ITEM(row, 14);
                if (!catalog_py_detail::tuple(raw, 3) && !catalog_py_detail::tuple(raw, 5))
                    return {};
                auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
                auto url = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
                auto options = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
                if (!provider || !url || !options)
                    return {};
                auto parsed = ::pal::native_v1::ir::parse_json(*options);
                if (std::holds_alternative<::pal::native_v1::ir::Error>(parsed))
                    return {};
                facts.cache_declaration =
                    HostCacheDeclaration{std::move(*provider), std::move(*url),
                                         std::get<::pal::native_v1::ir::Json>(std::move(parsed))};
                if (PyTuple_GET_SIZE(raw) == 5) {
                    auto mode = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
                    auto binding = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
                    if (!mode || !binding)
                        return {};
                    facts.cache_declaration->reminder =
                        HostCacheReminderDeclaration{std::move(*mode), std::move(*binding)};
                }
            }
            if (PyTuple_GET_SIZE(row) == 16) {
                auto* meta = PyTuple_GET_ITEM(row, 15);
                if ((!catalog_py_detail::tuple(meta, 3) && !catalog_py_detail::tuple(meta, 4)) ||
                    !catalog_py_detail::tuple(PyTuple_GET_ITEM(meta, 0), 5) ||
                    !PyBool_Check(PyTuple_GET_ITEM(meta, 1)) ||
                    !PyTuple_CheckExact(PyTuple_GET_ITEM(meta, 2)))
                    return {};
                HostPublicMetadataDeclaration declaration{};
                for (Py_ssize_t j = 0; j < 5; ++j) {
                    auto* flag = PyTuple_GET_ITEM(PyTuple_GET_ITEM(meta, 0), j);
                    if (!PyBool_Check(flag))
                        return {};
                    declaration.instructions[j] = flag == Py_True;
                }
                declaration.effort_relation = PyTuple_GET_ITEM(meta, 1) == Py_True;
                auto* bindings = PyTuple_GET_ITEM(meta, 2);
                for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(bindings); ++j) {
                    auto* entry = PyTuple_GET_ITEM(bindings, j);
                    if (!catalog_py_detail::tuple(entry, 3))
                        return {};
                    auto shape = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(entry, 0));
                    auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(entry, 1));
                    auto model = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(entry, 2));
                    if (!shape || !endpoint || !model)
                        return {};
                    declaration.ordered_bindings.push_back(
                        {std::move(*shape), std::move(*endpoint), std::move(*model)});
                }
                if (PyTuple_GET_SIZE(meta) == 4) {
                    auto presentation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(meta, 3));
                    if (!presentation)
                        return {};
                    auto parsed = ::pal::native_v1::ir::parse_json(*presentation);
                    if (std::holds_alternative<::pal::native_v1::ir::Error>(parsed))
                        return {};
                    declaration.presentation.emplace(
                        std::get<::pal::native_v1::ir::Json>(std::move(parsed)));
                }
                facts.public_declaration.emplace(std::move(declaration));
            }
            result.endpoints.push_back(std::move(facts));
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueRouteQuery> {
    using Value = ::pal::native_v1::model::HostCatalogueRouteQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto* image = PyTuple_GET_ITEM(raw, 2);
        std::optional<std::string> preferred;
        if (auto* value = PyTuple_GET_ITEM(raw, 1); value != Py_None) {
            auto endpoint = catalog_py_detail::text(ctx, value);
            if (!endpoint || endpoint->empty())
                return {};
            preferred = std::move(*endpoint);
        }
        if (!generation || !PyBool_Check(image))
            return {};
        return Value{*generation, std::move(preferred), image == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueRouteReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCatalogueRouteReceipt value) {
        auto* endpoint = value.endpoint
                             ? converter<std::string>::to(ctx, std::move(*value.endpoint))
                             : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), endpoint));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueViewQuery> {
    using Value = ::pal::native_v1::model::HostCatalogueViewQuery;
    static optional<Value> from(context_t&, PyObject* raw) {
        auto generation = history_py_detail::integer(raw);
        if (!generation)
            return {};
        return Value{*generation};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueViewReceipt> {
    using Value = ::pal::native_v1::model::HostCatalogueViewReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto* rows = PyTuple_New(value.entries.size());
        if (!rows)
            return nullptr;
        for (std::size_t i = 0; i < value.entries.size(); ++i) {
            auto& row = value.entries[i];
            auto* item = Py_BuildValue(
                "(NNNN)", converter<std::string>::to(ctx, std::move(row.endpoint)),
                converter<std::string>::to(ctx, std::move(row.model)),
                converter<std::string>::to(ctx, std::move(row.shape)),
                row.public_summary ? converter<std::string>::to(ctx, std::move(*row.public_summary))
                                   : Py_NewRef(Py_None));
            if (!item) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyTuple_SET_ITEM(rows, i, item);
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iKNNN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.generation),
            value.selected ? converter<std::string>::to(ctx, std::move(*value.selected))
                           : Py_NewRef(Py_None),
            value.effective ? converter<std::string>::to(ctx, std::move(*value.effective))
                            : Py_NewRef(Py_None),
            rows));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueMetadataReceipt> {
    using Value = ::pal::native_v1::model::HostCatalogueMetadataReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKNN)", static_cast<int>(value.code),
            static_cast<unsigned long long>(value.generation),
            value.selected ? converter<std::string>::to(ctx, std::move(*value.selected))
                           : Py_NewRef(Py_None),
            value.snapshot ? converter<std::string>::to(ctx, std::move(*value.snapshot))
                           : Py_NewRef(Py_None)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueCacheReceipt> {
    using Value = ::pal::native_v1::model::HostCatalogueCacheReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iKN)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.generation),
                          converter<std::string>::to(ctx, std::move(value.snapshot))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueSettingsQuery> {
    using Value = ::pal::native_v1::model::HostCatalogueSettingsQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto* inventory = PyTuple_GET_ITEM(raw, 1);
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!generation || !PyBool_Check(inventory) || !timestamp)
            return {};
        return Value{*generation, inventory == Py_True, std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueSettingsReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::HostCatalogueSettingsReceipt value) {
        auto* levels = PyTuple_New(static_cast<Py_ssize_t>(value.rejected_allowed.size()));
        if (!levels)
            return nullptr;
        for (std::size_t i = 0; i < value.rejected_allowed.size(); ++i) {
            auto* level = converter<std::string>::to(ctx, std::move(value.rejected_allowed[i]));
            if (!level) {
                Py_DECREF(levels);
                return nullptr;
            }
            PyTuple_SET_ITEM(levels, static_cast<Py_ssize_t>(i), level);
        }
        auto* setting = converter<::pal::native_v1::model::settings::SelectionReceipt>::to(
            ctx, std::move(value.setting));
        if (!setting) {
            Py_DECREF(levels);
            return nullptr;
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNNN)", static_cast<int>(value.code), setting, levels,
            value.cache_snapshot ? converter<std::string>::to(ctx, std::move(*value.cache_snapshot))
                                 : Py_NewRef(Py_None)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueOutputQuery> {
    using Value = ::pal::native_v1::model::HostCatalogueOutputQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        std::optional<std::string> preferred;
        if (auto* value = PyTuple_GET_ITEM(raw, 1); value != Py_None) {
            auto parsed = catalog_py_detail::text(ctx, value);
            if (!parsed)
                return {};
            preferred = std::move(*parsed);
        }
        std::optional<std::uint64_t> requested;
        if (auto* value = PyTuple_GET_ITEM(raw, 2); value != Py_None) {
            auto parsed = history_py_detail::integer(value);
            if (!parsed)
                return {};
            requested = *parsed;
        }
        auto fallback = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        if (!generation || !fallback)
            return {};
        return Value{*generation, std::move(preferred), requested, *fallback};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueOutputReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::model::HostCatalogueOutputReceipt value) {
        auto* limit = value.endpoint_limit ? PyLong_FromUnsignedLongLong(*value.endpoint_limit)
                                           : Py_NewRef(Py_None);
        if (!limit)
            return nullptr;
        return history_py_detail::checked(
            Py_BuildValue("(iNK)", static_cast<int>(value.code), limit,
                          static_cast<unsigned long long>(value.budget)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueEffortRead> {
    using Value = ::pal::native_v1::model::HostCatalogueEffortRead;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        std::optional<std::string> preferred;
        if (auto* value = PyTuple_GET_ITEM(raw, 1); value != Py_None) {
            auto parsed = catalog_py_detail::text(ctx, value);
            if (!parsed)
                return {};
            preferred = std::move(*parsed);
        }
        auto* inventory = PyTuple_GET_ITEM(raw, 2);
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!generation || !PyBool_Check(inventory) || !timestamp)
            return {};
        return Value{*generation, std::move(preferred), inventory == Py_True,
                     std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueEffortReadReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::HostCatalogueEffortReadReceipt value) {
        using namespace ::pal::native_v1::model;
        auto strings = [&](std::vector<std::string> items) -> PyObject* {
            auto* tuple = PyTuple_New(static_cast<Py_ssize_t>(items.size()));
            if (!tuple)
                return nullptr;
            for (std::size_t i = 0; i < items.size(); ++i) {
                auto* item = converter<std::string>::to(ctx, std::move(items[i]));
                if (!item) {
                    Py_DECREF(tuple);
                    return nullptr;
                }
                PyTuple_SET_ITEM(tuple, static_cast<Py_ssize_t>(i), item);
            }
            return tuple;
        };
        auto optional_text = [&](std::optional<std::string> text) {
            return text ? converter<std::string>::to(ctx, std::move(*text)) : Py_NewRef(Py_None);
        };
        auto* rows = PyTuple_New(static_cast<Py_ssize_t>(value.entries.size()));
        if (!rows)
            return nullptr;
        for (std::size_t i = 0; i < value.entries.size(); ++i) {
            auto row = std::move(value.entries[i]);
            auto* entry = history_py_detail::checked(Py_BuildValue(
                "(NNNNO)", converter<std::string>::to(ctx, std::move(row.endpoint)),
                converter<std::string>::to(ctx, std::move(row.model)),
                strings(std::move(row.levels)), optional_text(std::move(row.effective)),
                row.updates ? Py_True : Py_False));
            if (!entry) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyTuple_SET_ITEM(rows, static_cast<Py_ssize_t>(i), entry);
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNN)", static_cast<int>(value.code),
            converter<settings::Reply>::to(ctx, std::move(value.storage)), rows,
            optional_text(std::move(value.rejected)), strings(std::move(value.allowed))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueEffortCommit> {
    using Value = ::pal::native_v1::model::HostCatalogueEffortCommit;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        std::optional<std::string> endpoint;
        if (auto* value = PyTuple_GET_ITEM(raw, 1); value != Py_None) {
            auto parsed = catalog_py_detail::text(ctx, value);
            if (!parsed || parsed->empty())
                return {};
            endpoint = std::move(*parsed);
        }
        auto level = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!generation || !level || !timestamp)
            return {};
        return Value{*generation, std::move(endpoint), std::move(*level), std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogueEffortReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCatalogueEffortReceipt value) {
        auto* endpoint = value.endpoint
                             ? converter<std::string>::to(ctx, std::move(*value.endpoint))
                             : Py_NewRef(Py_None);
        auto* levels = PyTuple_New(static_cast<Py_ssize_t>(value.levels.size()));
        if (!levels) {
            Py_XDECREF(endpoint);
            return nullptr;
        }
        for (std::size_t i = 0; i < value.levels.size(); ++i) {
            auto* level = converter<std::string>::to(ctx, std::move(value.levels[i]));
            if (!level) {
                Py_XDECREF(endpoint);
                Py_DECREF(levels);
                return nullptr;
            }
            PyTuple_SET_ITEM(levels, static_cast<Py_ssize_t>(i), level);
        }
        auto* setting = converter<::pal::native_v1::model::settings::SelectionReceipt>::to(
            ctx, std::move(value.setting));
        if (!endpoint || !setting) {
            Py_XDECREF(endpoint);
            Py_XDECREF(setting);
            Py_DECREF(levels);
            return nullptr;
        }
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.code), endpoint, levels, setting));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogReplayQuery> {
    using Value = ::pal::native_v1::model::HostCatalogReplayQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto* effort = PyTuple_GET_ITEM(raw, 3);
        if (!endpoint || !digest || !generation || (effort != Py_None && !PyBool_Check(effort)))
            return {};
        return Value{std::move(*endpoint), std::move(*digest), *generation,
                     effort == Py_None ? std::nullopt : std::optional<bool>(effort == Py_True)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogReplayReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCatalogReplayReceipt value) {
        using namespace ::pal::native_v1::model;
        auto* pin = value.pin ? converter<replay::PolicyPin>::to(ctx, std::move(*value.pin))
                              : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(value.code), pin));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::HostCatalogReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::HostCatalogReceipt value) {
        auto strings = [&](std::vector<std::string> items) {
            py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(items.size())),
                                        py_backend::ref_policy::owned);
            for (std::size_t i = 0; i < items.size(); ++i)
                PyTuple_SET_ITEM(rows.get(), i,
                                 history_py_detail::checked(
                                     converter<std::string>::to(ctx, std::move(items[i]))));
            return rows.release();
        };
        auto* failure =
            value.failure ? model_host_py_detail::failure(ctx, *value.failure) : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iKKKNNNOON)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.generation),
                          static_cast<unsigned long long>(value.before),
                          static_cast<unsigned long long>(value.count),
                          strings(std::move(value.added)), strings(std::move(value.removed)),
                          converter<std::string>::to(ctx, std::move(value.refused)),
                          value.keepalive_cleared ? Py_True : Py_False,
                          value.transports_retired ? Py_True : Py_False, failure));
    }
};
}
