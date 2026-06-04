#pragma once
#include "json_value.h"
#include <string>
#include <string_view>
#include <stdexcept>

namespace pv {

class JsonParseError : public std::runtime_error {
public:
    JsonParseError(const std::string& msg, size_t pos)
        : std::runtime_error(msg + " (pos " + std::to_string(pos) + ")"),
          position(pos) {}
    const size_t position;
};

// Parse a JSON string into a JsonValue DOM.
// Throws JsonParseError on malformed input.
JsonValue parse_json(std::string_view input);

} // namespace pv
