#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
namespace portal::image {
namespace mutation = pal_live::mutation;
namespace text = pal_live::exec::file_text;
namespace commit = pal_live::exec::file_commit;
template <>
struct Codec<text::Edit> : Record<text::Edit, commit::Bytes, commit::Bytes, bool, bool> {};
template <>
struct Codec<pal_live::Change>
    : Record<pal_live::Change, std::string, std::string, commit::Bytes, files::Turn,
             pal_live::Visible, bool, commit::Bytes, std::vector<text::Edit>, bool> {};
template <class T> struct Codec<text::List<T>> {
    static Object to(text::List<T> values) noexcept {
        const auto count = values.size;
        return sequence(count, [rows = ::pal::native_v1::transfer::move(values)](std::size_t i) {
            return Codec<T>::to(rows.items()[i]);
        });
    }
};
template <> struct Codec<text::Result> {
    static Object to(text::Result value) noexcept {
        auto failures = sequence(
            value.failures.size, [items = std::exchange(value.failures.data, {})](std::size_t i) {
                auto item = std::exchange(items[i], {});
                return receipt(static_cast<unsigned>(item.error), item.match_count,
                               std::exchange(item.required, {}), std::exchange(item.current, {}),
                               std::exchange(item.conflicts, {}));
            });
        if (!failures)
            return {};
        return receipt(static_cast<unsigned>(value.stage), value.error,
                       std::exchange(value.content, {}), std::exchange(value.patch, {}),
                       std::string(value.before_digest.data(), 64),
                       std::string(value.after_digest.data(), 64), value.total, value.match_count,
                       std::exchange(value.applied, {}), ::pal::native_v1::transfer::move(failures),
                       std::exchange(value.standalone, {}), std::exchange(value.inherited, {}),
                       static_cast<unsigned>(value.cancellation));
    }
};
template <> struct Codec<commit::Result> {
    static Object to(commit::Result effect) noexcept {
        return receipt(static_cast<unsigned>(effect.stage), effect.uv_error, effect.system_error,
                       effect.applied, effect.directory_synced,
                       static_cast<unsigned>(effect.cancellation), effect.work_started,
                       effect.uv_error ? std::string(uv_err_name(effect.uv_error)) : std::string{});
    }
};
template <> struct Codec<mutation::Result> {
    static Object to(mutation::Result value) noexcept {
        return Codec{::pal::native_v1::transfer::move(value)}.encode();
    }
    mutation::Result value;
    Object encode() noexcept {
        if (!value.context)
            return receipt(static_cast<unsigned>(mutation::Failure::cancelled), 0u, false,
                           commit::Result{commit::Stage::cancelled, UV_ECANCELED, 0, false, false,
                                          value.cancellation},
                           text::Result{}, files::Ranges{}, std::vector<std::string>{}, 0u, 0);
        auto* ctx = value.context.get();
        return receipt(
            static_cast<unsigned>(ctx->failure), static_cast<unsigned>(ctx->owner_code),
            ctx->created, ctx->effect, std::exchange(ctx->plan, {}), ctx->take_coverage(),
            ctx->grant ? std::exchange(ctx->grant->result_ids, {}) : std::vector<std::string>{},
            static_cast<unsigned>(ctx->observation.stage), ctx->observation.error);
    }
};
template <> struct Codec<mutation::Claimed> {
    static Object to(mutation::Claimed value) noexcept {
        return receipt(value.accepted, std::exchange(value.refusal, {}));
    }
};
template <> struct Codec<mutation::Prepared> {
    static Object to(mutation::Prepared value) noexcept {
        return receipt(value.intent, value.expected, std::exchange(value.before, {}),
                       std::exchange(value.plan, {}), std::exchange(value.covered, {}),
                       std::exchange(value.parents, {}), std::exchange(value.refusal, {}));
    }
};
template <> struct Codec<pal_live::MutationPoll> {
    static Object to(pal_live::MutationPoll poll) noexcept {
        if (!poll.result && !poll.prepared)
            return none();
        if (poll.prepared)
            return receipt(0u, std::optional<mutation::Result>{}, std::exchange(poll.prepared, {}));
        auto* result = &*poll.result;
        std::optional<mutation::Result> change;
        if (result->code == files::Code::ok)
            change.emplace(std::exchange(result->value, {}));
        return receipt(static_cast<unsigned>(result->code),
                       ::pal::native_v1::transfer::move(change),
                       ::pal::native_v1::transfer::move(poll).prepared);
    }
};
}
