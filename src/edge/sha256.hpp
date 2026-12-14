#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace pal::native_v1::edge {

// Lowercase hex SHA-256 of one byte buffer (RFC 6234, standard padding).
std::string sha256_hex(std::span<std::uint8_t const> bytes);
std::string sha256_hex(std::string_view bytes);

// Lowercase hex SHA-256 of a whole file, streamed in bounded blocks. Throws
// std::runtime_error when the file cannot be read; the caller has already checked
// that it exists and is a regular file.
std::string sha256_file_hex(std::filesystem::path const& file);

// True when text is exactly 64 lowercase hexadecimal digits.
bool is_sha256_hex(std::string_view text) noexcept;

} // namespace pal::native_v1::edge
