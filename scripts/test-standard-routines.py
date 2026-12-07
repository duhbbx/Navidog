#!/usr/bin/env python3
"""Verify routines in new, authenticated, loopback-only HyperSQL / Derby servers.

Uses explicitly supplied official JDBC artifacts. Credentials and database data
stay in RAM; server logs live in an owned temporary directory and are removed.
Never reads saved connections or connects to an existing server.
"""
import argparse
import os
from pathlib import Path
import secrets
import selectors
import shutil
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--java", type=Path, default=Path(os.environ["JAVA_HOME"]) / "bin/java" if os.environ.get("JAVA_HOME") else shutil.which("java"))
    parser.add_argument("--hsql-jar", type=Path)
    parser.add_argument("--derby-dir", type=Path, help="Official Derby lib directory including derby, shared, tools, client and net JARs")
    args = parser.parse_args()
    binary = args.build_dir.resolve() / "quesail-routine-tests"
    if not binary.is_file() or not args.java or not Path(args.java).is_file():
        parser.error("Build quesail-routine-tests and select a source-capable JDK with --java")
    engines = []
    if args.hsql_jar:
        if not args.hsql_jar.is_file():
            parser.error("--hsql-jar is not a file")
        engines.append("hsqldb")
    if args.derby_dir:
        if any(not (args.derby_dir / name).is_file() for name in ("derby.jar", "derbyshared.jar", "derbyclient.jar", "derbynet.jar", "derbytools.jar")):
            parser.error("--derby-dir must contain the matching official Derby JARs")
        engines.append("derby")
    if not engines:
        parser.error("Pass --hsql-jar and/or --derby-dir")
    failures = []
    for kind in engines:
        with tempfile.TemporaryDirectory(prefix="quesail-routines-owned-") as temp:
            password = "Nd9@" + secrets.token_hex(12)
            with socket.socket() as listener:
                listener.bind(("127.0.0.1", 0))
                port = listener.getsockname()[1]
            env = {key: value for key, value in os.environ.items() if not key.startswith("QUESAIL_ROUTINE_STANDARD_")}
            env.update(QUESAIL_OWNED_STANDARD_PASSWORD=password, QUESAIL_OWNED_STANDARD_PORT=str(port),
                       QUESAIL_OWNED_STANDARD_LOG=str(Path(temp) / "derby.log"))
            classpath = str(args.hsql_jar.resolve()) if kind == "hsqldb" else str(args.derby_dir.resolve() / "*")
            server = subprocess.Popen([str(args.java), "--class-path", classpath,
                                       str(ROOT / "scripts/fixtures/OwnedStandardRoutinesServer.java"), kind],
                                      env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=temp)
            try:
                selector = selectors.DefaultSelector()
                selector.register(server.stdout, selectors.EVENT_READ)
                deadline, ready = time.monotonic() + 30, False
                while time.monotonic() < deadline:
                    if not selector.select(1):
                        if server.poll() is not None:
                            break
                        continue
                    line = server.stdout.readline()
                    if not line:
                        break
                    if line.strip() == "READY":
                        ready = True
                        break
                    print(line.replace(password, "[redacted]").rstrip(), flush=True)
                selector.close()
                if not ready:
                    raise RuntimeError("Owned server did not become ready")
                env.update(QUESAIL_ROUTINE_STANDARD_OWNED="1", QUESAIL_ROUTINE_STANDARD_KIND=kind,
                           QUESAIL_ROUTINE_STANDARD_PASSWORD=password,
                           QUESAIL_ROUTINE_STANDARD_JAR=str(args.hsql_jar.resolve() if kind == "hsqldb" else args.derby_dir.resolve() / "derbyclient.jar"),
                           QUESAIL_ROUTINE_STANDARD_CLASS="org.hsqldb.jdbc.JDBCDriver" if kind == "hsqldb" else "org.apache.derby.client.ClientAutoloadedDriver",
                           QUESAIL_ROUTINE_STANDARD_URL=f"jdbc:hsqldb:hsql://127.0.0.1:{port}/owned" if kind == "hsqldb" else f"jdbc:derby://127.0.0.1:{port}/memory:owned;create=true")
                result = subprocess.run([str(binary), "ownedStandardRoutineLifecycle"], env=env, capture_output=True,
                                        text=True, timeout=180, cwd=temp)
                print(kind, flush=True)
                print((result.stdout + result.stderr).replace(password, "[redacted]"), flush=True)
                if result.returncode:
                    failures.append(kind)
            except (OSError, RuntimeError, subprocess.SubprocessError) as error:
                print(f"{kind}: {str(error).replace(password, '[redacted]')}", flush=True)
                failures.append(kind)
            finally:
                server.terminate()
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()
    print("Routine fixture failures: " + (", ".join(failures) or "none"), flush=True)
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
