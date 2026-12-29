#pragma once
namespace portal {
namespace logical_py_detail {
namespace file_execution = ::pal::native_v1::execution::file_execution;
template <> struct Reader<file_execution::Ticket> {
    static std::optional<file_execution::Ticket> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_execution::Ticket, std::uint64_t, std::uint64_t>(ctx, value);
    }
};
template <> struct Reader<file_execution::Request> {
    static std::optional<file_execution::Request> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_execution::Request, std::uint64_t, file_registry::Begin,
                         std::optional<file_read::Request>, std::optional<file_mutation::Request>,
                         std::optional<file_registry::Sync>, bool, std::uint64_t>(ctx, value);
    }
};
template <> struct Reader<file_execution::Feedback> {
    static std::optional<file_execution::Feedback> from(ContextT& ctx, PyObject* value) {
        return aggregate<file_execution::Feedback, file_execution::Ticket, std::uint64_t,
                         std::optional<Delivery>, std::uint64_t, bool>(ctx, value);
    }
};
template <> struct Writer<file_execution::Ticket> {
    static PyObject* to(ContextT& ctx, file_execution::Ticket value) {
        return pack(ctx, value.slot, value.incarnation);
    }
};
template <> struct Writer<file_execution::Submission> {
    static PyObject* to(ContextT& ctx, file_execution::Submission value) {
        return pack(ctx, static_cast<std::uint64_t>(value.code), value.task);
    }
};
template <> struct Writer<file_execution::Output> {
    static PyObject* to(ContextT& ctx, file_execution::Output const& value) {
        return std::visit(
            [&](auto const& payload) {
                if constexpr (std::is_same_v<std::decay_t<decltype(payload)>, std::monostate>)
                    return pack(ctx, static_cast<std::uint64_t>(value.code), value.policy,
                                static_cast<std::uint64_t>(value.value.index()),
                                std::optional<bool>{});
                else
                    return pack(ctx, static_cast<std::uint64_t>(value.code), value.policy,
                                static_cast<std::uint64_t>(value.value.index()), payload);
            },
            value.value);
    }
};
}
#define PAL_FILE_ASYNC_READER(T)                                                                   \
    template <> struct py_backend::converter<::pal::native_v1::execution::file_execution::T> {     \
        static optional<::pal::native_v1::execution::file_execution::T> from(context_t& ctx,       \
                                                                             PyObject* value) {    \
            auto result = logical_py_detail::read<::pal::native_v1::execution::file_execution::T>( \
                ctx, value);                                                                       \
            if (!result)                                                                           \
                return {};                                                                         \
            return optional<::pal::native_v1::execution::file_execution::T>(std::move(*result));   \
        }                                                                                          \
    };
PAL_FILE_ASYNC_READER(Ticket)
PAL_FILE_ASYNC_READER(Request)
PAL_FILE_ASYNC_READER(Feedback)
#undef PAL_FILE_ASYNC_READER
template <> struct py_backend::converter<::pal::native_v1::execution::file_execution::Submission> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::execution::file_execution::Submission value) {
        return logical_py_detail::write(ctx, value);
    }
};
}
