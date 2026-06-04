#pragma once
#include "plan_model.h"
#include "plan_analyzer.h"
#include "plan_renderer.h"
#include <string>
#include <stdexcept>

namespace pv {

class VisualizerError : public std::runtime_error {
public:
    explicit VisualizerError(const std::string& msg)
        : std::runtime_error(msg) {}
};

struct VisualizerOptions {
    RenderOptions   render;
    AnalyzerOptions analyzer;
    bool            generate_indexes = true;
};

// Top-level orchestrator:  input → plan tree → analysis → rendered string.
class ExplainVisualizer {
public:
    explicit ExplainVisualizer(VisualizerOptions opts = {});

    // Accept raw EXPLAIN FORMAT=JSON output
    std::string visualize_json(const std::string& json_text);

    // Accept raw EXPLAIN FORMAT=TREE output
    std::string visualize_tree(const std::string& tree_text);

    const AnalysisResult& last_result() const { return result_; }

private:
    VisualizerOptions opts_;
    AnalysisResult    result_;

    std::string finalize(std::shared_ptr<PlanNode> root);
};

} // namespace pv
