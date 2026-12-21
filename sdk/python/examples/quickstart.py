# sdk/python/examples/quickstart.py: Minimal Vesta Python SDK walkthrough
# SPEC: spec.md#client-wire-protocol-v1

from __future__ import annotations

import os

from vesta import Patch, VestaClient


def main() -> None:
    host = os.environ.get("VESTA_HOST", "127.0.0.1")
    port = int(os.environ.get("VESTA_PORT", "7420"))
    tenant_id = os.environ.get("VESTA_TENANT", "tenant-demo")
    token = os.environ.get("VESTA_TOKEN", "dev-token")

    with VestaClient(host, port, tenant_id=tenant_id, token=token) as client:
        print("HEALTH:", client.health())

        created = client.create("session-1")
        print("CREATE:", created)

        committed = client.commit(
            "session-1",
            expected_version=created.version,
            patches=[
                Patch("set", "messages", b"hello vesta"),
                Patch("append", "messages", b"second turn"),
            ],
            checkpoint={"action": "bind", "name": "turn-1"},
        )
        print("COMMIT:", committed)

        lifecycle = client.set_lifecycle(
            "session-1",
            expected_version=committed.version,
            lifecycle="WAITING_TOOL",
            expected_resume_at=1_766_275_200_000,
        )
        print("SET_LIFECYCLE:", lifecycle)

        snapshot = client.get("session-1", checkpoint="turn-1")
        print("GET:", snapshot)
        print("STATS:", client.stats())

        deleted = client.delete("session-1", expected_version=lifecycle.version)
        print("DELETE:", deleted)


if __name__ == "__main__":
    main()
