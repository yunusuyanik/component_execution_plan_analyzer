#pragma once
#include "plan_model.h"
#include <string>

namespace pv {

struct RenderOptions {
    bool use_colors    = true;   // ANSI escape codes
    bool compact_mode  = false;  // omit per-node details
    bool show_costs    = true;
    bool show_rows     = true;
    bool show_filtered = true;
    bool show_extra    = true;   // index, condition, etc.
    bool show_warnings = true;   // inline warning markers
    bool show_summary  = true;   // top summary block
    bool show_insights = true;   // optimizer insights section
    bool show_indexes  = true;   // index recommendation section
    int  max_width     = 120;
};

class PlanRenderer {
public:
    explicit PlanRenderer(RenderOptions opts = {});

    std::string render(const AnalysisResult& result);

private:
    RenderOptions opts_;
    std::string   buf_;

    void renderSummary(const AnalysisResult& result);
    void renderTree(const PlanNode& node,
                    const std::string& prefix,
                    bool is_last);
    void renderNodeHeader(const PlanNode& node);
    void renderNodeDetail(const PlanNode& node,
                          const std::string& child_prefix);
    void renderInsights(const AnalysisResult& result);
    void renderIndexes(const AnalysisResult& result);

    void hline(char fill = '=', int width = 60);
    void header(const std::string& title, char fill = '=');
    void emit(const std::string& s);
    void line(const std::string& s);
    void nl();

    std::string nodeLabel(const PlanNode& node) const;
    std::string nodeCostStr(const PlanNode& node) const;
    std::string nodeRowStr(const PlanNode& node) const;
    std::string accessTypeColor(const PlanNode& node) const;
    std::string severityColor(WarnSeverity s) const;
    std::string fmtCost(double cost) const;
    std::string fmtRows(double rows) const;
    std::string fmtPct(double pct) const;
    std::string col(const char* c) const;
    std::string col(const std::string& c) const;
    std::string bold(const std::string& s) const;
};

} // namespace pv
