#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace pal::native_v1::model::shapes::wire_dfa {
template <std::size_t N> struct Literal {
    char bytes[N];
    constexpr std::string_view view() const noexcept {
        return {bytes, N - 1};
    }
};
template <Literal Text, auto Value> struct Name {
    static constexpr auto text = Text.view();
    static constexpr auto value = Value;
};
// Compile a DFA for the finite language with an alphabet induced by the
// declared names. The table stores only reachable states. Byte zero in the
// alphabet denotes a rejected character; transition zero is a dead edge.
template <class Tag, class... Names> class NameDfa {
    static constexpr std::size_t capacity = 1 + (Names::text.size() + ...);
    using Index = std::uint16_t;
    static_assert(capacity < std::numeric_limits<Index>::max());
    static_assert(
        []() consteval {
            constexpr auto names = std::array{Names::text...};
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (names[i].empty())
                    return false;
                for (std::size_t j = 0; j < i; ++j)
                    if (names[i] == names[j])
                        return false;
            }
            return true;
        }(),
        "DFA language requires unique nonempty names");

    struct Alphabet {
        std::array<std::uint8_t, 256> classes{};
        std::size_t width = 1;
        consteval void add(std::string_view name) {
            for (auto byte : name) {
                auto* c = &classes[static_cast<unsigned char>(byte)];
                if (!*c)
                    *c = static_cast<std::uint8_t>(width++);
            }
        }
    };
    static constexpr Alphabet alphabet = []() consteval {
        Alphabet result;
        (result.add(Names::text), ...);
        return result;
    }();
    static_assert(alphabet.width <= 255);
    using Row = std::array<Index, alphabet.width>;
    template <std::size_t Size> struct Table {
        std::array<Row, Size> next{};
        std::array<std::optional<Tag>, Size> accept{};
        Index count = 1;
        consteval void add(std::string_view name, Tag tag) {
            Index state = 0;
            for (auto byte : name) {
                auto* target = &next[state][alphabet.classes[static_cast<unsigned char>(byte)]];
                if (!*target)
                    *target = count++;
                state = *target;
            }
            accept[state].emplace(tag);
        }
    };
    static constexpr auto expanded = []() consteval {
        Table<capacity> result;
        (result.add(Names::text, Names::value), ...);
        return result;
    }();
    static constexpr auto table = []() consteval {
        Table<expanded.count> result;
        for (std::size_t i = 0; i < expanded.count; ++i) {
            for (std::size_t j = 0; j < alphabet.width; ++j)
                result.next[i][j] = expanded.next[i][j];
            if (expanded.accept[i])
                result.accept[i].emplace(*expanded.accept[i]);
        }
        result.count = expanded.count;
        return result;
    }();

  public:
    static constexpr std::optional<Tag> match(std::string_view name) noexcept {
        Index state = 0;
        for (auto byte : name) {
            state = table.next[state][alphabet.classes[static_cast<unsigned char>(byte)]];
            if (!state)
                return {};
        }
        return table.accept[state];
    }
};

}
