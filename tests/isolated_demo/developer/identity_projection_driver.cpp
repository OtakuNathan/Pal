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
        Persona{"default",
                "Original",
                "中文",
                "kind",
                std::nullopt,
                {"truth", "Never fabricate facts, memory, or runtime state.",
                 "If completion is uncertain, treat it as unconfirmed.",
                 "Verify before claiming success or repeating an action.", "verify"}},
        Preferences{"default",
                    "direct",
                    "Asia/Shanghai",
                    {{"z", "null", "None"}, {"a", "true", "True"}, {"empty", "\"\"", ""}}}};
    if (owner.publish(initial) != PublishCode::ok || !owner.ready())
        return 2;
    auto old = owner.prompt({"", true});
    if (old.system !=
            "You are Original, a persistent personal AI assistant.\n\n- truth\n- verify" ||
        old.developer !=
            "Language: 中文\nPersonality: kind\nCommunication style: direct\nTimezone: Asia/Shanghai\n\nUser preferences:\n- a: True\n- z: None")
        return 3;
    auto next = initial;
    next.persona->name.assign("Pending");
    next.persona->language.assign("English");
    if (owner.publish(next) != PublishCode::ok)
        return 4;
    auto current = owner.prompt({old.system, false});
    if (current.system != old.system || !current.developer.starts_with("Language: English"))
        return 5;
    if (!owner.prompt({"", true}).system.starts_with("You are Pending"))
        return 6;
    next.preferences->entries.push_back({"z", "1", "1"});
    if (owner.publish(pal::native_v1::transfer::move(next)) != PublishCode::duplicate_preference ||
        owner.read().persona->name != "Pending")
        return 7;
    if (owner.publish({}) != PublishCode::ok || owner.read().persona || owner.read().preferences ||
        !owner.ready())
        return 8;
    if (owner.prompt({old.system, false}).system != old.system ||
        !owner.prompt({"", true}).developer.empty())
        return 9;
    PromptSelection pinned{std::string(8192, 'p'), false};
    auto selected = owner.prompt(pal::native_v1::transfer::move(pinned));
    if (selected.system != std::string(8192, 'p') || !selected.developer.empty())
        return 11;
    ProjectionOwner unsupported(2);
    if (unsupported.publish(initial) != PublishCode::unsupported_version || unsupported.ready())
        return 10;
}
