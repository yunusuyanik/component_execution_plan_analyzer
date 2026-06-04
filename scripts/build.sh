#!/usr/bin/env bash
# build.sh — build component_execution_plan_analyzer.so (Linux x86_64) via Docker.
#
# Usage (from project root or anywhere):
#   ./scripts/build.sh
#
# Output: component_execution_plan_analyzer.so in the project root.
# Transfer to target server then:
#   sudo cp component_execution_plan_analyzer.so $(mysql_config --plugindir)/
#   mysql -u root -p < sql/install.sql

set -euo pipefail

SO="component_execution_plan_analyzer.so"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

cd "${PROJECT_ROOT}"

echo "==> Building ${SO} ..."
docker build --no-cache --platform linux/amd64 -f Dockerfile.build --output "type=local,dest=${PROJECT_ROOT}" .

if [[ -f "${PROJECT_ROOT}/${SO}" ]]; then
    echo ""
    echo "==> Done: ${PROJECT_ROOT}/${SO}"
    ls -lh "${PROJECT_ROOT}/${SO}"
else
    echo "ERROR: ${SO} not found after build." >&2
    exit 1
fi
