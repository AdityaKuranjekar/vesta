# scripts/demo/ledger.py: SQLite payment ledger with UNIQUE idempotency key

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import sqlite3
import uuid


@dataclass(frozen=True)
class ChargeRecord:
    id: int
    idem_key: str
    tool: str
    amount_cents: int
    status: str
    receipt_id: str


class PaymentLedger:
    def __init__(self, db_path: str | Path) -> None:
        self.db_path = str(db_path)
        if self.db_path != ":memory:":
            Path(self.db_path).parent.mkdir(parents=True, exist_ok=True)
        self._conn = sqlite3.connect(self.db_path)
        self._conn.execute("PRAGMA journal_mode=WAL")
        self._conn.execute("PRAGMA synchronous=FULL")
        self._conn.execute(
            """
            CREATE TABLE IF NOT EXISTS charges (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                idem_key TEXT NOT NULL UNIQUE,
                tool TEXT NOT NULL,
                amount_cents INTEGER NOT NULL,
                status TEXT NOT NULL DEFAULT 'CHARGED',
                receipt_id TEXT NOT NULL
            )
            """
        )
        self._conn.commit()

    def __enter__(self) -> PaymentLedger:
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self.close()

    def close(self) -> None:
        self._conn.close()

    def insert(
        self,
        idem_key: str,
        *,
        tool: str = "send_payment",
        amount_cents: int = 1000,
        receipt_id: str | None = None,
    ) -> ChargeRecord:
        if not idem_key:
            raise ValueError("idem_key must be non-empty")
        actual_receipt = receipt_id or f"rcpt-{uuid.uuid4().hex[:12]}"
        cur = self._conn.execute(
            """
            INSERT INTO charges (idem_key, tool, amount_cents, status, receipt_id)
            VALUES (?, ?, ?, 'CHARGED', ?)
            """,
            (idem_key, tool, amount_cents, actual_receipt),
        )
        self._conn.commit()
        assert cur.lastrowid is not None
        return ChargeRecord(
            id=int(cur.lastrowid),
            idem_key=idem_key,
            tool=tool,
            amount_cents=amount_cents,
            status="CHARGED",
            receipt_id=actual_receipt,
        )

    def get_by_idem_key(self, idem_key: str) -> ChargeRecord | None:
        cur = self._conn.execute(
            """
            SELECT id, idem_key, tool, amount_cents, status, receipt_id
            FROM charges
            WHERE idem_key = ?
            """,
            (idem_key,),
        )
        row = cur.fetchone()
        if row is None:
            return None
        return ChargeRecord(
            id=int(row[0]),
            idem_key=str(row[1]),
            tool=str(row[2]),
            amount_cents=int(row[3]),
            status=str(row[4]),
            receipt_id=str(row[5]),
        )

    def count(self) -> int:
        cur = self._conn.execute("SELECT COUNT(*) FROM charges")
        row = cur.fetchone()
        return int(row[0]) if row is not None else 0

    def all_charges(self) -> list[ChargeRecord]:
        cur = self._conn.execute(
            """
            SELECT id, idem_key, tool, amount_cents, status, receipt_id
            FROM charges
            ORDER BY id ASC
            """
        )
        return [
            ChargeRecord(
                id=int(row[0]),
                idem_key=str(row[1]),
                tool=str(row[2]),
                amount_cents=int(row[3]),
                status=str(row[4]),
                receipt_id=str(row[5]),
            )
            for row in cur.fetchall()
        ]
