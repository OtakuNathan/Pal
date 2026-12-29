#include "budget_values.hpp"
#include "ir_test_support.hpp"
#include <iostream>
#include <iterator>

namespace ir = pal::native_v1::ir;
namespace budget = pal::native_v1::model::budget;
int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    std::string mode = argv[1];
    auto parsed = ir::parse_json(std::string(std::istreambuf_iterator<char>(std::cin), {}));
    if (!std::holds_alternative<ir::Json>(parsed) || !std::get<0>(parsed).is_array())
        return 3;
    ir::Json out = ir::Json::array();
    for (auto& value : std::get<0>(parsed)) {
        ir::Result<std::uint64_t> result =
            ir::Error{ir::ErrorKind::schema, "invalid budget driver mode"};
        if (mode == "json")
            result = budget::json_bytes(&value);
        else if (mode == "request") {
            auto request = ir::decode_request(std::move(value));
            if (auto* error = std::get_if<ir::Error>(&request))
                result = *error;
            else
                result = budget::estimate(&*std::get<0>(request).get());
        }
        if (auto* error = std::get_if<ir::Error>(&result))
            out.push_back(
                {{"error", static_cast<int>(error->kind)}, {"diagnostic", error->diagnostic}});
        else
            out.push_back(std::get<0>(result));
    }
    std::cout << out.dump() << '\n';
}
