#include "pal_native/reply_stream.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Reply stream driver must compile without exceptions
#endif
using namespace pal::native_v1::persistence::reply_stream;
int main() {
    Owner owner;
    owner.append({"b", "中", "first"});
    owner.append({"a", "x", "second"});
    owner.append({"b", "文", "later"});
    owner.append({"none", "", "ignored"});
    if (owner.pending().turns != std::vector<std::string>{"b", "a"})
        return 1;
    auto partial = owner.take({"b", "", ""});
    if (partial.text != "中文" || partial.timestamp != "first")
        return 2;
    auto done = owner.take({"a", "final", "last"});
    if (done.text != "final" || done.timestamp != "second")
        return 3;
    done = owner.take({"c", "terminal", "now"});
    if (done.text != "terminal" || done.timestamp != "now")
        return 4;
    if (!owner.take({"a", "", ""}).text.empty() || !owner.pending().turns.empty())
        return 5;
    for (int i = 0; i < 100000; ++i)
        owner.append({"large", "a", "start"});
    auto large = owner.take({"large", "", "end"});
    if (large.text.size() != 100000 || large.timestamp != "start")
        return 6;
    owner.append({"a", "again", "new"});
    owner.clear();
    if (!owner.pending().turns.empty() || !owner.take({"a", "", ""}).text.empty())
        return 7;
}
