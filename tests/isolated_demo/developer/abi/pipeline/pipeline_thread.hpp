#pragma once
#include <pthread.h>
namespace pipeline_test {
// pthread erases the pointer only for the duration of the worker. The
// nonmovable fixture owns both queues and joins before destroying either.
template <class Consumer> [[nodiscard]] int start(pthread_t* worker, Consumer* owner) noexcept {
    return pthread_create(
        worker, nullptr,
        [](void* context) noexcept -> void* {
            static_cast<Consumer*>(context)->consume();
            return nullptr;
        },
        owner);
}
}
