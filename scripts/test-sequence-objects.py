#!/usr/bin/env python3
"""Run sequence lifecycle tests only against newly created disposable containers.

Uses already-downloaded images, binds published ports to loopback, never reads
saved connections, and removes its own containers even when a test fails.
"""
import argparse
import base64
import http.client
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import time
import uuid


def docker(*args):
    return subprocess.check_output(["docker", *args], text=True, stderr=subprocess.STDOUT).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--routine-binary",type=Path,help="Also run routine lifecycles in the newly created compatible fixture")
    engines = ["postgres", "mariadb", "tidb", "cockroach", "databend", "firebird", "firebird3",
               "oracle", "sqlserver", "opengauss", "yugabyte", "oceanbase", "greatsql", "doltgres", "polardbx", "polardbx-standard", "doltgres-protocol"]
    parser.add_argument("--engines", nargs="+", default=engines, choices=engines)
    parser.add_argument("--opengauss-jar", type=Path,
                        help="Official openGauss JDBC JAR; required when testing openGauss")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    binary = build / "navidog-sequence-tests"
    if not binary.is_file():
        parser.error("Build navidog-sequence-tests before running this script")
    specs = {
        "postgres": ("postgres:18", 5432, "NAVIDOG_SEQUENCE_PG_PORT",
                     ["-e", "POSTGRES_HOST_AUTH_METHOD=trust", "-e", "POSTGRES_DB=navidog_sequences",
                      "-e", "POSTGRES_USER=navidog_sequence_owner"], []),
        "mariadb": ("mariadb:11.4", 3306, "NAVIDOG_SEQUENCE_MARIA_PORT",
                    ["-e", "MARIADB_ALLOW_EMPTY_ROOT_PASSWORD=1", "-e", "MARIADB_ROOT_HOST=%",
                     "-e", "MARIADB_DATABASE=navidog_sequences"], []),
        "tidb": ("pingcap/tidb:v8.5.7", 4000, "NAVIDOG_SEQUENCE_TIDB_PORT", [],
                 ["--store=unistore", "--path=/tmp/navidog-sequences", "--host=0.0.0.0"]),
        "cockroach": ("cockroachdb/cockroach:v25.2.3", 26257, "NAVIDOG_SEQUENCE_COCKROACH_PORT", [],
                      ["start-single-node", "--insecure", "--cache=128MiB", "--max-sql-memory=128MiB"]),
        "databend": ("datafuselabs/databend:v1.2.925-patch-15", 8000, "NAVIDOG_SEQUENCE_DATABEND_PORT", [], []),
        "firebird": ("firebirdsql/firebird:5.0.4", 3050, "NAVIDOG_SEQUENCE_FIREBIRD_PORT", [], []),
        "firebird3": ("firebirdsql/firebird:3.0.13", 3050, "NAVIDOG_SEQUENCE_FIREBIRD3_PORT", [], []),
        "oracle": ("gvenzl/oracle-free:slim-faststart", 1521, "NAVIDOG_SEQUENCE_ORACLE_PORT",
                   ["--shm-size=1g", "--memory=4g"], []),
        "sqlserver": ("mcr.microsoft.com/mssql/server:2022-latest", 1433, "NAVIDOG_SEQUENCE_SQLSERVER_PORT",
                      ["-e", "ACCEPT_EULA=Y", "-e", "MSSQL_PID=Developer", "--memory=3g"], []),
        "opengauss": ("enmotech/opengauss-lite:latest", 5432, "NAVIDOG_SEQUENCE_OPENGAUSS_PORT",
                      ["--shm-size=512m", "--memory=3g"], []),
        "yugabyte": ("yugabytedb/yugabyte:2026.1.3.0-b100", 5433, "NAVIDOG_SEQUENCE_YUGABYTE_PORT", [],
                     ["bin/yugabyted", "start", "--base_dir=/tmp/navidog-sequences", "--background=false"]),
        "oceanbase": ("oceanbase/oceanbase-ce:latest", 2881, "NAVIDOG_SEQUENCE_OCEANBASE_PORT",
                      ["-e", "MODE=slim", "--memory=6g"], []),
        "greatsql": ("greatsql/greatsql:8.4.4-5", 3306, "NAVIDOG_SEQUENCE_GREATSQL_PORT", ["--memory=2g"], []),
        "doltgres": ("dolthub/doltgresql:1.4.0", 5432, "NAVIDOG_SEQUENCE_DOLTGRES_PORT", ["--memory=1g"], []),
        "doltgres-protocol": ("postgres:18", 5432, "NAVIDOG_SEQUENCE_DOLTGRES_PROTOCOL_PORT",
                              ["-e", "POSTGRES_HOST_AUTH_METHOD=trust", "-e", "POSTGRES_DB=navidog_sequences", "-e", "POSTGRES_USER=navidog_sequence_owner"], []),
        "polardbx": ("polardbx/polardb-x:v2.4.2_5.4.19-20250825", 8527, "NAVIDOG_SEQUENCE_POLARDBX_PORT",
                     ["-e", "mem_size=1024", "--memory=6g"], []),
    }
    specs["polardbx-standard"] = (
        "polardbx-opensource-registry.cn-beijing.cr.aliyuncs.com/polardbx/polardbx-engine:v2.5.0_8.4.21-20260918",
        3306, "NAVIDOG_SEQUENCE_POLARDBX_STANDARD_PORT",
        ["--memory=2g", "--cpus=2", "--entrypoint", "/bin/bash"],
        ["-c", "set -e; mkdir -p /tmp/navidog-sequences; "
         "mysqld --no-defaults --initialize-insecure --skip-enable-consensus --user=root --datadir=/tmp/navidog-sequences --innodb-buffer-pool-size=128M; "
         "exec mysqld --no-defaults --skip-enable-consensus --user=root --datadir=/tmp/navidog-sequences --socket=/tmp/navidog.sock "
         "--bind-address=0.0.0.0 --port=3306 --innodb-buffer-pool-size=128M --loose-mysqlx=0"])
    failures = []
    for engine in args.engines:
        image, private_port, variable, options, command = specs[engine]
        name = "navidog-sequence-test-" + engine + "-" + uuid.uuid4().hex[:8]
        print(f"Starting disposable {engine}", flush=True)
        started = False
        sensitive = True
        password = "Nd9@" + secrets.token_hex(10)
        try:
            docker("image", "inspect", image, "--format", "{{.Id}}")
            env = os.environ.copy()
            for key in list(env):
                if key.startswith("NAVIDOG_SEQUENCE_TEST_"):
                    env.pop(key)
            sensitive = engine in ("databend", "firebird", "firebird3", "oracle", "sqlserver", "opengauss", "greatsql", "doltgres", "polardbx", "polardbx-standard")
            if sensitive:
                env["NAVIDOG_SEQUENCE_TEST_PASSWORD"] = password
            options = list(options)
            if engine == "databend":
                # The image waits only one second for metadata startup. Wait for
                # its local gRPC port before starting the query process.
                options += ["--entrypoint", "/bin/bash"]
                command = ["-c", "sed '0,/sleep 1/s#sleep 1#until (echo > /dev/tcp/127.0.0.1/9191) 2>/dev/null; do sleep 0.2; done#' /bootstrap.sh > /tmp/sequence-bootstrap.sh; exec bash /tmp/sequence-bootstrap.sh"]
                options += ["-e", "QUERY_DEFAULT_USER=navidog_sequence_owner",
                            "-e", "QUERY_DEFAULT_PASSWORD=" + password]
                env["NAVIDOG_SEQUENCE_TEST_PASSWORD"] = password
            elif engine in ("firebird", "firebird3"):
                options += ["-e", "FIREBIRD_ROOT_PASSWORD=" + password,
                            "-e", "FIREBIRD_DATABASE=navidog_sequences.fdb",
                            "-e", "FIREBIRD_DATABASE_DEFAULT_CHARSET=UTF8"]
            elif engine == "oracle":
                options += ["-e", "ORACLE_PASSWORD=" + password,
                            "-e", "APP_USER=NAVIDOG_SEQUENCE_OWNER",
                            "-e", "APP_USER_PASSWORD=" + password]
                env.update(NAVIDOG_SEQUENCE_TEST_USER="NAVIDOG_SEQUENCE_OWNER",
                           NAVIDOG_SEQUENCE_TEST_DATABASE="FREEPDB1")
            elif engine == "sqlserver":
                options += ["-e", "MSSQL_SA_PASSWORD=" + password]
                env.update(NAVIDOG_SEQUENCE_TEST_USER="sa", NAVIDOG_SEQUENCE_TEST_DATABASE="master")
            elif engine == "opengauss":
                if not args.opengauss_jar or not args.opengauss_jar.is_file():
                    raise RuntimeError("Pass --opengauss-jar with an official JDBC JAR")
                options += ["-e", "GS_PASSWORD=" + password]
                env.update(NAVIDOG_SEQUENCE_TEST_USER="navidog_sequence_owner",
                           NAVIDOG_SEQUENCE_TEST_DATABASE="postgres",
                           NAVIDOG_SEQUENCE_TEST_JAR=str(args.opengauss_jar.resolve()))
            elif engine == "yugabyte":
                env.update(NAVIDOG_SEQUENCE_TEST_USER="yugabyte", NAVIDOG_SEQUENCE_TEST_DATABASE="yugabyte")
            elif engine == "oceanbase":
                env.update(NAVIDOG_SEQUENCE_TEST_USER="root", NAVIDOG_SEQUENCE_TEST_DATABASE="test")
            elif engine == "greatsql":
                options += ["-e", "MYSQL_ROOT_PASSWORD=" + password, "-e", "MYSQL_ROOT_HOST=%", "-e", "MYSQL_DATABASE=navidog_sequences"]
                env.update(NAVIDOG_SEQUENCE_TEST_USER="root", NAVIDOG_SEQUENCE_TEST_DATABASE="navidog_sequences")
            elif engine == "doltgres":
                options += ["-e", "DOLTGRES_USER=postgres", "-e", "DOLTGRES_PASSWORD=" + password]
                env.update(NAVIDOG_SEQUENCE_TEST_USER="postgres", NAVIDOG_SEQUENCE_TEST_DATABASE="postgres")
            elif engine == "doltgres-protocol":
                env.update(NAVIDOG_SEQUENCE_TEST_USER="navidog_sequence_owner", NAVIDOG_SEQUENCE_TEST_DATABASE="navidog_sequences")
            elif engine == "polardbx-standard":
                env.update(NAVIDOG_SEQUENCE_TEST_USER="navidog_sequence_owner", NAVIDOG_SEQUENCE_TEST_DATABASE="navidog_sequences")
            elif engine == "polardbx":
                bootstrap_password = os.environ.get("NAVIDOG_SEQUENCE_POLARDBX_BOOTSTRAP_PASSWORD", "")
                if not bootstrap_password:
                    raise RuntimeError("Set the disposable image's initial password in NAVIDOG_SEQUENCE_POLARDBX_BOOTSTRAP_PASSWORD")
                env.update(NAVIDOG_SEQUENCE_TEST_USER="navidog_sequence_owner", NAVIDOG_SEQUENCE_TEST_DATABASE="navidog_sequences")

            def service_sql(sql="SELECT 1;"):
                if engine == "oracle":
                    cmd = ["/bin/bash", "-c", 'exec "$ORACLE_HOME/bin/sqlplus" -s / as sysdba']
                    sql = "WHENEVER SQLERROR EXIT FAILURE\nALTER SESSION SET CONTAINER=FREEPDB1;\n" + sql + "\nEXIT;\n"
                elif engine == "sqlserver":
                    cmd = ["/bin/bash", "-c", 'IFS= read -r SQLCMDPASSWORD; export SQLCMDPASSWORD; exec /opt/mssql-tools18/bin/sqlcmd -C -S localhost -U sa -b']
                    sql = password + "\n" + sql + "\nGO\n"
                elif engine == "opengauss":
                    cmd = ["su", "-", "omm", "-c", "IFS= read -r PGPASSWORD; export PGPASSWORD; exec gsql -h /tmp -X -v ON_ERROR_STOP=1 -d postgres"]
                    sql = password + "\n" + sql
                elif engine == "yugabyte":
                    cmd = ["/bin/bash", "-c", 'exec bin/ysqlsh -h "$(hostname)" -U yugabyte -d yugabyte -v ON_ERROR_STOP=1']
                elif engine == "oceanbase":
                    cmd = ["obclient", "-h127.0.0.1", "-P2881", "-uroot", "-Dtest", "-e", sql]
                    sql = ""
                elif engine == "polardbx-standard":
                    cmd = ["mysql", "-uroot", "--socket=/tmp/navidog.sock", "--batch"]
                elif engine in ("greatsql", "polardbx"):
                    cmd = ["/bin/bash", "-c", 'IFS= read -r MYSQL_PWD; export MYSQL_PWD; exec mysql -h127.0.0.1 -P' + str(private_port) + ' -u' + ("root" if engine == "greatsql" else "polardbx_root") + ' --batch']
                    sql = (password if engine == "greatsql" else bootstrap_password) + "\n" + sql
                else:
                    cmd = ["/bin/bash", "-c", 'IFS= read -r ISC_PASSWORD; export ISC_PASSWORD; exec isql -b -q -user SYSDBA /var/lib/firebird/data/navidog_sequences.fdb']
                    sql = password + "\n" + sql.replace("SELECT 1;", "SELECT 1 FROM RDB$DATABASE;")
                return subprocess.run(["docker", "exec", "-i", name, *cmd], input=sql, text=True,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=8).returncode == 0
            started = True
            docker("run", "--detach", "--name", name, "--label", "navidog.test=sequence-objects",
                   "--publish", f"127.0.0.1::{private_port}", *options, image, *command)
            try:
                port = int(docker("port", name, f"{private_port}/tcp").splitlines()[0].rsplit(":", 1)[1])
            except subprocess.CalledProcessError:
                if not sensitive:
                    print(docker("logs", "--tail", "30", name), flush=True)
                raise
            deadline = time.monotonic() + (300 if engine in ("polardbx", "polardbx-standard") else 240 if engine in ("oracle", "oceanbase", "sqlserver", "greatsql") else 120)
            while True:
                if docker("inspect", "--format", "{{.State.Running}}", name) != "true":
                    if not sensitive:
                        print(docker("logs", "--tail", "20", name), flush=True)
                    raise RuntimeError(f"{engine} exited before accepting connections")
                try:
                    ready = False
                    with socket.create_connection(("127.0.0.1", port), timeout=0.5) as connection:
                        if engine in ("mariadb", "tidb"):
                            greeting = connection.recv(5)
                            ready = len(greeting) == 5 and greeting[4] == 10
                        elif engine in ("postgres", "doltgres-protocol"):
                            ready = subprocess.run(["docker", "exec", name, "pg_isready", "-h", "127.0.0.1", "-U", "navidog_sequence_owner", "-d", "navidog_sequences"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
                        elif engine == "doltgres":
                            client = shutil.which("psql")
                            if not client: raise RuntimeError("Install psql to check readiness of the owned DoltgreSQL fixture")
                            client_env = dict(os.environ, PGPASSWORD=password, PGCONNECT_TIMEOUT="2")
                            ready = subprocess.run([client, "-h", "127.0.0.1", "-p", str(port), "-U", "postgres", "-d", "postgres", "-c", "SELECT 1"], env=client_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5).returncode == 0
                        elif engine == "cockroach":
                            ready = subprocess.run(["docker", "exec", name, "/cockroach/cockroach", "sql", "--insecure", "--host=127.0.0.1", "--execute=SELECT 1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
                        elif engine in ("firebird", "firebird3", "oracle", "sqlserver", "opengauss", "yugabyte", "oceanbase", "greatsql", "polardbx", "polardbx-standard"):
                            ready = service_sql()
                            if engine == "oracle":
                                ready = ready and "DATABASE IS READY TO USE!" in docker("logs", name)
                            if engine == "opengauss":
                                ready = ready and "init process complete" in docker("logs", name)
                        else:
                            request = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
                            credentials = base64.b64encode(("navidog_sequence_owner:" + env["NAVIDOG_SEQUENCE_TEST_PASSWORD"]).encode()).decode()
                            request.request("POST", "/v1/query", json.dumps({"sql": "SELECT 1"}), {"Content-Type": "application/json", "Authorization": "Basic " + credentials})
                            response = request.getresponse()
                            payload = response.read()
                            ready = response.status == 200 and not json.loads(payload).get("error")
                            request.close()
                    if ready:
                        break
                    if time.monotonic() >= deadline:
                        raise RuntimeError(f"{engine} did not become ready")
                    time.sleep(0.3)
                except (OSError, http.client.HTTPException, ValueError, subprocess.TimeoutExpired):
                    if time.monotonic() >= deadline:
                        raise RuntimeError(f"{engine} did not become ready")
                    time.sleep(0.3)
            if engine == "opengauss" and not service_sql("CREATE USER navidog_sequence_owner WITH SYSADMIN PASSWORD '" + password + "';\n"):
                raise RuntimeError("Owned openGauss user setup failed")
            if engine == "polardbx-standard" and not service_sql(
                    "CREATE DATABASE navidog_sequences;\nCREATE USER 'navidog_sequence_owner'@'%' IDENTIFIED WITH mysql_native_password BY '" +
                    password + "';\nGRANT ALL PRIVILEGES ON navidog_sequences.* TO 'navidog_sequence_owner'@'%';\n"):
                raise RuntimeError("Owned Sequence Engine user setup failed")
            if engine == "polardbx" and not service_sql("CREATE DATABASE navidog_sequences MODE=DRDS;\nCREATE USER 'navidog_sequence_owner'@'%' IDENTIFIED BY '" + password + "';\nGRANT ALL PRIVILEGES ON navidog_sequences.* TO 'navidog_sequence_owner'@'%';\n"):
                raise RuntimeError("Owned PolarDB-X user setup failed")
            if args.routine_binary and engine=="polardbx-standard" and not service_sql("GRANT ALL PRIVILEGES ON *.* TO 'navidog_sequence_owner'@'%' WITH GRANT OPTION;\n"):
                raise RuntimeError("Owned routine test privileges could not be initialized")
            env[variable] = str(port)
            log = build / f"sequence-{engine}.txt"
            result = subprocess.run([str(binary), f"ownedNetworkLifecycle:{engine}", "-o", f"{log},txt"],
                                    env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
            report = log.read_text() if log.exists() else ""
            print(report, flush=True)
            if result.returncode:
                # Do not dump container configuration or command arguments;
                # their ephemeral authentication values must remain in memory.
                if result.stdout:
                    print(result.stdout, flush=True)
                failures.append(engine)
            if args.routine_binary and engine in ("polardbx-standard", "databend"):
                routine_env=dict(env,NAVIDOG_ROUTINE_FIXTURE="disposable",NAVIDOG_ROUTINE_KIND="polardbx-standard" if engine=="polardbx-standard" else "databend",NAVIDOG_ROUTINE_PORT=str(port))
                for field in ("USER","PASSWORD","DATABASE"):
                    routine_env["NAVIDOG_ROUTINE_"+field]=env.get("NAVIDOG_SEQUENCE_TEST_"+field,"")
                if engine=="databend":routine_env.update(NAVIDOG_ROUTINE_USER="navidog_sequence_owner",NAVIDOG_ROUTINE_DATABASE="default")
                routine_tests=["disposableServerRoutineLifecycle"]
                if engine=="databend":routine_tests.append("disposableDatabendRoutinesPreserveGrantsTagsAndOverloads")
                executed=subprocess.run([str(args.routine_binary.resolve()),*routine_tests],env=routine_env,capture_output=True,text=True,timeout=180)
                print((executed.stdout+executed.stderr).replace(password,"[redacted]"),flush=True)
                if executed.returncode:failures.append(engine+" routines")
        except (subprocess.SubprocessError, OSError, RuntimeError, ValueError) as error:
            print(f"{engine}: {type(error).__name__}; inspect its test report for details", flush=True)
            detail = error.output if isinstance(error, subprocess.CalledProcessError) else str(error)
            detail = str(detail).replace(password, "[redacted]")
            if engine == "polardbx" and 'bootstrap_password' in locals() and bootstrap_password: detail = detail.replace(bootstrap_password, "[redacted]")
            print(detail, flush=True)
            if sensitive and started:
                logs = subprocess.run(["docker", "logs", "--tail", "20", name], capture_output=True, text=True)
                # Startup diagnostics can contain generated authentication data.
                # Redact our secret and omit credential-related lines entirely.
                diagnostics = (logs.stdout + logs.stderr).replace(password, "[redacted]")
                if engine == "polardbx" and 'bootstrap_password' in locals() and bootstrap_password: diagnostics = diagnostics.replace(bootstrap_password, "[redacted]")
                lines = diagnostics.splitlines()
                print("\n".join(line for line in lines if not any(word in line.lower() for word in
                      ("password", "identified by", "auth_string"))), flush=True)
            failures.append(engine)
        finally:
            if started:
                subprocess.run(["docker", "rm", "--force", "--volumes", name],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    if failures:
        print("Failed: " + ", ".join(failures), flush=True)
        return 1
    print("All disposable sequence-service tests passed", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
