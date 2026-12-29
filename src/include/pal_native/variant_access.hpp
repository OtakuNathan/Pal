#pragma once
#include "transfer.hpp"
#include <variant>
#include <type_traits>

namespace pal::native_v1::transfer {
// Inspect one case synchronously, with the variant pinned by its caller.
// Like std::visit, this requires an engaged variant. Never materialize
// the contents just to dispatch a read.
template <std::size_t I = 0, class V, class Visit> auto inspect(V const* value, Visit visit) {
    if constexpr (I + 1 == std::variant_size_v<V>) {
        return visit(&std::get<I>(*value));
    } else {
        if (auto const* item = std::get_if<I>(value))
            return visit(item);
        return inspect<I + 1>(value, transfer::move(visit));
    }
}

// Replace a tagged value with a prepared alternative. This requires
// distinct member types, and never exposes a moved-from active case.
template <class... Cases>
void install(std::variant<Cases...>* target, std::variant<Cases...> next) {
    std::visit(
        [target](auto item) { target->template emplace<decltype(item)>(transfer::move(item)); },
        transfer::move(next));
}
}
