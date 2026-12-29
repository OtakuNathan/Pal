#include "model/strategy/parent_book.hpp"
#include <type_traits>
namespace m = pal::native_v1::model;
namespace {
bool expired(m::ParentRejection value) noexcept {
    return value.status == 404;
}
bool never(m::ParentRejection) noexcept {
    return false;
}
static_assert(!std::is_polymorphic_v<m::ContinuationPolicy>);
static_assert(!std::is_copy_constructible_v<m::ContinuationOwner>);
static_assert(sizeof(m::ContinuationOwner) == sizeof(m::ContinuationPolicy*));
}
int main() {
    constexpr auto primary = m::ContinuationFactory::bind<m::ParentBook<expired>>();
    constexpr auto alternate = m::ContinuationFactory::bind<m::ParentBook<never>>();
    auto book = primary.create();
    auto other = alternate.create();
    if (!book || !other || !book->stale({404, "p", {}, {}}) || other->stale({404, "p", {}, {}}))
        return 1;
    std::string digest(64, 'a');
    m::ParentCoordinate point{"m", 4, digest};
    if (book->remember({"", digest, "p", point}) || !book->remember({"a", digest, "p", point}))
        return 2;
    if (!other->known("a").empty() || !book->known("b").empty())
        return 3;
    if (book->choose({"a", digest, 4, {point}}) ||
        book->choose({"a", std::string(64, 'b'), 5, {point}}))
        return 4;
    auto exact = book->choose({"a", digest, 5, {point}});
    if (!exact || exact->provider_id != "p")
        return 5;
    if (!book->remember({"a", digest, "new", point}) || book->known("a").size() != 1)
        return 6;
    book->retire("p");
    auto replaced = book->choose({"a", digest, 5, {point}});
    if (!replaced || replaced->provider_id != "new")
        return 7;
    book->retire("new");
    if (!book->known("a").empty())
        return 8;
    for (unsigned i = 0; i < 257; ++i)
        if (!book->remember({"a", digest, "p", {std::to_string(i), i + 1, digest}}))
            return 9;
    auto remaining = book->known("a");
    if (remaining.size() != 256 || remaining.front() != "1" || remaining.back() != "256")
        return 10;
    return 0;
}
