#pragma once
#include "plan_model.h"
#include "table_metadata.h"
#include <string>
#include <vector>

namespace pv {

// MODE 0 = compact CLI  (cost + top issues + up to 3 index suggestions)
// MODE 1 = structured report, plain text
// MODE 2 = structured report, ANSI colors (same content as mode 1)
//
// Structured report sections (modes 1/2):
//   [EXECUTION PLAN tree]
//   [Plan stats: flags + cost + rows]
//   1. Execution Summary        — one paragraph
//   2. Optimization Suggestions — max 3, justified by plan data
//   3. Safety Note              — 2 lines max
class EPAReport {
public:
    explicit EPAReport(int mode = 0);
    std::string render(const AnalysisResult& result,
                       const TableMetaMap& meta = {});

private:
    int         mode_;
    bool        use_colors_;
    std::string buf_;

    const char* C(const char* ansi_code) const;

    void render_compact(const AnalysisResult& r, const TableMetaMap& meta);
    void render_detailed(const AnalysisResult& r, const TableMetaMap& meta);

    // Structured report sections
    void render_plan_stats(const AnalysisResult& r);
    void render_execution_summary(const AnalysisResult& r);
    void render_optimization_suggestions(const AnalysisResult& r, const TableMetaMap& meta);
    void render_safety_note();

    // Collectors
    static std::vector<const TableAccess*> collect_tables(const AnalysisResult& r);

    // Formatting helpers
    static std::string   risk_label(const std::string& code);
    static std::string   fmt_rows(double r);
    static std::string   fmt_cost(double c);
    static std::string   trunc(const std::string& s, size_t max);

    void sline(const std::string& s);
    void nl();
    void section(const char* title);
};

} // namespace pv
