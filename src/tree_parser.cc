#include "tree_parser.h"
#include <regex>
#include <sstream>
#include <vector>
#include <stack>
#include <cctype>
#include <algorithm>

namespace pv {

namespace {

// ── line representation ──────────────────────────────────────────────────────

struct TreeLine {
    int         indent = 0;    // nesting level (counted by spaces before ->)
    std::string desc;          // operation description (after ->)
    double      cost = 0.0;
    double      rows = 0.0;
    bool        has_cost_info = false;
};

// ── line parsing ─────────────────────────────────────────────────────────────

// Parses "  (cost=123.45 rows=678)" if present, removes from desc
void extract_cost_rows(std::string& desc, double& cost, double& rows, bool& has_info) {
    // Find trailing "(cost=... rows=...)"
    static const std::regex rx(R"(\(cost=([0-9.eE+\-]+)\s+rows=([0-9.eE+\-]+)\)\s*$)");
    std::smatch m;
    if (std::regex_search(desc, m, rx)) {
        try { cost = std::stod(m[1].str()); } catch (...) {}
        try { rows = std::stod(m[2].str()); } catch (...) {}
        has_info = true;
        desc = desc.substr(0, static_cast<size_t>(m.position()));
        while (!desc.empty() && std::isspace(static_cast<unsigned char>(desc.back())))
            desc.pop_back();
    }
}

bool line_has_arrow(const std::string& line) {
    size_t p = line.find("->");
    return p != std::string::npos;
}

TreeLine parse_tree_line(const std::string& raw) {
    TreeLine tl;
    // Find "->"
    size_t arrow = raw.find("->");
    if (arrow == std::string::npos) return tl;

    // Count indent
    for (size_t i = 0; i < arrow; ++i)
        if (raw[i] == ' ') ++tl.indent;
    tl.indent /= 4;  // 4 spaces per level

    // Description is everything after "-> "
    tl.desc = raw.substr(arrow + 2);
    while (!tl.desc.empty() && std::isspace(static_cast<unsigned char>(tl.desc.front())))
        tl.desc.erase(tl.desc.begin());

    extract_cost_rows(tl.desc, tl.cost, tl.rows, tl.has_cost_info);
    return tl;
}

// ── node classification ──────────────────────────────────────────────────────

struct ClassifiedNode {
    NodeType    type   = NodeType::UNKNOWN;
    AccessType  access = AccessType::UNKNOWN;
    std::string table_name;
    std::string index_name;
    std::string extra_desc;
};

// Patterns (case-insensitive after lower-casing)
ClassifiedNode classify(const std::string& raw_desc) {
    ClassifiedNode cn;
    std::string d;
    d.reserve(raw_desc.size());
    for (char c : raw_desc)
        d += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // Joins
    if (d.find("nested loop") != std::string::npos ||
        d.find("nested-loop") != std::string::npos) {
        cn.type = NodeType::NESTED_LOOP;
        return cn;
    }
    if (d.find("hash join") != std::string::npos) {
        cn.type = NodeType::HASH_JOIN;
        return cn;
    }

    // Sort / aggregation
    if (d.rfind("sort:", 0) == 0 || d.rfind("sort\n", 0) == 0 ||
        d.find("filesort") != std::string::npos) {
        cn.type = NodeType::SORT;
        return cn;
    }
    if (d.rfind("aggregate", 0) == 0 || d.find("group by") != std::string::npos) {
        cn.type = NodeType::GROUP_BY;
        return cn;
    }
    if (d.rfind("materialize", 0) == 0) {
        cn.type = NodeType::MATERIALIZE;
        return cn;
    }
    if (d.rfind("filter:", 0) == 0 || d.rfind("filter\n", 0) == 0) {
        cn.type = NodeType::FILTER;
        cn.extra_desc = raw_desc.substr(std::min(raw_desc.size(), (size_t)7));
        return cn;
    }
    if (d.find("temporary table scan") != std::string::npos ||
        d.find("scan on <temporary>") != std::string::npos) {
        cn.type   = NodeType::TABLE;
        cn.access = AccessType::ALL;
        cn.table_name = "<temporary>";
        return cn;
    }
    if (d.find("window aggregate") != std::string::npos) {
        cn.type = NodeType::WINDOW;
        return cn;
    }
    if (d.find("limit:") != std::string::npos || d.rfind("limit\n", 0) == 0) {
        cn.type = NodeType::LIMIT;
        return cn;
    }
    if (d.find("union") != std::string::npos) {
        cn.type = NodeType::UNION;
        return cn;
    }

    // Table access patterns
    // "table scan on T"
    static const std::regex rx_table_scan(
        R"(table scan on (\S+))", std::regex::icase);
    // "index scan on T using I"
    static const std::regex rx_idx_scan(
        R"(index scan on (\S+) using (\S+))", std::regex::icase);
    // "index lookup on T using I (K=V)"
    static const std::regex rx_idx_lookup(
        R"((?:index lookup|single-row index lookup) on (\S+) using (\S+))", std::regex::icase);
    // "index range scan on T using I"
    static const std::regex rx_idx_range(
        R"(index range scan on (\S+) using (\S+))", std::regex::icase);
    // "unique index lookup on T using I"
    static const std::regex rx_uniq(
        R"(unique index lookup on (\S+) using (\S+))", std::regex::icase);
    // "const row from T"
    static const std::regex rx_const(
        R"(const row from (\S+))", std::regex::icase);
    // Covering index scan
    static const std::regex rx_cov(
        R"(covering index scan on (\S+) using (\S+))", std::regex::icase);

    std::smatch m;
    if (std::regex_search(raw_desc, m, rx_table_scan)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::ALL;
        cn.table_name = m[1].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_uniq)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::EQ_REF;
        cn.table_name = m[1].str(); cn.index_name = m[2].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_idx_lookup)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::REF;
        cn.table_name = m[1].str(); cn.index_name = m[2].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_idx_range)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::RANGE;
        cn.table_name = m[1].str(); cn.index_name = m[2].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_cov)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::INDEX;
        cn.table_name = m[1].str(); cn.index_name = m[2].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_idx_scan)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::INDEX;
        cn.table_name = m[1].str(); cn.index_name = m[2].str(); return cn;
    }
    if (std::regex_search(raw_desc, m, rx_const)) {
        cn.type = NodeType::TABLE; cn.access = AccessType::CONST;
        cn.table_name = m[1].str(); return cn;
    }

    // Fallback
    cn.type = NodeType::UNKNOWN;
    cn.extra_desc = raw_desc;
    return cn;
}

// ── build node from TreeLine ─────────────────────────────────────────────────

std::shared_ptr<PlanNode> make_node_from_line(const TreeLine& tl) {
    auto node = std::make_shared<PlanNode>();
    node->cost.query_cost   = tl.cost;
    node->cost.prefix_cost  = tl.cost;
    node->estimated_rows    = tl.rows;

    auto cn = classify(tl.desc);
    node->type  = cn.type;

    if (cn.type == NodeType::TABLE) {
        TableAccess ta;
        ta.table_name   = cn.table_name;
        ta.alias        = cn.table_name;
        ta.access_type  = cn.access;
        ta.key          = cn.index_name;
        ta.rows_examined_per_scan = tl.rows;
        ta.rows_produced_per_join = tl.rows;
        node->table     = ta;
        std::string label = ta.table_name;
        if (!cn.index_name.empty())
            label += " [" + cn.index_name + "]";
        node->label = label;
    } else if (cn.type == NodeType::FILTER) {
        node->label = "Filter";
        if (!cn.extra_desc.empty()) {
            // Store condition in a synthetic TABLE child? No — store as label.
            node->label = "Filter: " + cn.extra_desc.substr(0, 60);
        }
    } else {
        node->label = tl.desc.substr(0, 80);
        if (node->label.empty()) node->label = node_type_name(cn.type);
    }

    return node;
}

// ── tree reconstruction ──────────────────────────────────────────────────────

void annotate_depth_and_last(PlanNode& node, int depth) {
    node.depth = depth;
    for (size_t i = 0; i < node.children.size(); ++i) {
        node.children[i]->is_last = (i == node.children.size() - 1);
        annotate_depth_and_last(*node.children[i], depth + 1);
    }
}

} // anonymous namespace

// ── public API ───────────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> build_plan_from_tree(const std::string& tree_text) {
    std::vector<TreeLine> lines;

    std::istringstream ss(tree_text);
    std::string raw;
    while (std::getline(ss, raw)) {
        // Strip \r
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (!line_has_arrow(raw)) continue;
        lines.push_back(parse_tree_line(raw));
    }

    if (lines.empty())
        throw TreeParseError("no EXPLAIN TREE lines found");

    // Build a root wrapper if the first node has indent > 0 (shouldn't happen,
    // but defensive).
    auto root = std::make_shared<PlanNode>();
    root->type  = NodeType::ROOT;
    root->label = "Query Block";

    // Use a stack to track parent at each indent level.
    // stack[i] = node at level i
    std::vector<std::shared_ptr<PlanNode>> level_stack;
    level_stack.push_back(root);

    for (const auto& tl : lines) {
        auto node = make_node_from_line(tl);
        int  lvl  = tl.indent;

        // Ensure stack is large enough
        while (static_cast<int>(level_stack.size()) <= lvl + 1)
            level_stack.push_back(nullptr);

        // Parent is the node at the previous level
        std::shared_ptr<PlanNode> parent;
        for (int i = lvl; i >= 0; --i) {
            if (i < static_cast<int>(level_stack.size()) && level_stack[i]) {
                parent = level_stack[i];
                break;
            }
        }

        if (!parent) parent = root;
        parent->children.push_back(node);
        level_stack[lvl + 1] = node;

        // Invalidate deeper levels
        for (size_t i = static_cast<size_t>(lvl + 2); i < level_stack.size(); ++i)
            level_stack[i] = nullptr;
    }

    // If root has exactly one child, and that child is a real operation,
    // hoist it to avoid redundant wrapper.
    if (root->children.size() == 1) {
        auto only = root->children[0];
        if (only->type != NodeType::ROOT) {
            // Keep root wrapper but copy cost upward
            root->cost = only->cost;
            root->estimated_rows = only->estimated_rows;
        }
    }

    annotate_depth_and_last(*root, 0);
    return root;
}

} // namespace pv
