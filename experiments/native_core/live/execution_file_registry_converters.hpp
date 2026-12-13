#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_registry = ::pal::native_v1::execution::file_registry;
template <> struct Reader<file_registry::Cancel> {
    static std::optional<file_registry::Cancel> from(ContextT& c, PyObject* v) {
        return aggregate<file_registry::Cancel, std::string, std::string>(c, v);
    }
};
template <> struct Reader<file_registry::Configure> {
    static std::optional<file_registry::Configure> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_registry::Configure, std::uint64_t>(ctx, value);
    }
};
template <> struct Reader<file_registry::Live> {
    static std::optional<file_registry::Live> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_registry::Live, std::string, std::string, std::string, Delivery>(
            ctx, value);
    }
};
template <> struct Reader<file_registry::Sync> {
    static std::optional<file_registry::Sync> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_registry::Sync, std::string, std::uint64_t, std::string,
                         std::vector<file_registry::Live>, std::vector<std::string>, bool,
                         file_registry::Visibility>(ctx, value);
    }
};
template <> struct Reader<file_registry::Begin> {
    static std::optional<file_registry::Begin> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_registry::Begin, std::string, std::uint64_t, std::string, std::string,
                         bool>(ctx, value);
    }
};
template <> struct Reader<file_registry::Finish> {
    static std::optional<file_registry::Finish> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_registry::Finish, std::string, std::uint64_t,
                         std::optional<Delivery>>(ctx, value);
    }
};
template <> struct Writer<file_registry::Error> {
    static PyObject* to(ContextT& ctx, file_registry::Error value) {
        return write(ctx, static_cast<std::uint64_t>(value));
    }
};
template <> struct Writer<file_registry::Visibility::value_type> {
    static PyObject* to(ContextT& ctx, file_registry::Visibility::value_type const& value) {
        return write(ctx, std::vector<std::string>(value.begin(), value.end()));
    }
};
template <> struct Writer<file_registry::Effect> {
    static PyObject* to(ContextT& ctx, file_registry::Effect const& value) {
        // Commit's writer is declared later in the shared Portal codec includes.
        auto const& e = value.physical;
        return pack(ctx, static_cast<std::uint64_t>(e.stage), static_cast<std::int64_t>(e.uv_error),
                    static_cast<std::int64_t>(e.system_error), e.applied, e.directory_synced,
                    static_cast<std::uint64_t>(e.cancellation), e.work_started, value.failure,
                    static_cast<std::uint64_t>(value.owner_code),
                    std::string(value.digest.data(), 64), value.total);
    }
};
template <> struct Writer<file_registry::Admission> {
    static PyObject* to(ContextT& ctx, file_registry::Admission const& value) {
        return pack(ctx, value.error, value.ticket, value.store, value.visible);
    }
};
}
#define PAL_FILE_REGISTRY_READER(T)                                                                \
    template <> struct py_backend::converter<::pal::native_v1::execution::file_registry::T> {      \
        static optional<::pal::native_v1::execution::file_registry::T> from(context_t& ctx,        \
                                                                            PyObject* value) {     \
            auto result = logical_py_detail::read<::pal::native_v1::execution::file_registry::T>(  \
                ctx, value);                                                                       \
            if (!result)                                                                           \
                return {};                                                                         \
            return optional<::pal::native_v1::execution::file_registry::T>(std::move(*result));    \
        }                                                                                          \
    };
PAL_FILE_REGISTRY_READER(Sync)
PAL_FILE_REGISTRY_READER(Configure)
PAL_FILE_REGISTRY_READER(Cancel)
PAL_FILE_REGISTRY_READER(Begin)
PAL_FILE_REGISTRY_READER(Finish)
#undef PAL_FILE_REGISTRY_READER
}
