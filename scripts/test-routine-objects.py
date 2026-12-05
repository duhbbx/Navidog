#!/usr/bin/env python3
"""Verify routine and trigger lifecycles in newly created disposable containers.

Never reads saved profiles or reuses existing containers. Credentials are generated
in memory, passed through the environment, and never printed or written to files.
"""
import argparse
import os
from pathlib import Path
import secrets
import subprocess
import time
import uuid
import json
import urllib.request
import urllib.error


def docker(*args):
    return subprocess.check_output(["docker", *args], text=True, stderr=subprocess.STDOUT).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--engines", nargs="+", default=["postgres", "mysql", "mariadb", "firebird"],
                        choices=["postgres", "timescale", "mysql", "mariadb", "greatsql", "firebird",
                                 "firebird3", "cockroach", "yugabyte", "oracle", "sqlserver", "opengauss", "dameng", "db2", "clickhouse", "dolt", "doltgres", "trino", "oceanbase", "vastbase", "iris", "spanner"])
    parser.add_argument("--opengauss-jar", type=Path)
    parser.add_argument("--dameng-jar", type=Path)
    parser.add_argument("--db2-jar", type=Path)
    parser.add_argument("--trino-jar", type=Path)
    parser.add_argument("--iris-jar", type=Path)
    parser.add_argument("--spanner-jar", type=Path)
    parser.add_argument("--spanner-emulator-dir", type=Path, help="Extracted official Linux emulator release, mounted read-only into a new Debian container with tzdata")
    parser.add_argument("--keep-on-failure", action="store_true", help="Keep only this run's failed container for local diagnosis; remove it manually with docker rm -fv")
    args = parser.parse_args()
    binary = args.binary.resolve() if args.binary else args.build_dir.resolve() / "navidog-routine-tests"
    if not binary.is_file():
        parser.error("Build navidog-routine-tests first")
    specs = {
        "postgres": ("postgres:18", 5432, "postgres", "navidog_routines", "navidog_owner"),
        "timescale": ("timescale/timescaledb:latest-pg16", 5432, "timescaledb", "navidog_routines", "navidog_owner"),
        "mysql": ("mysql:8.4.11", 3306, "mysql", "navidog_routines", "root"),
        "mariadb": ("mariadb:11.4", 3306, "mariadb", "navidog_routines", "root"),
        "greatsql": ("greatsql/greatsql:8.4.4-5", 3306, "greatsql", "navidog_routines", "root"),
        "firebird": ("firebirdsql/firebird:5.0.4", 3050, "firebird", "/var/lib/firebird/data/navidog_routines.fdb", "SYSDBA"),
        "firebird3": ("firebirdsql/firebird:3.0.13", 3050, "firebird", "/var/lib/firebird/data/navidog_routines.fdb", "SYSDBA"),
        "cockroach": ("cockroachdb/cockroach:v25.2.3", 26257, "cockroachdb", "defaultdb", "root"),
        "yugabyte": ("yugabytedb/yugabyte:2026.1.3.0-b100", 5433, "yugabytedb", "yugabyte", "yugabyte"),
        "oracle": ("gvenzl/oracle-free:slim-faststart", 1521, "oracle", "FREEPDB1", "NAVIDOG_OWNER"),
        "sqlserver": ("mcr.microsoft.com/mssql/server:2022-latest", 1433, "sqlserver", "master", "sa"),
        "opengauss": ("enmotech/opengauss-lite:latest", 5432, "opengauss", "postgres", "navidog_owner"),
        "dameng": ("dm8_single:dm8_20240715_rev232765_x86_rh6_64", 5236, "dameng", "DAMENG", "SYSDBA"),
        "db2": ("icr.io/db2_community/db2:11.5.9.0", 50000, "db2", "NDTEST", "db2inst1"),
        "clickhouse": ("clickhouse/clickhouse-server:25.8", 9000, "clickhouse", "navidog_routines", "default"),
        "dolt": ("dolthub/dolt-sql-server:latest", 3306, "dolt", "navidog_routines", "root"),
        "doltgres": ("docker.1ms.run/dolthub/doltgresql:1.4.0", 5432, "doltgres", "postgres", "postgres"),
        "trino": ("trinodb/trino:484", 8080, "trino", "memory", "navidog_owner"),
        "oceanbase": ("oceanbase/oceanbase-ce:latest", 2881, "oceanbase", "navidog_routines", "root@test"),
        "vastbase": ("thankwhite/vastbase_g100:2.2.15", 5432, "vastbase", "postgres", "navidog_owner"),
        "iris": ("intersystems/iris-community:latest-cd", 1972, "iris", "USER", "navidog_owner"),
        # This official Debian-based image supplies tzdata and libstdc++; its
        # PostgreSQL server is never started. Only the official emulator runs.
        "spanner": ("postgres:18", 9010, "spanner", "projects/navidog-owned/instances/owned-instance/databases/owned-routines", ""),
    }
    failed = []
    for engine in args.engines:
        image, private_port, kind, database, user = specs[engine]
        name = "navidog-routine-test-" + engine + "-" + uuid.uuid4().hex[:8]
        password = "Nd9@" + secrets.token_hex(10)
        print(f"Starting disposable {engine}", flush=True)
        started = False
        try:
            docker("image", "inspect", image, "--format", "{{.Id}}")
            options, command = [], []
            env = {key: value for key, value in os.environ.items() if not key.startswith("NAVIDOG_ROUTINE_")}
            if engine in ("postgres", "timescale"):
                options = ["-e", "POSTGRES_HOST_AUTH_METHOD=trust", "-e", "POSTGRES_DB="+database,
                           "-e", "POSTGRES_USER="+user]
                password = ""
            elif engine in ("mysql", "greatsql"):
                options = ["-e", "MYSQL_ROOT_PASSWORD="+password, "-e", "MYSQL_ROOT_HOST=%",
                           "-e", "MYSQL_DATABASE="+database, "--memory=2g"]
            elif engine == "mariadb":
                options = ["-e", "MARIADB_ROOT_PASSWORD="+password, "-e", "MARIADB_ROOT_HOST=%",
                           "-e", "MARIADB_DATABASE="+database]
            elif engine == "oceanbase":
                options = ["--memory=6g", "-e", "MODE=MINI", "-e", "OB_DATABASE="+database,
                           "-e", "OB_SYS_PASSWORD="+password, "-e", "OB_TENANT_PASSWORD="+password]
            elif engine.startswith("firebird"):
                options = ["-e", "FIREBIRD_ROOT_PASSWORD="+password, "-e", "FIREBIRD_DATABASE=navidog_routines.fdb",
                           "-e", "FIREBIRD_DATABASE_DEFAULT_CHARSET=UTF8"]
            elif engine == "trino":
                password = ""
                if not args.trino_jar or not args.trino_jar.is_file():
                    raise RuntimeError("--trino-jar must identify an official JDBC JAR")
                options = ["--memory=3g"]
                env["NAVIDOG_ROUTINE_JAR"] = str(args.trino_jar.resolve())
            elif engine == "iris":
                if not args.iris_jar or not args.iris_jar.is_file():
                    raise RuntimeError("--iris-jar must identify an official JDBC JAR")
                env["NAVIDOG_ROUTINE_JAR"] = str(args.iris_jar.resolve())
                options = ["--memory=2g"]
                command = ["--check-caps", "false"]
            elif engine == "spanner":
                if not args.spanner_jar or not args.spanner_jar.is_file() or not args.spanner_emulator_dir or not (args.spanner_emulator_dir / "gateway_main").is_file():
                    raise RuntimeError("Spanner requires --spanner-jar and --spanner-emulator-dir from official releases")
                password = ""
                env["NAVIDOG_ROUTINE_JAR"] = str(args.spanner_jar.resolve())
                options = ["--memory=3g", "--entrypoint", "/spanner/gateway_main", "--publish", "127.0.0.1::9020", "--mount", "type=bind,source="+str(args.spanner_emulator_dir.resolve())+",target=/spanner,readonly", "--workdir", "/spanner"]
                command = ["--grpc_binary=/spanner/emulator_main", "--hostname=0.0.0.0", "--grpc_port=9010", "--http_port=9020"]
            elif engine == "doltgres":
                options = ["-e", "POSTGRES_PASSWORD="+password]
            elif engine == "dolt":
                options = ["-e", "DOLT_ROOT_PASSWORD="+password, "-e", "DOLT_ROOT_HOST=%", "-e", "DOLT_DATABASE="+database]
            elif engine == "clickhouse":
                options = ["-e", "CLICKHOUSE_DB="+database, "-e", "CLICKHOUSE_PASSWORD="+password, "-e", "CLICKHOUSE_DEFAULT_ACCESS_MANAGEMENT=1"]
            elif engine in ("dameng", "db2"):
                jar = args.dameng_jar if engine == "dameng" else args.db2_jar
                if not jar or not jar.is_file():
                    raise RuntimeError("--"+engine+"-jar must identify an official JDBC JAR")
                env["NAVIDOG_ROUTINE_JAR"] = str(jar.resolve())
                if engine == "dameng":
                    options = ["--memory=3g", "-e", "SYSDBA_PWD="+password, "-e", "ADMIN_PWD="+password, "-e", "PAGE_SIZE=16", "-e", "CASE_SENSITIVE=Y"]
                else:
                    options = ["--cap-add=IPC_OWNER", "--cap-add=SYS_RESOURCE", "--shm-size=1g", "--memory=4g", "-e", "LICENSE=accept", "-e", "DB2INST1_PASSWORD="+password, "-e", "DBNAME="+database, "-e", "ARCHIVE_LOGS=false", "-e", "AUTOCONFIG=false"]
            elif engine == "cockroach":
                password = ""
                command = ["start-single-node", "--insecure", "--cache=128MiB", "--max-sql-memory=128MiB"]
            elif engine == "yugabyte":
                password = ""
                command = ["bin/yugabyted", "start", "--base_dir=/tmp/navidog-routines", "--background=false"]
            elif engine == "oracle":
                options = ["--shm-size=1g", "--memory=4g", "-e", "ORACLE_PASSWORD="+password,
                           "-e", "APP_USER="+user, "-e", "APP_USER_PASSWORD="+password]
            elif engine == "sqlserver":
                options = ["-e", "ACCEPT_EULA=Y", "-e", "MSSQL_PID=Developer",
                           "-e", "MSSQL_SA_PASSWORD="+password, "--memory=3g"]
            elif engine == "opengauss":
                if not args.opengauss_jar or not args.opengauss_jar.is_file():
                    raise RuntimeError("--opengauss-jar must identify an official JDBC JAR")
                options = ["--shm-size=512m", "--memory=3g", "-e", "GS_PASSWORD="+password]
                env["NAVIDOG_ROUTINE_JAR"] = str(args.opengauss_jar.resolve())
            started = True
            docker("run", "--detach", "--name", name, "--label", "navidog.test=routine-objects",
                   "--publish", f"127.0.0.1::{private_port}", *options, image, *command)
            port = docker("port", name, f"{private_port}/tcp").splitlines()[0].rsplit(":", 1)[1]
            env.update(NAVIDOG_ROUTINE_FIXTURE="disposable", NAVIDOG_ROUTINE_KIND=kind,
                       NAVIDOG_ROUTINE_PORT=port, NAVIDOG_ROUTINE_DATABASE=database,
                       NAVIDOG_ROUTINE_USER=user, NAVIDOG_ROUTINE_PASSWORD=password)
            deadline = time.monotonic() + (600 if engine in ("db2", "oceanbase", "oracle") else 300 if engine in ("oracle", "sqlserver", "greatsql", "dameng") else 150)
            provisioned = engine not in ("opengauss", "vastbase", "iris", "spanner")
            spanner_instance = False
            last = ""
            while time.monotonic() < deadline:
                if docker("inspect", "--format", "{{.State.Running}}", name) != "true":
                    state = docker("inspect", "--format", "exit={{.State.ExitCode}} oom={{.State.OOMKilled}} error={{.State.Error}}", name)
                    tail = docker("logs", "--tail", "25", name)
                    raise RuntimeError("Disposable server exited during startup: " + state + "\n" + tail)
                if not provisioned:
                    if engine == "spanner":
                        rest_port = docker("port", name, "9020/tcp").splitlines()[0].rsplit(":", 1)[1]
                        def post(path, data):
                            request = urllib.request.Request("http://127.0.0.1:"+rest_port+"/v1/"+path,
                                data=json.dumps(data).encode(), headers={"Content-Type":"application/json"})
                            with urllib.request.urlopen(request,timeout=5) as response:
                                return json.load(response)
                        try:
                            if not spanner_instance:
                                post("projects/navidog-owned/instances", {"instanceId":"owned-instance", "instance":{"config":"emulator-config","displayName":"Navidog disposable routines","nodeCount":1}})
                                spanner_instance = True
                            post("projects/navidog-owned/instances/owned-instance/databases", {"createStatement":"CREATE DATABASE `owned-routines`"})
                            provisioned = True
                        except (urllib.error.URLError, TimeoutError):
                            time.sleep(2)
                            continue
                    else:
                    # Password arrives over stdin; no credentials in a command string or fixture.
                        sql = password + "\nCREATE USER navidog_owner WITH SYSADMIN PASSWORD '" + password + "';\n"
                        if engine == "vastbase":
                            sql = "SET password_encryption_type=0;\nCREATE USER navidog_owner WITH SYSADMIN PASSWORD '" + password + "';\n"
                        provision_command = ["docker", "exec", "-i", name, "su", "-", "omm", "-c",
                         "IFS= read -r PGPASSWORD; export PGPASSWORD; exec gsql -h /tmp -X -v ON_ERROR_STOP=1 -d postgres"]
                        if engine == "vastbase":
                            provision_command = ["docker", "exec", "-i", name, "/bin/bash", "-lc", "source /home/vastbase/.Vastbase; exec gsql -h 127.0.0.1 -X -v ON_ERROR_STOP=1 -d postgres"]
                        if engine == "iris":
                            sql = 'write ##class(Security.Users).Create("navidog_owner","%All","'+password+'","Navidog temporary owner","USER","","",0,1),!\nhalt\n'
                            provision_command = ["docker", "exec", "-i", name, "iris", "session", "IRIS", "-U", "%SYS"]
                        provisioned = subprocess.run(
                            provision_command,
                            input=sql, text=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10).returncode == 0
                if provisioned:
                    probe = subprocess.run([str(binary), "disposableServerProbe"], env=env, text=True,
                                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
                    last = probe.stdout.replace(password, "[redacted]") if password else probe.stdout
                    if probe.returncode == 0:
                        break
                time.sleep(2)
            else:
                raise RuntimeError("Disposable server did not become ready:\n" + last[-3000:])
            tests = ["disposableServerRoutineLifecycle", "disposableServerTriggerLifecycle"]
            if engine in ("oracle","firebird","firebird3"):
                tests.append("disposableServerPackageLifecycle")
            if engine.startswith("firebird"):
                tests.append("disposableFirebirdServicePreservesTransactionsAndReleasesIdleAttachments")
            if engine == "iris":
                tests.append("disposableIrisEditsPreserveAttributesGrantsAndQueryMembers")
            result = subprocess.run([str(binary), *tests],
                                    env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
            output = result.stdout.replace(password, "[redacted]") if password else result.stdout
            print(output, flush=True)
            if result.returncode:
                failed.append(engine)
        except (subprocess.SubprocessError, RuntimeError) as error:
            # Container startup errors can contain environment arguments, so do not dump raw command exceptions.
            message = str(error).replace(password, "[redacted]") if password else str(error)
            print(f"{engine}: {message[:4000]}", flush=True)
            failed.append(engine)
        finally:
            if started:
                if args.keep_on_failure and engine in failed:
                    print("Kept disposable fixture: "+name,flush=True)
                else:
                    subprocess.run(["docker", "rm", "--force", "--volumes", name], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if failed:
        raise SystemExit("Failed: " + ", ".join(failed))


if __name__ == "__main__":
    main()
