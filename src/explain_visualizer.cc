#include "explain_visualizer.h"
#include "plan_builder.h"
#include "tree_parser.h"
#include "plan_analyzer.h"
#include "index_advisor.h"

namespace pv {

ExplainVisualizer::ExplainVisualizer(VisualizerOptions opts)
    : opts_(std::move(opts)) {}

std::string ExplainVisualizer::visualize_json(const std::string& json_text) {
    std::shared_ptr<PlanNode> root;
    try {
        root = build_plan_from_json_string(json_text);
    } catch (const std::exception& e) {
        throw VisualizerError(std::string("JSON parse/build failed: ") + e.what());
    }
    return finalize(root);
}

std::string ExplainVisualizer::visualize_tree(const std::string& tree_text) {
    std::shared_ptr<PlanNode> root;
    try {
        root = build_plan_from_tree(tree_text);
    } catch (const std::exception& e) {
        throw VisualizerError(std::string("TREE parse failed: ") + e.what());
    }
    return finalize(root);
}

std::string ExplainVisualizer::finalize(std::shared_ptr<PlanNode> root) {
    result_ = AnalysisResult{};
    result_.root = root;

    analyze_plan(result_, opts_.analyzer);

    if (opts_.generate_indexes)
        result_.indexes = generate_index_recommendations(result_);

    PlanRenderer renderer(opts_.render);
    return renderer.render(result_);
}

} // namespace pv
