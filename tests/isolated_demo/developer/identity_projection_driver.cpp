#include "projection.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Identity projection must compile without exceptions
#endif
using namespace pal::native_v1::identity;
int main() {
    ProjectionOwner owner;
    if (owner.ready() || owner.read().persona)
        return 1;
    Snapshot initial{
        Persona{"default", "Original", "中文", "kind", std::nullopt, {"truth", "verify"}},
        Preferences{"default",
                    "direct",
                    "Asia/Shanghai",
                    {{"z", "null", "None"}, {"a", "true", "True"}, {"empty", "\"\"", ""}}}};
    if (owner.publish(initial) != PublishCode::ok || !owner.ready())
        return 2;
    auto old = owner.prompt({"", true});
    if (old.system != "Name: Original\nCore policy:\n- truth\n- verify" ||
        old.developer !=
            "Language: 中文\nVibe: kind\nStyle: direct\nTimezone: Asia/Shanghai\nUser preferences:\n- a: True\n- z: None")
        return 3;
    auto next = initial;
    next.persona->name = "Pending";
    next.persona->language = "English";
    if (owner.publish(next) != PublishCode::ok)
        return 4;
    auto current = owner.prompt({old.system, false});
    if (current.system != old.system || !current.developer.starts_with("Language: English"))
        return 5;
    if (!owner.prompt({"", true}).system.starts_with("Name: Pending"))
        return 6;
    next.preferences->entries.push_back({"z", "1", "1"});
    if (owner.publish(std::move(next)) != PublishCode::duplicate_preference ||
        owner.read().persona->name != "Pending")
        return 7;
    if (owner.publish({}) != PublishCode::ok || owner.read().persona || owner.read().preferences ||
        !owner.ready())
        return 8;
    if (owner.prompt({old.system, false}).system != old.system ||
        !owner.prompt({"", true}).developer.empty())
        return 9;
    ProjectionOwner unsupported(2);
    if (unsupported.publish(initial) != PublishCode::unsupported_version || unsupported.ready())
        return 10;
}
