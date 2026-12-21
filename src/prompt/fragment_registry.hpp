#pragma once
#include <algorithm>
#include <string>
#include <thread>
#include <vector>

namespace pal::native_v1::prompt::fragments {
// Passive contribution identities only. The adapter owns callback objects;
// this owner never invokes one or changes plugin lifecycle/permissions.
enum class Code { ok, duplicate, wrong_owner, invalid_version };
struct Entry {
    std::string provider, module;
};
struct MutationReceipt {
    Code code = Code::ok;
    std::string owner{};
    std::vector<std::string> removed{};
};
struct View {
    Code code = Code::ok;
    std::vector<Entry> entries{};
    std::vector<std::string> modules{};
};
// Core ownership is resident-affine. The explicit adapter specialization
// requires external serialization and a shared Lease at its language ABI.
template <bool resident_affine> class RegistryValue {
    const unsigned version_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::vector<Entry> entries_;
    std::vector<std::string> modules_;

    [[nodiscard]] Code status() const noexcept {
        if constexpr (resident_affine)
            if (thread_ != std::this_thread::get_id())
                return Code::wrong_owner;
        return version_ == 1 ? Code::ok : Code::invalid_version;
    }

  public:
    explicit RegistryValue(unsigned version) : version_(version) {}
    RegistryValue(RegistryValue const&) = delete;
    RegistryValue& operator=(RegistryValue const&) = delete;
    [[nodiscard]] MutationReceipt insert(std::string provider, std::string module) noexcept {
        if (auto code = status(); code != Code::ok)
            return {code};
        auto found = std::ranges::find(entries_, provider, &Entry::provider);
        if (found != entries_.end())
            return {Code::duplicate, found->module};
        if (std::ranges::find(modules_, module) == modules_.end())
            modules_.push_back(module);
        entries_.push_back({std::move(provider), std::move(module)});
        return {};
    }
    [[nodiscard]] MutationReceipt remove(std::string provider) noexcept {
        if (auto code = status(); code != Code::ok)
            return {code};
        auto found = std::ranges::find(entries_, provider, &Entry::provider);
        if (found == entries_.end())
            return {};
        MutationReceipt receipt{Code::ok, found->module, {found->provider}};
        entries_.erase(found);
        return receipt;
    }
    [[nodiscard]] MutationReceipt remove_module(std::string module) noexcept {
        if (auto code = status(); code != Code::ok)
            return {code};
        MutationReceipt receipt;
        for (auto const& item : entries_)
            if (item.module == module)
                receipt.removed.push_back(item.provider);
        std::erase_if(entries_, [&](auto const& item) { return item.module == module; });
        std::erase(modules_, module);
        return receipt;
    }
    [[nodiscard]] View read() const noexcept {
        if (auto code = status(); code != Code::ok)
            return {code};
        return {Code::ok, entries_, modules_};
    }
};
using Registry = RegistryValue<true>;
using SerializedAdapterRegistry = RegistryValue<false>;
}
