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
import socket
import subprocess
import time
import uuid


def docker(*args):
    return subprocess.check_output(["docker", *args], text=True, stderr=subprocess.STDOUT).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--engines", nargs="+", default=["postgres", "mariadb", "tidb", "cockroach", "databend"],
                        choices=["postgres", "mariadb", "tidb", "cockroach", "databend"])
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
    }
    failures = []
    for engine in args.engines:
        image, private_port, variable, options, command = specs[engine]
        name = "navidog-sequence-test-" + engine + "-" + uuid.uuid4().hex[:8]
        print(f"Starting disposable {engine}", flush=True)
        started = False
        try:
            docker("image", "inspect", image, "--format", "{{.Id}}")
            env = os.environ.copy()
            # Inherit no test-service credentials from another test run.
            env.pop("NAVIDOG_SEQUENCE_TEST_PASSWORD", None)
            options = list(options)
            if engine == "databend":
                password = secrets.token_urlsafe(24)
                # The image waits only one second for metadata startup. Wait for
                # its local gRPC port before starting the query process.
                options += ["--entrypoint", "/bin/bash"]
                command = ["-c", "sed '0,/sleep 1/s#sleep 1#until (echo > /dev/tcp/127.0.0.1/9191) 2>/dev/null; do sleep 0.2; done#' /bootstrap.sh > /tmp/sequence-bootstrap.sh; exec bash /tmp/sequence-bootstrap.sh"]
                options += ["-e", "QUERY_DEFAULT_USER=navidog_sequence_owner",
                            "-e", "QUERY_DEFAULT_PASSWORD=" + password]
                env["NAVIDOG_SEQUENCE_TEST_PASSWORD"] = password
            started = True
            docker("run", "--detach", "--name", name, "--label", "navidog.test=sequence-objects",
                   "--publish", f"127.0.0.1::{private_port}", *options, image, *command)
            try:
                port = int(docker("port", name, f"{private_port}/tcp").splitlines()[0].rsplit(":", 1)[1])
            except subprocess.CalledProcessError:
                if engine != "databend":
                    print(docker("logs", "--tail", "30", name), flush=True)
                raise
            deadline = time.monotonic() + 90
            while True:
                if docker("inspect", "--format", "{{.State.Running}}", name) != "true":
                    if engine != "databend":
                        print(docker("logs", "--tail", "20", name), flush=True)
                    raise RuntimeError(f"{engine} exited before accepting connections")
                try:
                    ready = False
                    with socket.create_connection(("127.0.0.1", port), timeout=0.5) as connection:
                        if engine in ("mariadb", "tidb"):
                            greeting = connection.recv(5)
                            ready = len(greeting) == 5 and greeting[4] == 10
                        elif engine == "postgres":
                            ready = subprocess.run(["docker", "exec", name, "pg_isready", "-h", "127.0.0.1", "-U", "navidog_sequence_owner", "-d", "navidog_sequences"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
                        elif engine == "cockroach":
                            ready = subprocess.run(["docker", "exec", name, "/cockroach/cockroach", "sql", "--insecure", "--host=127.0.0.1", "--execute=SELECT 1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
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
                except (OSError, http.client.HTTPException, ValueError):
                    if time.monotonic() >= deadline:
                        raise RuntimeError(f"{engine} did not become ready")
                    time.sleep(0.3)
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
        except (subprocess.SubprocessError, OSError, RuntimeError, ValueError) as error:
            print(f"{engine}: {type(error).__name__}; inspect its test report for details", flush=True)
            if engine != "databend":
                print(error.output if isinstance(error, subprocess.CalledProcessError) else str(error), flush=True)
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
