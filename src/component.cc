// MySQL 8.4 Component: execution_plan_analyzer
// Registers UDFs:
//   execution_plan_analyzer(explain_json, mode)  - DBA-grade plan analysis report
//     mode 0 = compact CLI
//     mode 1 = detailed plain (MSSQL-style tree)
//     mode 2 = detailed with ANSI colors
//   plan_visualize_json(json_text)               - tree visualization, plain
//   plan_visualize_query(select_text)            - run EXPLAIN internally, then visualize

#include <mysql/components/component_implementation.h>
#include <mysql/components/services/udf_registration.h>
#include <mysql/components/services/mysql_command_services.h>
#include <mysql/components/services/mysql_current_thread_reader.h>
#include <mysql/udf_registration_types.h>
#include <mysql/service_mysql_alloc.h>
#include <mysql_com.h>

#include "explain_visualizer.h"
#include "plan_builder.h"
#include "plan_analyzer.h"
#include "index_advisor.h"
#include "epa_report.h"
#include "table_metadata.h"

#include <cstring>
#include <string>
#include <new>

// ── Service placeholders ──────────────────────────────────────────────────────

REQUIRES_SERVICE_PLACEHOLDER(udf_registration);
REQUIRES_SERVICE_PLACEHOLDER(mysql_command_factory);
REQUIRES_SERVICE_PLACEHOLDER(mysql_command_options);
REQUIRES_SERVICE_PLACEHOLDER(mysql_command_query);
REQUIRES_SERVICE_PLACEHOLDER(mysql_command_query_result);
REQUIRES_SERVICE_PLACEHOLDER(mysql_current_thread_reader);

// ── Per-call UDF context ──────────────────────────────────────────────────────

struct UdfContext {
    std::string result;
};

// ── Helper: validate single STRING argument ───────────────────────────────────

static bool validate_one_string_arg(UDF_ARGS* args, char* msg,
                                     const char* func_name) {
    if (args->arg_count != 1) {
        snprintf(msg, MYSQL_ERRMSG_SIZE,
                 "%s() requires exactly 1 argument", func_name);
        return true;
    }
    if (args->arg_type[0] != STRING_RESULT)
        args->arg_type[0] = STRING_RESULT;
    return false;
}

// ── plan_visualize_json ───────────────────────────────────────────────────────

extern "C" {

bool plan_visualize_json_init(UDF_INIT* initid, UDF_ARGS* args, char* message) {
    if (validate_one_string_arg(args, message, "plan_visualize_json"))
        return true;

    auto* ctx = new (std::nothrow) UdfContext();
    if (!ctx) {
        snprintf(message, MYSQL_ERRMSG_SIZE, "plan_visualize_json: out of memory");
        return true;
    }
    initid->ptr        = reinterpret_cast<char*>(ctx);
    initid->max_length = 1024 * 1024;
    initid->maybe_null = true;
    initid->const_item = false;
    return false;
}

char* plan_visualize_json(UDF_INIT* initid, UDF_ARGS* args,
                           char* /* result */, unsigned long* length,
                           unsigned char* is_null, unsigned char* error) {
    *is_null = 0;
    *error   = 0;

    if (!args->args[0] || args->lengths[0] == 0) {
        *is_null = 1; *length = 0;
        return nullptr;
    }

    auto* ctx = reinterpret_cast<UdfContext*>(initid->ptr);
    if (!ctx) { *error = 1; *length = 0; return nullptr; }

    std::string json_text(args->args[0], args->lengths[0]);

    try {
        pv::VisualizerOptions vo;
        vo.render.use_colors = false;
        pv::ExplainVisualizer viz(vo);
        ctx->result = viz.visualize_json(json_text);
    } catch (const std::exception& e) {
        ctx->result = std::string("ERROR: ") + e.what();
    } catch (...) {
        ctx->result = "ERROR: unexpected exception";
    }

    *length = static_cast<unsigned long>(ctx->result.size());
    return const_cast<char*>(ctx->result.data());
}

void plan_visualize_json_deinit(UDF_INIT* initid) {
    delete reinterpret_cast<UdfContext*>(initid->ptr);
    initid->ptr = nullptr;
}

// ── plan_visualize_query ──────────────────────────────────────────────────────
// Runs EXPLAIN FORMAT=JSON on the given SELECT using the current session's
// thread handle, then visualizes the result.

bool plan_visualize_query_init(UDF_INIT* initid, UDF_ARGS* args, char* message) {
    if (validate_one_string_arg(args, message, "plan_visualize_query"))
        return true;

    auto* ctx = new (std::nothrow) UdfContext();
    if (!ctx) {
        snprintf(message, MYSQL_ERRMSG_SIZE, "plan_visualize_query: out of memory");
        return true;
    }
    initid->ptr        = reinterpret_cast<char*>(ctx);
    initid->max_length = 1024 * 1024;
    initid->maybe_null = true;
    initid->const_item = false;
    return false;
}

char* plan_visualize_query(UDF_INIT* initid, UDF_ARGS* args,
                            char* /* result */, unsigned long* length,
                            unsigned char* is_null, unsigned char* error) {
    *is_null = 0;
    *error   = 0;

    if (!args->args[0] || args->lengths[0] == 0) {
        *is_null = 1; *length = 0;
        return nullptr;
    }

    auto* ctx = reinterpret_cast<UdfContext*>(initid->ptr);
    if (!ctx) { *error = 1; *length = 0; return nullptr; }

    std::string explain_sql = "EXPLAIN FORMAT=JSON ";
    explain_sql.append(args->args[0], args->lengths[0]);

    MYSQL_THD thd = nullptr;
    mysql_service_mysql_current_thread_reader->get(&thd);

    MYSQL_H mysql_h = nullptr;
    if (mysql_service_mysql_command_factory->init(&mysql_h)) {
        ctx->result = "ERROR: failed to init command handle";
        *length = ctx->result.size();
        return const_cast<char*>(ctx->result.data());
    }

    mysql_service_mysql_command_options->set(
        mysql_h, MYSQL_COMMAND_LOCAL_THD_HANDLE, thd);

    if (mysql_service_mysql_command_factory->connect(mysql_h)) {
        mysql_service_mysql_command_factory->close(mysql_h);
        ctx->result = "ERROR: failed to connect command handle";
        *length = ctx->result.size();
        return const_cast<char*>(ctx->result.data());
    }

    if (mysql_service_mysql_command_query->query(
            mysql_h, explain_sql.c_str(),
            static_cast<unsigned long>(explain_sql.size()))) {
        mysql_service_mysql_command_factory->close(mysql_h);
        ctx->result = "ERROR: EXPLAIN query failed";
        *length = ctx->result.size();
        return const_cast<char*>(ctx->result.data());
    }

    MYSQL_RES_H res = nullptr;
    std::string json_text;

    if (!mysql_service_mysql_command_query_result->store_result(mysql_h, &res) && res) {
        MYSQL_ROW_H row = nullptr;
        if (!mysql_service_mysql_command_query_result->fetch_row(res, &row) && row && row[0]) {
            ulong* lengths = nullptr;
            if (!mysql_service_mysql_command_query_result->fetch_lengths(res, &lengths) && lengths)
                json_text.assign(row[0], lengths[0]);
        }
        mysql_service_mysql_command_query_result->free_result(res);
    }

    mysql_service_mysql_command_factory->close(mysql_h);

    if (json_text.empty()) {
        *is_null = 1; *length = 0;
        return nullptr;
    }

    try {
        pv::VisualizerOptions vo;
        vo.render.use_colors = false;
        pv::ExplainVisualizer viz(vo);
        ctx->result = viz.visualize_json(json_text);
    } catch (const std::exception& e) {
        ctx->result = std::string("ERROR: ") + e.what();
    } catch (...) {
        ctx->result = "ERROR: unexpected exception";
    }

    *length = static_cast<unsigned long>(ctx->result.size());
    return const_cast<char*>(ctx->result.data());
}

void plan_visualize_query_deinit(UDF_INIT* initid) {
    delete reinterpret_cast<UdfContext*>(initid->ptr);
    initid->ptr = nullptr;
}

// ── execution_plan_analyzer ───────────────────────────────────────────────────

bool execution_plan_analyzer_init(UDF_INIT* initid, UDF_ARGS* args, char* message) {
    if (args->arg_count < 1 || args->arg_count > 2) {
        snprintf(message, MYSQL_ERRMSG_SIZE,
                 "execution_plan_analyzer() requires 1-2 args: "
                 "(explain_json TEXT [, mode INT (0=compact, 1=detailed, 2=colored)])");
        return true;
    }
    if (args->arg_type[0] != STRING_RESULT)
        args->arg_type[0] = STRING_RESULT;
    if (args->arg_count == 2 && args->arg_type[1] != INT_RESULT)
        args->arg_type[1] = INT_RESULT;

    auto* ctx = new (std::nothrow) UdfContext();
    if (!ctx) {
        snprintf(message, MYSQL_ERRMSG_SIZE, "execution_plan_analyzer: out of memory");
        return true;
    }
    initid->ptr        = reinterpret_cast<char*>(ctx);
    initid->max_length = 4 * 1024 * 1024;
    initid->maybe_null = true;
    initid->const_item = false;
    return false;
}

char* execution_plan_analyzer(UDF_INIT* initid, UDF_ARGS* args,
                               char* /* result */, unsigned long* length,
                               unsigned char* is_null, unsigned char* error) {
    *is_null = 0;
    *error   = 0;

    if (!args->args[0] || args->lengths[0] == 0) {
        *is_null = 1; *length = 0;
        return nullptr;
    }

    static constexpr unsigned long kMaxInput = 16 * 1024 * 1024;
    if (args->lengths[0] > kMaxInput) {
        auto* ctx2 = reinterpret_cast<UdfContext*>(initid->ptr);
        if (ctx2) {
            ctx2->result = "ERROR: input exceeds 16 MB limit";
            *length = static_cast<unsigned long>(ctx2->result.size());
            return const_cast<char*>(ctx2->result.data());
        }
        *error = 1; *length = 0;
        return nullptr;
    }

    // mode: 0=compact, 1=detailed plain, 2=detailed with ANSI colors
    int mode = 0;
    if (args->arg_count >= 2 && args->args[1] && args->lengths[1] > 0) {
        long long mv = *reinterpret_cast<long long*>(args->args[1]);
        if (mv >= 0 && mv <= 2) mode = static_cast<int>(mv);
    }

    auto* ctx = reinterpret_cast<UdfContext*>(initid->ptr);
    if (!ctx) { *error = 1; *length = 0; return nullptr; }

    std::string json_text(args->args[0], args->lengths[0]);

    try {
        auto root = pv::build_plan_from_json_string(json_text);

        pv::AnalysisResult result;
        result.root = root;
        pv::analyze_plan(result);
        result.indexes = pv::generate_index_recommendations(result);

        pv::TableMetaMap meta;
        pv::EPAReport report(mode);
        ctx->result = report.render(result, meta);

    } catch (const std::exception& e) {
        ctx->result = std::string("ERROR: ") + e.what();
    } catch (...) {
        ctx->result = "ERROR: unexpected exception";
    }

    *length = static_cast<unsigned long>(ctx->result.size());
    return const_cast<char*>(ctx->result.data());
}

void execution_plan_analyzer_deinit(UDF_INIT* initid) {
    delete reinterpret_cast<UdfContext*>(initid->ptr);
    initid->ptr = nullptr;
}

} // extern "C"

// ── Component lifecycle ───────────────────────────────────────────────────────

static const struct {
    const char*          name;
    enum Item_result     ret_type;
    Udf_func_any         func;
    Udf_func_init        init;
    Udf_func_deinit      deinit;
} k_udfs[] = {
    {
        "execution_plan_analyzer",
        STRING_RESULT,
        reinterpret_cast<Udf_func_any>(execution_plan_analyzer),
        execution_plan_analyzer_init,
        execution_plan_analyzer_deinit
    },
    {
        "plan_visualize_json",
        STRING_RESULT,
        reinterpret_cast<Udf_func_any>(plan_visualize_json),
        plan_visualize_json_init,
        plan_visualize_json_deinit
    },
    {
        "plan_visualize_query",
        STRING_RESULT,
        reinterpret_cast<Udf_func_any>(plan_visualize_query),
        plan_visualize_query_init,
        plan_visualize_query_deinit
    },
};

static constexpr size_t k_udf_count = sizeof(k_udfs) / sizeof(k_udfs[0]);

mysql_service_status_t component_init() {
    for (size_t i = 0; i < k_udf_count; ++i) {
        if (mysql_service_udf_registration->udf_register(
                k_udfs[i].name,
                k_udfs[i].ret_type,
                k_udfs[i].func,
                k_udfs[i].init,
                k_udfs[i].deinit)) {
            for (size_t j = 0; j < i; ++j) {
                int was_present = 0;
                mysql_service_udf_registration->udf_unregister(
                    k_udfs[j].name, &was_present);
            }
            return 1;
        }
    }
    return 0;
}

mysql_service_status_t component_deinit() {
    mysql_service_status_t ret = 0;
    for (size_t i = 0; i < k_udf_count; ++i) {
        int was_present = 0;
        if (mysql_service_udf_registration->udf_unregister(
                k_udfs[i].name, &was_present))
            ret = 1;
    }
    return ret;
}

// ── Component metadata ────────────────────────────────────────────────────────

BEGIN_COMPONENT_PROVIDES(execution_plan_analyzer)
END_COMPONENT_PROVIDES();

BEGIN_COMPONENT_REQUIRES(execution_plan_analyzer)
    REQUIRES_SERVICE(udf_registration),
    REQUIRES_SERVICE(mysql_command_factory),
    REQUIRES_SERVICE(mysql_command_options),
    REQUIRES_SERVICE(mysql_command_query),
    REQUIRES_SERVICE(mysql_command_query_result),
    REQUIRES_SERVICE(mysql_current_thread_reader),
END_COMPONENT_REQUIRES();

BEGIN_COMPONENT_METADATA(execution_plan_analyzer)
    METADATA("mysql.author",  "DBA Observability Tools"),
    METADATA("mysql.dev",     "execution_plan_analyzer"),
    METADATA("mysql.license", "GPL-2.0"),
    METADATA("mysql.version", "1.0.0"),
END_COMPONENT_METADATA();

DECLARE_COMPONENT(execution_plan_analyzer, "mysql:execution_plan_analyzer")
    component_init,
    component_deinit,
END_DECLARE_COMPONENT();

DECLARE_LIBRARY_COMPONENTS
    &COMPONENT_REF(execution_plan_analyzer)
END_DECLARE_LIBRARY_COMPONENTS
