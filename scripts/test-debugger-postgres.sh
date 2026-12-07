#!/usr/bin/env bash
set -euo pipefail
# Uses only a fresh temporary cluster; never probes an existing server.
project_dir="$(cd "$(dirname "$0")/.." && pwd)"
pg_bin="${QUESAIL_DEBUG_PG_BIN:-/opt/homebrew/opt/postgresql@15/bin}"
test_binary="${QUESAIL_DEBUG_TEST_BINARY:-$project_dir/build/quesail-debugger-tests}"
if [[ ! -x "$pg_bin/initdb" || ! -x "$test_binary" ]]; then
  echo 'Build quesail-debugger-tests and set QUESAIL_DEBUG_PG_BIN to a PostgreSQL server bin directory.' >&2
  exit 1
fi
cluster_dir="$(mktemp -d "${TMPDIR:-/tmp}/quesail-debugger-test.XXXXXX")"
cleanup() {
  "$pg_bin/pg_ctl" -D "$cluster_dir/data" -m immediate -w stop >/dev/null 2>&1 || true
  rm -rf -- "$cluster_dir"
}
trap cleanup EXIT
port="$(python3 - <<'PY'
import socket
with socket.socket() as sock:
    sock.bind(('127.0.0.1', 0))
    print(sock.getsockname()[1])
PY
)"
"$pg_bin/initdb" -D "$cluster_dir/data" --no-locale -E UTF8 -A trust >/dev/null
cat >> "$cluster_dir/data/postgresql.conf" <<CONFIG
listen_addresses='127.0.0.1'
port=$port
shared_preload_libraries='plugin_debugger'
unix_socket_directories='$cluster_dir'
CONFIG
"$pg_bin/pg_ctl" -D "$cluster_dir/data" -l "$cluster_dir/server.log" -w start >/dev/null
"$pg_bin/createdb" -h 127.0.0.1 -p "$port" quesail_debugger_test
"$pg_bin/psql" -X -v ON_ERROR_STOP=1 -h 127.0.0.1 -p "$port" -d quesail_debugger_test -c 'CREATE EXTENSION pldbgapi'
QUESAIL_DEBUG_TEST_PORT="$port" "$test_binary"
