#pragma once
#include <memory>
namespace pal::native_v1::read_range {
// The predicate inspects one stable element synchronously. No element is copied.
template <class It, class End, class Test> It first(It it, End end, Test test) {
    for (; it != end; ++it)
        if (test(std::addressof(*it)))
            break;
    return it;
}
template <class It, class End, class Test> bool any(It it, End end, Test test) {
    return first(it, end, test) != end;
}
template <class It, class End, class Test> bool all(It it, End end, Test test) {
    for (; it != end; ++it)
        if (!test(std::addressof(*it)))
            return false;
    return true;
}
}
