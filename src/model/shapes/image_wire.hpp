#pragma once
#include "model_failure.hpp"
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <openssl/evp.h>
#include <array>
#include <limits>

namespace pal::native_v1::model::shapes {
inline ir::Json response_image(lease::access::shared_access<ir::Image const> value) {
  return value.read([](ir::Image const& image) { return ir::Json{{"type", "input_image"}, {"image_url", image.source}}; });
}
inline ir::Json completion_image(lease::access::shared_access<ir::Image const> value) {
  return value.read([](ir::Image const& image) { return ir::Json{{"type", "image_url"}, {"image_url", {{"url", image.source}}}}; });
}
inline ir::Json anthropic_image(lease::access::shared_access<ir::Image const> value) {
  return value.read([](ir::Image const& image) {
    if(image.source.starts_with("data:") && image.source.find(";base64,") != std::string::npos) {
      auto comma = image.source.find(',');
      auto header = std::string_view(image.source).substr(5, comma - 5);
      auto semicolon = header.find(';');
      auto media = image.media_type && !image.media_type->empty() ? *image.media_type : std::string(header.substr(0, semicolon));
      return ir::Json{{"type", "image"}, {"source", {{"type", "base64"}, {"media_type", std::move(media)}, {"data", image.source.substr(comma + 1)}}}};
    }
    return ir::Json{{"type", "image"}, {"source", {{"type", "url"}, {"url", image.source}}}};
  });
}
inline unsigned hex_nibble(char byte) noexcept {
  auto c = static_cast<unsigned char>(byte);
  if(c >= '0' && c <= '9') return c - '0';
  if(c >= 'a' && c <= 'f') return c - 'a' + 10;
  if(c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 16;
}
inline ShapeResult<std::string> percent_base64(std::string_view encoded) {
  if(encoded.size() > std::size_t(std::numeric_limits<int>::max() / 2)) return invalid_shape_request("image data URI extent");
  std::string decoded;
  decoded.reserve(encoded.size());
  for(std::size_t i = 0; i < encoded.size(); ++i) {
    if(encoded[i] == '%' && i + 2 < encoded.size()) {
      auto high = hex_nibble(encoded[i + 1]), low = hex_nibble(encoded[i + 2]);
      if(high < 16 && low < 16) {
        decoded.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    decoded.push_back(encoded[i]);
  }
  if(decoded.empty()) return std::string{};
  std::string result(4 * ((decoded.size() + 2) / 3) + 1, '\0');
  auto count = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(result.data()), reinterpret_cast<unsigned char const*>(decoded.data()),
                               static_cast<int>(decoded.size()));
  if(count < 0 || std::size_t(count) != result.size() - 1) return failure(FailureKind::unavailable, Extent::not_submitted, "image base64 encoding refused");
  result.resize(std::size_t(count));
  return result;
}
inline std::string_view image_path(std::string_view source) noexcept {
  source = source.substr(0, source.find_first_of("?#"));
  auto scheme = source.find(':');
  auto slash = source.find('/');
  if(scheme != source.npos && (slash == source.npos || scheme < slash)) source.remove_prefix(scheme + 1);
  if(source.starts_with("//")) {
    source.remove_prefix(2);
    auto path = source.find('/');
    return path == source.npos ? std::string_view{} : source.substr(path);
  }
  return source;
}
inline std::string guess_image_media(std::string_view uri) {
  auto path = image_path(uri);
  auto extension = [](std::string_view value) {
    auto dot = value.rfind('.'), slash = value.find_last_of("/\\");
    if(dot == value.npos || (slash != value.npos && dot < slash)) return std::string{};
    std::string result(value.substr(dot + 1));
    for(char& c : result)
      if(c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return result;
  };
  auto ext = extension(path);
  if(ext == "gz" || ext == "bz2" || ext == "xz" || ext == "z") {
    path = path.substr(0, path.rfind('.'));
    ext = extension(path);
  }
  // The image formats recognized by the portable MIME oracle. Explicit
  // media_type always wins; unknown extensions retain an untyped URI.
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 30> media{{{"png", "image/png"},
                                                                                        {"jpg", "image/jpeg"},
                                                                                        {"jpeg", "image/jpeg"},
                                                                                        {"jpe", "image/jpeg"},
                                                                                        {"jfif", "image/jpeg"},
                                                                                        {"gif", "image/gif"},
                                                                                        {"webp", "image/webp"},
                                                                                        {"bmp", "image/bmp"},
                                                                                        {"tiff", "image/tiff"},
                                                                                        {"tif", "image/tiff"},
                                                                                        {"svg", "image/svg+xml"},
                                                                                        {"svgz", "image/svg+xml"},
                                                                                        {"ico", "image/vnd.microsoft.icon"},
                                                                                        {"avif", "image/avif"},
                                                                                        {"heic", "image/heic"},
                                                                                        {"heif", "image/heif"},
                                                                                        {"heics", "image/heic-sequence"},
                                                                                        {"heifs", "image/heif-sequence"},
                                                                                        {"apng", "image/apng"},
                                                                                        {"jp2", "image/jp2"},
                                                                                        {"j2k", "image/j2c"},
                                                                                        {"jpx", "image/jpx"},
                                                                                        {"jpm", "image/jpm"},
                                                                                        {"pbm", "image/x-portable-bitmap"},
                                                                                        {"pgm", "image/x-portable-graymap"},
                                                                                        {"ppm", "image/x-portable-pixmap"},
                                                                                        {"pnm", "image/x-portable-anymap"},
                                                                                        {"xbm", "image/x-xbitmap"},
                                                                                        {"xpm", "image/x-xpixmap"},
                                                                                        {"pdf", "application/pdf"}}};
  if(ext == "psd") return "image/vnd.adobe.photoshop";
  for(auto [suffix, kind] : media)
    if(ext == suffix) return std::string(kind);
  return {};
}
inline ShapeResult<ir::Json> gemini_image(lease::access::shared_access<ir::Image const> value) {
  return value.read([](ir::Image const& image) -> ShapeResult<ir::Json> {
    if(image.source.starts_with("data:")) {
      auto comma = image.source.find(',');
      if(comma == std::string::npos) return invalid_shape_request("invalid Gemini image data URI");
      auto header = std::string_view(image.source).substr(5, comma - 5);
      auto semicolon = header.find(';');
      auto type = header.substr(0, semicolon);
      auto media = image.media_type && !image.media_type->empty() ? *image.media_type : std::string(type);
      bool base64 = false;
      if(semicolon != header.npos) {
        auto parameters = header.substr(semicolon + 1);
        while(true) {
          auto separator = parameters.find(';');
          if(parameters.substr(0, separator) == "base64") base64 = true;
          if(separator == parameters.npos) break;
          parameters.remove_prefix(separator + 1);
        }
      }
      auto data = std::string_view(image.source).substr(comma + 1);
      if(base64) return ir::Json{{"type", "image"}, {"mime_type", std::move(media)}, {"data", std::string(data)}};
      auto rendered = percent_base64(data);
      if(auto* error = std::get_if<Failure>(&rendered)) return std::move(*error);
      return ir::Json{{"type", "image"}, {"mime_type", std::move(media)}, {"data", std::move(std::get<std::string>(rendered))}};
    }
    auto media = image.media_type && !image.media_type->empty() ? *image.media_type : guess_image_media(image.source);
    ir::Json result = {{"type", "image"}, {"uri", image.source}};
    if(!media.empty()) result["mime_type"] = std::move(media);
    return result;
  });
}
}
