#include "epa_report.h"
#include "index_advisor.h"
#include "plan_renderer.h"
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>

namespace pv {

// ── ANSI color codes ──────────────────────────────────────────────────────────
namespace ansi {
    static const char* RESET        = "\033[0m";
    static const char* DIM          = "\033[2m";
    static const char* BOLD_YELLOW  = "\033[1;33m";
    static const char* BOLD_GREEN   = "\033[1;32m";
    static const char* BOLD_WHITE   = "\033[1;37m";
    static const char* GREEN        = "\033[32m";
}

static constexpr size_t kMaxOutputCompact  =  512 * 1024;
static constexpr size_t kMaxOutputDetailed = 2048 * 1024;
static constexpr double kSmallTableRows    = 1000.0;

// ── Constructor ───────────────────────────────────────────────────────────────

EPAReport::EPAReport(int mode)
    : mode_(mode), use_colors_(mode == 2) {}

const char* EPAReport::C(const char* code) const {
    return use_colors_ ? code : "";
}

// ── Entry point ───────────────────────────────────────────────────────────────

std::string EPAReport::render(const AnalysisResult& result,
                               const TableMetaMap& meta) {
    buf_.clear();
    buf_.reserve(mode_ == 0 ? 65536 : 524288);

    if (mode_ == 0) render_compact(result, meta);
    else             render_detailed(result, meta);

    const size_t cap = (mode_ == 0) ? kMaxOutputCompact : kMaxOutputDetailed;
    if (buf_.size() > cap) {
        buf_.resize(cap - 48);
        buf_ += "\n[OUTPUT TRUNCATED]\n";
    }

    return buf_;
}

// ── MODE 0: compact CLI ───────────────────────────────────────────────────────

void EPAReport::render_compact(const AnalysisResult& r, const TableMetaMap& meta) {
    sline("cost=" + fmt_cost(r.total_cost) +
          "  rows=" + fmt_rows(r.estimated_rows) +
          "  score=" + std::to_string(r.complexity_score) + "/100");
    {
        std::string active;
        if (r.has_filesort)    active += " filesort";
        if (r.has_temp_table)  active += " tmp_table";
        if (r.has_nested_loop) active += " nested_loop";
        if (r.has_hash_join)   active += " hash_join";
        if (!active.empty()) sline("features:" + active);
    }
    nl();

    int shown = 0;
    for (const auto& w : r.warnings) {
        if (shown >= 5) break;
        bool is_warn = (w.severity != WarnSeverity::INFO);
        std::string pfx = is_warn ? "\xe2\x9a\xa0 " : "  ";
        std::string fix = w.suggestion.empty()
                          ? "" : " \xe2\x80\x94 " + w.suggestion;
        sline(pfx + risk_label(w.code) + fix);
        ++shown;
    }
    if (shown > 0) nl();

    if (!r.indexes.empty()) {
        sline("Recommended:");
        int n = 0;
        for (const auto& idx : r.indexes) {
            if (n >= 3) break;
            std::string cols;
            for (size_t i = 0; i < idx.key_cols.size(); ++i) {
                if (i) cols += ", ";
                cols += idx.key_cols[i];
            }
            sline("  " + std::to_string(++n) + ". " + idx.table +
                  " (" + cols + ")");
        }
        nl();
    }

    sline("EXPLAIN estimates only. Validate with EXPLAIN ANALYZE.");
}

// ── MODE 1/2: structured report ───────────────────────────────────────────────

void EPAReport::render_detailed(const AnalysisResult& r, const TableMetaMap& meta) {
    // Plan tree diagram
    if (r.root) {
        RenderOptions ro;
        ro.use_colors    = use_colors_;
        ro.show_summary  = false;
        ro.show_insights = false;
        ro.show_indexes  = false;
        PlanRenderer tree_render(ro);
        buf_ += tree_render.render(r);
    }

    render_plan_stats(r);
    render_execution_summary(r);
    render_optimization_suggestions(r, meta);
    render_safety_note();
}

// ── Plan stats block (inline after tree) ─────────────────────────────────────

void EPAReport::render_plan_stats(const AnalysisResult& r) {
    std::vector<std::string> flags;
    if (r.has_filesort)   flags.push_back("Filesort");
    if (r.has_temp_table) flags.push_back("Temporary table");
    if (r.has_hash_join)  flags.push_back("Hash join");

    std::string line = "  ";
    if (!flags.empty()) {
        for (size_t i = 0; i < flags.size(); ++i) {
            if (i) line += "  |  ";
            line += C(ansi::BOLD_YELLOW) + flags[i] + C(ansi::RESET);
        }
        line += "  |  ";
    }
    line += std::string("Cost: ") + C(ansi::GREEN) + fmt_cost(r.total_cost) + C(ansi::RESET);
    line += std::string("  |  Rows: ") + C(ansi::GREEN) + fmt_rows(r.estimated_rows) + C(ansi::RESET);

    sline(line);
    nl();
}

// ── Execution Summary ─────────────────────────────────────────────────────────

void EPAReport::render_execution_summary(const AnalysisResult& r) {
    section("Execution Summary");

    std::string para;

    // Join type + table count
    if (r.table_count > 1) {
        if (r.has_hash_join && !r.has_nested_loop)
            para += "The plan uses a hash join across " +
                    std::to_string(r.table_count) + " tables. ";
        else
            para += "The plan executes a nested loop join across " +
                    std::to_string(r.table_count) + " tables. ";
    } else {
        para += "The plan scans a single table. ";
    }

    // Access pattern summary
    auto tables = collect_tables(r);
    int large_scans = 0;
    int small_scans = 0;
    for (auto* ta : tables) {
        if (ta->access_type == AccessType::ALL) {
            if (ta->rows_examined_per_scan < kSmallTableRows) ++small_scans;
            else ++large_scans;
        }
    }

    if (large_scans == 0 && small_scans == 0 && !tables.empty())
        para += "All table accesses use index-based lookups. ";
    else if (large_scans == 0 && small_scans > 0)
        para += "Full table scan" + std::string(small_scans > 1 ? "s" : "") +
                " on small table" + (small_scans > 1 ? "s" : "") +
                " — expected and efficient at this scale. ";
    else if (large_scans == 1 && static_cast<int>(tables.size()) > 2)
        para += "Most accesses are index-driven; one full table scan is present. ";
    else if (large_scans == 1)
        para += "One full table scan is present. ";
    else if (large_scans > 1)
        para += std::to_string(large_scans) + " full table scans are present. ";

    // Expensive operations
    std::vector<std::string> ops;
    if (r.has_filesort)   ops.push_back("filesort for ORDER BY");
    if (r.has_temp_table) ops.push_back("temporary table for GROUP BY");

    if (ops.size() == 1) {
        para += "The execution includes a " + ops[0] + ". ";
    } else if (ops.size() >= 2) {
        para += "The execution includes a " + ops[0];
        for (size_t i = 1; i < ops.size(); ++i)
            para += " and a " + ops[i];
        para += ". ";
    }

    // Efficiency judgment
    if (r.complexity_score < 30)
        para += "Execution is efficient at the observed data scale.";
    else if (r.complexity_score < 60)
        para += "Execution is moderately complex; "
                "sorting and aggregation overhead may be acceptable depending on data volume.";
    else
        para += "Execution carries significant overhead — optimization review recommended.";

    sline(para);
    nl();
}

// ── Optimization suggestions ──────────────────────────────────────────────────

void EPAReport::render_optimization_suggestions(const AnalysisResult& r,
                                                 const TableMetaMap& meta) {
    section("Optimization Suggestions");

    int count = 0;

    // From index advisor (highest-priority first, max 3)
    for (const auto& idx : r.indexes) {
        if (count >= 3) break;
        ++count;

        sline("  " + std::to_string(count) + ". " + idx.reason);

        if (!idx.key_cols.empty()) {
            std::string cols;
            for (size_t i = 0; i < idx.key_cols.size(); ++i) {
                if (i) cols += ", ";
                cols += idx.key_cols[i];
            }
            sline("     " + std::string(C(ansi::DIM)) +
                  "ALTER TABLE " + idx.table +
                  " ADD INDEX (" + cols + ");" +
                  C(ansi::RESET));
        }

        if (!idx.estimated_improvement.empty())
            sline("     " + std::string(C(ansi::BOLD_GREEN)) +
                  idx.estimated_improvement + C(ansi::RESET));
    }

    // Fall back to top warnings if no index recommendations
    if (count == 0) {
        for (const auto& w : r.warnings) {
            if (count >= 3) break;
            if (w.severity != WarnSeverity::INFO && !w.suggestion.empty()) {
                ++count;
                sline("  " + std::to_string(count) + ". " + w.suggestion);
            }
        }
    }

    if (count == 0)
        sline("  No critical optimizations required.");

    nl();
}

// ── Safety note ───────────────────────────────────────────────────────────────

void EPAReport::render_safety_note() {
    section("Safety Note");
    sline("  EXPLAIN output reflects optimizer estimates and may differ from actual runtime behavior.");
    sline("  Validate with EXPLAIN ANALYZE on representative workloads before applying changes.");
    nl();
}

// ── Collector ─────────────────────────────────────────────────────────────────

std::vector<const TableAccess*> EPAReport::collect_tables(const AnalysisResult& r) {
    std::vector<const TableAccess*> out;
    if (!r.root) return out;

    std::vector<const PlanNode*> stack;
    stack.reserve(64);
    stack.push_back(r.root.get());

    while (!stack.empty()) {
        const PlanNode* node = stack.back();
        stack.pop_back();

        if (node->type == NodeType::TABLE && node->table) {
            const auto& ta = *node->table;
            if (!ta.table_name.empty() && ta.table_name[0] != '<')
                out.push_back(&ta);
        }

        const size_t n = node->children.size();
        for (int i = static_cast<int>(n) - 1; i >= 0; --i)
            stack.push_back(node->children[i].get());
    }
    return out;
}

// ── Formatting helpers ────────────────────────────────────────────────────────

std::string EPAReport::risk_label(const std::string& code) {
    if (code == "FULL_TABLE_SCAN")       return "Full table scan";
    if (code == "FILESORT")              return "Filesort";
    if (code == "TMP_TABLE")             return "Temporary table";
    if (code == "LOW_FILTER")            return "Low filter ratio";
    if (code == "VERY_LOW_FILTER")       return "Very low filter ratio";
    if (code == "NON_COVERING_INDEX")    return "Non-covering index";
    if (code == "CARDINALITY_EXPLOSION") return "Cardinality explosion";
    if (code == "JOIN_ORDER")            return "Suboptimal join order";
    if (code == "JOIN_NO_INDEX")         return "Join without indexes";
    std::string out;
    bool cap = true;
    for (char c : code) {
        if (c == '_')  { out += ' '; cap = true; }
        else if (cap)  { out += static_cast<char>(std::toupper(static_cast<unsigned char>(c))); cap = false; }
        else           { out += static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
    }
    return out;
}


std::string EPAReport::fmt_rows(double r) {
    if (r < 0.0)    return "-";
    if (r >= 1.0e9) return std::to_string(static_cast<int64_t>(r / 1.0e9)) + "B";
    if (r >= 1.0e6) return std::to_string(static_cast<int64_t>(r / 1.0e6)) + "M";
    if (r >= 1.0e3) return std::to_string(static_cast<int64_t>(r / 1.0e3)) + "K";
    return std::to_string(static_cast<int64_t>(r));
}

std::string EPAReport::fmt_cost(double c) {
    if (c >= 1.0e9) return std::to_string(static_cast<int64_t>(c / 1.0e9)) + "G";
    if (c >= 1.0e6) return std::to_string(static_cast<int64_t>(c / 1.0e6)) + "M";
    if (c >= 1.0e3) return std::to_string(static_cast<int64_t>(c / 1.0e3)) + "K";
    std::ostringstream o;
    o << std::fixed << std::setprecision(1) << c;
    return o.str();
}

std::string EPAReport::trunc(const std::string& s, size_t max) {
    return s.size() <= max ? s : s.substr(0, max - 1) + "~";
}

// ── Output helpers ────────────────────────────────────────────────────────────

void EPAReport::sline(const std::string& s) { buf_ += s; buf_ += '\n'; }
void EPAReport::nl()                        { buf_ += '\n'; }

void EPAReport::section(const char* title) {
    nl();
    buf_ += C(ansi::BOLD_WHITE);
    buf_ += title;
    buf_ += C(ansi::RESET);
    buf_ += '\n';
    buf_ += C(ansi::DIM);
    buf_ += std::string(std::strlen(title), '-');
    buf_ += C(ansi::RESET);
    buf_ += '\n';
}

} // namespace pv
