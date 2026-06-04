#include "plan_analyzer.h"
#include <algorithm>
#include <cmath>
#include <sstream>
#include <set>

namespace pv {

namespace {

// ── warning helpers ───────────────────────────────────────────────────────────

PlanWarning make_warn(WarnSeverity sev, const char* code,
                      std::string msg, std::string detail = {},
                      std::string suggestion = {},
                      double confidence = 1.0) {
    return {sev, code, std::move(msg), std::move(detail),
            std::move(suggestion), confidence};
}

void add_warn(std::vector<PlanWarning>& v, PlanWarning w) {
    v.push_back(std::move(w));
}

std::string q(const std::string& s) { return "`" + s + "`"; }

std::string fmt_rows(double r) {
    if (r >= 1e9) return std::to_string(static_cast<int64_t>(r / 1e9)) + "B";
    if (r >= 1e6) return std::to_string(static_cast<int64_t>(r / 1e6)) + "M";
    if (r >= 1e3) return std::to_string(static_cast<int64_t>(r / 1e3)) + "K";
    return std::to_string(static_cast<int64_t>(r));
}

// ── per-node detectors — pure computation, no recursion ──────────────────────

void detect_full_scan(PlanNode& node, AnalysisResult& r,
                       const AnalyzerOptions& opts) {
    if (node.type != NodeType::TABLE || !node.table) return;
    const auto& ta = *node.table;
    if (ta.access_type != AccessType::ALL) return;

    double rows = ta.rows_examined_per_scan;

    // Small table: full scan is normal — note it at INFO level, don't count it
    if (rows < opts.small_table_rows) {
        auto w = make_warn(WarnSeverity::INFO, "FULL_TABLE_SCAN",
            "Full table scan on " + q(ta.table_name) +
                " (~" + fmt_rows(rows) + " rows) — expected for small table",
            "Table is small; full scan is efficient and normal",
            "");
        add_warn(node.warnings, w);
        add_warn(r.warnings, w);
        return;
    }

    ++r.full_scan_count;
    WarnSeverity sev = (rows >= opts.full_scan_critical_rows)
                        ? WarnSeverity::CRITICAL : WarnSeverity::WARNING;

    std::string suggestion;
    if (!ta.attached_condition.empty())
        suggestion = "Add a selective index on column(s) in: " +
                     ta.attached_condition.substr(0, 120);
    else
        suggestion = "Consider adding a selective index on " + q(ta.table_name);

    auto w = make_warn(sev, "FULL_TABLE_SCAN",
        "Full table scan on " + q(ta.table_name),
        "Estimated " + fmt_rows(rows) + " rows examined",
        suggestion);
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_filesort(PlanNode& node, AnalysisResult& r,
                      const AnalyzerOptions& opts) {
    if (node.type == NodeType::SORT) {
        r.has_filesort = true;
        double rows = node.estimated_rows;
        WarnSeverity sev = rows >= opts.filesort_critical_rows
                            ? WarnSeverity::CRITICAL : WarnSeverity::WARNING;
        auto w = make_warn(sev, "FILESORT",
            "Filesort operation on ~" + fmt_rows(rows) + " rows",
            "Sort not satisfied by index; materializes entire result set",
            "Add a composite index matching ORDER BY column list "
            "(equality predicates first)");
        add_warn(node.warnings, w);
        add_warn(r.warnings, w);
        return;
    }
    if (node.type != NodeType::TABLE || !node.table) return;
    const auto& ta = *node.table;
    if (!ta.using_filesort) return;
    r.has_filesort = true;

    double rows = ta.rows_produced_per_join;
    WarnSeverity sev = rows >= opts.filesort_critical_rows
                        ? WarnSeverity::CRITICAL : WarnSeverity::WARNING;
    auto w = make_warn(sev, "FILESORT",
        "Filesort on " + q(ta.table_name),
        "~" + fmt_rows(rows) + " rows sorted; ORDER BY not covered by index",
        "Extend index " + (ta.key.empty() ? "on " + ta.table_name : q(ta.key)) +
            " to include ORDER BY column(s) after existing key parts");
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_temp_table(PlanNode& node, AnalysisResult& r) {
    bool is_tmp = (node.type == NodeType::MATERIALIZE);
    if (!is_tmp && node.table) is_tmp = node.table->using_temporary;
    // GROUP_BY / DISTINCT encode their temporary-table flag in the label
    if (!is_tmp && (node.type == NodeType::GROUP_BY || node.type == NodeType::DISTINCT))
        is_tmp = node.label.find("[tmp]") != std::string::npos;
    if (!is_tmp) return;

    r.has_temp_table = true;
    std::string tbl_name = node.table ? node.table->table_name : "";
    auto w = make_warn(WarnSeverity::WARNING, "TMP_TABLE",
        "Temporary table" + (tbl_name.empty() ? "" : " for " + q(tbl_name)),
        "MySQL created an internal temporary table (memory or disk)",
        "Review query structure to avoid unnecessary materialization; "
        "if disk spill is confirmed via EXPLAIN ANALYZE, increase tmp_table_size / max_heap_table_size");
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_low_filter(PlanNode& node, AnalysisResult& r,
                        const AnalyzerOptions& opts) {
    if (node.type != NodeType::TABLE || !node.table) return;
    const auto& ta = *node.table;
    if (ta.filtered <= 0.0) return;
    if (ta.access_type == AccessType::ALL) return; // already flagged

    WarnSeverity sev;
    const char* code;
    if (ta.filtered <= opts.low_filter_critical_pct) {
        sev = WarnSeverity::CRITICAL; code = "VERY_LOW_FILTER";
    } else if (ta.filtered <= opts.low_filter_warn_pct) {
        sev = WarnSeverity::WARNING; code = "LOW_FILTER";
    } else {
        return;
    }

    auto w = make_warn(sev, code,
        "Low filter ratio on " + q(ta.table_name) + ": " +
            std::to_string(static_cast<int>(ta.filtered)) + "% rows pass",
        "Only " + std::to_string(static_cast<int>(ta.filtered)) +
            "% of rows from " + q(ta.key.empty() ? ta.table_name : ta.key) +
            " satisfy predicates",
        "Add a more selective composite index that includes all filter columns",
        0.9);
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_non_covering_index(PlanNode& node, AnalysisResult& r) {
    if (node.type != NodeType::TABLE || !node.table) return;
    const auto& ta = *node.table;
    if (ta.key.empty() || ta.using_index) return;
    if (ta.access_type == AccessType::ALL || ta.access_type == AccessType::INDEX) return;
    if (ta.used_columns.empty() || ta.used_key_parts.empty()) return;

    std::set<std::string> key_set(ta.used_key_parts.begin(), ta.used_key_parts.end());
    int outside = 0;
    for (const auto& col : ta.used_columns)
        if (key_set.find(col) == key_set.end()) ++outside;

    double ratio = static_cast<double>(outside) /
                   static_cast<double>(ta.used_columns.size());
    if (ratio < 0.5) return;

    auto w = make_warn(WarnSeverity::INFO, "NON_COVERING_INDEX",
        q(ta.key) + " on " + q(ta.table_name) + " is non-covering",
        std::to_string(outside) + " of " + std::to_string(ta.used_columns.size()) +
            " selected columns require table row lookups",
        "Create a wider composite index: " + q(ta.key) + " key columns + "
            "selected columns (MySQL composite index — no INCLUDE syntax)",
        0.7);
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_cardinality_explosion(PlanNode& node, AnalysisResult& r,
                                   const AnalyzerOptions& opts) {
    if (node.type != NodeType::NESTED_LOOP) return;
    if (node.children.size() < 2) return;

    double outer_rows = node.children[0]->estimated_rows;
    double total_rows = node.estimated_rows;
    if (outer_rows <= 0.0 || total_rows <= 0.0) return;

    double fan_out = total_rows / outer_rows;

    if (fan_out > r.cost_breakdown.max_expansion) {
        r.cost_breakdown.max_expansion       = fan_out;
        r.cost_breakdown.max_expansion_label = node.label;
    }

    if (fan_out < opts.cardinality_explosion_factor) return;

    std::string outer_name;
    if (node.children[0]->table)
        outer_name = node.children[0]->table->table_name;
    else
        outer_name = node.children[0]->label;

    auto w = make_warn(WarnSeverity::CRITICAL, "CARDINALITY_EXPLOSION",
        "Row count exploded x" + fmt_rows(fan_out) + " at nested loop join",
        "Outer side produces " + fmt_rows(outer_rows) +
            " rows; inner join multiplies to " + fmt_rows(total_rows),
        "Review join conditions; reduce outer result with WHERE predicates; "
        "ensure inner table has a selective index on the join column(s)",
        0.85);
    add_warn(node.warnings, w);
    add_warn(r.warnings, w);
}

void detect_join_order(PlanNode& node, AnalysisResult& r) {
    if (node.type != NodeType::NESTED_LOOP) return;
    if (node.children.size() < 2) return;
    r.has_nested_loop = true;

    auto& outer = *node.children[0];
    auto& inner = *node.children[1];

    double outer_rows = outer.estimated_rows;
    double inner_rows = inner.estimated_rows;
    bool   outer_scan = outer.is_full_scan();
    bool   inner_idx  = inner.table && !inner.table->key.empty();

    if (outer_scan && outer_rows > 100000 && inner_idx) {
        auto w = make_warn(WarnSeverity::WARNING, "JOIN_ORDER",
            "Potential suboptimal join order in nested loop",
            "Outer side (" + (outer.table ? outer.table->table_name : outer.label) +
                ") performs a full scan of " + fmt_rows(outer_rows) + " rows",
            "Consider forcing join order with STRAIGHT_JOIN or adding a selective "
            "index to the outer table; check optimizer_switch for hash join eligibility",
            0.75);
        add_warn(node.warnings, w);
        add_warn(r.warnings, w);
    }

    if (outer_scan && inner.is_full_scan()) {
        auto w = make_warn(WarnSeverity::CRITICAL, "JOIN_NO_INDEX",
            "Nested loop with two full table scans — O(NxM) complexity",
            fmt_rows(outer_rows) + " x " + fmt_rows(inner_rows) + " = " +
                fmt_rows(outer_rows * inner_rows) + " potential row pairs",
            "Add join key indexes on both tables; consider switching to hash join "
            "via optimizer_switch='block_nested_loop=on'");
        add_warn(node.warnings, w);
        add_warn(r.warnings, w);
    }
}

void detect_hash_join(PlanNode& node, AnalysisResult& r) {
    if (node.type != NodeType::HASH_JOIN) return;
    r.has_hash_join = true;
    if (node.children.empty()) return;
    double build_rows = node.children[0]->estimated_rows;
    if (build_rows > 1e6) {
        auto w = make_warn(WarnSeverity::INFO, "HASH_JOIN_LARGE_BUILD",
            "Hash join build side is " + fmt_rows(build_rows) + " rows",
            "Large hash table may exceed join_buffer_size and spill to disk",
            "Increase join_buffer_size, or add an index to enable nested loop with "
            "index lookup instead",
            0.6);
        add_warn(node.warnings, w);
        add_warn(r.warnings, w);
    }
}

// ── iterative tree walk ───────────────────────────────────────────────────────
// No recursion — explicit stack, bounded by node count from plan_builder.

void walk_and_analyze(AnalysisResult& r, const AnalyzerOptions& opts) {
    struct Frame { PlanNode* node; int nl_depth; };
    std::vector<Frame> stack;
    stack.reserve(64);
    stack.push_back({r.root.get(), 0});

    while (!stack.empty()) {
        auto [node, nl_depth] = stack.back();
        stack.pop_back();

        int next_nl_depth = nl_depth;
        if (node->type == NodeType::NESTED_LOOP) {
            next_nl_depth = nl_depth + 1;
            if (next_nl_depth > r.max_nested_loop_depth)
                r.max_nested_loop_depth = next_nl_depth;
        }

        if (opts.check_full_scans)     detect_full_scan(*node, r, opts);
        if (opts.check_filesort)       detect_filesort(*node, r, opts);
        if (opts.check_temp_tables)    detect_temp_table(*node, r);
        if (opts.check_filter_ratio)   detect_low_filter(*node, r, opts);
        if (opts.check_index_coverage) detect_non_covering_index(*node, r);
        if (opts.check_join_order)     detect_join_order(*node, r);
        if (opts.check_join_order)     detect_hash_join(*node, r);
        if (opts.check_cardinality)    detect_cardinality_explosion(*node, r, opts);

        ++r.node_count;

        if (node->type == NodeType::TABLE && node->table) {
            ++r.table_count;
            const auto& ta = *node->table;
            if (!ta.key.empty()) ++r.index_lookup_count;
            if (ta.using_join_buffer) ++r.join_buffer_count;

            auto& cb = r.cost_breakdown;
            if (ta.cost.read_cost > cb.worst_read_cost) {
                cb.worst_read_cost  = ta.cost.read_cost;
                cb.worst_read_label = ta.table_name;
            }
            if (ta.cost.prefix_cost > cb.worst_prefix_cost) {
                cb.worst_prefix_cost  = ta.cost.prefix_cost;
                cb.worst_prefix_label = ta.table_name;
            }
            if (ta.cost.eval_cost > cb.worst_eval_cost) {
                cb.worst_eval_cost  = ta.cost.eval_cost;
                cb.worst_eval_label = ta.table_name;
            }
        }

        double nc = node->node_cost();
        if (nc > r.worst_node_cost) {
            r.worst_node_cost  = nc;
            r.worst_node_label = node->label;
        }

        // Push children in reverse order so leftmost child is processed first
        const size_t n = node->children.size();
        for (int i = static_cast<int>(n) - 1; i >= 0; --i)
            stack.push_back({node->children[i].get(), next_nl_depth});
    }
}

// ── complexity scoring ────────────────────────────────────────────────────────

void compute_score(AnalysisResult& r) {
    std::vector<ScoreFactor> factors;
    int score = 0;

    auto add = [&](const char* name, int pts, std::string detail) {
        if (pts > 0) {
            score += pts;
            factors.push_back({name, pts, std::move(detail)});
        }
    };

    if (r.full_scan_count > 0)
        add("Full table scan", r.full_scan_count * 20,
            std::to_string(r.full_scan_count) + " scan(s) x 20");

    if (r.has_filesort)   add("Filesort",    15, "unindexed ORDER BY");
    if (r.has_temp_table) add("Temp table",  15, "implicit materialization");

    if (r.max_nested_loop_depth > 0)
        add("Nested loop depth", r.max_nested_loop_depth * 5,
            "depth " + std::to_string(r.max_nested_loop_depth) + " x 5");

    if (r.join_buffer_count > 0)
        add("Join buffer", 10, "block nested loop join");

    if (r.total_cost > 1.0) {
        int cost_pts = std::min(static_cast<int>(std::log10(r.total_cost) * 4), 20);
        if (cost_pts > 0)
            add("Query cost", cost_pts,
                "log10(" + std::to_string(static_cast<int64_t>(r.total_cost)) + ") x 4");
    }

    r.score_factors    = std::move(factors);
    r.complexity_score = std::min(score, 100);
}

// ── dedup + sort warnings ─────────────────────────────────────────────────────

void sort_warnings(std::vector<PlanWarning>& v) {
    std::stable_sort(v.begin(), v.end(), [](const PlanWarning& a, const PlanWarning& b) {
        return static_cast<int>(a.severity) > static_cast<int>(b.severity);
    });
    std::set<std::string> seen;
    auto it = std::remove_if(v.begin(), v.end(), [&seen](const PlanWarning& w) {
        return !seen.insert(w.code + "|" + w.message).second;
    });
    v.erase(it, v.end());

    // Cap warnings list to prevent unbounded output
    static constexpr size_t kMaxWarnings = 50;
    if (v.size() > kMaxWarnings)
        v.resize(kMaxWarnings);
}

} // anonymous namespace

// ── public API ────────────────────────────────────────────────────────────────

void analyze_plan(AnalysisResult& result, const AnalyzerOptions& opts) {
    if (!result.root) return;

    result.total_cost     = result.root->cost.effective();
    result.estimated_rows = result.root->estimated_rows;

    walk_and_analyze(result, opts);

    sort_warnings(result.warnings);
    compute_score(result);
}

} // namespace pv
