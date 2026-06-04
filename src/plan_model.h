#pragma once
// Core execution plan model.
// Decoupled from any particular input format (JSON or TREE).

#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <functional>
#include <cstdint>

namespace pv {

// ============================================================
// Access Types (mirrors MySQL's access type names)
// ============================================================

enum class AccessType {
    SYSTEM,           // const system table (1 row)
    CONST,            // eq on PK/unique, 1 row at most
    EQ_REF,           // 1 row per outer row via unique/PK
    REF,              // multiple rows via non-unique index
    FULLTEXT,
    REF_OR_NULL,
    INDEX_MERGE,
    UNIQUE_SUBQUERY,
    INDEX_SUBQUERY,
    RANGE,            // index range scan
    INDEX,            // full index scan
    ALL,              // full table scan
    UNKNOWN
};

AccessType  parse_access_type(const std::string& s);
const char* access_type_name(AccessType t);

inline bool is_scan(AccessType t) {
    return t == AccessType::ALL || t == AccessType::INDEX;
}

inline bool is_good_access(AccessType t) {
    return t == AccessType::CONST  || t == AccessType::SYSTEM ||
           t == AccessType::EQ_REF || t == AccessType::REF;
}

// ============================================================
// Cost
// ============================================================

struct CostInfo {
    double read_cost  = 0.0;
    double eval_cost  = 0.0;
    double prefix_cost = 0.0;
    double query_cost  = 0.0;
    std::string data_read_per_join;

    bool has_data()       const { return prefix_cost > 0.0 || query_cost > 0.0; }
    double effective()    const { return prefix_cost > 0.0 ? prefix_cost : query_cost; }
};

// ============================================================
// Node Types
// ============================================================

enum class NodeType {
    TABLE,          // any table access (scan / lookup)
    NESTED_LOOP,    // nested loop join
    HASH_JOIN,      // hash join (MySQL 8.0.18+)
    SORT,           // filesort / sort operation
    GROUP_BY,       // grouping / aggregation
    DISTINCT,       // duplicates removal
    MATERIALIZE,    // materialize subquery / CTE
    FILTER,         // additional predicate evaluation
    UNION,          // UNION
    UNION_RESULT,   // UNION ALL result node
    SUBQUERY,       // dependent or independent subquery
    WINDOW,         // window function
    LIMIT,          // LIMIT / OFFSET
    ROOT,           // root query block wrapper
    UNKNOWN
};

const char* node_type_name(NodeType t);

// ============================================================
// Warnings
// ============================================================

enum class WarnSeverity { INFO, WARNING, CRITICAL };

struct PlanWarning {
    WarnSeverity    severity   = WarnSeverity::INFO;
    std::string     code;       // e.g. "FULL_TABLE_SCAN"
    std::string     message;    // human-readable
    std::string     detail;     // additional context
    std::string     suggestion; // actionable advice
    double          confidence = 1.0;
};

const char* warn_severity_symbol(WarnSeverity s);
const char* warn_severity_ansi(WarnSeverity s);
const char* warn_severity_name(WarnSeverity s);

// ============================================================
// Index Recommendation Confidence
// ============================================================

enum class IndexConfidence { HIGH, MEDIUM, LOW };
const char* confidence_name(IndexConfidence c);

// ============================================================
// Complexity Score Factor
// ============================================================

struct ScoreFactor {
    std::string name;    // e.g. "Full Table Scan"
    int         points;  // contribution to complexity_score
    std::string detail;  // e.g. "2 scans × 20"
};

// ============================================================
// Cost Breakdown — worst nodes by cost dimension
// ============================================================

struct CostBreakdown {
    double      worst_read_cost    = 0.0;
    std::string worst_read_label;
    double      worst_prefix_cost  = 0.0;
    std::string worst_prefix_label;
    double      worst_eval_cost    = 0.0;
    std::string worst_eval_label;
    double      max_expansion      = 0.0;   // row amplification ratio (cardinality)
    std::string max_expansion_label;
};

// ============================================================
// Index Recommendation
// ============================================================

struct IndexRecommendation {
    std::string              table;
    std::string              index_name;
    std::vector<std::string> key_cols;              // all index columns in order
    std::string              reason;
    std::string              ddl;                   // CREATE INDEX statement
    std::string              estimated_improvement; // human-readable impact
    double                   priority   = 0.0;
    IndexConfidence          confidence = IndexConfidence::LOW;
};

// ============================================================
// Table Access Details (populated for NodeType::TABLE)
// ============================================================

struct TableAccess {
    std::string              table_name;
    std::string              alias;
    std::string              schema;
    AccessType               access_type = AccessType::UNKNOWN;
    std::string              key;
    std::vector<std::string> possible_keys;
    std::vector<std::string> used_key_parts;
    std::string              key_length;
    std::vector<std::string> ref;
    double                   rows_examined_per_scan  = 0.0;
    double                   rows_produced_per_join  = 0.0;
    double                   filtered                = 100.0;
    bool                     using_filesort          = false;
    bool                     using_temporary         = false;
    bool                     using_index             = false; // covering
    bool                     using_index_condition   = false; // ICP
    bool                     using_mrr               = false;
    bool                     using_join_buffer       = false;
    std::string              join_buffer_type;
    std::string              attached_condition;
    std::vector<std::string> used_columns;
    CostInfo                 cost;
    std::string              partitions;
};

// ============================================================
// Plan Node
// ============================================================

struct PlanNode {
    NodeType                              type      = NodeType::UNKNOWN;
    int                                   select_id = 0;
    std::string                           label;    // display label override
    std::optional<TableAccess>            table;    // set for TABLE nodes
    CostInfo                              cost;
    double                                estimated_rows = 0.0;
    bool                                  is_subquery   = false;
    bool                                  is_correlated = false;
    std::vector<std::shared_ptr<PlanNode>> children;
    std::vector<PlanWarning>              warnings;

    // Populated by the analyzer
    int    depth      = 0;
    bool   is_last    = false;   // last child of parent
    double input_rows = 0.0;
    double output_rows = 0.0;

    double node_cost() const { return cost.effective(); }

    bool is_full_scan() const {
        return table && table->access_type == AccessType::ALL;
    }

    bool has_filesort() const {
        return type == NodeType::SORT ||
               (table && table->using_filesort);
    }

    bool has_temp_table() const {
        return type == NodeType::MATERIALIZE ||
               (table && table->using_temporary);
    }

    // Walk this node and all descendants depth-first
    void walk(const std::function<void(PlanNode&)>& fn) {
        fn(*this);
        for (auto& child : children) child->walk(fn);
    }

    // Const walk — separate name to avoid overload ambiguity
    void cwalk(const std::function<void(const PlanNode&)>& fn) const {
        fn(*this);
        for (const auto& child : children) child->cwalk(fn);
    }
};

// ============================================================
// Full Analysis Result
// ============================================================

struct AnalysisResult {
    std::shared_ptr<PlanNode>        root;
    std::vector<PlanWarning>         warnings;    // all, sorted by severity desc
    std::vector<IndexRecommendation> indexes;
    std::vector<ScoreFactor>         score_factors;   // complexity score breakdown
    CostBreakdown                    cost_breakdown;

    double      total_cost            = 0.0;
    double      worst_node_cost       = 0.0;
    std::string worst_node_label;
    double      estimated_rows        = 0.0;
    int         node_count            = 0;
    int         table_count           = 0;
    int         full_scan_count       = 0;
    int         index_lookup_count    = 0;
    int         join_buffer_count     = 0;
    int         max_nested_loop_depth = 0;
    bool        has_filesort          = false;
    bool        has_temp_table        = false;
    bool        has_nested_loop       = false;
    bool        has_hash_join         = false;
    int         complexity_score      = 0;  // 0-100
};

} // namespace pv
