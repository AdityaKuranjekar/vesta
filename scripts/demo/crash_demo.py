# crash_demo: native vestad process-crash and WAL recovery demonstrations

import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "sdk" / "python"))

from vesta import Patch, VestaClient, VestaConnectionError, encode_frame
from vesta.client import encode_json_body

HOST = "127.0.0.1"
SESSION = "crash-demo"
TOTAL_COMMITS = 500
CRASH_AFTER = TOTAL_COMMITS // 2


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def loopback_ports():
    with socket.socket() as tcp, socket.socket() as management:
        tcp.bind((HOST, 0))
        management.bind((HOST, 0))
        return tcp.getsockname()[1], management.getsockname()[1]


class DemoClient(VestaClient):
    def send_without_reply(self, payload):
        self._sock.sendall(encode_frame(self._alloc_req_id(), encode_json_body(payload)))


class DemoStore:
    def __init__(self, vestad, directory, tuning=""):
        self.directory = directory
        self.data = directory / "store"
        self.port, management = loopback_ports()
        config = directory / "vestad.conf"
        config.write_text(
            f"data_dir = {self.data}\nlisten_addr = {HOST}:{self.port}\n"
            f"mgmt_addr = {HOST}:{management}\n{tuning}",
            encoding="utf-8",
        )
        (directory / "tenants.toml").write_text("demo = demo-token\n", encoding="utf-8")
        self.command = [vestad, "--config", str(config)]
        result = subprocess.run(
            [*self.command, "--init"], capture_output=True, text=True, timeout=10
        )
        require(result.returncode == 0, f"formatting failed: {result.stderr.strip()}")

    def client(self):
        return DemoClient(
            HOST, self.port, tenant_id="demo", token="demo-token", timeout=5, max_retries=0
        )

    @contextmanager
    def running(self, phase):
        log = self.directory / f"{phase}.log"
        with log.open("wb") as output:
            process = subprocess.Popen(self.command, stdout=output, stderr=subprocess.STDOUT)
            try:
                stop = time.monotonic() + 10
                while process.poll() is None and time.monotonic() < stop:
                    try:
                        with self.client() as client:
                            client.health()
                        break
                    except VestaConnectionError:
                        time.sleep(0.05)
                else:
                    raise RuntimeError(f"vestad did not start: {log.read_text().strip()} ({log})")
                yield process
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        require(process.wait(timeout=5) == 0, f"vestad shutdown failed: {log}")
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                        raise RuntimeError(f"vestad did not shut down: {log}")


def operation_id(index):
    return f"{index + 1:032x}"


def value(index):
    return f"commit-{index:03d}".encode()


def append(client, index, journal):
    reply = client.commit(
        SESSION,
        index,
        [Patch("append", "commits", value(index))],
        operation_id=operation_id(index),
    )
    require(
        reply.version == reply.wal_seq == index + 1,
        f"unexpected acknowledgement for commit {index}: {reply}",
    )
    print(
        json.dumps({
            "index": index,
            "version": reply.version,
            "wal_seq": reply.wal_seq,
            "operation_id": reply.operation_id,
            "value": value(index).decode(),
        }),
        file=journal,
        flush=True,
    )


def recovered_commits(client):
    doc = client.get(SESSION)
    values = [item["inline"] for item in doc["state"].get("commits", [])]
    require(doc["version"] == len(values) + 1, "session version disagrees with recovered entries")
    require(values == [value(index) for index in range(1, len(values) + 1)],
            "recovered commits are not a clean prefix")
    return values


def process_crash(vestad, directory):
    store = DemoStore(vestad, directory, "batch_max_us = 20000\n")
    journal = directory / "acks.jsonl"
    print(f"Submitting {TOTAL_COMMITS} commits; acknowledgement log: {journal}")
    with store.running("before-sigkill") as daemon, store.client() as client, journal.open(
        "w", encoding="utf-8"
    ) as acks:
        client.create(SESSION, operation_id=operation_id(0))
        for index in range(1, CRASH_AFTER + 1):
            append(client, index, acks)
        pending = CRASH_AFTER + 1
        client.send_without_reply({
            "op": "COMMIT",
            "session_id": SESSION,
            "expected_version": str(pending),
            "operation_id": operation_id(pending),
            "patches": [Patch("append", "commits", value(pending)).to_wire()],
        })
        time.sleep(0.005)
        daemon.kill()
        require(daemon.wait(timeout=5) == -signal.SIGKILL, "expected vestad to die by SIGKILL")
    print(f"Sent SIGKILL during the workload after {CRASH_AFTER} acknowledged commits.")

    with store.running("after-sigkill"), store.client() as client:
        values = recovered_commits(client)
        acks = [json.loads(line) for line in journal.read_text(encoding="utf-8").splitlines()]
        require(len(acks) == CRASH_AFTER, "incomplete pre-crash acknowledgement log")
        lost = sum(
            ack["version"] - 1 > len(values)
            or values[ack["version"] - 2] != ack["value"].encode()
            for ack in acks
        )
        require(lost == 0, f"{lost} of {len(acks)} acknowledged writes lost")
        require(len(values) in (CRASH_AFTER, pending), "unexpected number of recovered commits")
        with journal.open("a", encoding="utf-8") as acks_file:
            for index in range(pending, TOTAL_COMMITS + 1):
                append(client, index, acks_file)
        require(len(recovered_commits(client)) == TOTAL_COMMITS, "incomplete workload")
    print(
        f"0 of {len(acks)} acknowledged writes lost "
        "(process crash; OS-crash evidence = CrashFs + LazyFS)"
    )


def corruption(vestad, directory):
    store = DemoStore(vestad, directory, "wal_segment_bytes = 8192\nmax_record_bytes = 4096\n")
    segment = store.data / "wal" / "1.wal"
    with store.running("before-tail-cut"), store.client() as client:
        created = client.create(SESSION)
        complete_end = segment.stat().st_size
        client.commit(SESSION, created.version, [Patch("set", "discarded", b"x" * 1024)])
        final_end = segment.stat().st_size
    require(final_end > complete_end, "last WAL record is missing")
    with segment.open("r+b") as wal:
        wal.truncate(complete_end + (final_end - complete_end) // 2)

    with store.running("after-tail-cut"), store.client() as client:
        recovered = client.get(SESSION)
        require(recovered["version"] == created.version and not recovered["state"],
                "torn record was visible after recovery")
        require(segment.stat().st_size == complete_end,
                "recovery did not truncate the WAL to the last complete record")
        print(f"Torn tail: restart truncated {segment.name} to the last complete record.")
        version = recovered["version"]
        for _ in range(12):
            reply = client.commit(SESSION, version, [Patch("set", "payload", b"x" * 1024)])
            version = reply.version

    require(len(list(segment.parent.glob("*.wal"))) > 1, "expected a sealed WAL segment")
    offset = segment.stat().st_size // 2
    with segment.open("r+b") as wal:
        wal.seek(offset)
        byte = wal.read(1)
        wal.seek(offset)
        wal.write(bytes([byte[0] ^ 1]))

    result = subprocess.run(store.command, capture_output=True, text=True, timeout=10)
    log = directory / "after-sealed-corruption.log"
    log.write_text(result.stdout + result.stderr, encoding="utf-8")
    expected = f"CORRUPTION segment={segment}: invalid WAL record"
    diagnostic = f"vestad: storage startup failed: {expected}"
    require(
        result.returncode == 1 and diagnostic in result.stderr.splitlines(),
        f"expected startup to refuse the damaged segment: {result.stderr.strip()} ({log})",
    )
    print(f"Sealed segment: flipped byte {offset} in {segment.name}; startup refused it.")
    print(expected)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("scenario", choices=("process-crash", "corruption"))
    parser.add_argument("--vestad", required=True, type=Path)
    parser.add_argument("--out", type=Path, default=ROOT / "build" / "tmp")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=f"vesta-{args.scenario}-", dir=args.out.resolve()))
    scenario = process_crash if args.scenario == "process-crash" else corruption
    print(f"Demo artifacts: {directory}")
    scenario(str(args.vestad.resolve()), directory)


if __name__ == "__main__":
    main()
