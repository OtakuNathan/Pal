#pragma once
#include "file_execution_service.hpp"
namespace pal::native_v1::execution::file_execution {
// Each callback borrows all authority only for this synchronous owner turn.
// The route is an FF/uv ABI handle pinned by its admission gates. No native
// authority, Python object, or stack loan crosses the file-work suspension.
template <class Root> struct Bindings {
    static void retain(file_registry::Registry& registry, file_mutation::Context const& value,
                       bool confirmed = false) noexcept {
        if (!confirmed && !value.effect.work_started)
            return;
        (void)registry.retain_effect(value.request.store,
                                     {value.effect, static_cast<std::uint64_t>(value.failure),
                                      value.owner_code, value.plan.after_digest, value.plan.total});
    }
    static Services make(Host life, uv_loop_t* loop, flux_foundry::uv_executor* executor,
                         logical::Code (*status)(void*) noexcept, bool (*pin)(void*) noexcept,
                         bool (*pin_reply)(void*) noexcept,
                         void (*release_reply)(void*) noexcept) noexcept {
        return {life,
                loop,
                executor,
                status,
                pin,
                pin_reply,
                release_reply,
                [](void* route, Dispatcher& dispatcher) noexcept {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto& registry, auto&) {
                            return dispatcher.next(registry, stores);
                        });
                },
                [](void* route, Dispatcher& dispatcher, Ticket task) noexcept {
                    static_cast<Root*>(route)->with_file_authority(
                        [&](auto&, auto& registry, auto& helpers) {
                            dispatcher.progress(task, registry, helpers);
                        });
                },
                [](void* route, Dispatcher& dispatcher, Ticket task) noexcept {
                    static_cast<Root*>(route)->with_file_authority([&](auto& stores, auto& registry,
                                                                       auto& helpers) {
                        auto claim = [&](std::uint64_t intent, file_cancellation::Control control) {
                            auto result =
                                helpers.claim(intent, &control, [&](file_mutation::Context* value) {
                                    return stores.template inspect<logical::Status>(
                                        value->request.store, [&](logical::Store const& store) {
                                            return file_mutation::admit(&store, value);
                                        });
                                });
                            if (result.code == logical::Code::ok && result.value.accepted)
                                helpers.inspect(intent, [&](file_mutation::Context const& value) {
                                    retain(registry, value);
                                    dispatcher.retain(task, value);
                                });
                            return result;
                        };
                        auto finish = [&](file_mutation::HelperCompletion receipt,
                                          file_cancellation::Control control) {
                            auto result = helpers.finish(receipt, &control);
                            if (result.code == logical::Code::ok) {
                                file_mutation::finalize(
                                    &result.value, [&](file_mutation::Context* value) {
                                        return stores.template apply<logical::Status>(
                                            value->request.store, [&](logical::Store& store) {
                                                return file_mutation::publish(&store, value);
                                            });
                                    });
                                if (result.value.context) {
                                    retain(registry, *result.value.context, true);
                                    dispatcher.retain(task, *result.value.context);
                                }
                            }
                            return result;
                        };
                        dispatcher.feedback(task, registry, claim, finish);
                    });
                },
                [](void* route, Dispatcher& dispatcher) noexcept {
                    static_cast<Root*>(route)->with_file_authority(
                        [&](auto&, auto& registry, auto& helpers) {
                            dispatcher.stop(registry, helpers);
                        });
                },
                [](void* route, file_read::Request const& request) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto&, auto&) {
                            return stores
                                .template inspect<logical::Status>(
                                    request.store,
                                    [&](logical::Store const& store) {
                                        auto code = file_read::preflight(&store, &request);
                                        return logical::Status{code, code == logical::Code::ok};
                                    })
                                .code;
                        });
                },
                [](void* route, file_read::Source const& source) {
                    return static_cast<Root*>(route)->with_file_authority([&](auto& stores, auto&,
                                                                              auto&) {
                        return stores.template inspect<logical::Receipt<file_read::Authorization>>(
                            source.request.store, [&](logical::Store const& store) {
                                return file_read::authorize(&store, &source);
                            });
                    });
                },
                [](void* route, file_read::Result const& result) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto&, auto&) {
                            return stores.template apply<logical::Status>(
                                result.source.request.store, [&](logical::Store& store) {
                                    return file_read::publish(&store, &result);
                                });
                        });
                },
                [](void* route, file_mutation::Context& value) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto&, auto&) {
                            return stores.template inspect<logical::Status>(
                                value.request.store, [&](logical::Store const& store) {
                                    return file_mutation::authorize(&store, &value);
                                });
                        });
                },
                [](void* route, file_mutation::Context& value) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto&, auto&) {
                            return stores.template inspect<logical::Status>(
                                value.request.store, [&](logical::Store const& store) {
                                    return file_mutation::admit(&store, &value);
                                });
                        });
                },
                [](void* route, file_mutation::Context& value) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto& stores, auto&, auto&) {
                            return stores.template apply<logical::Status>(
                                value.request.store, [&](logical::Store& store) {
                                    return file_mutation::publish(&store, &value);
                                });
                        });
                },
                [](void* route, file_mutation::Result input, file_cancellation::Control control) {
                    return static_cast<Root*>(route)->with_file_authority(
                        [&](auto&, auto& registry, auto& helpers) {
                            auto result = helpers.hold(std::move(input), control);
                            if (result.code == logical::Code::ok && result.value.intent)
                                helpers.inspect(result.value.intent,
                                                [&](file_mutation::Context const& value) {
                                                    retain(registry, value);
                                                });
                            return result;
                        });
                },
                [](void* route, file_mutation::Context const& value, bool confirmed) noexcept {
                    static_cast<Root*>(route)->with_file_authority(
                        [&](auto&, auto& registry, auto&) { retain(registry, value, confirmed); });
                }};
    }
};
}
