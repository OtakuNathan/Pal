#pragma once
#include <span>
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "python_receipts.hpp"
namespace portal::image {
namespace transfer = ::pal::native_v1::transfer;
namespace artifact_read_py = ::pal::native_v1::artifact::read_repository;
inline Object artifact_rows(artifact_read_py::Receipt value) noexcept {
    auto n = value.rows.size();
    return sequence(n, [rows = std::span(value.rows)](std::size_t i) {
        auto width = rows[i].size();
        return sequence(width, [row = std::exchange(rows[i], {})](std::size_t j) {
            if (auto* text = std::get_if<std::string>(&row[j]))
                return Codec<std::string>::to(*text);
            return Codec<std::int64_t>::to(std::get<std::int64_t>(row[j]));
        });
    });
}
template <> struct Codec<artifact_read_py::Receipt> {
    static Object to(artifact_read_py::Receipt value) noexcept {
        auto rows = artifact_rows({value.code, value.system, std::exchange(value.rows, {})});
        if (!rows)
            return {};
        return receipt(static_cast<int>(value.code), value.system,
                       ::pal::native_v1::transfer::move(rows));
    }
};
}
