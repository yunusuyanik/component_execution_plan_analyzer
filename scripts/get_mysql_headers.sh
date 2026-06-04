#!/usr/bin/env bash
# get_mysql_headers.sh — fetch MySQL 8.4 server component headers
# needed to build component_plan_visualizer.so.
#
# These headers are NOT in mysql-community-devel (client-side only).
# They live in the MySQL server source tree under include/.
#
# After running this script, rebuild with:
#   cmake -B build -DMYSQL_SERVER_INCLUDE_DIR=$(pwd)/mysql_server_include ..
#   cmake --build build
#
# Works on: Linux (any), macOS.  Needs: curl or wget, tar.

set -euo pipefail

MYSQL_VERSION="${1:-8.4.0}"
DEST="${2:-$(pwd)/mysql_server_include}"
GITHUB_TAG="mysql-${MYSQL_VERSION}"
TARBALL_URL="https://github.com/mysql/mysql-server/archive/refs/tags/${GITHUB_TAG}.tar.gz"
TMPDIR=$(mktemp -d)

echo "Fetching MySQL ${MYSQL_VERSION} source headers..."
echo "  From : ${TARBALL_URL}"
echo "  Into : ${DEST}"
echo ""

# ── Download ─────────────────────────────────────────────────────────────────

TARBALL="${TMPDIR}/mysql-src.tar.gz"

if command -v curl &>/dev/null; then
    curl -fSL --progress-bar -o "${TARBALL}" "${TARBALL_URL}"
elif command -v wget &>/dev/null; then
    wget -q --show-progress -O "${TARBALL}" "${TARBALL_URL}"
else
    echo "ERROR: neither curl nor wget found." >&2
    exit 1
fi

# ── Extract only the include directory ───────────────────────────────────────
# The source tarball is ~300MB but we only need include/ (~4MB).

STRIP_COMPONENTS=2   # strips "mysql-server-mysql-8.4.0/include/" prefix

mkdir -p "${DEST}"

echo ""
echo "Extracting include/ directory..."

tar xzf "${TARBALL}" \
    --strip-components="${STRIP_COMPONENTS}" \
    -C "${DEST}" \
    --wildcards \
    "*/include/mysql/components" \
    "*/include/mysql/components.h" \
    "*/include/mysql/udf_registration_types.h" \
    "*/include/mysql/service_mysql_alloc.h" \
    "*/include/mysql/components/services/udf_registration.h" \
    "*/include/mysql/components/services/log_builtins.h" \
    "*/include/mysql/components/services/log_shared.h" \
    "*/include/mysql/components/services/bits" \
    "*/include/my_inttypes.h" \
    "*/include/my_macros.h" \
    "*/include/my_compiler.h" \
    2>/dev/null || true

# Some headers pull in mysql.h / mysqld_error.h; copy a broad set.
tar xzf "${TARBALL}" \
    --strip-components="${STRIP_COMPONENTS}" \
    -C "${DEST}" \
    --wildcards \
    "*/include/mysql/*.h" \
    2>/dev/null || true

rm -rf "${TMPDIR}"

# ── Verify ───────────────────────────────────────────────────────────────────

KEY_HEADER="${DEST}/mysql/components/component_implementation.h"
if [[ -f "${KEY_HEADER}" ]]; then
    echo ""
    echo "Success!  Key header present:"
    echo "  ${KEY_HEADER}"
    echo ""
    echo "Now rebuild:"
    echo "  rm -rf build"
    echo "  cmake -B build -DMYSQL_SERVER_INCLUDE_DIR=${DEST} ."
    echo "  cmake --build build -j\$(nproc)"
else
    echo ""
    echo "WARNING: ${KEY_HEADER} not found after extraction."
    echo "The tarball layout may have changed.  Try extracting manually:"
    echo "  tar tzf /tmp/mysql-src.tar.gz | grep component_implementation"
    exit 1
fi
