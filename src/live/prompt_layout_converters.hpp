#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::prompt::Manifest> {
    static optional<::pal::native_v1::prompt::Manifest> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::prompt;
        using namespace catalog_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::prompt::Manifest manifest;
        manifest.fragments.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* entry = PyTuple_GET_ITEM(value, i);
            if (!tuple(entry, 9))
                return {};
            std::array<std::string, 4> fields;
            for (unsigned j = 0; j < fields.size(); ++j) {
                auto field = text(ctx, PyTuple_GET_ITEM(entry, j));
                if (!field)
                    return {};
                fields[j] = std::move(*field);
            }
            auto* p = PyTuple_GET_ITEM(entry, 4);
            auto* rp = PyTuple_GET_ITEM(entry, 5);
            if (!PyLong_CheckExact(p) || !PyLong_CheckExact(rp))
                return {};
            int overflow = 0;
            auto priority = PyLong_AsLongLongAndOverflow(p, &overflow);
            if (overflow || PyErr_Occurred())
                return {};
            auto reminder = PyLong_AsLongLongAndOverflow(rp, &overflow);
            if (overflow || PyErr_Occurred())
                return {};
            std::array<bool, 3> flags{};
            for (unsigned j = 0; j < flags.size(); ++j) {
                auto* flag = PyTuple_GET_ITEM(entry, 6 + j);
                if (!PyBool_Check(flag))
                    return {};
                flags[j] = flag == Py_True;
            }
            manifest.fragments.push_back({std::move(fields[0]), std::move(fields[1]),
                                          std::move(fields[2]), std::move(fields[3]), priority,
                                          reminder, flags[0], flags[1], flags[2]});
        }
        return optional<::pal::native_v1::prompt::Manifest>(std::move(manifest));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::Plan> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::Plan const& plan) {
        py_backend::object_ref blocks(history_py_detail::checked(PyTuple_New(plan.blocks.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < plan.blocks.size(); ++i) {
            auto const& b = plan.blocks[i];
            PyTuple_SET_ITEM(
                blocks.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(KiNN)", static_cast<unsigned long long>(b.ordinal),
                    static_cast<int>(b.region),
                    history_py_detail::checked(converter<std::string>::to(ctx, b.id)),
                    history_py_detail::checked(converter<std::string>::to(ctx, b.title)))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iKN)", static_cast<int>(plan.code),
                          static_cast<unsigned long long>(plan.ordinal), blocks.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::SurfaceManifest> {
    static optional<::pal::native_v1::prompt::SurfaceManifest> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace ::pal::native_v1::prompt;
        using namespace catalog_py_detail;
        if (!tuple(value, 2) || !PyBool_Check(PyTuple_GET_ITEM(value, 0)))
            return {};
        auto* rows = PyTuple_GET_ITEM(value, 1);
        if (!PyTuple_CheckExact(rows))
            return {};
        ::pal::native_v1::prompt::SurfaceManifest manifest{PyTuple_GET_ITEM(value, 0) == Py_True,
                                                           {}};
        manifest.blocks.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!tuple(row, 6))
                return {};
            auto* region = PyTuple_GET_ITEM(row, 0);
            auto* state = PyTuple_GET_ITEM(row, 5);
            if (!PyLong_CheckExact(region) || !PyBool_Check(state))
                return {};
            auto r = PyLong_AsLong(region);
            if (PyErr_Occurred() || r < 1 || r > 4)
                return {};
            std::array<std::string, 4> fields;
            for (unsigned j = 0; j < fields.size(); ++j) {
                auto item = text(ctx, PyTuple_GET_ITEM(row, 1 + j));
                if (!item)
                    return {};
                fields[j] = std::move(*item);
            }
            manifest.blocks.push_back({static_cast<Region>(r), std::move(fields[0]),
                                       std::move(fields[1]), std::move(fields[2]),
                                       std::move(fields[3]), state == Py_True});
        }
        return optional<::pal::native_v1::prompt::SurfaceManifest>(std::move(manifest));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::SurfacePlan> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::SurfacePlan const& plan) {
        py_backend::object_ref entries(history_py_detail::checked(PyTuple_New(plan.entries.size())),
                                       py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < plan.entries.size(); ++i) {
            auto const& entry = plan.entries[i];
            PyTuple_SET_ITEM(
                entries.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(KiNN)", static_cast<unsigned long long>(entry.ordinal),
                    static_cast<int>(entry.kind),
                    history_py_detail::checked(converter<std::string>::to(ctx, entry.key)),
                    history_py_detail::checked(
                        converter<std::string>::to(ctx, entry.reminder_tag)))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iKN)", static_cast<int>(plan.code),
                          static_cast<unsigned long long>(plan.ordinal), entries.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::SurfaceCompileInput> {
    static optional<::pal::native_v1::prompt::SurfaceCompileInput> from(context_t& ctx,
                                                                        PyObject* value) {
        using namespace ::pal::native_v1::prompt;
        using namespace catalog_py_detail;
        if (!tuple(value, 3) || !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        auto layout =
            converter<::pal::native_v1::prompt::Manifest>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto* rows = PyTuple_GET_ITEM(value, 1);
        if (!layout || !PyTuple_CheckExact(rows))
            return {};
        ::pal::native_v1::prompt::SurfaceCompileInput result{
            std::move(*layout), {}, PyTuple_GET_ITEM(value, 2) == Py_True};
        result.facts.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!tuple(row, 4))
                return {};
            auto provider = text(ctx, PyTuple_GET_ITEM(row, 0)),
                 tag = text(ctx, PyTuple_GET_ITEM(row, 1));
            auto* authored = PyTuple_GET_ITEM(row, 2);
            auto* state = PyTuple_GET_ITEM(row, 3);
            if (!provider || !tag || !PyBool_Check(authored) || !PyBool_Check(state))
                return {};
            result.facts.push_back(
                {std::move(*provider), std::move(*tag), authored == Py_True, state == Py_True});
        }
        return optional<::pal::native_v1::prompt::SurfaceCompileInput>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::CompiledSurface> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::CompiledSurface const& result) {
        return history_py_detail::checked(Py_BuildValue(
            "(NN)",
            history_py_detail::checked(
                converter<::pal::native_v1::prompt::Plan>::to(ctx, result.layout)),
            history_py_detail::checked(
                converter<::pal::native_v1::prompt::SurfacePlan>::to(ctx, result.surface))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::RenderBlocks> {
    static optional<::pal::native_v1::prompt::RenderBlocks> from(context_t& ctx, PyObject* value) {
        using namespace catalog_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::prompt::RenderBlocks result;
        result.values.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!tuple(row, 3))
                return {};
            auto id = text(ctx, PyTuple_GET_ITEM(row, 0)),
                 tag = text(ctx, PyTuple_GET_ITEM(row, 1)),
                 body = text(ctx, PyTuple_GET_ITEM(row, 2));
            if (!id || !tag || !body)
                return {};
            result.values.push_back({std::move(*id), std::move(*tag), std::move(*body)});
        }
        return optional<::pal::native_v1::prompt::RenderBlocks>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::RenderGroups> {
    static optional<::pal::native_v1::prompt::RenderGroups> from(context_t& ctx, PyObject* value) {
        using namespace catalog_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::prompt::RenderGroups result;
        result.values.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!tuple(row, 2))
                return {};
            auto tag = text(ctx, PyTuple_GET_ITEM(row, 0)),
                 body = text(ctx, PyTuple_GET_ITEM(row, 1));
            if (!tag || !body)
                return {};
            result.values.push_back({std::move(*tag), std::move(*body)});
        }
        return optional<::pal::native_v1::prompt::RenderGroups>(std::move(result));
    }
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::RenderGroups const& groups) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(groups.values.size())),
                                   py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < groups.values.size(); ++i) {
            auto const& v = groups.values[i];
            PyTuple_SET_ITEM(
                out.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NN)", history_py_detail::checked(converter<std::string>::to(ctx, v.tag)),
                    history_py_detail::checked(converter<std::string>::to(ctx, v.body)))));
        }
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::L1SurfaceCompileInput> {
    static optional<::pal::native_v1::prompt::L1SurfaceCompileInput> from(context_t& ctx,
                                                                          PyObject* raw) {
        using namespace ::pal::native_v1::prompt;
        if (!catalog_py_detail::tuple(raw, 3) || !PyBool_Check(PyTuple_GET_ITEM(raw, 2)))
            return {};
        auto input = converter<SurfaceCompileInput>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto bodies = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!input || !bodies)
            return {};
        return L1SurfaceCompileInput{std::move(*input), std::move(*bodies),
                                     PyTuple_GET_ITEM(raw, 2) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::CompiledL1Surface> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::CompiledL1Surface const& value) {
        using namespace ::pal::native_v1::prompt;
        py_backend::object_ref sections(history_py_detail::checked(PyTuple_New(4)),
                                        py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.sections.size(); ++i)
            PyTuple_SET_ITEM(
                sections.get(), i,
                history_py_detail::checked(catalog_py_detail::strings_to(ctx, value.sections[i])));
        py_backend::object_ref states(
            history_py_detail::checked(PyTuple_New(value.history_states.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.history_states.size(); ++i) {
            auto const& row = value.history_states[i];
            PyTuple_SET_ITEM(states.get(), i,
                             history_py_detail::checked(
                                 Py_BuildValue("(KN)", static_cast<unsigned long long>(row.ordinal),
                                               converter<std::string>::to(ctx, row.id))));
        }
        py_backend::object_ref instructions(history_py_detail::checked(PyTuple_New(2)),
                                            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.instructions.size(); ++i)
            PyTuple_SET_ITEM(instructions.get(), i,
                             history_py_detail::checked(
                                 converter<RenderGroups>::to(ctx, value.instructions[i])));
        return history_py_detail::checked(
            Py_BuildValue("(NNNNN)", converter<Plan>::to(ctx, value.base.layout),
                          converter<SurfacePlan>::to(ctx, value.base.surface), sections.release(),
                          states.release(), instructions.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::Rendered> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::Rendered const& result) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKN)", static_cast<int>(result.code), static_cast<unsigned long long>(result.ordinal),
            history_py_detail::checked(converter<std::string>::to(ctx, result.text))));
    }
};

template <> struct py_backend::converter<::pal::native_v1::prompt::ContextText> {
    static optional<::pal::native_v1::prompt::ContextText> from(context_t& ctx, PyObject* value) {
        using namespace catalog_py_detail;
        if (!tuple(value, 7))
            return {};
        std::array<std::string, 4> fields;
        for (unsigned i = 0; i < fields.size(); ++i) {
            auto field = text(ctx, PyTuple_GET_ITEM(value, i));
            if (!field)
                return {};
            fields[i] = std::move(*field);
        }
        std::array<bool, 3> flags{};
        for (unsigned i = 0; i < flags.size(); ++i) {
            auto* field = PyTuple_GET_ITEM(value, i + fields.size());
            if (!PyBool_Check(field))
                return {};
            flags[i] = field == Py_True;
        }
        return optional<::pal::native_v1::prompt::ContextText>(
            {std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]),
             flags[0], flags[1], flags[2]});
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::ContextTextResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::ContextTextResult value) {
        return catalog_py_detail::strings_to(ctx, value.parts);
    }
};

template <> struct py_backend::converter<::pal::native_v1::prompt::UserTextInput> {
    static optional<::pal::native_v1::prompt::UserTextInput> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::prompt;
        using namespace catalog_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        UserTextInput input;
        input.rows.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!tuple(row, 2))
                return {};
            auto* user = PyTuple_GET_ITEM(row, 0);
            auto* body = PyTuple_GET_ITEM(row, 1);
            if (!PyBool_Check(user))
                return {};
            if (PyUnicode_CheckExact(body)) {
                auto string = text(ctx, body);
                if (!string)
                    return {};
                input.rows.push_back({user == Py_True, std::move(*string)});
            } else if (PyTuple_CheckExact(body)) {
                UserTextParts parts;
                parts.reserve(PyTuple_GET_SIZE(body));
                for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(body); ++j) {
                    auto* part = PyTuple_GET_ITEM(body, j);
                    if (PyLong_CheckExact(part)) {
                        auto n = PyLong_AsSize_t(part);
                        if (PyErr_Occurred())
                            return {};
                        parts.emplace_back(n);
                    } else {
                        auto string = text(ctx, part);
                        if (!string)
                            return {};
                        parts.emplace_back(std::move(*string));
                    }
                }
                input.rows.push_back({user == Py_True, std::move(parts)});
            } else
                return {};
        }
        return optional<UserTextInput>(std::move(input));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::UserTextResult> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::UserTextResult result) {
        using namespace ::pal::native_v1::prompt;
        using history_py_detail::checked;
        py_backend::object_ref out(checked(PyTuple_New(result.groups.size())),
                                   py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < result.groups.size(); ++i) {
            auto& group = result.groups[i];
            PyObject* content;
            if (!group.merged)
                content = Py_NewRef(Py_None);
            else if (auto* text = std::get_if<std::string>(&*group.merged))
                content = checked(converter<std::string>::to(ctx, std::move(*text)));
            else {
                auto parts = std::get<UserTextParts>(std::move(*group.merged));
                py_backend::object_ref values(checked(PyTuple_New(parts.size())),
                                              py_backend::ref_policy::owned);
                for (std::size_t j = 0; j < parts.size(); ++j) {
                    auto* ordinal = std::get_if<std::size_t>(&parts[j]);
                    PyTuple_SET_ITEM(values.get(), j,
                                     ordinal
                                         ? checked(PyLong_FromSize_t(*ordinal))
                                         : checked(converter<std::string>::to(
                                               ctx, std::get<std::string>(std::move(parts[j])))));
                }
                content = values.release();
            }
            PyTuple_SET_ITEM(out.get(), i,
                             checked(Py_BuildValue(
                                 "(KN)", static_cast<unsigned long long>(group.count), content)));
        }
        return out.release();
    }
};

}
