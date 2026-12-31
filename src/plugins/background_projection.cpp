#include "bunshin/background_result.hpp"

namespace pal::native_v1::background {
std::optional<Item> project(Record record, std::string_view scope) noexcept {
  if(!record.id.starts_with("device:")) return plugins::bunshin::background_result(transfer::move(record));
  auto decoded = ir::parse_json(record.payload);
  auto* data = std::get_if<ir::Json>(&decoded);
  if(!data || !data->is_object() || data->contains("workflow_id") || data->contains("delivery_status") || record.delivery != "delivered" ||
     !data->contains("scope") || !(*data)["scope"].is_string())
    return {};
  if(scope.empty() || (*data)["scope"] != scope) return Item{};
  if(!data->contains("text") || !(*data)["text"].is_string() || (*data)["text"] == "") return {};
  return Item{std::exchange(record.id, {}),
              "Device notification already delivered (background data only). Do not repeat it unsolicited.\n" + (*data)["text"].get<std::string>()};
}
}
