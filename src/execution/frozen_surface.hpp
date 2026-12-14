#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace pal::native_v1::execution {
// The process tool surface is a value, not the live dispatch generation.
// An absent route is legal (withdrawal must remain immediate). A new or
// incompatible direct route requires a new process, never a hidden alias.
enum class SurfaceCode { ok, invalid_manifest, new_direct, incompatible };
struct SurfaceRow {
    std::string alias, signature, provider;
};
struct SurfaceManifest {
    std::vector<SurfaceRow> rows;
};
struct SurfaceReceipt {
    SurfaceCode code;
    std::string alias;
};
class FrozenSurface {
    std::vector<SurfaceRow> rows_;
    SurfaceReceipt receipt_{SurfaceCode::invalid_manifest, {}};
    static SurfaceReceipt ordered(SurfaceManifest& manifest) {
        auto& rows = manifest.rows;
        std::sort(rows.begin(), rows.end(),
                  [](auto const& a, auto const& b) { return a.alias < b.alias; });
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto const& row = rows[i];
            if (row.alias.empty() || row.signature.empty() || (i && rows[i - 1].alias == row.alias))
                return {SurfaceCode::invalid_manifest, row.alias};
        }
        return {SurfaceCode::ok, {}};
    }

  public:
    explicit FrozenSurface(SurfaceManifest manifest) {
        receipt_ = ordered(manifest);
        if (receipt_.code != SurfaceCode::ok)
            return;
        for (auto& row : manifest.rows)
            if (!row.provider.empty())
                rows_.push_back(std::move(row));
    }
    SurfaceReceipt status() const {
        return receipt_;
    }
    SurfaceReceipt validate(SurfaceManifest candidate) const {
        if (receipt_.code != SurfaceCode::ok)
            return receipt_;
        auto checked = ordered(candidate);
        if (checked.code != SurfaceCode::ok)
            return checked;
        for (auto const& row : candidate.rows) {
            auto existing =
                std::lower_bound(rows_.begin(), rows_.end(), row.alias,
                                 [](auto const& a, auto const& alias) { return a.alias < alias; });
            bool frozen = existing != rows_.end() && existing->alias == row.alias;
            if (!frozen && !row.provider.empty())
                return {SurfaceCode::new_direct, row.alias};
            if (frozen && (row.provider.empty() || existing->signature != row.signature))
                return {SurfaceCode::incompatible, row.alias};
        }
        return {SurfaceCode::ok, {}};
    }
    std::vector<std::string> contracts() const {
        std::vector<std::string> result;
        result.reserve(rows_.size());
        for (auto const& row : rows_)
            result.push_back(row.provider);
        return result;
    }
};
}
