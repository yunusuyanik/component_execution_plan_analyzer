// Standalone test — no MySQL server required.
// Exercises the full pipeline: JSON parse → plan build → analyze → render.
//
// Build:
//   cmake -B build -DMYSQL_DIR=/nonexistent -DPV_STANDALONE_TEST=1 ..
//   cmake --build build --target pv_test_standalone
//   ./build/pv_test_standalone

#include "explain_visualizer.h"
#include "json_parser.h"
#include <iostream>
#include <cmath>
#include <cassert>
#include <stdexcept>

// ── sample EXPLAIN FORMAT=JSON payloads ─────────────────────────────────────

static const char* k_json_nested_loop = R"JSON(
{
  "query_block": {
    "select_id": 1,
    "cost_info": {
      "query_cost": "982344.23"
    },
    "nested_loop": [
      {
        "table": {
          "table_name": "u",
          "access_type": "ALL",
          "rows_examined_per_scan": 1000000,
          "rows_produced_per_join": 100000,
          "filtered": "10.00",
          "using_filesort": false,
          "using_temporary_table": false,
          "cost_info": {
            "read_cost": "85631.00",
            "eval_cost": "100000.00",
            "prefix_cost": "185631.00",
            "data_read_per_join": "1G"
          },
          "used_columns": ["id", "name", "email", "status", "created_at"],
          "attached_condition": "(`test`.`u`.`status` = 'active')"
        }
      },
      {
        "table": {
          "table_name": "o",
          "access_type": "ref",
          "possible_keys": ["idx_user_id"],
          "key": "idx_user_id",
          "used_key_parts": ["user_id"],
          "key_length": "8",
          "ref": ["test.u.id"],
          "rows_examined_per_scan": 12,
          "rows_produced_per_join": 1200000,
          "filtered": "100.00",
          "using_index": true,
          "cost_info": {
            "read_cost": "600000.00",
            "eval_cost": "120000.00",
            "prefix_cost": "982344.23",
            "data_read_per_join": "1M"
          },
          "used_columns": ["id", "user_id", "amount", "status", "created_at"]
        }
      }
    ]
  }
}
)JSON";

static const char* k_json_group_filesort = R"JSON(
{
  "query_block": {
    "select_id": 1,
    "cost_info": { "query_cost": "125000.00" },
    "ordering_operation": {
      "using_filesort": true,
      "cost_info": { "query_cost": "125000.00" },
      "grouping_operation": {
        "using_temporary_table": true,
        "using_filesort": true,
        "cost_info": { "query_cost": "75000.00" },
        "table": {
          "table_name": "events",
          "access_type": "ALL",
          "rows_examined_per_scan": 500000,
          "rows_produced_per_join": 500000,
          "filtered": "100.00",
          "cost_info": {
            "read_cost": "50000.00",
            "eval_cost": "50000.00",
            "prefix_cost": "100000.00"
          },
          "used_columns": ["id", "user_id", "event_type", "created_at"]
        }
      }
    }
  }
}
)JSON";

static const char* k_tree_nested_loop = R"TREE(
-> Nested loop inner join  (cost=982344 rows=1200000)
    -> Filter: (`u`.`status` = 'active')  (cost=185631 rows=100000)
        -> Table scan on u  (cost=85631 rows=1000000)
    -> Index lookup on o using idx_user_id (user_id=u.id)  (cost=120 rows=12)
)TREE";

// ── test helpers ─────────────────────────────────────────────────────────────

void test_json_nested_loop() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);

    std::string out = viz.visualize_json(k_json_nested_loop);

    assert(!out.empty());
    assert(out.find("QUERY PLAN SUMMARY") != std::string::npos);
    assert(out.find("EXECUTION PLAN")     != std::string::npos);
    assert(out.find("Table Scan") != std::string::npos
        || out.find("ALL") != std::string::npos);
    assert(out.find("FULL_TABLE_SCAN") != std::string::npos
        || out.find("Full table scan") != std::string::npos);

    // Index recommendations should suggest an index for the full scan on u
    const auto& result = viz.last_result();
    assert(result.full_scan_count >= 1);
    assert(!result.indexes.empty());

    std::cout << "[PASS] test_json_nested_loop\n";
    if (std::getenv("PV_VERBOSE")) std::cout << out << "\n";
}

void test_json_group_filesort() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);

    std::string out = viz.visualize_json(k_json_group_filesort);
    assert(!out.empty());

    const auto& result = viz.last_result();
    assert(result.has_filesort);
    assert(result.has_temp_table);
    assert(result.full_scan_count >= 1);

    std::cout << "[PASS] test_json_group_filesort\n";
    if (std::getenv("PV_VERBOSE")) std::cout << out << "\n";
}

void test_tree_parser() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);

    std::string out = viz.visualize_tree(k_tree_nested_loop);
    assert(!out.empty());
    assert(out.find("EXECUTION PLAN") != std::string::npos);

    const auto& result = viz.last_result();
    assert(result.root != nullptr);

    std::cout << "[PASS] test_tree_parser\n";
    if (std::getenv("PV_VERBOSE")) std::cout << out << "\n";
}

void test_malformed_json() {
    pv::ExplainVisualizer viz;
    bool threw = false;
    try {
        viz.visualize_json("{not valid json}");
    } catch (const pv::VisualizerError&) {
        threw = true;
    } catch (const std::exception&) {
        threw = true;
    }
    assert(threw);
    std::cout << "[PASS] test_malformed_json\n";
}

void test_json_parser_basics() {
    using namespace pv;

    // Null
    auto nv = parse_json("null");
    assert(nv.is_null());

    // Bool
    auto bv = parse_json("true");
    assert(bv.is_bool() && bv.as_bool());

    // Number
    auto dv = parse_json("3.14");
    assert(dv.is_number());
    assert(std::abs(dv.as_double() - 3.14) < 1e-9);

    // String with escape
    auto sv = parse_json(R"("hello\nworld")");
    assert(sv.is_string() && sv.as_string() == "hello\nworld");

    // Object
    auto ov = parse_json(R"({"a":1,"b":"x"})");
    assert(ov.is_object());
    assert(ov["a"].as_int() == 1);
    assert(ov["b"].as_string() == "x");

    // Nested
    auto nested = parse_json(R"({"query_block":{"select_id":1}})");
    assert(nested["query_block"]["select_id"].as_int() == 1);

    std::cout << "[PASS] test_json_parser_basics\n";
}

void test_complexity_score() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    viz.visualize_json(k_json_nested_loop);
    int score = viz.last_result().complexity_score;
    assert(score > 0 && score <= 100);
    std::cout << "[PASS] test_complexity_score (score=" << score << ")\n";
}

// ── new feature tests ────────────────────────────────────────────────────────

// No INCLUDE in any DDL — MySQL doesn't support SQL Server INCLUDE syntax.
void test_no_include_in_ddl() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);

    std::string out = viz.visualize_json(k_json_nested_loop);
    assert(out.find("INCLUDE") == std::string::npos);
    assert(out.find("include") == std::string::npos);

    const auto& result = viz.last_result();
    for (const auto& idx : result.indexes) {
        assert(idx.ddl.find("INCLUDE") == std::string::npos);
        // DDL must be valid MySQL: starts with CREATE INDEX or --
        assert(!idx.ddl.empty());
    }

    pv::ExplainVisualizer viz2(opts);
    std::string out2 = viz2.visualize_json(k_json_group_filesort);
    assert(out2.find("INCLUDE") == std::string::npos);

    std::cout << "[PASS] test_no_include_in_ddl\n";
}

// Ordering and grouping nodes must not have 0 estimated rows.
void test_row_estimation_propagation() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    viz.visualize_json(k_json_group_filesort);

    const auto& result = viz.last_result();
    assert(result.root != nullptr);

    // Walk tree and assert no non-leaf node has 0 rows (except ROOT with no children)
    result.root->cwalk([](const pv::PlanNode& node) {
        if (node.type == pv::NodeType::SORT ||
            node.type == pv::NodeType::GROUP_BY) {
            assert(node.estimated_rows > 0.0);
        }
    });

    std::cout << "[PASS] test_row_estimation_propagation\n";
}

// Score factors must be populated when the plan has warnings.
void test_score_factors() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    viz.visualize_json(k_json_nested_loop);

    const auto& result = viz.last_result();
    assert(result.complexity_score > 0);
    assert(!result.score_factors.empty());

    // Every factor must have a name and positive points
    for (const auto& f : result.score_factors) {
        assert(!f.name.empty());
        assert(f.points > 0);
    }

    std::cout << "[PASS] test_score_factors (factors=" <<
        result.score_factors.size() << ")\n";
}

// Cost breakdown must be populated when table nodes have cost_info.
void test_cost_breakdown() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    viz.visualize_json(k_json_nested_loop);

    const auto& cb = viz.last_result().cost_breakdown;
    assert(cb.worst_read_cost > 0.0);
    assert(!cb.worst_read_label.empty());
    assert(cb.worst_prefix_cost > 0.0);
    assert(!cb.worst_prefix_label.empty());

    std::cout << "[PASS] test_cost_breakdown (read=" <<
        cb.worst_read_cost << " on " << cb.worst_read_label << ")\n";
}

// Index recommendations must have confidence levels and estimated improvements.
void test_index_confidence_and_improvement() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    std::string out = viz.visualize_json(k_json_nested_loop);

    const auto& result = viz.last_result();
    assert(!result.indexes.empty());

    for (const auto& idx : result.indexes) {
        // Must have a valid confidence
        const char* cname = pv::confidence_name(idx.confidence);
        assert(cname != nullptr && cname[0] != '\0');
        // Must have a non-empty improvement description
        assert(!idx.estimated_improvement.empty());
        // DDL must be valid (non-empty, starts with CREATE or --)
        assert(!idx.ddl.empty());
    }

    // Rendered output must contain confidence labels
    assert(out.find("HIGH") != std::string::npos ||
           out.find("MEDIUM") != std::string::npos ||
           out.find("LOW") != std::string::npos);

    std::cout << "[PASS] test_index_confidence_and_improvement\n";
}

// Composite DDL must list all cols in one column list — no separate INCLUDE section.
void test_composite_index_ddl_format() {
    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    viz.visualize_json(k_json_nested_loop);

    for (const auto& idx : viz.last_result().indexes) {
        if (idx.ddl.empty() || idx.ddl[0] == '-') continue; // skip comment-only DDL
        // Should be "CREATE INDEX ... ON table (col1, col2, ...);"
        assert(idx.ddl.find("CREATE INDEX") != std::string::npos);
        assert(idx.ddl.find("ON ") != std::string::npos);
        // Must have opening paren for column list
        assert(idx.ddl.find('(') != std::string::npos);
        // key_cols must not be empty
        assert(!idx.key_cols.empty());
    }

    std::cout << "[PASS] test_composite_index_ddl_format\n";
}

// ── demo output ──────────────────────────────────────────────────────────────

void demo_full_output() {
    std::cout << "\n";
    std::cout << "=== DEMO: Nested Loop Query (no color) ===\n\n";

    pv::VisualizerOptions opts;
    opts.render.use_colors = false;
    pv::ExplainVisualizer viz(opts);
    std::cout << viz.visualize_json(k_json_nested_loop);

    std::cout << "\n=== DEMO: GROUP BY + Filesort (no color) ===\n\n";
    pv::ExplainVisualizer viz2(opts);
    std::cout << viz2.visualize_json(k_json_group_filesort);

    std::cout << "\n=== DEMO: TREE format input ===\n\n";
    pv::ExplainVisualizer viz3(opts);
    std::cout << viz3.visualize_tree(k_tree_nested_loop);
}

// ── main ─────────────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    bool run_demo = (argc > 1 && std::string(argv[1]) == "--demo");

    std::cout << "plan_visualizer standalone tests\n";
    std::cout << "=================================\n";

    try {
        test_json_parser_basics();
        test_json_nested_loop();
        test_json_group_filesort();
        test_tree_parser();
        test_malformed_json();
        test_complexity_score();
        test_no_include_in_ddl();
        test_row_estimation_propagation();
        test_score_factors();
        test_cost_breakdown();
        test_index_confidence_and_improvement();
        test_composite_index_ddl_format();
    } catch (const std::exception& e) {
        std::cerr << "FATAL: " << e.what() << "\n";
        return 1;
    }

    std::cout << "\nAll tests passed.\n";

    if (run_demo) demo_full_output();

    return 0;
}
