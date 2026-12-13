#pragma once
#include "../history/memory_recall.hpp"

namespace portal::pal_live {
class MemoryRecall {
    const bool valid_;

  public:
    explicit MemoryRecall(unsigned version) : valid_(version == 1) {}
    template <class Callback>
    ::pal::native_v1::memory::recall::Receipt recall(::pal::native_v1::memory::recall::Input input,
                                                     Callback& callback);
};
}
