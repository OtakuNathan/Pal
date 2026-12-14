#pragma once
#include "python_receipts.hpp"
namespace portal::image {
namespace artifact_read_py = ::pal::native_v1::artifact::read_repository;
inline Object artifact_rows(artifact_read_py::Receipt value) noexcept {
    return sequence(value.rows.size(), [&](std::size_t i) {
        auto& row = value.rows[i];
        return sequence(row.size(), [&](std::size_t j) {
            return std::visit([](auto item) { return Codec<decltype(item)>::to(std::move(item)); },
                              std::move(row[j]));
        });
    });
}
template <> struct Codec<artifact_read_py::Receipt> {
    static Object to(artifact_read_py::Receipt value) noexcept {
        auto rows = artifact_rows({value.code, value.system, std::move(value.rows)});
        if (!rows)
            return {};
        return receipt(static_cast<int>(value.code), value.system, std::move(rows));
    }
};
}
