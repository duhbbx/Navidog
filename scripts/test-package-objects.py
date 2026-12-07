#!/usr/bin/env python3
"""Exercise package editors against newly created, disposable local databases.

Credentials are generated in RAM and passed over stdin / process environment.
No existing container, database, connection profile or user data is selected.
"""
import argparse
import os
import platform
from pathlib import Path
import secrets
import shlex
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engines", nargs="*", choices=["mariadb", "firebird", "firebird3", "oracle", "opengauss", "dameng", "gbase8s", "uxdb", "yashandb", "xugudb", "oscar", "opentenbase", "db2", "ivorysql", "mogdb"], default=["mariadb", "firebird", "opengauss", "oracle"])
    parser.add_argument("--opentenbase-image", default="quesail-package-owned-opentenbase:source", help="Image built with scripts/fixtures/opentenbase-packages.Dockerfile")
    parser.add_argument("--ivorysql-image", default="ivorysql/ivorysql:5.6-trixie")
    parser.add_argument("--mogdb-jar", type=Path, help="MogDB or compatible openGauss JDBC driver")
    parser.add_argument("--dameng-jar", type=Path)
    parser.add_argument("--db2-jar", type=Path, help="Official Db2 JCC driver from the vendor distribution")
    parser.add_argument("--gbase8s-jar", type=Path)
    parser.add_argument("--uxdb-jar", type=Path)
    parser.add_argument("--yashandb-jar", type=Path)
    parser.add_argument("--xugudb-jar", type=Path)
    parser.add_argument("--oscar-jar", type=Path)
    parser.add_argument("--xugudb-image", default="pandama0314/xugu-database:12.10.13-20260521-"+("aarch64" if platform.machine().lower() in ("arm64","aarch64") else "x86_64"))
    parser.add_argument("--uxdb-root", type=Path, help="Vendor Linux runtime directory containing bin, lib and share")
    parser.add_argument("--gbase8s-image", default="liaosnet/gbase8s:"+("v8.8_3633x21_csdk_arm64" if platform.machine().lower() in ("arm64","aarch64") else "v8.8_3633x42_csdk_x64"))
    parser.add_argument("--mariadb-image", default="mariadb:11.4",
                        help="MariaDB image to provision for version-specific package checks")
    parser.add_argument("--routine-binary",type=Path,help="Also run routine and trigger lifecycles in this new fixture")
    parser.add_argument("--routine-sqlmode",choices=["oracle","spl"],default="oracle",help="GBase 8s routine-only session mode; package checks retain Oracle mode")
    parser.add_argument("--ui", action="store_true",
                        help="Also exercise package recovery UI on owned MariaDB, openGauss and Db2 fixtures")
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--opengauss-jar", type=Path, default=Path("/tmp/quesail-opengauss-jdbc.jar"))
    args = parser.parse_args()
    binary = args.build.resolve() / "quesail-package-tests"
    if not binary.is_file():
        parser.error("Build quesail-package-tests first")
    ui_binary = args.build.resolve() / "quesail-ui-tests"
    if args.ui and not ui_binary.is_file():
        parser.error("Build quesail-ui-tests for --ui")
    failures = []
    for engine in args.engines:
        name = "quesail-packages-owned-" + secrets.token_hex(6)
        password = "Nd9@" + secrets.token_hex(12)
        server = None
        image, private_port = {
            "mariadb": (args.mariadb_image, 3306),
            "firebird": ("firebirdsql/firebird:5.0.4", 3050),
            "firebird3": ("firebirdsql/firebird:3.0.13", 3050),
            "oracle": ("gvenzl/oracle-free:slim-faststart", 1521),
            "opengauss": ("enmotech/opengauss-lite:latest", 5432),
            "dameng": ("dm8_single:dm8_20240715_rev232765_x86_rh6_64", 5236),
            "gbase8s": (args.gbase8s_image, 9088),
            "uxdb": ("postgres:18", 52025),
            "yashandb": ("yasdb/yashandb:23.4.7.100", 1688),
            "xugudb": (args.xugudb_image, 5138),
            "oscar": ("shentongdata/shentongdb:7.0.8", 2003),
            "opentenbase": (args.opentenbase_image, 5432),
            "db2": ("icr.io/db2_community/db2:11.5.9.0", 50000),
            "ivorysql": (args.ivorysql_image, 1521),
            "mogdb": ("swr.cn-north-4.myhuaweicloud.com/mogdb/mogdb:5.0.0", 5432),
        }[engine]
        env = dict(os.environ, QUESAIL_PACKAGE_TEST_OWNED="1", QUESAIL_PACKAGE_TEST_KIND="firebird" if engine == "firebird3" else engine,
                   QUESAIL_PACKAGE_TEST_PASSWORD=password)
        if engine == "db2":
            if not args.db2_jar or not args.db2_jar.is_file():
                parser.error("Pass --db2-jar with an official JCC driver")
            startup = 'IFS= read -r DB2INST1_PASSWORD; export DB2INST1_PASSWORD LICENSE=accept DB2_COMPATIBILITY_VECTOR=ORA DBNAME= ARCHIVE_LOGS=false AUTOCONFIG=false; exec /var/db2_setup/lib/setup_db2_instance.sh'
            env.update(QUESAIL_PACKAGE_TEST_USER="db2inst1", QUESAIL_PACKAGE_TEST_DATABASE="NDGORA",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.db2_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="com.ibm.db2.jcc.DB2Driver")
        elif engine == "ivorysql":
            startup = 'IFS= read -r IVORYSQL_PASSWORD; export IVORYSQL_PASSWORD POSTGRES_INITDB_ARGS="--encoding=UTF8 --locale=C.UTF-8"; exec docker-entrypoint.sh postgres'
            env.update(QUESAIL_PACKAGE_TEST_USER="ivorysql", QUESAIL_PACKAGE_TEST_DATABASE="ivorysql")
        elif engine == "mogdb":
            if not args.mogdb_jar or not args.mogdb_jar.is_file():
                parser.error("Pass --mogdb-jar with a MogDB or compatible openGauss driver")
            startup = 'IFS= read -r GS_PASSWORD; export GS_PASSWORD; exec /usr/local/bin/entrypoint.sh mogdb -c max_process_memory=2GB -c shared_buffers=32MB -c cstore_buffers=16MB -c max_connections=40'
            env.update(QUESAIL_PACKAGE_TEST_USER="mogdb", QUESAIL_PACKAGE_TEST_DATABASE="quesail_packages",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.mogdb_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="org.opengauss.Driver")
        elif engine == "opentenbase":
            startup = '''IFS= read -r quesail_fixture_password
printf '%s\\n' "$quesail_fixture_password" | initdb -D /home/ndg/data --nodename=owned_pkg --nodetype=datanode -U ndg --auth-local=trust --auth-host=md5 --pwfile=/dev/stdin -E UTF8 --locale=C >/tmp/ndg-init.log 2>&1 || exit 1
printf '%s\\n' "listen_addresses='*'" "is_centralized_mode=on" "allow_dml_on_datanode=on" >> /home/ndg/data/postgresql.conf
printf '%s\\n' 'host all all 0.0.0.0/0 md5' >> /home/ndg/data/pg_hba.conf
exec postgres --datanode -D /home/ndg/data'''
            env.update(QUESAIL_PACKAGE_TEST_USER="ndg", QUESAIL_PACKAGE_TEST_DATABASE="quesail_packages")
        elif engine == "mariadb":
            startup = 'IFS= read -r MARIADB_ROOT_PASSWORD; export MARIADB_ROOT_PASSWORD; export MARIADB_DATABASE=quesail_packages; exec docker-entrypoint.sh mariadbd'
            env.update(QUESAIL_PACKAGE_TEST_USER="root", QUESAIL_PACKAGE_TEST_DATABASE="quesail_packages")
        elif engine.startswith("firebird"):
            startup = 'IFS= read -r FIREBIRD_ROOT_PASSWORD; export FIREBIRD_ROOT_PASSWORD; export FIREBIRD_DATABASE=quesail_packages.fdb FIREBIRD_DATABASE_DEFAULT_CHARSET=UTF8; exec entrypoint.sh firebird'
            env.update(QUESAIL_PACKAGE_TEST_USER="SYSDBA", QUESAIL_PACKAGE_TEST_DATABASE="/var/lib/firebird/data/quesail_packages.fdb")
        elif engine == "oracle":
            startup = 'IFS= read -r ORACLE_PASSWORD; export ORACLE_PASSWORD; export APP_USER=QUESAIL_PACKAGE_OWNER APP_USER_PASSWORD="$ORACLE_PASSWORD"; exec container-entrypoint.sh'
            env.update(QUESAIL_PACKAGE_TEST_USER="QUESAIL_PACKAGE_OWNER", QUESAIL_PACKAGE_TEST_DATABASE="FREEPDB1")
        elif engine == "dameng":
            if not args.dameng_jar or not args.dameng_jar.is_file():
                parser.error("Pass --dameng-jar with an official Dameng JDBC JAR")
            startup = 'IFS= read -r SYSDBA_PWD; export SYSDBA_PWD; export ADMIN_PWD="$SYSDBA_PWD" DM_USER_PWD="$SYSDBA_PWD" BUFFER=128; exec /opt/startup.sh'
            env.update(QUESAIL_PACKAGE_TEST_USER="SYSDBA", QUESAIL_PACKAGE_TEST_DATABASE="DAMENG", QUESAIL_PACKAGE_TEST_JAR=str(args.dameng_jar.resolve()))
        elif engine == "gbase8s":
            if not args.gbase8s_jar or not args.gbase8s_jar.is_file():
                parser.error("Pass --gbase8s-jar with a GBase 8s JDBC JAR")
            # The image entrypoint prints USERPASS; remove that line before Docker can log it.
            startup = "IFS= read -r USERPASS; export USERPASS MEMS=1024 CPUS=1; /usr/local/bin/docker_entrypoint.sh 2>&1 | sed -u '/Use password : /d'"
            env.update(QUESAIL_PACKAGE_TEST_USER="gbasedbt", QUESAIL_PACKAGE_TEST_DATABASE="quesail_packages",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.gbase8s_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="com.gbasedbt.jdbc.Driver")
        elif engine == "oscar":
            if not args.oscar_jar or not args.oscar_jar.is_file() or not os.environ.get("QUESAIL_PACKAGE_OSCAR_BOOTSTRAP_PASSWORD"):
                parser.error("Pass --oscar-jar and set QUESAIL_PACKAGE_OSCAR_BOOTSTRAP_PASSWORD to the vendor factory credential for this new fixture")
            startup = 'IFS= read -r quesail_fixture_discard; exec /scripts/shentong/entrypoint.sh oscar -d osrdb -o normal'
            env.update(QUESAIL_PACKAGE_TEST_USER="SYSDBA", QUESAIL_PACKAGE_TEST_DATABASE="OSRDB",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.oscar_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="com.oscar.Driver")
            env.pop("QUESAIL_PACKAGE_OSCAR_BOOTSTRAP_PASSWORD", None)
        elif engine == "xugudb":
            if not args.xugudb_jar or not args.xugudb_jar.is_file():
                parser.error("Pass --xugudb-jar with the vendor JDBC driver")
            startup = 'IFS= read -r quesail_fixture_discard; for quesail_server in /opt/database/Server/BIN/xugu*_linux_*; do exec "$quesail_server" --child; done; exit 1'
            env.update(QUESAIL_PACKAGE_TEST_USER="SYSDBA", QUESAIL_PACKAGE_TEST_DATABASE="SYSTEM",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.xugudb_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="com.xugu.cloudjdbc.Driver")
        elif engine == "yashandb":
            if not args.yashandb_jar or not args.yashandb_jar.is_file():
                parser.error("Pass --yashandb-jar with the vendor JDBC driver")
            startup = 'IFS= read -r SYS_PASSWD; export SYS_PASSWD; exec /usr/local/bin/entrypoint.sh'
            env.update(QUESAIL_PACKAGE_TEST_USER="QUESAIL_PACKAGE_OWNER", QUESAIL_PACKAGE_TEST_DATABASE="",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.yashandb_jar.resolve()), QUESAIL_PACKAGE_TEST_CLASS="com.yashandb.jdbc.Driver")
        elif engine == "uxdb":
            if not args.uxdb_jar or not args.uxdb_jar.is_file() or not args.uxdb_root or not (args.uxdb_root / "bin/uxdb").is_file():
                parser.error("Pass --uxdb-jar and --uxdb-root with the vendor Linux runtime and its dependencies")
            startup = 'export LD_LIBRARY_PATH=/opt/quesail-ux-runtime/lib; export PATH=/opt/quesail-ux-runtime/bin:$PATH; initdb -D /tmp/quesail_ux_packages -U quesail_package_owner -r compatible --locale=C.UTF-8 -E UTF8 --auth-host=md5 --auth-local=trust --pwfile=/dev/stdin && exec uxdb -D /tmp/quesail_ux_packages -h 0.0.0.0 -p 52025 -c shared_buffers=32MB -c max_connections=30 -c max_wal_senders=0 -c logging_collector=off'
            env.update(QUESAIL_PACKAGE_TEST_USER="QUESAIL_PACKAGE_OWNER", QUESAIL_PACKAGE_TEST_DATABASE="UXDB",
                       QUESAIL_PACKAGE_TEST_JAR=str(args.uxdb_jar.resolve()))
        else:
            if not args.opengauss_jar.is_file():
                parser.error("Pass --opengauss-jar with an official openGauss JDBC JAR")
            startup = 'IFS= read -r GS_PASSWORD; export GS_PASSWORD; exec entrypoint.sh gaussdb -c max_process_memory=2GB -c shared_buffers=32MB -c cstore_buffers=16MB -c wal_buffers=8MB -c max_connections=40'
            env.update(QUESAIL_PACKAGE_TEST_USER="quesail_package_owner", QUESAIL_PACKAGE_TEST_DATABASE="quesail_packages", QUESAIL_PACKAGE_TEST_JAR=str(args.opengauss_jar.resolve()))

        def docker(*arguments, timeout=20):
            return subprocess.run(["docker", *arguments], text=True, capture_output=True, timeout=timeout)

        def service_sql(statement="SELECT 1", database=None):
            if engine == "opentenbase":
                command = 'exec psql -X -U ndg -d ' + shlex.quote(database or "postgres") + ' -v ON_ERROR_STOP=1 -c ' + shlex.quote(statement)
            elif engine == "ivorysql":
                command = 'exec psql -U ivorysql -d ivorysql -p 1521 -tA -v ON_ERROR_STOP=1 -c ' + shlex.quote(statement)
            elif engine == "mogdb":
                command = 'exec gsql -d postgres -tA -v ON_ERROR_STOP=1 -c ' + shlex.quote(statement)
            elif engine == "mariadb":
                command = 'IFS= read -r MYSQL_PWD; export MYSQL_PWD; exec mariadb -uroot -h127.0.0.1 --batch -e ' + shlex.quote(statement)
            elif engine.startswith("firebird"):
                command = 'IFS= read -r ISC_PASSWORD; export ISC_PASSWORD; exec isql -b -q -user SYSDBA /var/lib/firebird/data/quesail_packages.fdb'
                statement = ("SELECT 1 FROM RDB$DATABASE;" if statement == "SELECT 1" else statement)
            elif engine == "oracle":
                command = 'exec sqlplus -s / as sysdba'
                statement = "WHENEVER SQLERROR EXIT FAILURE\nALTER SESSION SET CONTAINER=FREEPDB1;\n" + statement + ";\nEXIT;\n"
            elif engine == "dameng":
                command = 'export LD_LIBRARY_PATH=/opt/dmdbms/bin; exec /opt/dmdbms/bin/disql -S /nolog'
                statement = 'CONNECT SYSDBA/"' + password + '"@127.0.0.1:5236;\n' + statement + ';\nEXIT;\n'
            elif engine == "gbase8s":
                command = 'exec dbaccess - -'
                statement = "DATABASE quesail_packages; SELECT 1 FROM systables WHERE tabid=1;\n" if statement == "SELECT 1" else statement
            elif engine == "yashandb":
                command = 'source /home/yashan/.yasboot/yashandb_yasdb_home/conf/yashandb.bashrc; exec yasql -S / as sysdba'
                statement = "WHENEVER SQLERROR EXIT FAILURE\n" + ("SELECT COUNT(*) FROM user_objects" if statement == "SELECT 1" else statement) + ";\nEXIT;\n"
            elif engine == "uxdb":
                command = 'export LD_LIBRARY_PATH=/opt/quesail-ux-runtime/lib; exec /opt/quesail-ux-runtime/bin/uxsql -h /tmp -p 52025 -U QUESAIL_PACKAGE_OWNER -d UXDB -X -v ON_ERROR_STOP=1'
                statement = statement + ';\n'
            else:
                command = 'IFS= read -r PGPASSWORD; export PGPASSWORD; exec gsql -h /tmp -X -v ON_ERROR_STOP=1 -d ' + shlex.quote(database or "postgres") + ' -c ' + shlex.quote(statement)
            command_args = ["su", "-", "omm", "-c", command] if engine in ("opengauss", "mogdb") else ["su", "-", "gbasedbt", "-c", command] if engine == "gbase8s" else ["/bin/bash", "-c", command]
            payload = statement if engine in ("oracle", "dameng", "gbase8s", "uxdb", "yashandb") else password + "\n" + (statement if engine.startswith("firebird") else "")
            return subprocess.run(["docker", "exec", "-i", name, *command_args], input=payload, text=True, capture_output=True, timeout=30)

        print(f"Provisioning disposable {engine} package fixture", flush=True)
        try:
            runtime_args = ["--user", "postgres", "--volume", str(args.uxdb_root.resolve()) + ":/opt/quesail-ux-runtime:ro"] if engine == "uxdb" else []
            if engine in ("yashandb", "xugudb", "oscar", "db2", "ivorysql", "mogdb"):
                runtime_args += ["--log-driver", "none"]
            if engine == "db2":
                runtime_args += ["--platform=linux/amd64", "--cap-add=IPC_OWNER", "--cap-add=SYS_RESOURCE", "--shm-size=1g"]
            server = subprocess.Popen(["docker", "run", "--rm", "-i", "--name", name, "--label", "app.quesail.test=package-objects",
                                       "--memory=4g", "--cpus=2", "--shm-size=512m", "--publish", f"127.0.0.1::{private_port}",
                                       *runtime_args,
                                       "--entrypoint", "/bin/bash", image, "-c", startup],
                                      stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            server.stdin.write((password + "\n").encode())
            server.stdin.close()
            deadline = time.monotonic() + (600 if engine == "db2" else 300)
            bootstrap_error = ""
            while time.monotonic() < deadline:
                if server.poll() is not None:
                    raise RuntimeError("Owned fixture exited during startup")
                if engine in ("ivorysql", "mogdb"):
                    serverName = "postgres" if engine == "ivorysql" else "mogdb"
                    running = docker("exec", name, "cat", "/proc/1/comm")
                    if running.returncode or running.stdout.strip() != serverName:
                        time.sleep(1)
                        continue
                if engine == "db2":
                    result=docker("exec", name, "test", "-f", "/database/config/.shared-data/setup_complete")
                    if result.returncode==0:
                        break
                    time.sleep(2)
                    continue
                if engine in ("xugudb", "oscar"):
                    mapping = docker("port", name, f"{private_port}/tcp")
                    if mapping.returncode == 0 and ':' in mapping.stdout:
                        env["QUESAIL_PACKAGE_TEST_PORT"] = mapping.stdout.strip().rsplit(':',1)[1]
                        env["QUESAIL_PACKAGE_TEST_URL"] = ("jdbc:xugu://" if engine == "xugudb" else "jdbc:oscar://") + "127.0.0.1:" + env["QUESAIL_PACKAGE_TEST_PORT"] + "/" + env["QUESAIL_PACKAGE_TEST_DATABASE"]
                        # The factory credential is used only in RAM on this
                        # new cluster and immediately rotated to a random one.
                        initial = os.environ["QUESAIL_PACKAGE_OSCAR_BOOTSTRAP_PASSWORD"] if engine == "oscar" else os.environ.get("QUESAIL_PACKAGE_XUGU_BOOTSTRAP_PASSWORD", env["QUESAIL_PACKAGE_TEST_USER"])
                        bootstrap = dict(env, QUESAIL_PACKAGE_TEST_BOOTSTRAP_PASSWORD=initial)
                        result = subprocess.run([str(binary), "ownedPackageFixtureBootstrap"], env=bootstrap, capture_output=True, text=True, timeout=20)
                        if result.returncode == 0:
                            break
                        bootstrap_error = (result.stdout+result.stderr).replace(password,"[redacted]").replace(bootstrap["QUESAIL_PACKAGE_TEST_BOOTSTRAP_PASSWORD"],"[redacted]")[-3000:]
                    time.sleep(1)
                    continue
                boot = docker("logs", name)
                ready_marker = "DATABASE IS READY TO USE!" if engine == "oracle" else "init process complete" if engine == "opengauss" else None
                if ready_marker and ready_marker not in boot.stdout + boot.stderr:
                    time.sleep(1)
                    continue
                if engine == "gbase8s":
                    state=docker("exec",name,"su","-","gbasedbt","-c","onstat -")
                    if "On-Line" in state.stdout:
                        break
                    time.sleep(1)
                    continue
                try:
                    result=service_sql()
                    if (result.returncode == 0 and
                        (engine!="dameng" or ("1" in result.stdout and not any(marker in result.stdout for marker in ("错误", "失败", "[-")))) and
                        (engine!="yashandb" or ("COUNT(*)" in result.stdout and not any(marker in result.stdout+result.stderr for marker in ("YAS-", "YASQL-"))))):
                        break
                except subprocess.TimeoutExpired:
                    pass
                time.sleep(1)
            else:
                raise RuntimeError("Owned fixture startup timed out" + (": " + bootstrap_error if bootstrap_error else ""))
            port_result = docker("port", name, f"{private_port}/tcp")
            port_result.check_returncode()
            env["QUESAIL_PACKAGE_TEST_PORT"] = port_result.stdout.strip().rsplit(":", 1)[1]
            if engine == "db2":
                # Refresh the instance IPC token on the new container filesystem.
                # Memory and compatibility settings apply only to this owned fixture.
                setup=subprocess.run(["docker","exec","--user","db2inst1",name,"bash","-c",
                    "cd /database/config/db2inst1; source sqllib/db2profile; db2stop force >/dev/null 2>&1; db2ftok; db2set DB2_COMPATIBILITY_VECTOR=ORA; db2 update dbm cfg using INSTANCE_MEMORY 262144; db2start"],
                    capture_output=True,text=True,timeout=120)
                if setup.returncode:
                    raise RuntimeError("Owned Db2 instance setup failed: "+(setup.stdout+setup.stderr).replace(password,"[redacted]"))
                created=subprocess.run(["docker","exec","--user","db2inst1",name,"bash","-c",
                    "source /database/config/db2inst1/sqllib/db2profile; db2 CREATE DATABASE NDGORA USING CODESET UTF-8 TERRITORY US"],
                    capture_output=True,text=True,timeout=300)
                if created.returncode:
                    raise RuntimeError("Owned Db2 Oracle-compatible database setup failed: "+(created.stdout+created.stderr).replace(password,"[redacted]"))
                env["QUESAIL_PACKAGE_TEST_URL"]="jdbc:db2://127.0.0.1:"+env["QUESAIL_PACKAGE_TEST_PORT"]+"/NDGORA"
            if engine == "mogdb":
                created = service_sql("CREATE DATABASE quesail_packages OWNER mogdb DBCOMPATIBILITY='A'")
                if created.returncode:
                    raise RuntimeError("Owned MogDB A-mode database setup failed: " + created.stderr)
                env["QUESAIL_PACKAGE_TEST_URL"] = "jdbc:opengauss://127.0.0.1:" + env["QUESAIL_PACKAGE_TEST_PORT"] + "/quesail_packages?sslmode=disable"
            if engine == "opentenbase":
                result=service_sql("CREATE DATABASE quesail_packages TEMPLATE template0_ora")
                if result.returncode:
                    raise RuntimeError("Owned OpenTenBase database setup failed: "+(result.stdout+result.stderr).replace(password,"[redacted]"))
            if engine == "yashandb":
                result = service_sql('CREATE USER QUESAIL_PACKAGE_OWNER IDENTIFIED BY "'+password+'";\nGRANT DBA TO QUESAIL_PACKAGE_OWNER')
                if result.returncode or any(marker in result.stdout+result.stderr for marker in ("YAS-", "YASQL-")):
                    raise RuntimeError("Owned Yashan user setup failed: "+(result.stdout+result.stderr).replace(password,"[redacted]"))
                env["QUESAIL_PACKAGE_TEST_URL"] = "jdbc:yasdb://127.0.0.1:" + env["QUESAIL_PACKAGE_TEST_PORT"] + "/"
            if engine == "gbase8s":
                result=service_sql("CREATE DATABASE quesail_packages WITH LOG;\n")
                if "数据库已建立" not in result.stdout+result.stderr and "Database created" not in result.stdout+result.stderr:
                    raise RuntimeError("Owned GBase database creation failed: "+result.stdout+result.stderr)
                env["QUESAIL_PACKAGE_TEST_URL"]=("jdbc:gbasedbt-sqli://127.0.0.1:"+env["QUESAIL_PACKAGE_TEST_PORT"]+
                    "/quesail_packages:GBASEDBTSERVER=gbase01;DB_LOCALE=zh_CN.utf8;CLIENT_LOCALE=zh_CN.utf8;DELIMIDENT=y;sqlmode=oracle;IFX_LOCK_MODE_WAIT=5;")
            if engine == "dameng":
                result=service_sql('CREATE USER QUESAIL_PACKAGE_OWNER IDENTIFIED BY "'+password+'";\nGRANT RESOURCE TO QUESAIL_PACKAGE_OWNER;\nGRANT CREATE PACKAGE, DROP PACKAGE, EXECUTE PACKAGE TO QUESAIL_PACKAGE_OWNER')
                if result.returncode or any(marker in result.stdout for marker in ("错误", "失败", "[-")):
                    raise RuntimeError("Owned Dameng user setup failed: "+(result.stdout+result.stderr).replace(password,"[redacted]"))
                env["QUESAIL_PACKAGE_TEST_USER"]="QUESAIL_PACKAGE_OWNER"
            if engine == "opengauss":
                for statement in ["CREATE USER quesail_package_owner WITH SYSADMIN PASSWORD '" + password + "'", "CREATE DATABASE quesail_packages OWNER quesail_package_owner DBCOMPATIBILITY='A'"]:
                    result = service_sql(statement)
                    if result.returncode:
                        raise RuntimeError("Owned openGauss setup failed: " + (result.stdout + result.stderr).replace(password, "[redacted]"))
            result = subprocess.run([str(binary), "ownedNetworkLifecycle"], env=env, capture_output=True, text=True, timeout=300 if engine=="db2" else 180)
            print((result.stdout + result.stderr).replace(password, "[redacted]"), flush=True)
            if result.returncode:
                failures.append(engine)
            if args.routine_binary:
                routine_env=dict(env,QUESAIL_ROUTINE_FIXTURE="disposable")
                for field in ("KIND","PORT","USER","PASSWORD","DATABASE","JAR","CLASS","URL"):
                    routine_env["QUESAIL_ROUTINE_"+field]=env.get("QUESAIL_PACKAGE_TEST_"+field,"")
                if engine=="gbase8s" and args.routine_sqlmode=="spl":
                    routine_env["QUESAIL_ROUTINE_URL"]=routine_env["QUESAIL_ROUTINE_URL"].replace(";sqlmode=oracle;",";")
                routine_tests=["disposableServerRoutineLifecycle","disposableServerTriggerLifecycle"]
                if engine=="gbase8s":routine_tests.append("disposableInformixRoutineFailures")
                if engine=="ivorysql":routine_tests.append("disposableIvoryCaseModesCannotRetargetDeletion")
                if engine=="xugudb":routine_tests.append("disposableXuguLargeDefinitionRoundTrip")
                if engine=="oscar":routine_tests.append("disposableOscarDefaultsAndOutputParameters")
                routine=subprocess.run([str(args.routine_binary.resolve()),*routine_tests],env=routine_env,capture_output=True,text=True,timeout=240)
                print((routine.stdout+routine.stderr).replace(password,"[redacted]"),flush=True)
                if routine.returncode:failures.append(engine+" routines")
            if not result.returncode and args.ui and engine in ("mariadb", "opengauss", "db2"):
                ui_env = dict(env, QT_QPA_PLATFORM="offscreen")
                result = subprocess.run([str(ui_binary), "ownedPackageRecoveryUi"],
                                        env=ui_env, capture_output=True, text=True, timeout=180)
                print((result.stdout + result.stderr).replace(password, "[redacted]"), flush=True)
                if result.returncode:
                    failures.append(engine + " UI")
        except (OSError, subprocess.SubprocessError, RuntimeError, ValueError) as error:
            print(f"{engine}: {type(error).__name__}: " + str(error).replace(password, "[redacted]"), flush=True)
            logs = docker("logs", "--tail", "20", name)
            for line in (logs.stdout + logs.stderr).replace(password, "[redacted]").splitlines():
                if not any(word in line.lower() for word in ("password", "identified by", "pwd", "authentication")):
                    print(line, flush=True)
            failures.append(engine)
        finally:
            docker("rm", "-f", "-v", name)
            if server is not None:
                try:
                    server.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    server.terminate()
                    server.wait(timeout=10)
    print("Package integration failures: " + (", ".join(failures) if failures else "none"), flush=True)
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
