#include "index_advisor.h"
#include <algorithm>
#include <sstream>
#include <set>
#include <cctype>
#include <cmath>

namespace pv {

namespace {

// ── deterministic scoring model ───────────────────────────────────────────────
//
// SCORE = access_penalty + rows_penalty + predicate_penalty + sort_penalty
//                        - confidence_bonus
//
// HIGH   >= 8  (recommend with confidence)
// MEDIUM  5-7  (recommend, note uncertainty)
// LOW     3-4  (informational only)
// SUPPRESS < 3 (omit — noise)

static int access_penalty(AccessType t) {
    switch (t) {
        case AccessType::ALL:          return 10;
        case AccessType::INDEX:        return 7;
        case AccessType::RANGE:        return 3;
        case AccessType::REF:
        case AccessType::REF_OR_NULL:  return 1;
        default:                       return 0;
    }
}

static int rows_penalty(double rows) {
    if (rows <= 0.0) return 0;
    return static_cast<int>(std::min(5.0, std::floor(std::log10(rows + 1.0))));
}

// filtered: MySQL's "filtered" percentage (0-100)
static int predicate_penalty(double filtered) {
    if (filtered <= 0.0)   return 0;
    if (filtered < 10.0)   return 4;
    if (filtered < 30.0)   return 2;
    if (filtered < 70.0)   return 1;
    return 0;
}

static int sort_penalty(bool filesort, bool tmp_table) {
    return (filesort ? 3 : 0) + (tmp_table ? 2 : 0);
}

static int confidence_bonus(const TableAccess& ta) {
    if (ta.access_type == AccessType::EQ_REF ||
        ta.access_type == AccessType::CONST  ||
        ta.access_type == AccessType::SYSTEM)   return 20; // suppress entirely
    if (ta.using_index)                          return 3;  // already covering
    return 0;
}

static IndexConfidence score_to_confidence(int score) {
    if (score >= 8) return IndexConfidence::HIGH;
    if (score >= 5) return IndexConfidence::MEDIUM;
    return IndexConfidence::LOW;
}

static bool should_suppress(const TableAccess& ta, int score) {
    if (score < 3) return true;
    // Small table: suppress unless filesort makes an ORDER BY index worthwhile
    if (ta.rows_examined_per_scan < 1000.0 && !ta.using_filesort) return true;
    if (ta.access_type == AccessType::EQ_REF ||
        ta.access_type == AccessType::CONST  ||
        ta.access_type == AccessType::SYSTEM) return true;
    return false;
}

// ── condition parsing helpers ─────────────────────────────────────────────────

std::vector<std::string> extract_predicate_columns(const std::string& cond) {
    std::vector<std::string> cols;
    std::string cur;
    bool in_backtick = false;

    for (size_t i = 0; i < cond.size(); ++i) {
        char c = cond[i];
        if (c == '`') {
            if (!in_backtick) {
                in_backtick = true;
                cur.clear();
            } else {
                in_backtick = false;
                if (!cur.empty()) {
                    size_t j = i + 1;
                    while (j < cond.size() && cond[j] == ' ') ++j;
                    if (!(j < cond.size() && cond[j] == '.'))
                        cols.push_back(cur);
                }
            }
        } else if (in_backtick) {
            cur += c;
        }
    }
    return cols;
}

bool is_equality_op(const std::string& cond, const std::string& col) {
    auto pos = cond.find(col + "`");
    if (pos == std::string::npos) return true;
    pos += col.size() + 1;
    while (pos < cond.size() && cond[pos] == ' ') ++pos;
    if (pos < cond.size()) {
        char op = cond[pos];
        if (op == '<' || op == '>') return false;
    }
    return true;
}

// ── DDL helpers ───────────────────────────────────────────────────────────────

std::string make_ddl(const IndexRecommendation& rec) {
    if (rec.table.empty() || rec.key_cols.empty()) return {};
    std::ostringstream oss;
    oss << "CREATE INDEX " << rec.index_name << "\n  ON " << rec.table << " (";
    for (size_t i = 0; i < rec.key_cols.size(); ++i) {
        if (i) oss << ", ";
        oss << rec.key_cols[i];
    }
    oss << ");";
    return oss.str();
}

std::string safe_index_name(const std::string& table,
                              const std::vector<std::string>& cols,
                              const std::string& suffix = "") {
    std::string name = "idx_" + table;
    for (const auto& c : cols) {
        name += "_" + c;
        if (name.size() > 55) { name += "_etc"; break; }
    }
    if (!suffix.empty()) name += "_" + suffix;
    for (char& ch : name)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_')
            ch = '_';
    return name;
}

std::string join_cols(const std::vector<std::string>& cols,
                       const std::string& sep = ", ") {
    std::string out;
    for (size_t i = 0; i < cols.size(); ++i) {
        if (i) out += sep;
        out += cols[i];
    }
    return out;
}

// ── advisor per node ──────────────────────────────────────────────────────────

void advise_node(const PlanNode& node, std::vector<IndexRecommendation>& recs,
                  std::set<std::string>& seen) {
    if (recs.size() >= 10) return; // hard cap
    if (node.type != NodeType::TABLE || !node.table) return;
    const auto& ta = *node.table;
    if (ta.table_name.empty() || ta.table_name[0] == '<') return;

    // Compute base score
    int score = access_penalty(ta.access_type)
              + rows_penalty(ta.rows_examined_per_scan)
              + predicate_penalty(ta.filtered)
              + sort_penalty(ta.using_filesort, ta.using_temporary)
              - confidence_bonus(ta);

    if (should_suppress(ta, score)) return;

    IndexConfidence conf = score_to_confidence(score);
    double priority      = static_cast<double>(score);

    // ── Case 1: Full table scan with filter condition ──────────────────────────
    if (ta.access_type == AccessType::ALL && !ta.attached_condition.empty()) {
        auto pred_cols = extract_predicate_columns(ta.attached_condition);
        if (pred_cols.empty()) return;

        std::vector<std::string> eq_cols, range_cols;
        std::set<std::string> col_set;
        for (const auto& col : pred_cols) {
            if (col_set.count(col)) continue;
            col_set.insert(col);
            if (is_equality_op(ta.attached_condition, col))
                eq_cols.push_back(col);
            else
                range_cols.push_back(col);
        }
        if (eq_cols.empty() && range_cols.empty()) return;

        // Equality columns first (leftmost prefix), range column last
        std::vector<std::string> key_cols;
        key_cols.insert(key_cols.end(), eq_cols.begin(), eq_cols.end());
        key_cols.insert(key_cols.end(), range_cols.begin(), range_cols.end());

        // Add up to 3 covering columns from used_columns not already in key
        std::set<std::string> key_set(key_cols.begin(), key_cols.end());
        int covering_added = 0;
        for (const auto& col : ta.used_columns) {
            if (!key_set.count(col) && covering_added < 3) {
                key_cols.push_back(col);
                key_set.insert(col);
                ++covering_added;
            }
        }

        std::string ikey = ta.table_name + "|" + safe_index_name(ta.table_name, key_cols);
        if (seen.count(ikey)) return;
        seen.insert(ikey);

        IndexRecommendation rec;
        rec.table      = ta.table_name;
        rec.key_cols   = key_cols;
        rec.index_name = safe_index_name(ta.table_name, key_cols);
        rec.reason     = "Full table scan on " + ta.table_name + " (~" +
                         std::to_string(static_cast<int64_t>(ta.rows_examined_per_scan)) +
                         " rows) with WHERE predicate";
        rec.priority   = priority + ta.rows_examined_per_scan / 1000.0;
        rec.confidence = conf;

        std::string imp = "Eliminates full table scan (~" +
            std::to_string(static_cast<int64_t>(ta.rows_examined_per_scan)) +
            " rows -> selective range scan)";
        if (ta.using_filesort) imp += "; may also eliminate filesort";
        rec.estimated_improvement = imp;
        rec.ddl = make_ddl(rec);
        recs.push_back(std::move(rec));
        return;
    }

    // ── Case 2: REF/RANGE with filesort — extend index to cover ORDER BY ───────
    if ((ta.access_type == AccessType::REF || ta.access_type == AccessType::RANGE)
        && ta.using_filesort && !ta.key.empty()) {

        std::string ikey = ta.table_name + "|filesort_ext|" + ta.key;
        if (seen.count(ikey)) return;
        seen.insert(ikey);

        std::vector<std::string> base_cols = ta.used_key_parts;
        std::string ext_name = ta.key + "_ord";
        for (char& ch : ext_name)
            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') ch = '_';

        std::ostringstream ddl;
        ddl << "-- Extend existing index '" << ta.key << "' on " << ta.table_name
            << " to cover ORDER BY:\n";
        ddl << "CREATE INDEX " << ext_name << "\n";
        ddl << "  ON " << ta.table_name << " (";
        ddl << join_cols(base_cols);
        if (!base_cols.empty()) ddl << ", ";
        ddl << "<add ORDER BY column(s) here>);\n";
        ddl << "-- Then: DROP INDEX " << ta.key << " ON " << ta.table_name << ";";

        IndexRecommendation rec;
        rec.table      = ta.table_name;
        rec.key_cols   = base_cols;
        rec.index_name = ext_name;
        rec.reason     = "Index " + ta.key + " on " + ta.table_name +
                         " used for join/range but filesort still occurs; "
                         "extend to include ORDER BY column(s)";
        rec.priority   = priority + ta.rows_produced_per_join / 1000.0 + 10.0;
        rec.confidence = IndexConfidence::HIGH;
        rec.estimated_improvement =
            "Eliminates filesort on ~" +
            std::to_string(static_cast<int64_t>(ta.rows_produced_per_join)) + " rows";
        rec.ddl = ddl.str();
        recs.push_back(std::move(rec));
        return;
    }

    // ── Case 3: Non-covering index — extend to covering composite ─────────────
    if (!ta.key.empty() && !ta.using_index
        && ta.access_type != AccessType::ALL && ta.access_type != AccessType::INDEX
        && !ta.used_columns.empty() && !ta.used_key_parts.empty()) {

        std::set<std::string> key_set(ta.used_key_parts.begin(), ta.used_key_parts.end());
        std::vector<std::string> outside;
        for (const auto& col : ta.used_columns)
            if (!key_set.count(col)) outside.push_back(col);

        double ratio = outside.empty() ? 0.0 :
            static_cast<double>(outside.size()) /
            static_cast<double>(ta.used_columns.size());
        if (ratio < 0.5) return;

        std::string ikey = ta.table_name + "|noncov|" + ta.key;
        if (seen.count(ikey)) return;
        seen.insert(ikey);

        std::vector<std::string> key_cols = ta.used_key_parts;
        int extra = 0;
        for (const auto& col : outside) {
            if (extra >= 4) break;
            key_cols.push_back(col);
            ++extra;
        }

        IndexRecommendation rec;
        rec.table      = ta.table_name;
        rec.key_cols   = key_cols;
        rec.index_name = safe_index_name(ta.table_name, key_cols, "cov");
        rec.reason     = "Index " + ta.key + " on " + ta.table_name +
                         " is non-covering; " + std::to_string(outside.size()) +
                         " selected column(s) require table row lookups";
        rec.priority   = priority + (ta.rows_produced_per_join * outside.size()) / 5000.0;
        rec.confidence = conf;
        rec.estimated_improvement =
            "Converts " + ta.key + " to a covering index; eliminates table "
            "row lookups for " + std::to_string(outside.size()) + " column(s)";
        rec.ddl = make_ddl(rec);
        recs.push_back(std::move(rec));
        return;
    }

    // ── Case 4: Full index scan with predicate — composite may enable range ────
    if (ta.access_type == AccessType::INDEX && !ta.attached_condition.empty()
        && !ta.key.empty()) {
        auto pred_cols = extract_predicate_columns(ta.attached_condition);
        if (pred_cols.empty()) return;

        std::string ikey = ta.table_name + "|idx_scan_pred|" + ta.key;
        if (seen.count(ikey)) return;
        seen.insert(ikey);

        std::vector<std::string> key_cols = ta.used_key_parts;
        std::set<std::string> kset(key_cols.begin(), key_cols.end());
        for (const auto& c : pred_cols)
            if (!kset.count(c)) { key_cols.push_back(c); kset.insert(c); }

        IndexRecommendation rec;
        rec.table      = ta.table_name;
        rec.key_cols   = key_cols;
        rec.index_name = safe_index_name(ta.table_name, key_cols, "rng");
        rec.reason     = "Full index scan on " + ta.key +
                         " with WHERE predicate; composite index may enable range scan";
        rec.priority   = priority + ta.rows_examined_per_scan / 5000.0;
        rec.confidence = conf;
        rec.estimated_improvement =
            "May convert full index scan (~" +
            std::to_string(static_cast<int64_t>(ta.rows_examined_per_scan)) +
            " rows) to an index range scan";
        rec.ddl = make_ddl(rec);
        recs.push_back(std::move(rec));
    }
}

} // anonymous namespace

// ── public API — iterative walk ───────────────────────────────────────────────

std::vector<IndexRecommendation> generate_index_recommendations(
    const AnalysisResult& result) {
    std::vector<IndexRecommendation> recs;
    if (!result.root) return recs;

    std::set<std::string> seen;

    // Iterative DFS — bounded by plan_builder's node limit (max 512 nodes)
    std::vector<const PlanNode*> stack;
    stack.reserve(64);
    stack.push_back(result.root.get());

    while (!stack.empty() && recs.size() < 10) {
        const PlanNode* node = stack.back();
        stack.pop_back();

        advise_node(*node, recs, seen);

        const size_t n = node->children.size();
        for (int i = static_cast<int>(n) - 1; i >= 0; --i)
            stack.push_back(node->children[i].get());
    }

    std::sort(recs.begin(), recs.end(),
        [](const IndexRecommendation& a, const IndexRecommendation& b) {
            return a.priority > b.priority;
        });

    return recs;
}

} // namespace pv
