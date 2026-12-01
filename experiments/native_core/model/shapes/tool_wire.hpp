#pragma once
#include "basic_http_backend.hpp"

namespace pal::native_v1::model::shapes {
inline ShapeResult<std::string_view> thinking_wire(ir::Thinking value) {
  switch(value) {
  case ir::Thinking::off:
    return std::string_view("off");
  case ir::Thinking::minimal:
    return std::string_view("minimal");
  case ir::Thinking::low:
    return std::string_view("low");
  case ir::Thinking::medium:
    return std::string_view("medium");
  case ir::Thinking::high:
    return std::string_view("high");
  case ir::Thinking::xhigh:
    return std::string_view("xhigh");
  case ir::Thinking::max:
    return std::string_view("max");
  }
  return invalid_shape_request("invalid thinking level");
}
// This is only used when the original provider argument string is absent;
// native replay always keeps that original string verbatim.
inline void write_argument(std::string& out, ir::Json const& value) {
  if(value.is_object()) {
    out.push_back('{');
    bool first = true;
    for(auto it = value.begin(); it != value.end(); ++it) {
      if(!first) out += ", ";
      first = false;
      out += ir::Json(it.key()).dump();
      out += ": ";
      write_argument(out, *it);
    }
    out.push_back('}');
  } else if(value.is_array()) {
    out.push_back('[');
    bool first = true;
    for(auto const& element : value) {
      if(!first) out += ", ";
      first = false;
      write_argument(out, element);
    }
    out.push_back(']');
  } else out += value.dump();
}
inline ShapeResult<std::string> argument_string(ir::Json const& value) {
  if(!value.is_object()) return invalid_shape_request("tool arguments must be an object");
  if(auto error = validate_wire_json(value)) return request_ir_failure(*error);
  std::string out;
  write_argument(out, value);
  return out;
}
}
