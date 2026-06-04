#pragma once
#include "plan_model.h"
#include "json_value.h"
#include <stdexcept>
#include <string>

namespace pv {

class PlanBuildError : public std::runtime_error {
public:
    explicit PlanBuildError(const std::string& msg)
        : std::runtime_error("PlanBuildError: " + msg) {}
};

// Build an execution plan tree from EXPLAIN FORMAT=JSON output.
// The root JsonValue must be the top-level object containing "query_block".
std::shared_ptr<PlanNode> build_plan_from_json(const JsonValue& root);

// Convenience: parse JSON string and build plan.
std::shared_ptr<PlanNode> build_plan_from_json_string(const std::string& json);

} // namespace pv
