# examples/python/crash_resume_agent.py: agent that survives a SIGKILL of vestad and resumes from its last committed step
# SPEC: spec.md#client-wire-protocol-v1

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "sdk" / "python"))

from vesta import Patch, VestaClient, VestaConnectionError

HOST = "127.0.0.1"
TENANT = "agent"
TOKEN = "agent-token"
SESSION = "research-agent"
STEPS = [f"step {n}: gather source {n}".encode() for n in range(1, 9)]
CRASH_AFTER = 4


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def free_port() -> int:
    with socket.socket() as probe:
        probe.bind((HOST, 0))
        return probe.getsockname()[1]


def client_for(port: int) -> VestaClient:
    return VestaClient(HOST, port, tenant_id=TENANT, token=TOKEN, timeout=5)


class Store:
    def __init__(self, vestad: Path, directory: Path) -> None:
        self.vestad = vestad
        self.directory = directory
        self.data = directory / "store"
        self.port = free_port()
        management = free_port()
        config = directory / "vestad.conf"
        config.write_text(
            f"data_dir = {self.data}\nlisten_addr = {HOST}:{self.port}\nmgmt_addr = {HOST}:{management}\n",
            encoding="utf-8",
        )
        (directory / "tenants.toml").write_text(f"{TENANT} = {TOKEN}\n", encoding="utf-8")
        self.command = [str(vestad), "--config", str(config)]
        result = subprocess.run([*self.command, "--init"], capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, f"vestad --init failed: {result.stderr.strip()}")

    def start(self, phase: str) -> subprocess.Popen:
        log = (self.directory / f"{phase}.log").open("wb")
        process = subprocess.Popen(self.command, stdout=log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise RuntimeError(f"vestad exited during start; see {log.name}")
            try:
                with client_for(self.port) as client:
                    client.health()
                return process
            except VestaConnectionError:
                time.sleep(0.05)
        process.kill()
        raise RuntimeError("vestad did not become healthy")


def agent_run(client: VestaClient, stop_before: int | None = None) -> None:
    doc = client.get(SESSION)
    log = [item["inline"] for item in doc["state"].get("log", [])]
    require(log == STEPS[: len(log)], "recovered log is not a prefix of the plan")
    version = doc["version"]
    print(f"agent: resuming at step {len(log) + 1} from version {version} ({len(log)} steps done)")
    for index in range(len(log), len(STEPS)):
        if stop_before is not None and index >= stop_before:
            break
        reply = client.commit(
            SESSION,
            version,
            [Patch("append", "log", STEPS[index])],
            checkpoint={"action": "bind", "name": f"step-{index + 1}"},
        )
        version = reply.version
        print(f"agent: committed step {index + 1} at version {version}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vestad", default=os.environ.get("VESTAD", str(ROOT / "build" / "release" / "vestad")))
    parser.add_argument("--workdir", type=Path, default=None)
    args = parser.parse_args()

    work = args.workdir or Path(tempfile.mkdtemp(prefix="vesta-agent-"))
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    store = Store(Path(args.vestad), work)

    daemon = store.start("before-crash")
    try:
        with client_for(store.port) as client:
            created = client.create(SESSION)
            print(f"agent: created session at version {created.version}")
            agent_run(client, stop_before=CRASH_AFTER)
    finally:
        daemon.send_signal(signal.SIGKILL)
        require(daemon.wait(timeout=5) == -signal.SIGKILL, "vestad did not die by SIGKILL")
    print("driver: vestad killed with SIGKILL after an acknowledged step")

    daemon = store.start("after-crash")
    try:
        with client_for(store.port) as client:
            agent_run(client)
            final = client.get(SESSION)
            require(len(final["state"]["log"]) == len(STEPS), "not every step committed")
            checkpoint = client.get(SESSION, checkpoint=f"step-{CRASH_AFTER}")
            require(checkpoint["version"] == CRASH_AFTER + 1, "checkpoint from before the crash is wrong")
            print(f"driver: all {len(STEPS)} steps present; checkpoint step-{CRASH_AFTER} still resolves")
    finally:
        daemon.terminate()
        require(daemon.wait(timeout=10) == 0, "vestad shutdown failed")
    print(f"driver: OK (store in {work})")


if __name__ == "__main__":
    main()
