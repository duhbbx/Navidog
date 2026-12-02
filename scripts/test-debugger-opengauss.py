#!/usr/bin/env python3
"""Create only a disposable, labelled openGauss container; keep secrets in RAM."""
import hashlib
import io
import tarfile
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time

root = Path(__file__).resolve().parents[1]
jar = Path(os.environ.get("NAVIDOG_DEBUG_OPENGAUSS_JAR", "/tmp/navidog-opengauss-jdbc.jar"))
if not jar.is_file():
    raise SystemExit("Set NAVIDOG_DEBUG_OPENGAUSS_JAR to the official org.opengauss JDBC JAR")
if jar.name == "navidog-opengauss-jdbc.jar" and hashlib.sha256(jar.read_bytes()).hexdigest() != "976a3eb98a9ca537a667be672d9bd8f6bc6415fcc6f4a782217a5bd7be30dc4f":
    raise SystemExit("JDBC checksum mismatch")
container = "navidog-debugger-owned-" + secrets.token_hex(6)
password = "Nd9@" + secrets.token_hex(10)
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    port = str(sock.getsockname()[1])
image = os.environ.get("NAVIDOG_DEBUG_OPENGAUSS_IMAGE", "enmotech/opengauss-lite:latest")
startup = "IFS= read -r GS_PASSWORD; export GS_PASSWORD; exec entrypoint.sh gaussdb"
if "lite" not in image:
    startup = "IFS= read -r GS_PASSWORD; export GS_PASSWORD; printf 'enable_numa=false\\naffinity_mode=none\\n' > /tmp/navidog-mot.conf; exec entrypoint.sh gaussdb -c mot_config_file=/tmp/navidog-mot.conf -c max_process_memory=2GB -c shared_buffers=32MB -c cstore_buffers=16MB -c wal_buffers=8MB -c max_connections=100"
server = subprocess.Popen(
    ["docker", "run", "-i", "--name", container, "--label", "app.navidog.test=true",
     "--memory=3g", "--cpus=2", "--shm-size=512m", "-p", "127.0.0.1:" + port + ":5432",
     "--entrypoint", "/bin/bash", image, "-c", startup],
    stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
server.stdin.write((password + "\n").encode())
server.stdin.close()

def sql(text):
    return subprocess.run(["docker", "exec", "-i", container, "su", "-", "omm", "-c",
                           "IFS= read -r PGPASSWORD; export PGPASSWORD; exec gsql -h /tmp -X -v ON_ERROR_STOP=1 -d postgres"],
                          input=password+"\n"+text, text=True, capture_output=True, timeout=60)
try:
    deadline = time.monotonic() + 150
    while time.monotonic() < deadline and server.poll() is None:
        try:
            result = sql("SELECT 1;\n")
        except subprocess.TimeoutExpired:
            time.sleep(1)
            continue
        if result.returncode == 0:
            break
        time.sleep(1)
    else:
        logs=subprocess.run(["docker","logs",container],capture_output=True,text=True)
        print((logs.stdout+logs.stderr).replace(password,"[redacted]")[-4000:])
        for directory in ["/home/omm/pg_log", "/var/lib/opengauss/data/pg_log"]:
            archive=subprocess.run(["docker","cp",container+":"+directory,"-"],capture_output=True)
            if archive.returncode==0:
                with tarfile.open(fileobj=io.BytesIO(archive.stdout)) as tar:
                    for member in tar.getmembers()[-4:]:
                        if member.isfile() and member.size<1024*1024:
                            print(tar.extractfile(member).read().decode(errors="replace").replace(password,"[redacted]")[-5000:])
        raise RuntimeError("Owned openGauss did not become ready")
    # The image briefly runs a temporary server while initializing. Wait for
    # its entrypoint to announce the final server before bootstrapping data.
    final_deadline=time.monotonic()+120
    while time.monotonic()<final_deadline:
        boot=subprocess.run(["docker","logs",container],text=True,capture_output=True)
        top=subprocess.run(["docker","top",container,"-eo","comm"],text=True,capture_output=True)
        commands=top.stdout.splitlines()[1:]
        if "init process complete" in boot.stdout+boot.stderr or (len(commands)==1 and commands[0].strip()=="gaussdb"):
            time.sleep(3)
            break
        time.sleep(1)
    result = sql("CREATE USER navidog_debugger WITH SYSADMIN PASSWORD '" + password + "';\n")
    if result.returncode:
        raise RuntimeError((result.stdout+result.stderr).replace(password,"[redacted]"))
    result=sql("CREATE DATABASE navidog_debugger_test OWNER navidog_debugger;\n")
    if result.returncode:
        raise RuntimeError((result.stdout + result.stderr).replace(password, "[redacted]"))
    env = dict(os.environ, NAVIDOG_DEBUG_OPENGAUSS_PORT=port,
               NAVIDOG_DEBUG_OPENGAUSS_PASSWORD=password, NAVIDOG_DEBUG_OPENGAUSS_JAR=str(jar))
    completed = subprocess.run([str(root / "build/navidog-debugger-tests"), "liveOpenGauss"], env=env, timeout=90)
    sys.exit(completed.returncode)
finally:
    subprocess.run(["docker", "rm", "-f", container], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    server.wait(timeout=15)
