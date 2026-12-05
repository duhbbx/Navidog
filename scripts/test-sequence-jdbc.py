#!/usr/bin/env python3
"""Validate HSQLDB and Derby sequences using only owned, temporary databases.

Supply official HSQLDB and Derby JARs and Java 21+. The Derby server binds to
loopback; its in-memory databases, temporary home and process are cleaned up.
"""
import argparse
import os
from pathlib import Path
import secrets
import socket
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--jar-dir", type=Path, required=True,
                        help="Directory containing hsqldb.jar, derby.jar, derbyshared.jar, derbytools.jar, derbyclient.jar and derbynet.jar")
    parser.add_argument("--java", type=Path, required=True)
    args = parser.parse_args()
    build, jars, java = args.build_dir.resolve(), args.jar_dir.resolve(), args.java.resolve()
    binary = build / "navidog-sequence-tests"
    for required in [binary, java, *[jars / (name + ".jar") for name in
                                  ("hsqldb", "derby", "derbyshared", "derbytools", "derbyclient", "derbynet")]]:
        if not required.is_file():
            parser.error("Required local file is missing: " + str(required))
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    env = os.environ.copy()
    env.update(NAVIDOG_SEQUENCE_HSQLDB_JAR=str(jars / "hsqldb.jar"),
               NAVIDOG_SEQUENCE_DERBY_JAR=str(jars / "derbytools.jar"),
               NAVIDOG_SEQUENCE_DERBY_PORT=str(port),
               NAVIDOG_SEQUENCE_DERBY_PASSWORD=secrets.token_hex(16))
    with tempfile.TemporaryDirectory(prefix="navidog-sequence-jdbc-") as home:
        command = [str(java), "-Dderby.system.home=" + home, "-cp", str(jars / "derbytools.jar"),
                   "org.apache.derby.drda.NetworkServerControl", "start", "-h", "127.0.0.1",
                   "-p", str(port), "-noSecurityManager"]
        server = subprocess.Popen(command, cwd=home, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 60
            while True:
                if server.poll() is not None:
                    raise RuntimeError("Owned Derby server exited before readiness")
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                        break
                except OSError:
                    if time.monotonic() >= deadline:
                        raise RuntimeError("Owned Derby server did not become ready")
                    time.sleep(0.2)
            log = build / "sequence-standard-jdbc.txt"
            result = subprocess.run([str(binary), "ownedStandardJdbcLifecycle", "-o", str(log) + ",txt"],
                                    cwd=home, env=env, timeout=120)
            if log.exists():
                print(log.read_text(), flush=True)
            return result.returncode
        finally:
            if server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()


if __name__ == "__main__":
    raise SystemExit(main())
