#pragma once
#include "../include/pal_native/transfer.hpp"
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
    static SurfaceReceipt ordered(std::vector<SurfaceRow>* rows) {
        std::ranges::sort(*rows, {}, &SurfaceRow::alias);
        for (std::size_t i = 0; i < rows->size(); ++i) {
            auto* row = &(*rows)[i];
            if (row->alias.empty() || row->signature.empty() ||
                (i && (*rows)[i - 1].alias == row->alias))
                return {SurfaceCode::invalid_manifest, row->alias};
        }
        return {SurfaceCode::ok, {}};
    }

  public:
    explicit FrozenSurface(SurfaceManifest manifest)
        : rows_(transfer::move(manifest).rows), receipt_(ordered(&rows_)) {
        if (receipt_.code != SurfaceCode::ok) {
            rows_.clear();
            return;
        }
        auto indirect = std::ranges::remove(rows_, std::string{}, &SurfaceRow::provider);
        rows_.erase(indirect.begin(), indirect.end());
    }
    SurfaceReceipt status() const {
        return receipt_;
    }
    SurfaceReceipt validate(SurfaceManifest candidate) const {
        if (receipt_.code != SurfaceCode::ok)
            return receipt_;
        auto checked = ordered(&candidate.rows);
        if (checked.code != SurfaceCode::ok)
            return {checked.code, transfer::move(checked).alias};
        for (auto row_it = (candidate.rows).begin(); row_it != (candidate.rows).end(); ++row_it) {
            auto* row = &*row_it;
            auto existing = std::ranges::lower_bound(rows_, row->alias, {}, &SurfaceRow::alias);
            bool frozen = existing != rows_.end() && existing->alias == row->alias;
            if (!frozen && !row->provider.empty())
                return {SurfaceCode::new_direct, row->alias};
            if (frozen && (row->provider.empty() || existing->signature != row->signature))
                return {SurfaceCode::incompatible, row->alias};
        }
        return {SurfaceCode::ok, {}};
    }
    std::vector<std::string> contracts() const {
        std::vector<std::string> result;
        result.reserve(rows_.size());
        for (auto row = rows_.begin(); row != rows_.end(); ++row)
            result.push_back(row->provider);
        return result;
    }
};
}
