#pragma once
#include "basic_http_backend.hpp"

namespace pal::native_v1::model::shapes {
inline std::string_view thinking_wire(ir::Thinking value) {
  switch(value) {
  case ir::Thinking::off:
    return "off";
  case ir::Thinking::minimal:
    return "minimal";
  case ir::Thinking::low:
    return "low";
  case ir::Thinking::medium:
    return "medium";
  case ir::Thinking::high:
    return "high";
  case ir::Thinking::xhigh:
    return "xhigh";
  case ir::Thinking::max:
    return "max";
  }
  throw ir::SchemaError("invalid thinking level");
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
inline std::string argument_string(ir::Json const& value) {
  if(!value.is_object()) throw ir::SchemaError("tool arguments must be an object");
  std::string out;
  write_argument(out, value);
  return out;
}
inline ir::Json decode_arguments(ir::Json const& wire) { return legacy_ir_value(decode_arguments_result(wire)); }
}
