#include "plan_builder.h"
#include "json_parser.h"
#include <cmath>
#include <algorithm>

namespace pv {

// Hard safety limits — enforced before any crash can occur
static constexpr size_t kMaxJsonInput  = 16 * 1024 * 1024; // 16 MB
static constexpr int    kMaxParseDepth = 64;                // nesting levels
static constexpr int    kMaxParseNodes = 512;               // total plan nodes

namespace {

// ── helpers ──────────────────────────────────────────────────────────────────

CostInfo parse_cost_info(const JsonValue& obj) {
    CostInfo ci;
    if (obj.is_null() || !obj.is_object()) return ci;
    ci.read_cost          = obj["read_cost"].as_double();
    ci.eval_cost          = obj["eval_cost"].as_double();
    ci.prefix_cost        = obj["prefix_cost"].as_double();
    ci.query_cost         = obj["query_cost"].as_double();
    ci.data_read_per_join = obj["data_read_per_join"].as_string();
    return ci;
}

std::vector<std::string> json_array_strings(const JsonValue& v) {
    std::vector<std::string> out;
    if (const auto* arr = v.as_array()) {
        out.reserve(arr->size());
        for (const auto& elem : *arr)
            if (elem.is_string()) out.push_back(elem.as_string());
    }
    return out;
}

// Forward declarations (all take depth + node_count for limit enforcement)
std::shared_ptr<PlanNode> parse_table_node(const JsonValue& tbl, int select_id,
                                             int depth, int& nc);
std::shared_ptr<PlanNode> parse_query_block(const JsonValue& block,
                                              int depth, int& nc);
std::shared_ptr<PlanNode> parse_operation(const JsonValue& block, int select_id,
                                           int depth, int& nc);

// ── depth / node guards ───────────────────────────────────────────────────────

static void check_limits(int depth, int nc) {
    if (depth > kMaxParseDepth)
        throw PlanBuildError("plan nesting exceeds depth limit (" +
                             std::to_string(kMaxParseDepth) + ")");
    if (nc > kMaxParseNodes)
        throw PlanBuildError("plan node count exceeds limit (" +
                             std::to_string(kMaxParseNodes) + ")");
}

// ── table node ───────────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_table_node(const JsonValue& tbl, int select_id,
                                             int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node       = std::make_shared<PlanNode>();
    node->type      = NodeType::TABLE;
    node->select_id = select_id;

    TableAccess ta;
    ta.table_name = tbl["table_name"].as_string();
    ta.alias      = tbl["alias"].as_string();
    if (ta.alias.empty()) ta.alias = ta.table_name;

    ta.access_type = parse_access_type(tbl["access_type"].as_string());
    ta.key         = tbl["key"].as_string();
    ta.key_length  = tbl["key_length"].as_string();

    if (const auto* pk = tbl.get("possible_keys"))
        ta.possible_keys = json_array_strings(*pk);
    if (const auto* ukp = tbl.get("used_key_parts"))
        ta.used_key_parts = json_array_strings(*ukp);
    if (const auto* r = tbl.get("ref"))
        ta.ref = json_array_strings(*r);
    if (const auto* uc = tbl.get("used_columns"))
        ta.used_columns = json_array_strings(*uc);

    ta.rows_examined_per_scan = tbl["rows_examined_per_scan"].as_double();
    ta.rows_produced_per_join = tbl["rows_produced_per_join"].as_double();
    ta.filtered               = tbl["filtered"].as_double(100.0);

    ta.using_filesort        = tbl["using_filesort"].as_bool();
    ta.using_temporary       = tbl["using_temporary_table"].as_bool();
    ta.using_index           = tbl["using_index"].as_bool();
    ta.using_index_condition = tbl["using_index_condition"].as_bool();
    ta.using_mrr             = tbl["using_MRR"].as_bool();
    ta.using_join_buffer     = tbl.has("using_join_buffer");
    if (ta.using_join_buffer)
        ta.join_buffer_type = tbl["using_join_buffer"].as_string();

    ta.attached_condition = tbl["attached_condition"].as_string();
    ta.partitions         = tbl["partitions"].as_string();
    ta.cost               = parse_cost_info(tbl["cost_info"]);

    node->table          = ta;
    node->estimated_rows = ta.rows_produced_per_join > 0.0
                            ? ta.rows_produced_per_join
                            : ta.rows_examined_per_scan;
    node->cost           = ta.cost;
    node->label          = ta.alias;

    if (ta.using_filesort) {
        check_limits(depth + 1, ++nc);
        auto sort_node            = std::make_shared<PlanNode>();
        sort_node->type           = NodeType::SORT;
        sort_node->select_id      = select_id;
        sort_node->label          = "Filesort on " + ta.alias;
        sort_node->estimated_rows = ta.rows_produced_per_join;
        node->children.push_back(sort_node);
    }

    if (tbl.has("materialized_from_subquery")) {
        const auto& sub_block = tbl["materialized_from_subquery"]["query_block"];
        if (!sub_block.is_null()) {
            auto sub_node         = parse_query_block(sub_block, depth + 1, nc);
            sub_node->is_subquery = true;
            node->children.push_back(sub_node);
        }
    }

    return node;
}

// ── ordering_operation ────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_ordering_op(const JsonValue& op, int select_id,
                                              int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node             = std::make_shared<PlanNode>();
    node->type            = NodeType::SORT;
    node->select_id       = select_id;
    node->label           = op["using_filesort"].as_bool() ? "Filesort" : "Order by";
    node->cost            = parse_cost_info(op["cost_info"]);
    node->estimated_rows  = op["estimated_output_rows"].as_double();

    auto child = parse_operation(op, select_id, depth + 1, nc);
    if (child) {
        node->children.push_back(child);
        if (node->estimated_rows == 0.0) node->estimated_rows = child->estimated_rows;
        if (!node->cost.has_data())      node->cost = child->cost;
    }
    return node;
}

// ── grouping_operation ────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_grouping_op(const JsonValue& op, int select_id,
                                              int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node            = std::make_shared<PlanNode>();
    node->type           = NodeType::GROUP_BY;
    node->select_id      = select_id;
    node->cost           = parse_cost_info(op["cost_info"]);
    node->estimated_rows = op["estimated_output_rows"].as_double();

    bool tmp  = op["using_temporary_table"].as_bool();
    bool sort = op["using_filesort"].as_bool();
    std::string lbl = "Group by";
    if (tmp)  lbl += " [tmp]";
    if (sort) lbl += " [filesort]";
    node->label = lbl;

    auto child = parse_operation(op, select_id, depth + 1, nc);
    if (child) {
        node->children.push_back(child);
        if (node->estimated_rows == 0.0) node->estimated_rows = child->estimated_rows;
        if (!node->cost.has_data())      node->cost = child->cost;
    }
    return node;
}

// ── duplicates_removal ────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_duplicates_removal(const JsonValue& op, int select_id,
                                                     int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node       = std::make_shared<PlanNode>();
    node->type      = NodeType::DISTINCT;
    node->select_id = select_id;
    node->label     = "Duplicates removal";
    node->cost      = parse_cost_info(op["cost_info"]);

    if (op["using_temporary_table"].as_bool()) node->label += " [tmp]";

    auto child = parse_operation(op, select_id, depth + 1, nc);
    if (child) node->children.push_back(child);
    return node;
}

// ── nested_loop / hash join ───────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_join(const JsonValue& block,
                                      NodeType jtype,
                                      const char* key_name,
                                      int select_id,
                                      int depth, int& nc) {
    check_limits(depth, ++nc);

    const auto* arr = block.get(key_name);
    if (!arr || !arr->is_array()) return nullptr;

    auto join_node       = std::make_shared<PlanNode>();
    join_node->type      = jtype;
    join_node->select_id = select_id;
    join_node->label     = node_type_name(jtype);

    for (const auto& entry : *arr->as_array()) {
        if (entry.has("table")) {
            join_node->children.push_back(
                parse_table_node(entry["table"], select_id, depth + 1, nc));
        } else if (entry.has("nested_loop")) {
            join_node->children.push_back(
                parse_join(entry, NodeType::NESTED_LOOP, "nested_loop",
                           select_id, depth + 1, nc));
        } else if (entry.has("hash_join")) {
            join_node->children.push_back(
                parse_join(entry, NodeType::HASH_JOIN, "hash_join",
                           select_id, depth + 1, nc));
        }
    }

    if (!join_node->children.empty()) {
        join_node->cost          = join_node->children.back()->cost;
        join_node->estimated_rows = join_node->children.back()->estimated_rows;
    }
    return join_node;
}

// ── union ─────────────────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_union(const JsonValue& block, int select_id,
                                       int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node       = std::make_shared<PlanNode>();
    node->type      = NodeType::UNION;
    node->select_id = select_id;
    node->label     = "Union";

    const auto* qs = block.get("query_specifications");
    if (qs && qs->is_array()) {
        for (const auto& spec : *qs->as_array()) {
            if (spec.has("query_block"))
                node->children.push_back(
                    parse_query_block(spec["query_block"], depth + 1, nc));
        }
    }

    if (block.has("table")) {
        auto tr   = parse_table_node(block["table"], select_id, depth + 1, nc);
        tr->type  = NodeType::UNION_RESULT;
        tr->label = "Union result";
        node->children.push_back(tr);
    }

    return node;
}

// ── buffer_result ─────────────────────────────────────────────────────────────
// MySQL uses buffer_result when it materializes rows before further processing
// (e.g. GROUP BY over a buffered temp table). Maps to the JSON key "buffer_result".

std::shared_ptr<PlanNode> parse_buffer_result(const JsonValue& op, int select_id,
                                               int depth, int& nc) {
    check_limits(depth, ++nc);

    auto node       = std::make_shared<PlanNode>();
    node->type      = NodeType::MATERIALIZE;
    node->select_id = select_id;
    node->label     = op["using_temporary_table"].as_bool()
                        ? "Buffer result [tmp]"
                        : "Buffer result";

    auto child = parse_operation(op, select_id, depth + 1, nc);
    if (child) {
        node->children.push_back(child);
        node->estimated_rows = child->estimated_rows;
        node->cost           = child->cost;
    }
    return node;
}

// ── dispatch on operation type ────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_operation(const JsonValue& block, int select_id,
                                           int depth, int& nc) {
    if (block.has("nested_loop"))
        return parse_join(block, NodeType::NESTED_LOOP, "nested_loop",
                          select_id, depth, nc);
    if (block.has("hash_join"))
        return parse_join(block, NodeType::HASH_JOIN, "hash_join",
                          select_id, depth, nc);
    if (block.has("ordering_operation"))
        return parse_ordering_op(block["ordering_operation"], select_id, depth, nc);
    if (block.has("grouping_operation"))
        return parse_grouping_op(block["grouping_operation"], select_id, depth, nc);
    if (block.has("buffer_result"))
        return parse_buffer_result(block["buffer_result"], select_id, depth, nc);
    if (block.has("duplicates_removal"))
        return parse_duplicates_removal(block["duplicates_removal"], select_id, depth, nc);
    if (block.has("table"))
        return parse_table_node(block["table"], select_id, depth, nc);
    if (block.has("union_result"))
        return parse_union(block["union_result"], select_id, depth, nc);
    return nullptr;
}

// ── query block ───────────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> parse_query_block(const JsonValue& block,
                                              int depth, int& nc) {
    check_limits(depth, ++nc);

    auto root        = std::make_shared<PlanNode>();
    root->type       = NodeType::ROOT;
    root->select_id  = static_cast<int>(block["select_id"].as_int(1));
    root->cost       = parse_cost_info(block["cost_info"]);
    root->label      = "Query block (select #" + std::to_string(root->select_id) + ")";
    root->estimated_rows = block["estimated_output_rows"].as_double();

    auto child = parse_operation(block, root->select_id, depth + 1, nc);
    if (child) {
        root->children.push_back(child);
        if (!root->cost.has_data())      root->cost = child->cost;
        if (root->estimated_rows == 0.0) root->estimated_rows = child->estimated_rows;
    }
    return root;
}

// ── depth / is_last annotation — iterative ────────────────────────────────────

void annotate_depth(PlanNode& root) {
    struct Frame { PlanNode* node; int depth; };
    std::vector<Frame> stack;
    stack.reserve(64);
    stack.push_back({&root, 0});

    while (!stack.empty()) {
        auto [node, d] = stack.back();
        stack.pop_back();
        node->depth = d;
        const size_t n = node->children.size();
        // Push in reverse so leftmost child is processed first
        for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
            node->children[i]->is_last = (static_cast<size_t>(i) == n - 1);
            stack.push_back({node->children[i].get(), d + 1});
        }
    }
}

} // anonymous namespace

// ── public API ────────────────────────────────────────────────────────────────

std::shared_ptr<PlanNode> build_plan_from_json(const JsonValue& root) {
    const JsonValue* qb = root.get("query_block");
    if (!qb)
        throw PlanBuildError("EXPLAIN JSON missing 'query_block' key");

    int nc = 0;
    auto plan = parse_query_block(*qb, 0, nc);
    annotate_depth(*plan);
    return plan;
}

std::shared_ptr<PlanNode> build_plan_from_json_string(const std::string& json) {
    if (json.size() > kMaxJsonInput)
        throw PlanBuildError("input exceeds 16 MB limit");
    JsonValue v = parse_json(json);
    return build_plan_from_json(v);
}

} // namespace pv
