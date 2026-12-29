#include "checkpoint.hpp"
#include "../include/pal_native/transfer.hpp"
#include "journal.hpp"
#include "runtime_key.hpp"
#include <cstdio>
#include <string>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native checkpoint inspection must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
namespace {
using namespace persistence;
constexpr char const* spelling(Code code) noexcept {
    switch (code) {
    case Code::ok:
        return "ok";
    case Code::invalid:
        return "invalid";
    case Code::authentication:
        return "authentication";
    case Code::io:
        return "io";
    case Code::busy:
        return "busy";
    case Code::stale:
        return "stale";
    case Code::legacy_present:
        return "legacy_present";
    case Code::overflow:
        return "overflow";
    case Code::unavailable:
        return "unavailable";
    case Code::uncertain:
        return "uncertain";
    case Code::cleanup:
        return "cleanup";
    }
    return "unknown";
}
int failure(Failure value) noexcept {
    std::puts((std::string("checkpoint: refused (") + spelling(value.code) + ")").c_str());
    return 1;
}
}
persistence::Reply read_checkpoint(std::string root) noexcept {
    using namespace persistence;
    // An absence observation never provisions a deployment key or opens
    // later state under a synthetic key. The original journal performs the
    // complete authenticated read when an existing key is available.
    auto key = runtime_key::resolve(root, runtime_key::Policy::inspect_empty_journal);
    if (!key.failure.ok())
        return {key.failure};
    if (!key.key)
        return {};
    Journal owner(transfer::move(root), *transfer::move(key).key, true);
    auto receipt = owner.read(SnapshotReadView::durable);
    owner.close();
    return receipt;
}
int check_checkpoint(std::string root) {
    auto receipt = read_checkpoint(transfer::move(root));
    if (!receipt.failure.ok())
        return failure(receipt.failure);
    if (!receipt.sequence) {
        std::puts("checkpoint: absent");
        return 0;
    }
    std::puts(("checkpoint: authenticated\nsequence: " + std::to_string(receipt.sequence)).c_str());
    return 0;
}
}
