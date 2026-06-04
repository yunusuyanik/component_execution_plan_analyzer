cmake_minimum_required(VERSION 3.14)
project(mysql_execution_plan_analyzer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ── Find MySQL installation ──────────────────────────────────────────────────

# Option 1: Set MYSQL_DIR to MySQL install root  (e.g. /usr/local/mysql)
# Option 2: Let cmake find mysql_config on PATH
# Option 3: Build inside MySQL source tree (uses MySQL cmake macros directly)

if(DEFINED MYSQL_DIR)
    set(MYSQL_INCLUDE_DIRS "${MYSQL_DIR}/include")
    set(MYSQL_PLUGIN_DIR   "${MYSQL_DIR}/lib/plugin")
elseif(DEFINED ENV{MYSQL_DIR})
    set(MYSQL_INCLUDE_DIRS "$ENV{MYSQL_DIR}/include")
    set(MYSQL_PLUGIN_DIR   "$ENV{MYSQL_DIR}/lib/plugin")
else()
    # Try mysql_config
    find_program(MYSQL_CONFIG_EXECUTABLE
        NAMES mysql_config mysql_config8
        HINTS /usr/local/mysql/bin /usr/bin /opt/homebrew/bin
              /opt/homebrew/opt/mysql/bin
              /usr/local/bin
    )

    if(MYSQL_CONFIG_EXECUTABLE)
        execute_process(
            COMMAND ${MYSQL_CONFIG_EXECUTABLE} --include
            OUTPUT_VARIABLE _MC_INCLUDES
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        # Strip leading "-I"
        string(REGEX REPLACE "^-I" "" MYSQL_INCLUDE_DIRS "${_MC_INCLUDES}")
        string(STRIP "${MYSQL_INCLUDE_DIRS}" MYSQL_INCLUDE_DIRS)

        execute_process(
            COMMAND ${MYSQL_CONFIG_EXECUTABLE} --plugindir
            OUTPUT_VARIABLE MYSQL_PLUGIN_DIR
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )

        message(STATUS "Found MySQL via mysql_config: ${MYSQL_CONFIG_EXECUTABLE}")
        message(STATUS "  Includes : ${MYSQL_INCLUDE_DIRS}")
        message(STATUS "  Plugin dir: ${MYSQL_PLUGIN_DIR}")
    else()
        # Common macOS Homebrew paths
        foreach(_p
            "/opt/homebrew/opt/mysql@8.4/include/mysql"
            "/opt/homebrew/opt/mysql/include/mysql"
            "/usr/local/opt/mysql@8.4/include/mysql"
            "/usr/local/opt/mysql/include/mysql"
            "/usr/include/mysql"
            "/usr/local/include/mysql"
        )
            if(EXISTS "${_p}/mysql.h")
                set(MYSQL_INCLUDE_DIRS "${_p}")
                break()
            endif()
        endforeach()

        if(NOT MYSQL_INCLUDE_DIRS)
            message(FATAL_ERROR
                "MySQL headers not found.\n"
                "Pass -DMYSQL_DIR=/path/to/mysql or ensure mysql_config is on PATH.\n"
                "Example: cmake -DMYSQL_DIR=/usr/local/mysql .."
            )
        endif()
        message(STATUS "Found MySQL headers: ${MYSQL_INCLUDE_DIRS}")
    endif()
endif()

if(NOT MYSQL_PLUGIN_DIR)
    set(MYSQL_PLUGIN_DIR "${MYSQL_INCLUDE_DIRS}/../lib/plugin")
endif()

# ── Source files (core — no MySQL headers) ───────────────────────────────────

set(PV_CORE_SOURCES
    src/json_parser.cc
    src/plan_model.cc
    src/plan_builder.cc
    src/tree_parser.cc
    src/plan_analyzer.cc
    src/index_advisor.cc
    src/plan_renderer.cc
    src/explain_visualizer.cc
    src/epa_report.cc
)

# ── Probe for MySQL server component headers ──────────────────────────────────
# These are NOT in mysql-community-devel (client headers only).
# They ship with:
#   - mysql-community-server-devel (RPM)
#   - MySQL source tree  include/
#   - MYSQL_SERVER_INCLUDE_DIR cmake variable (override)
#
# The header is included as <mysql/components/component_implementation.h>
# so the compiler needs the *parent* of the "mysql/" directory, i.e. one
# level above MYSQL_INCLUDE_DIRS.

set(_COMP_SEARCH_ROOTS
    "${MYSQL_INCLUDE_DIRS}/.."          # parent of /usr/include/mysql → /usr/include
    "${MYSQL_INCLUDE_DIRS}"             # sometimes mysql/ is already the root
    "/usr/include"
    "/usr/local/include"
    "/opt/mysql/include"
    "/usr/local/mysql/include"
)

if(DEFINED MYSQL_SERVER_INCLUDE_DIR)
    list(PREPEND _COMP_SEARCH_ROOTS "${MYSQL_SERVER_INCLUDE_DIR}")
endif()

find_file(MYSQL_COMPONENT_IMPL_H
    NAMES mysql/components/component_implementation.h
    HINTS ${_COMP_SEARCH_ROOTS}
    NO_DEFAULT_PATH
)

# ── MySQL Component shared library (conditional) ──────────────────────────────

if(MYSQL_COMPONENT_IMPL_H)
    # Strip filename to get the include root (parent of mysql/)
    get_filename_component(_MYSQL_COMP_INCLUDE_ROOT
        "${MYSQL_COMPONENT_IMPL_H}" DIRECTORY)              # …/mysql/components
    get_filename_component(_MYSQL_COMP_INCLUDE_ROOT
        "${_MYSQL_COMP_INCLUDE_ROOT}" DIRECTORY)             # …/mysql
    get_filename_component(_MYSQL_COMP_INCLUDE_ROOT
        "${_MYSQL_COMP_INCLUDE_ROOT}" DIRECTORY)             # parent of mysql/

    message(STATUS "Found MySQL component headers in: ${_MYSQL_COMP_INCLUDE_ROOT}")
    message(STATUS "Building component_execution_plan_analyzer.so")

    add_library(execution_plan_analyzer MODULE
        ${PV_CORE_SOURCES}
        src/component.cc
    )

    target_include_directories(execution_plan_analyzer PRIVATE
        src
        "${MYSQL_INCLUDE_DIRS}"
        "${_MYSQL_COMP_INCLUDE_ROOT}"
    )

    target_compile_options(execution_plan_analyzer PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
            -Wall -Wextra -Wno-unused-parameter -fno-rtti>
        $<$<CXX_COMPILER_ID:MSVC>:/W3 /GR->
    )

    # Components are dlopen'd by the server — never link libmysqlclient.
    if(APPLE)
        set_target_properties(execution_plan_analyzer PROPERTIES
            LINK_FLAGS "-undefined dynamic_lookup")
    endif()

    set_target_properties(execution_plan_analyzer PROPERTIES
        PREFIX ""
        OUTPUT_NAME "component_execution_plan_analyzer"
        SUFFIX ".so"
    )

    install(TARGETS execution_plan_analyzer
        LIBRARY DESTINATION "${MYSQL_PLUGIN_DIR}")

else()
    message(STATUS "")
    message(STATUS "┌─────────────────────────────────────────────────────┐")
    message(STATUS "│  MySQL server component headers NOT found.          │")
    message(STATUS "│  component_execution_plan_analyzer.so will NOT be built. │")
    message(STATUS "│                                                     │")
    message(STATUS "│  To enable the .so build, choose one option:        │")
    message(STATUS "│                                                     │")
    message(STATUS "│  Option A — RPM (Oracle/RHEL/CentOS):               │")
    message(STATUS "│    yum install mysql-community-server-devel         │")
    message(STATUS "│                                                     │")
    message(STATUS "│  Option B — Debian/Ubuntu:                          │")
    message(STATUS "│    see scripts/get_mysql_headers.sh                 │")
    message(STATUS "│                                                     │")
    message(STATUS "│  Option C — Point at MySQL source tree:             │")
    message(STATUS "│    cmake -DMYSQL_SERVER_INCLUDE_DIR=                │")
    message(STATUS "│          /path/to/mysql-8.4-src/include ..          │")
    message(STATUS "└─────────────────────────────────────────────────────┘")
    message(STATUS "")
    message(STATUS "pv_test_standalone (no MySQL headers) will still build.")
    message(STATUS "It validates the full parser → analyzer → renderer pipeline.")
    message(STATUS "")
endif()

# ── Standalone test executable ────────────────────────────────────────────────
# Builds without MySQL headers — uses a stub to test core logic.

add_executable(pv_test_standalone
    src/json_parser.cc
    src/plan_model.cc
    src/plan_builder.cc
    src/tree_parser.cc
    src/plan_analyzer.cc
    src/index_advisor.cc
    src/plan_renderer.cc
    src/explain_visualizer.cc
    tests/standalone_test.cc
)

target_include_directories(pv_test_standalone PRIVATE src)
target_compile_definitions(pv_test_standalone PRIVATE PV_STANDALONE_TEST=1)
target_compile_options(pv_test_standalone PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wno-unused-parameter>
)

message(STATUS "")
message(STATUS "=== execution_plan_analyzer build configured ===")
message(STATUS "  MySQL headers : ${MYSQL_INCLUDE_DIRS}")
message(STATUS "  Plugin dir    : ${MYSQL_PLUGIN_DIR}")
message(STATUS "  C++ standard  : C++${CMAKE_CXX_STANDARD}")
message(STATUS "")
message(STATUS "Build:   cmake --build .")
message(STATUS "Test:    ./build/pv_test_standalone --demo")
message(STATUS "Build .so: ./scripts/build.sh  (Docker, outputs component_execution_plan_analyzer.so)")
message(STATUS "")
