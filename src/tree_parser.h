#pragma once
#include "plan_model.h"
#include <string>
#include <stdexcept>

namespace pv {

class TreeParseError : public std::runtime_error {
public:
    explicit TreeParseError(const std::string& msg)
        : std::runtime_error("TreeParseError: " + msg) {}
};

// Build an execution plan tree from EXPLAIN FORMAT=TREE output.
// Each node line is:  [indent]-> <description>  (cost=N rows=N)
std::shared_ptr<PlanNode> build_plan_from_tree(const std::string& tree_text);

} // namespace pv
