#pragma once
#include "plan_model.h"

namespace pv {

struct AnalyzerOptions {
    // Tables below this row count are considered small; full scans are normal
    double small_table_rows        = 1'000.0;

    // Thresholds for full table scan warnings (large tables only)
    double full_scan_warn_rows     = 10'000.0;
    double full_scan_critical_rows = 1'000'000.0;

    // Filesort
    double filesort_warn_rows     = 50'000.0;
    double filesort_critical_rows = 500'000.0;

    // Low filter ratio (percentage)
    double low_filter_warn_pct     = 20.0;
    double low_filter_critical_pct = 5.0;

    // Cardinality explosion: row count multiplied by this factor qualifies
    double cardinality_explosion_factor = 50.0;

    // Non-covering index: key columns vs selected columns ratio
    // If >50% of selected cols not in index, warn
    double non_covering_ratio_warn = 0.5;

    bool check_full_scans      = true;
    bool check_filesort        = true;
    bool check_temp_tables     = true;
    bool check_join_order      = true;
    bool check_cardinality     = true;
    bool check_filter_ratio    = true;
    bool check_index_coverage  = true;
};

// Run all analyzers over the result. Populates result.warnings,
// result.has_filesort, result.full_scan_count, etc.
// Also computes result.complexity_score.
void analyze_plan(AnalysisResult& result,
                  const AnalyzerOptions& opts = {});

} // namespace pv
