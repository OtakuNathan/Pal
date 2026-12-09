#pragma once
#include "../persistence/runtime_key.hpp"
#include "../security/fernet.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <array>
#include <charconv>
#include <optional>

namespace pal::native_v1::history::role_checkpoint_auth {
namespace p = persistence;
namespace fern = security::fernet;
inline constexpr std::string_view purpose = "pal_bunshin_logical_coroutine_checkpoint_v8";
enum class Code { ok, invalid_version, invalid_envelope, authentication, identity_mismatch, invalid_private, missing_coroutine, missing_snapshot };
struct Receipt {
  Code code = Code::invalid_envelope;
  std::string plaintext, field;
};
struct KeyFailure {
  int system = 0;
};
using KeyOutcome = std::variant<fern::Key, KeyFailure>;
inline KeyOutcome checkpoint_key(std::string root) {
  // Verification is strictly read-only. A missing key cannot be repaired
  // by manufacturing a replacement during authentication.
  auto master = p::runtime_key::resolve(std::move(root), p::runtime_key::Policy::require_existing);
  if(!master.failure.ok() || !master.key) return KeyFailure{master.failure.system};
  auto derived = master.key->derive(p::prefix(purpose));
  if(!derived.failure.ok()) return KeyFailure{derived.failure.system};
  auto key = fern::Key::from_bytes(fern::Bytes(derived.value.begin(), derived.value.end()));
  OPENSSL_cleanse(derived.value.data(), derived.value.size());
  if(auto* fault = std::get_if<fern::Failure>(&key)) return KeyFailure{static_cast<int>(*fault)};
  return std::get<fern::Key>(std::move(key));
}
inline constexpr std::array identity_names{"logical_coroutine_id", "workflow_id", "stage_key", "sequence", "producer_fencing_token", "runtime_spec_hash"};
// Lexical value lookup is a local non-escaping implementation borrow.
inline std::optional<std::string_view> field(ir::JsonObjectMembers const& members, std::string_view name) {
  for(auto const& raw : members)
    if(raw.key == name) return raw.value;
  return {};
}
inline std::optional<std::string> as_string(std::optional<std::string_view> raw) {
  if(!raw) return {};
  auto parsed = ir::parse_json(*raw);
  auto* value = std::get_if<ir::Json>(&parsed);
  if(!value || !value->is_string()) return {};
  auto text = value->get<std::string>();
  if(text.find('\0') != text.npos) return {};
  return text;
}
inline std::optional<std::uint64_t> positive(std::optional<std::string_view> raw) {
  if(!raw || raw->empty()) return {};
  std::uint64_t value = 0;
  auto result = std::from_chars(raw->data(), raw->data() + raw->size(), value);
  if(result.ec != std::errc{} || result.ptr != raw->data() + raw->size() || !value) return {};
  return value;
}
inline bool object(std::optional<std::string_view> raw) {
  // The enclosing strict scanner already verified nested grammar and
  // duplicate keys; do not materialize opaque snapshot/metrics values.
  return raw && !raw->empty() && raw->front() == '{';
}
inline Receipt authenticate(std::string root, std::string envelope) {
  if(envelope.size() > p::max_record * 4 / 3 + 4096) return {Code::invalid_envelope};
  auto outer = ir::split_json_object_strict(envelope);
  auto* fields = std::get_if<ir::JsonObjectMembers>(&outer);
  if(!fields || fields->size() != 10 || as_string(field(*fields, "schema_version")) != "8" || as_string(field(*fields, "cipher")) != "fernet" ||
     !object(field(*fields, "metrics")))
    return {Code::invalid_envelope};
  std::array<std::string, 6> public_identity;
  for(std::size_t i = 0; i < identity_names.size(); ++i) {
    auto raw = field(*fields, identity_names[i]);
    if(i == 3 || i == 4) {
      auto value = positive(raw);
      if(!value) return {Code::invalid_envelope, {}, identity_names[i]};
      public_identity[i] = std::to_string(*value);
    } else {
      auto value = as_string(raw);
      if(!value || text::strip(*value).empty()) return {Code::invalid_envelope, {}, identity_names[i]};
      public_identity[i] = std::move(*value);
    }
  }
  auto ciphertext = as_string(field(*fields, "ciphertext"));
  if(!ciphertext || ciphertext->empty()) return {Code::invalid_envelope};
  auto derived = checkpoint_key(std::move(root));
  auto* key = std::get_if<fern::Key>(&derived);
  if(!key) return {Code::authentication};
  auto opened = key->open(std::move(*ciphertext), p::max_record);
  auto* raw = std::get_if<std::string>(&opened);
  if(!raw) return {Code::authentication};
  fern::Cleansed plaintext(std::move(*raw));
  auto parsed = ir::split_json_object_strict(plaintext.value);
  auto* private_fields = std::get_if<ir::JsonObjectMembers>(&parsed);
  if(!private_fields) return {Code::invalid_private};
  // All fragments contain encrypted data. They are local owning copies;
  // wipe them before destruction, including failure paths.
  struct FragmentCleanup {
    ir::JsonObjectMembers& fields;
    ~FragmentCleanup() {
      for(auto& item : fields) {
        if(!item.value.empty()) OPENSSL_cleanse(item.value.data(), item.value.size());
        if(!item.key.empty()) OPENSSL_cleanse(item.key.data(), item.key.size());
      }
    }
  } cleanup{*private_fields};
  for(std::size_t i = 0; i < identity_names.size(); ++i) {
    auto value = field(*private_fields, identity_names[i]);
    if(i == 3 || i == 4) {
      auto number = positive(value);
      if(!number || std::to_string(*number) != public_identity[i]) return {Code::identity_mismatch, {}, identity_names[i]};
    } else {
      auto decoded = as_string(value);
      if(!decoded) return {Code::identity_mismatch, {}, identity_names[i]};
      fern::Cleansed identity(std::move(*decoded));
      if(identity.value != public_identity[i]) return {Code::identity_mismatch, {}, identity_names[i]};
    }
  }
  if(!object(field(*private_fields, "coroutine_state"))) return {Code::missing_coroutine};
  if(!object(field(*private_fields, "runtime_snapshot"))) return {Code::missing_snapshot};
  return {Code::ok, std::move(plaintext.value), {}};
}
}
