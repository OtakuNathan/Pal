#pragma once
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace pal::native_v1::persistence::reply_stream {
struct Delta {
    std::string turn, text, timestamp;
};
struct Completion {
    std::string turn, text, timestamp;
};
struct Reply {
    std::string text, timestamp;
};
struct Pending {
    std::vector<std::string> turns;
};

// The resident serially supplies already delivered visible text. No model,
// execution or transport decision is made here. Values do not escape the
// accumulator except as detached completed replies.
class Owner {
    struct Entry {
        std::string turn;
        Reply reply;
    };
    // Preserve insertion order for the existing archive-before-reset contract.
    // A resident normally has one pending visible stream.
    std::vector<Entry> entries_;

  public:
    explicit Owner(unsigned stream_hint = 1) {
        entries_.reserve(std::min(stream_hint, 8u));
    }
    void append(Delta value) {
        if (value.text.empty())
            return;
        auto found = std::find_if(entries_.begin(), entries_.end(),
                                  [&](Entry const& entry) { return entry.turn == value.turn; });
        if (found == entries_.end()) {
            entries_.push_back(
                {std::move(value.turn), {std::move(value.text), std::move(value.timestamp)}});
        } else {
            found->reply.text.append(value.text);
        }
    }
    [[nodiscard]] Reply take(Completion value) {
        auto found = std::find_if(entries_.begin(), entries_.end(),
                                  [&](Entry const& entry) { return entry.turn == value.turn; });
        if (found == entries_.end())
            return {std::move(value.text), std::move(value.timestamp)};
        auto result = std::move(found->reply);
        entries_.erase(found);
        // The final delivered text, when present, is authoritative rather
        // than an extra delta. Preserve the timestamp of the first fragment.
        if (!value.text.empty())
            result.text = std::move(value.text);
        return result;
    }
    [[nodiscard]] Pending pending() const {
        Pending output;
        output.turns.reserve(entries_.size());
        for (auto const& entry : entries_)
            output.turns.push_back(entry.turn);
        return output;
    }
    void clear() noexcept {
        entries_.clear();
    }
};
}
