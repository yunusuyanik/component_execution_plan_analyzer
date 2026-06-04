#include "plan_renderer.h"
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pv {

// ── ANSI color constants ─────────────────────────────────────────────────────

namespace ansi {
    static const char* RESET   = "\033[0m";
    static const char* BOLD    = "\033[1m";
    static const char* DIM     = "\033[2m";
    static const char* YELLOW  = "\033[33m";
    static const char* GREEN   = "\033[32m";
    static const char* CYAN    = "\033[36m";
    static const char* BLUE    = "\033[34m";
    static const char* MAGENTA = "\033[35m";
    static const char* WHITE   = "\033[97m";
    static const char* BR_RED  = "\033[91m";
    static const char* BR_YEL  = "\033[93m";
    static const char* BR_GRN  = "\033[92m";
    static const char* BR_CYN  = "\033[96m";
}

// ── box drawing ─────────────────────────────────────────────────────────────

static const char* TEE    = "├──";   // ├── (U+251C U+2500 U+2500)
static const char* CORNER = "└──";   // └── (U+2514 U+2500 U+2500)
static const char* PIPE   = "│  ";   // │   (U+2502 space space)
static const char* SPACE3 = "   ";   // three spaces (continuation after last)

// ── PlanRenderer ────────────────────────────────────────────────────────────

PlanRenderer::PlanRenderer(RenderOptions opts)
    : opts_(std::move(opts)) {}

std::string PlanRenderer::render(const AnalysisResult& result) {
    buf_.clear();
    buf_.reserve(16384);

    if (opts_.show_summary)  renderSummary(result);
    if (result.root)         {
        header("EXECUTION PLAN");
        if (result.root->children.size() == 1 &&
            result.root->type == NodeType::ROOT) {
            // Skip root wrapper if it just holds one child
            renderTree(*result.root->children[0], "", true);
        } else {
            renderTree(*result.root, "", true);
        }
        nl();
    }
    if (opts_.show_insights) renderInsights(result);
    if (opts_.show_indexes)  renderIndexes(result);

    return buf_;
}

// ── Summary ─────────────────────────────────────────────────────────────────

void PlanRenderer::renderSummary(const AnalysisResult& result) {
    header("QUERY PLAN SUMMARY");

    // Warnings list
    if (result.warnings.empty()) {
        line(col(ansi::BR_GRN) + "  ✓ No significant optimizer issues detected" + col(ansi::RESET));
    } else {
        for (const auto& w : result.warnings) {
            const char* sym   = warn_severity_symbol(w.severity);
            const char* color = warn_severity_ansi(w.severity);
            line(std::string("  ") + col(color) + sym + " " + w.message + col(ansi::RESET));
        }
    }

    nl();

    // Metrics
    std::string cost_str = fmtCost(result.total_cost);
    std::string rows_str = fmtRows(result.estimated_rows);

    line("  Estimated Query Cost  : " + col(ansi::BOLD) + cost_str + col(ansi::RESET));
    line("  Estimated Output Rows : " + col(ansi::BOLD) + rows_str + col(ansi::RESET));

    // Cost breakdown by dimension
    const auto& cb = result.cost_breakdown;
    if (cb.worst_read_cost > 0 || cb.worst_prefix_cost > 0 || cb.worst_eval_cost > 0) {
        if (cb.worst_read_cost > 0)
            line("  Highest Read Cost     : " +
                 col(ansi::BR_YEL) + fmtCost(cb.worst_read_cost) + col(ansi::RESET) +
                 "  (" + cb.worst_read_label + ")");
        if (cb.worst_prefix_cost > 0)
            line("  Highest Prefix Cost   : " +
                 col(ansi::BR_YEL) + fmtCost(cb.worst_prefix_cost) + col(ansi::RESET) +
                 "  (" + cb.worst_prefix_label + ")");
        if (cb.worst_eval_cost > 0)
            line("  Highest Eval Cost     : " +
                 col(ansi::YELLOW) + fmtCost(cb.worst_eval_cost) + col(ansi::RESET) +
                 "  (" + cb.worst_eval_label + ")");
        if (cb.max_expansion > 1.0)
            line("  Max Row Amplification : " +
                 col(ansi::BR_YEL) + fmtRows(cb.max_expansion) + "×" + col(ansi::RESET) +
                 "  (" + cb.max_expansion_label + ")");
    }

    // Complexity score with heatmap color and factor breakdown
    {
        int sc = result.complexity_score;
        const char* sc_color = sc >= 70 ? ansi::BR_RED
                             : sc >= 40 ? ansi::BR_YEL
                             :            ansi::BR_GRN;
        line("  Complexity Score      : " +
             col(sc_color) + std::to_string(sc) + "/100" + col(ansi::RESET));

        if (!result.score_factors.empty()) {
            for (const auto& f : result.score_factors) {
                std::string factor_line = "    +" + std::to_string(f.points) +
                    "  " + col(ansi::DIM) + f.name;
                if (!f.detail.empty()) factor_line += "  [" + f.detail + "]";
                factor_line += col(ansi::RESET);
                line(factor_line);
            }
        }
    }

    // Active features
    {
        std::string flags;
        if (result.has_filesort)    flags += " filesort";
        if (result.has_temp_table)  flags += " tmp_table";
        if (result.has_nested_loop) flags += " nested_loop";
        if (result.has_hash_join)   flags += " hash_join";
        if (!flags.empty())
            line("  Active Features       :" + col(ansi::DIM) + flags + col(ansi::RESET));
    }

    nl();
}

// ── Tree rendering ───────────────────────────────────────────────────────────

void PlanRenderer::renderTree(const PlanNode& node,
                               const std::string& prefix,
                               bool is_last) {
    // ── node header line ────────────────────────────────────────────────────
    std::string connector = is_last ? CORNER : TEE;
    std::string child_pfx = prefix + (is_last ? SPACE3 : PIPE);

    // Build the node label line
    std::string lbl    = nodeLabel(node);
    std::string clr    = accessTypeColor(node);
    std::string cost_s = nodeCostStr(node);
    std::string row_s  = nodeRowStr(node);

    // Inline warning count
    int warn_cnt = 0;
    WarnSeverity worst_sev = WarnSeverity::INFO;
    for (const auto& w : node.warnings) {
        ++warn_cnt;
        if (static_cast<int>(w.severity) > static_cast<int>(worst_sev))
            worst_sev = w.severity;
    }

    std::string warn_badge;
    if (warn_cnt > 0 && opts_.show_warnings) {
        warn_badge = " " + col(warn_severity_ansi(worst_sev)) +
                     "[" + warn_severity_symbol(worst_sev) + " " +
                     std::to_string(warn_cnt) + "]" + col(ansi::RESET);
    }

    // Metrics inline
    std::string metrics;
    if (!opts_.compact_mode) {
        if (opts_.show_costs && !cost_s.empty())
            metrics += "  cost=" + col(ansi::CYAN) + cost_s + col(ansi::RESET);
        if (opts_.show_rows && !row_s.empty())
            metrics += "  rows=" + col(ansi::CYAN) + row_s + col(ansi::RESET);
        if (opts_.show_filtered && node.table && node.table->filtered < 100.0) {
            metrics += "  filtered=" + col(ansi::YELLOW) +
                       fmtPct(node.table->filtered) + col(ansi::RESET);
        }
    }

    if (prefix.empty()) {
        // Root node — no connector
        line(col(clr) + lbl + col(ansi::RESET) + metrics + warn_badge);
    } else {
        line(prefix + connector + " " + col(clr) + lbl + col(ansi::RESET) + metrics + warn_badge);
    }

    // ── node details (compact: skip) ────────────────────────────────────────
    if (!opts_.compact_mode) {
        renderNodeDetail(node, child_pfx);
    }

    // ── children ────────────────────────────────────────────────────────────
    for (size_t i = 0; i < node.children.size(); ++i) {
        bool last_child = (i == node.children.size() - 1);
        renderTree(*node.children[i], child_pfx, last_child);
    }
}

void PlanRenderer::renderNodeDetail(const PlanNode& node,
                                     const std::string& child_prefix) {
    if (!node.table) return;
    const auto& ta = *node.table;

    auto detail = [&](const std::string& key, const std::string& val,
                      const char* clr = nullptr) {
        std::string line_str = child_prefix + "   " +
            col(ansi::DIM) + key + ": " + col(ansi::RESET);
        if (clr) line_str += col(clr);
        line_str += val;
        if (clr) line_str += col(ansi::RESET);
        line(line_str);
    };

    if (!ta.key.empty()) {
        std::string key_str = ta.key;
        if (!ta.used_key_parts.empty()) {
            key_str += " (";
            for (size_t i = 0; i < ta.used_key_parts.size(); ++i) {
                if (i) key_str += ", ";
                key_str += ta.used_key_parts[i];
            }
            key_str += ")";
        }
        if (!ta.key_length.empty()) key_str += " len=" + ta.key_length;
        detail("key", key_str, ta.using_index ? ansi::BR_GRN : ansi::CYAN);
    }

    if (!ta.ref.empty()) {
        std::string refs;
        for (size_t i = 0; i < ta.ref.size(); ++i) {
            if (i) refs += ", ";
            refs += ta.ref[i];
        }
        detail("ref", refs);
    }

    if (opts_.show_extra) {
        std::vector<std::string> extras;
        if (ta.using_index)           extras.push_back("Using index (covering)");
        if (ta.using_index_condition) extras.push_back("Using ICP");
        if (ta.using_mrr)             extras.push_back("Using MRR");
        if (ta.using_join_buffer && !ta.join_buffer_type.empty())
            extras.push_back("Using join buffer (" + ta.join_buffer_type + ")");
        if (ta.using_filesort)        extras.push_back("Using filesort");
        if (ta.using_temporary)       extras.push_back("Using temporary table");
        if (!extras.empty()) {
            std::string v;
            for (size_t i = 0; i < extras.size(); ++i) {
                if (i) v += "; ";
                v += extras[i];
            }
            detail("extra", v, ansi::YELLOW);
        }
        if (!ta.attached_condition.empty()) {
            std::string cond = ta.attached_condition;
            if (cond.size() > 80) cond = cond.substr(0, 77) + "...";
            detail("where", cond, ansi::DIM);
        }
    }

    // Per-node inline warnings
    if (opts_.show_warnings) {
        for (const auto& w : node.warnings) {
            std::string warn_line = child_prefix + "   " +
                col(warn_severity_ansi(w.severity)) +
                warn_severity_symbol(w.severity) + " " + w.message +
                col(ansi::RESET);
            line(warn_line);
        }
    }
}

// ── Insights ────────────────────────────────────────────────────────────────

void PlanRenderer::renderInsights(const AnalysisResult& result) {
    if (result.warnings.empty()) return;
    header("OPTIMIZER INSIGHTS");

    for (const auto& w : result.warnings) {
        std::string bullet = "  " + col(warn_severity_ansi(w.severity)) +
                             warn_severity_symbol(w.severity) +
                             " [" + w.code + "]" +
                             col(ansi::RESET) + " " + w.message;
        line(bullet);
        if (!w.detail.empty())
            line("      " + col(ansi::DIM) + w.detail + col(ansi::RESET));
        if (!w.suggestion.empty())
            line("      " + col(ansi::BR_GRN) + "→ " + w.suggestion + col(ansi::RESET));
        nl();
    }
}

// ── Index Recommendations ────────────────────────────────────────────────────

void PlanRenderer::renderIndexes(const AnalysisResult& result) {
    if (result.indexes.empty()) return;
    header("INDEX RECOMMENDATIONS");

    int n = 1;
    for (const auto& idx : result.indexes) {
        // Confidence color
        const char* conf_color = (idx.confidence == IndexConfidence::HIGH)   ? ansi::BR_GRN
                               : (idx.confidence == IndexConfidence::MEDIUM)  ? ansi::BR_YEL
                               :                                                ansi::DIM;

        line("  " + col(ansi::BOLD) + std::to_string(n++) + ". " +
             idx.table + col(ansi::RESET) +
             "  [" + col(conf_color) + confidence_name(idx.confidence) + col(ansi::RESET) + "]" +
             "  (priority: " + col(ansi::CYAN) +
             std::to_string(static_cast<int>(idx.priority)) + col(ansi::RESET) + ")");

        line("     " + col(ansi::DIM) + idx.reason + col(ansi::RESET));

        if (!idx.estimated_improvement.empty())
            line("     " + col(ansi::BR_GRN) + "Impact: " +
                 idx.estimated_improvement + col(ansi::RESET));

        nl();
        if (!idx.ddl.empty()) {
            std::istringstream ss(idx.ddl);
            std::string dl;
            while (std::getline(ss, dl)) {
                line("     " + col(ansi::BR_CYN) + dl + col(ansi::RESET));
            }
        }
        nl();
    }
}

// ── Utilities ────────────────────────────────────────────────────────────────

void PlanRenderer::hline(char fill, int width) {
    buf_ += std::string(static_cast<size_t>(width), fill) + "\n";
}

void PlanRenderer::header(const std::string& title, char fill) {
    const int width = 60;
    hline(fill, width);
    std::string padded = " " + title + " ";
    int lpad = (width - static_cast<int>(padded.size())) / 2;
    if (lpad < 0) lpad = 0;
    buf_ += std::string(static_cast<size_t>(lpad), fill) + col(ansi::BOLD) +
            padded + col(ansi::RESET) +
            std::string(static_cast<size_t>(width - lpad - padded.size()), fill) + "\n";
    hline(fill, width);
}

void PlanRenderer::emit(const std::string& s) { buf_ += s; }
void PlanRenderer::line(const std::string& s)  { buf_ += s + "\n"; }
void PlanRenderer::nl()                        { buf_ += "\n"; }

std::string PlanRenderer::col(const char* c) const {
    if (!opts_.use_colors || !c) return {};
    return c;
}

std::string PlanRenderer::col(const std::string& c) const {
    if (!opts_.use_colors || c.empty()) return {};
    return c;
}

std::string PlanRenderer::bold(const std::string& s) const {
    return col(ansi::BOLD) + s + col(ansi::RESET);
}

// ── Node display helpers ─────────────────────────────────────────────────────

std::string PlanRenderer::nodeLabel(const PlanNode& node) const {
    if (!node.label.empty() && node.type != NodeType::TABLE)
        return node.label;

    if (node.type == NodeType::TABLE && node.table) {
        const auto& ta = *node.table;
        std::string name = ta.alias.empty() ? ta.table_name : ta.alias;
        std::string access = access_type_name(ta.access_type);
        if (ta.access_type == AccessType::ALL)
            return "Table Scan  " + name;
        if (!ta.key.empty())
            return access + "  " + name + " [" + ta.key + "]";
        return access + "  " + name;
    }

    if (!node.label.empty()) return node.label;
    return node_type_name(node.type);
}

std::string PlanRenderer::nodeCostStr(const PlanNode& node) const {
    double c = node.cost.effective();
    if (c <= 0.0) return {};
    return fmtCost(c);
}

std::string PlanRenderer::nodeRowStr(const PlanNode& node) const {
    double r = node.estimated_rows;
    if (r <= 0.0 && node.table)
        r = node.table->rows_produced_per_join;
    if (r <= 0.0) return {};
    return fmtRows(r);
}

std::string PlanRenderer::accessTypeColor(const PlanNode& node) const {
    if (!opts_.use_colors) return {};
    if (node.type == NodeType::TABLE && node.table) {
        switch (node.table->access_type) {
            case AccessType::ALL:   return ansi::BR_RED;
            case AccessType::INDEX: return ansi::YELLOW;
            case AccessType::RANGE: return ansi::BR_YEL;
            case AccessType::REF:
            case AccessType::REF_OR_NULL:
            case AccessType::INDEX_MERGE:   return ansi::BR_GRN;
            case AccessType::EQ_REF:
            case AccessType::CONST:
            case AccessType::SYSTEM: return ansi::GREEN;
            default: break;
        }
    }
    if (node.type == NodeType::NESTED_LOOP) return ansi::MAGENTA;
    if (node.type == NodeType::HASH_JOIN)   return ansi::BLUE;
    if (node.type == NodeType::SORT)        return ansi::YELLOW;
    if (node.type == NodeType::MATERIALIZE) return ansi::CYAN;
    if (node.type == NodeType::GROUP_BY)    return ansi::CYAN;
    return ansi::WHITE;
}

std::string PlanRenderer::severityColor(WarnSeverity s) const {
    return col(warn_severity_ansi(s));
}

std::string PlanRenderer::fmtCost(double c) const {
    if (c >= 1e9)  return std::to_string(static_cast<int64_t>(c / 1e9))  + "G";
    if (c >= 1e6)  return std::to_string(static_cast<int64_t>(c / 1e6))  + "M";
    if (c >= 1e3)  return std::to_string(static_cast<int64_t>(c / 1e3))  + "K";
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << c;
    return oss.str();
}

std::string PlanRenderer::fmtRows(double r) const {
    if (r >= 1e12) return std::to_string(static_cast<int64_t>(r / 1e9)) + "B";
    if (r >= 1e9)  return std::to_string(static_cast<int64_t>(r / 1e9)) + "B";
    if (r >= 1e6)  return std::to_string(static_cast<int64_t>(r / 1e6)) + "M";
    if (r >= 1e3)  return std::to_string(static_cast<int64_t>(r / 1e3)) + "K";
    return std::to_string(static_cast<int64_t>(r));
}

std::string PlanRenderer::fmtPct(double p) const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << p << "%";
    return oss.str();
}

} // namespace pv
