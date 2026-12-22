#!/usr/bin/env python3
import json
import os
import re
import sys
from xml.sax.saxutils import escape

BG = "#0d1117"
GRID = "#161b22"
STROKE = "#30363d"
STROKE2 = "#484f58"
TEXT = "#c9d1d9"
MUTED = "#8b949e"
DIM = "#6e7681"
ACC = "#58a6ff"
FONT = "'JetBrains Mono','DejaVu Sans Mono',Consolas,monospace"


class Svg:
    def __init__(self, w, h, title):
        self.w, self.h = w, h
        self.o = []
        self.o.append(
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}" font-family="{FONT}">'
        )
        self.o.append(
            f'<defs><pattern id="g" width="24" height="24" patternUnits="userSpaceOnUse">'
            f'<path d="M24 0H0V24" fill="none" stroke="{GRID}" stroke-width="1"/></pattern>'
            f'<marker id="a" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto">'
            f'<path d="M0 0L10 5L0 10z" fill="{STROKE2}"/></marker>'
            f'<marker id="aa" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto">'
            f'<path d="M0 0L10 5L0 10z" fill="{ACC}"/></marker></defs>'
        )
        self.o.append(f'<rect width="{w}" height="{h}" fill="{BG}"/>')
        self.o.append(f'<rect width="{w}" height="{h}" fill="url(#g)"/>')
        self.text(32, 40, title, 17, TEXT, bold=True)

    def text(self, x, y, s, size=12, fill=MUTED, bold=False, anchor="start"):
        wt = ' font-weight="700"' if bold else ""
        self.o.append(
            f'<text x="{x}" y="{y}" font-size="{size}" fill="{fill}" text-anchor="{anchor}"{wt}>{escape(s)}</text>'
        )

    def rect(self, x, y, w, h, stroke=STROKE, fill=BG, dash=None, sw=1):
        d = f' stroke-dasharray="{dash}"' if dash else ""
        self.o.append(
            f'<rect x="{x}" y="{y}" width="{w}" height="{h}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{d}/>'
        )

    def line(self, x1, y1, x2, y2, acc=False, dash=None, arrow=True, stroke=None):
        c = stroke or (ACC if acc else STROKE2)
        d = f' stroke-dasharray="{dash}"' if dash else ""
        m = ""
        if arrow:
            m = ' marker-end="url(#aa)"' if acc else ' marker-end="url(#a)"'
        self.o.append(
            f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{c}" stroke-width="1"{d}{m}/>'
        )

    def poly(self, pts, acc=False, dash=None, arrow=True):
        c = ACC if acc else STROKE2
        d = f' stroke-dasharray="{dash}"' if dash else ""
        m = ""
        if arrow:
            m = ' marker-end="url(#aa)"' if acc else ' marker-end="url(#a)"'
        p = " ".join(f"{x},{y}" for x, y in pts)
        self.o.append(f'<polyline points="{p}" fill="none" stroke="{c}" stroke-width="1"{d}{m}/>')

    def box(self, x, y, w, h, title, lines=(), acc=False, dash=None):
        self.rect(x, y, w, h, ACC if acc else STROKE, BG, dash)
        self.text(x + 10, y + 20, title, 12.5, ACC if acc else TEXT, bold=True)
        for i, ln in enumerate(lines):
            self.text(x + 10, y + 38 + i * 16, ln, 11, MUTED)

    def zone(self, x, y, w, h, label):
        self.rect(x, y, w, h, STROKE, "none", dash="4 4")
        self.text(x + 10, y - 8, label, 11, DIM)

    def save(self, path):
        self.o.append("</svg>")
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(self.o) + "\n")


def system(path):
    s = Svg(1700, 1020, "vesta: process view, thread ownership, durability path")
    s.text(32, 62, "accent = durability path. every label is a symbol, constant or file in include/vesta or src.", 11, DIM)

    s.zone(32, 110, 520, 470, "THREAD DOMAIN A: asio::io_context.run() x io_threads, asio::thread_pool workers")
    s.box(48, 128, 488, 98, "accept + read (net/connection.cpp)", [
        "tcp::acceptor, asio::make_strand(io) per socket",
        "async_read: 1 B first, then header, then body",
        "partial_frame_timeout_ms, max_connections, max_frame_bytes",
    ])
    s.box(48, 250, 488, 98, "frame decode + auth (net/frame.cpp, auth.cpp)", [
        "kFrameHeaderLen header, strict length check",
        "tenant resolved from token, tenant_id checked",
        "asio::post(server.workers, ...) hands off the body",
    ], acc=True)
    s.box(48, 372, 488, 98, "strict JSON + schema (net/json.cpp, schema.cpp)", [
        "parse_strict: max_depth, max_string_bytes, max_total_bytes",
        "parse_op, request_to_mutation -> session::Mutation",
        "dispatch.cpp / dispatch_blob.cpp / dispatch_hint.cpp",
    ], acc=True)
    s.box(48, 494, 488, 70, "reply path (connection.cpp)", [
        "asio::post(conn->executor) -> async_write(outbound)",
        "outbound_bytes_cap, queue_timeout_ms, request_timeout_ms",
    ])
    s.line(292, 226, 292, 250, True)
    s.line(292, 348, 292, 372, True)

    s.zone(600, 110, 330, 470, "SHARED STATE: Engine::Impl, std::mutex")
    s.box(616, 128, 298, 248, "bounded admission queue", [
        "Engine::submit -> Impl::enqueue",
        "std::deque<Pending> pending",
        "queued_bytes, condition_variable ready",
        "queue_max_items = 4096",
        "queue_max_bytes = 64 MiB",
        "full  -> Code::kBusy",
        "closed or !write_path_open",
        "      -> Code::kUnavailable",
        "gauges: vesta_queue_depth,",
        "        vesta_queue_bytes",
    ], acc=True)
    s.box(616, 394, 298, 170, "published state (read side)", [
        "Engine::root() -> shared_ptr<const Root>",
        "Root: sessions, retries, last_seq",
        "immutable; readers pin it, take no lock",
        "Engine::get, get_blob, stats",
        "read by workers and cache::Cache",
    ])
    s.poly([(536, 421), (576, 421), (576, 252), (616, 252)], True)

    s.zone(978, 110, 690, 470, "THREAD DOMAIN B: Engine::Impl::writer (std::thread), sole mutator; CommitPipeline::run holds run_mu_")
    s.box(994, 128, 658, 60, "collect batch   Impl::collect", [
        "stops at batch_max_records = 64 or batch_max_us = 1000",
    ], acc=True)
    s.box(994, 202, 658, 84, "stage   CommitPipeline::stage", [
        "retries_->lookup: kSame -> replay original, kReused -> kOpIdReused",
        "needs_blob -> externalize ; session::apply (limits)",
        "encode_record(RecordHeader{epoch, seq, op_id}) ; > max_record_bytes -> kLimitExceeded",
    ], acc=True)
    s.box(994, 300, 658, 60, "append   SegmentWriter::append", [
        "write only; rotate() seals at segment_max_bytes = 64 MiB",
    ], acc=True)
    s.box(994, 374, 658, 76, "group commit   CommitPipeline::flush -> SegmentWriter::sync", [
        "ONE fdatasync for the whole batch (appended_ records)",
        "EIO -> fail(): close_path(), open_ = false, kOutcomeUnknown (D-06)",
    ], acc=True)
    s.box(994, 464, 658, 56, "publish   Index::publish   (linearization point)", [
        "retries_->insert ; expire_through(last_seq_ - R), R = retry_horizon_R",
    ], acc=True)
    s.box(994, 534, 658, 40, "complete   entry.done(value) for every held_ Completion", [], acc=True)
    for ya, yb in [(188, 202), (286, 300), (360, 374), (450, 464), (520, 534)]:
        s.line(1323, ya, 1323, yb, True)
    s.line(914, 252, 994, 160, True)
    s.poly([(994, 554), (950, 554), (950, 600), (292, 600), (292, 564)], True)
    s.text(960, 596, "ACK", 11, ACC, bold=True)

    s.text(32, 652, "SIDE LANES (called under run_mu_ by the writer thread unless noted)", 11, DIM)
    s.box(32, 668, 400, 190, "blob store (storage/blob_store.cpp)", [
        "stage() in externalize(), writer thread",
        "payload > blob_inline_threshold",
        "address = SHA-256 (EVP_Q_digest), per tenant",
        "<digest>.tmp  open kCreateExcl",
        "sync_all -> rename(tmp, final)",
        "-> sync_dir(dir)",
        "publish_commit after Index::publish",
        "blob durable BEFORE the WAL record: INV-3",
    ])
    s.box(448, 668, 400, 190, "snapshot (storage/snapshot.cpp)", [
        "CommitPipeline::snapshot(), takes run_mu_",
        "rotate_snapshot_boundary at cut_seq:",
        "  seal, new segment first_seq = cut + 1",
        "publish_snapshot: snapshot.tmp",
        "  sync_all -> rename -> sync_dir",
        "reclaim_snapshot_wal drops covered segments",
        "body: store_uuid, cut_seq, epoch,",
        "  sessions, tombstones, retries",
    ])
    s.box(864, 668, 400, 190, "cache (cache/*.cpp)", [
        "cache::Cache over CachePolicy",
        "policies: lru.cpp, gdsf.cpp, arc.cpp",
        "arena.cpp, retention.cpp, prefetch.cpp",
        "misses read via Engine::read_blob_for_cache",
        "-> CommitPipeline::read_blob",
        "blob hash verified on read",
        "never touches the WAL or Index",
    ])
    s.box(1280, 668, 388, 190, "metrics (metrics/metrics.cpp)", [
        "Registry: counter, gauge, histogram",
        "vesta_commit_latency_seconds",
        "vesta_fsync_batch_records",
        "vesta_queue_depth, vesta_queue_bytes",
        "vesta_write_path_open, vesta_recovery_seconds",
        "net/mgmt_http.cpp serves the registry",
        "-> Prometheus scrape",
    ])
    s.text(32, 900, "state ownership", 12, TEXT, bold=True)
    s.text(32, 920, "writer thread owns: Index index_, RetryTable retries_, SegmentWriter writer_, staged_ops_, inserts_, held_, retry_log_, BlobState blob_.", 11, MUTED)
    s.text(32, 938, "mutex owns: pending, queued_bytes, open. immutable Root is the only state shared with readers. workers own nothing across requests.", 11, MUTED)
    s.text(32, 956, "queue is one global deque with item and byte bounds; tenant isolation is by token auth and per-tenant keys, not per-tenant queues.", 11, MUTED)
    s.save(path)


def wal_format(path):
    s = Svg(1600, 860, "wal-format: byte layout (little-endian, unsigned, no padding) - include/vesta/wal/format.h")
    sc = 24
    x0 = 40

    def strip(y, label, fields, total, tag):
        s.text(x0, y - 36, label, 13, TEXT, bold=True)
        s.text(x0 + total * sc + 14, y + 28, tag, 11, DIM)
        for off, size, name, sub, acc in fields:
            x = x0 + off * sc
            w = size * sc
            s.rect(x, y, w, 52, ACC if acc else STROKE, BG)
            s.text(x + w / 2, y + 22, name, 11.5, ACC if acc else TEXT, anchor="middle", bold=True)
            s.text(x + w / 2, y + 40, sub, 10, MUTED, anchor="middle")
            s.text(x, y - 6, str(off), 10, DIM)
        s.text(x0 + total * sc, y - 6, str(total), 10, DIM)

    s.text(32, 62, "segment file <first_seq>.wal  =  SegmentHeader (48 B)  +  VREC record*  ; sequence starts at 1, +1 per record", 11, DIM)
    strip(
        130,
        "SegmentHeader   kSegHeaderLen = 48",
        [
            (0, 8, "magic", "VESTAWAL", False),
            (8, 2, "ver", "u16", False),
            (10, 2, "len", "48", False),
            (12, 16, "store_uuid", "16 B", False),
            (28, 8, "first_seq", "u64", False),
            (36, 8, "epoch", "u64", False),
            (44, 4, "crc32c", "u32", True),
        ],
        48,
        "",
    )
    s.line(x0, 196, x0 + 44 * sc, 196, True, arrow=False)
    s.line(x0, 190, x0, 202, True, arrow=False)
    s.line(x0 + 44 * sc, 190, x0 + 44 * sc, 202, True, arrow=False)
    s.text(x0 + 22 * sc, 216, "CRC32C (Castagnoli) covers bytes [0, 44)", 11, ACC, anchor="middle")
    s.text(x0 + 48 * sc + 18, 160, "offsets: ver 8, header_len 10, uuid 12,", 11, DIM)
    s.text(x0 + 48 * sc + 18, 176, "first_seq 28, epoch 36, crc 44", 11, DIM)

    s.text(32, 290, "VREC record   kRecOverhead = 52 = kRecHeaderLen 48 + 4 B trailer CRC ; total_size = 52 + payload bytes", 13, TEXT, bold=True)
    strip(
        340,
        "",
        [
            (0, 4, "magic", "VREC", False),
            (4, 2, "ver", "u16", False),
            (6, 2, "kind", "1", False),
            (8, 4, "total", "u32", False),
            (12, 8, "epoch", "u64", False),
            (20, 8, "seq", "u64", False),
            (28, 16, "op_id", "16 B", False),
            (44, 4, "hcrc", "u32", True),
        ],
        48,
        "",
    )
    px = x0 + 48 * sc
    s.rect(px, 340, 200, 52, STROKE, BG, dash="5 3")
    s.text(px + 100, 362, "payload", 11.5, TEXT, anchor="middle", bold=True)
    s.text(px + 100, 380, "JSON, total_size - 52 B", 10, MUTED, anchor="middle")
    s.text(px, 334, "48", 10, DIM)
    tx = px + 200
    s.rect(tx, 340, 4 * sc, 52, ACC, BG)
    s.text(tx + 2 * sc, 362, "tcrc", 11.5, ACC, anchor="middle", bold=True)
    s.text(tx + 2 * sc, 380, "u32", 10, MUTED, anchor="middle")
    s.text(tx, 334, "total-4", 10, DIM)

    s.line(x0, 414, x0 + 44 * sc, 414, True, arrow=False)
    s.line(x0, 408, x0, 420, True, arrow=False)
    s.line(x0 + 44 * sc, 408, x0 + 44 * sc, 420, True, arrow=False)
    s.text(x0 + 22 * sc, 434, "header CRC32C covers [0, 44)", 11, ACC, anchor="middle")
    s.line(x0, 456, tx, 456, True, arrow=False)
    s.line(x0, 450, x0, 462, True, arrow=False)
    s.line(tx, 450, tx, 462, True, arrow=False)
    s.text((x0 + tx) / 2, 476, "trailer CRC32C covers [0, total_size - 4): header, header CRC and payload", 11, ACC, anchor="middle")

    s.text(32, 540, "decode_record outcomes", 13, TEXT, bold=True)
    rows = [
        ("kOk", "magic, version 1, kind 1 (kRecKindMutation), header CRC, 52 <= total_size <= max_record, epoch/seq match expected, trailer CRC all hold"),
        ("kNeedMore", "buffer shorter than 48 B but a valid prefix, or total_size > bytes present. at EOF of the FINAL segment this is a torn tail"),
        ("kCorrupt", "any mismatch: magic, version, kind, CRC, size bounds, epoch 0, seq 0 or UINT64_MAX, unexpected epoch or seq"),
    ]
    for i, (k, v) in enumerate(rows):
        y = 566 + i * 26
        s.text(40, y, k, 12, ACC if k == "kNeedMore" else TEXT, bold=True)
        s.text(160, y, v, 11, MUTED)

    s.text(32, 676, "segment files", 13, TEXT, bold=True)
    s.box(32, 692, 1536, 120, "wal/<first_seq>.wal ... sorted by first_seq, contiguous", [
        "file name is std::to_string(first_seq) + \".wal\", no zero padding; for_each_record sorts by first_seq and rejects gaps",
        "rotation: SegmentWriter::seal(), then SegmentWriter::create with first_seq = next_seq; segment_max_bytes default 64 MiB",
        "sealed segments are immutable. a short or invalid record in a sealed segment is kCorruption, never repaired",
        "torn tail allowed ONLY at EOF of the active (last) segment: recovery truncates to the last whole record, sync_data, sync_dir",
    ])
    s.save(path)


def group_commit(path):
    s = Svg(1600, 900, "group-commit: one fdatasync per batch, publish, then ACK")
    s.text(32, 62, "writer thread, CommitPipeline::run -> stage() per record -> flush(). time flows left to right. not to scale.", 11, DIM)
    lx = 32
    lanes = [
        ("client A", 120),
        ("client B", 170),
        ("client C", 220),
        ("client D", 270),
        ("queue", 340),
        ("writer thread", 420),
        ("segment file", 500),
        ("Index root", 580),
    ]
    for name, y in lanes:
        s.text(lx, y + 4, name, 11.5, TEXT, bold=True)
        s.line(160, y, 1560, y, False, "2 4", arrow=False, stroke=STROKE)
    xs = {"A": 230, "B": 300, "C": 380, "D": 450}
    for i, (c, x) in enumerate(xs.items()):
        y = 120 + i * 50
        s.rect(x - 6, y - 6, 12, 12, STROKE2, BG)
        s.text(x + 12, y - 10, "submit", 10, DIM)
        s.line(x, y + 6, x, 334, False, "3 3")
        s.rect(x - 6, 334, 12, 12, ACC, BG)
    s.rect(220, 326, 250, 28, ACC, "none", dash="4 3")
    s.text(345, 316, "Impl::collect: until batch_max_records = 64 or batch_max_us = 1000", 10.5, ACC, anchor="middle")

    s.rect(520, 408, 160, 24, ACC, BG)
    s.text(600, 424, "stage x N", 11, TEXT, anchor="middle")
    s.text(600, 400, "apply + encode_record", 10, DIM, anchor="middle")
    s.rect(520, 488, 160, 24, STROKE2, BG)
    s.text(600, 504, "append x N (page cache)", 10.5, MUTED, anchor="middle")
    s.line(600, 432, 600, 488, False)
    s.line(470, 340, 520, 420, True)
    s.rect(720, 488, 120, 24, ACC, BG, sw=2)
    s.text(780, 504, "fdatasync", 11, ACC, anchor="middle", bold=True)
    s.text(780, 528, "SegmentWriter::sync", 10, DIM, anchor="middle")
    s.text(780, 544, "one call, whole batch", 10, DIM, anchor="middle")
    s.line(680, 500, 720, 500, True)
    s.line(780, 432, 780, 488, False, "3 3")
    s.rect(900, 568, 140, 24, ACC, BG)
    s.text(970, 584, "Index::publish", 11, ACC, anchor="middle", bold=True)
    s.text(970, 610, "linearization point", 10, ACC, anchor="middle")
    s.text(970, 626, "retries_->insert first", 10, DIM, anchor="middle")
    s.poly([(840, 500), (870, 500), (870, 580), (900, 580)], True)
    s.rect(1100, 408, 160, 24, ACC, BG)
    s.text(1180, 424, "done() x N", 11, ACC, anchor="middle", bold=True)
    s.poly([(1040, 580), (1070, 580), (1070, 420), (1100, 420)], True)
    for i, (c, x) in enumerate(xs.items()):
        y = 120 + i * 50
        xa = 1300 + i * 50
        s.line(1260, 420, xa, y + 6, True)
        s.rect(xa - 6, y - 6, 12, 12, ACC, ACC)
        s.text(xa + 12, y - 10, "ACK", 10, ACC)

    s.text(220, 662, "hooks in flush(): after_append, after_sync, after_publish, before_reply (Options::hooks)", 10.5, DIM)

    def crash(x, label):
        s.line(x, 100, x, 640, False, "6 4", arrow=False, stroke="#da3633")
        s.text(x, 90, label, 11.5, "#f85149", anchor="middle", bold=True)

    crash(700, "CRASH 1")
    crash(870, "CRASH 2")
    crash(1380, "CRASH 3")

    s.box(32, 700, 500, 150, "crash 1: after append, before sync", [
        "records only in the page cache of the file",
        "no ACK was sent: every client sees a dropped connection",
        "CrashFs may drop them (UT_CRASHFS.UnsyncedWriteLost)",
        "or keep a torn prefix (UnsyncedTruncateCanSurvive)",
        "outcome: lost, never acked. recovery truncates the tail",
        "oracle: UT_ORACLE.AckedMustSurvive is not violated",
    ])
    s.box(550, 700, 500, 150, "crash 2: after sync, before ACK", [
        "records durable, Index root not yet visible, no ACK sent",
        "recovery replays them: seq and op_id come back",
        "client retry with the same op_id hits the retry window R:",
        "  same request -> original MutationResult (INV-5)",
        "  different request -> kOpIdReused",
        "outcome: durable, unacked. never applied twice",
    ], acc=True)
    s.box(1068, 700, 500, 150, "crash 3: after ACK", [
        "records fsynced before publish, publish before ACK",
        "any ACKed op is in the synced prefix of the log",
        "outcome: durable, acked. must survive recovery",
        "INV_1.CrashAtEveryBoundary, INV_1.GroupCommitOneSyncPerBatch",
        "metric: vesta_fsync_batch_records = appended_ per sync",
        "sync EIO instead of crash: kOutcomeUnknown + fence (D-06)",
    ])
    s.save(path)


def recovery(path):
    s = Svg(1600, 900, "recovery: storage/recovery.cpp recover_store, then CommitPipeline::resume")
    s.text(32, 62, "accent = happy path. refusal and fence states are dashed.", 11, DIM)

    def st(x, y, w, h, title, lines, acc=True, dash=None):
        s.box(x, y, w, h, title, lines, acc=acc, dash=dash)

    st(32, 120, 300, 130, "OPEN", [
        "fs.lock_exclusive(dir/LOCK)",
        "Manifest::load(fs, dir)",
        "missing manifest -> kCorruption",
        "settings_equal vs Options",
        "  else kInvalidArgument",
    ])
    st(372, 120, 300, 130, "LOAD SNAPSHOT", [
        "dir/snapshot, absent => cut = 0",
        "decode_snapshot_envelope",
        "net::parse_strict",
        "load_snapshot: uuid, epoch, cut_seq",
        "  retries with wal_seq <= cut",
    ])
    st(712, 120, 300, 130, "REPLAY SEGMENTS", [
        "wal::for_each_record(from cut + 1)",
        "wal/<first_seq>.wal sorted, contiguous",
        "decode_record(buf, at_eof, max_record,",
        "  expected epoch, seq)",
        "replay_record: session::apply",
    ])
    s.line(332, 185, 372, 185, True)
    s.line(672, 185, 712, 185, True)

    s.poly([(862, 250), (862, 300)], True)
    s.poly([(862, 300), (862, 330)], True)
    s.text(872, 292, "record outcome", 11, DIM)
    cx, cy = 862, 400
    s.o.append(
        f'<polygon points="{cx},{cy-70} {cx+130},{cy} {cx},{cy+70} {cx-130},{cy}" fill="{BG}" stroke="{ACC}" stroke-width="1"/>'
    )
    s.text(cx, cy - 6, "DecodeOutcome", 12, ACC, anchor="middle", bold=True)
    s.text(cx, cy + 12, "at final segment EOF?", 10.5, MUTED, anchor="middle")
    s.poly([(cx - 130, cy), (532, cy), (532, 520)], True)
    s.text(540, cy - 8, "kOk through last record", 10.5, ACC)

    st(1100, 330, 330, 140, "TRUNCATE TORN TAIL", [
        "kNeedMore and final segment",
        "open active_path, truncate(truncate_at)",
        "sync_data(), sync_dir(wal)",
        "only the unacked suffix can be lost",
        "ReplayResult.torn_tail",
    ])
    s.poly([(cx + 130, cy), (1100, cy)], True)
    s.text(cx + 138, cy - 8, "kNeedMore", 10.5, ACC)

    st(1100, 520, 330, 150, "REFUSE START", [
        "anything else => Code::kCorruption",
        "kNeedMore in a sealed segment",
        "kCorrupt record, bad CRC, seq gap",
        "missing required segment",
        "oversized total_size, epoch mismatch",
        "no repair, no serve",
    ], acc=False, dash="5 3")
    s.poly([(cx, cy + 70), (cx, 595), (1100, 595)], False)
    s.text(cx + 8, 590, "anything else", 10.5, MUTED)

    st(372, 520, 320, 150, "VERIFY + DURABLE BARRIERS", [
        "verify_blobs: every BlobRef exists,",
        "  length matches; else kCorruption",
        "sync_data(active), sync_dir(wal), sync_dir(dir)",
        "remove_temporaries: *.tmp in dir, wal",
    ])
    s.poly([(1100, 450), (1040, 450), (1040, 490), (660, 490), (660, 520)], True)

    st(32, 520, 300, 150, "REBUILD INDEX", [
        "Builder -> SessionMap, Root",
        "RetryTable: expire_through(last - R)",
        "retry list kept only inside horizon",
        "RecoveredStore.next_seq, active_end",
    ])
    s.poly([(372, 595), (332, 595)], True)
    st(32, 730, 300, 120, "SERVE", [
        "CommitPipeline::resume",
        "SegmentWriter::resume(active_end)",
        "writer thread starts",
        "vesta_recovery_seconds observed",
    ])
    s.line(182, 670, 182, 730, True)

    st(412, 730, 1020, 120, "FENCE (D-06): fsync or write EIO while serving", [
        "SegmentWriter::append / sync fails, or dir sync fails -> CommitPipeline::fail(status) -> close_path()",
        "open_ = false, vesta_write_path_open = 0, held completions get Code::kOutcomeUnknown, staged index discarded",
        "new mutations: Engine::enqueue returns Code::kUnavailable. no append after an error (INV_4.NoAppendAfterError)",
        "reads of the published Root keep working. only a process restart re-enters OPEN; a failed sync is never retried on the same fd",
    ], acc=False, dash="5 3")
    s.poly([(332, 790), (412, 790)], False, "3 3")
    s.text(1000, 900, "", 10)
    s.save(path)


def proof(path):
    s = Svg(1600, 900, "proof: invariant verification matrix, filled only where a test, target or recorded run exists")
    s.text(32, 62, "source: tests/EXPECTED_TESTS.txt, tests/crash, tests/fuzz, CMakePresets.json, docs/testing/crash-report.md, docs/spec.md section 7", 11, DIM)
    cols = ["GoogleTest", "CrashFs", "libFuzzer", "ASan/UBSan", "TSan", "LazyFS", "neg. control"]
    names = [
        "Acknowledged durability", "Publication and CAS", "Dependencies precede WAL",
        "Fail closed on I/O errors", "Bounded retry identity", "Version and patch semantics",
        "Wire and resource bounds", "Codec integrity", "Tail versus corruption",
        "Snapshot cut", "Reachability under GC", "Tenant isolation, cache budgets",
        "Ordered replication", "Bounded catch-up", "Fenced promotion", "Ambiguous tools",
    ]
    gt = {1: 3, 2: 3, 3: 3, 4: 8, 5: 6, 6: 7, 7: 8, 8: 6, 9: 6, 10: 3, 11: 3, 12: 15}
    crash = {1: "200 seeds", 2: "cuts", 3: "cuts", 4: "cuts", 5: "cuts", 9: "cuts", 10: "cuts", 11: "cuts"}
    fuzz = {7: "frame, json", 8: "wal", 9: "wal, snapshot"}
    sani = set(gt)
    lazy = {1: "20/20 seeds"}
    neg = {1: "caught"}
    x0, y0, rh = 32, 100, 40
    cw = [90, 330, 130, 140, 190, 140, 140, 160, 140]
    xs = [x0]
    for w in cw:
        xs.append(xs[-1] + w)
    hdr = ["INV", "invariant"] + cols
    for i, h in enumerate(hdr):
        s.text(xs[i] + 8, y0 + 8, h, 11.5, TEXT, bold=True)
    s.line(x0, y0 + 20, xs[-1], y0 + 20, False, arrow=False, stroke=STROKE2)
    for n in range(1, 17):
        y = y0 + 20 + (n - 1) * rh
        s.line(x0, y + rh, xs[-1], y + rh, False, arrow=False, stroke=STROKE)
        s.text(xs[0] + 8, y + 25, f"INV-{n}", 12, TEXT, bold=True)
        s.text(xs[1] + 8, y + 25, names[n - 1], 11.5, MUTED)
        cells = [
            f"{gt[n]} tests" if n in gt else None,
            crash.get(n),
            fuzz.get(n),
            "full suite" if n in sani else None,
            "full suite" if n in sani else None,
            lazy.get(n),
            neg.get(n),
        ]
        for j, c in enumerate(cells):
            cx = xs[j + 2]
            if c:
                s.rect(cx + 6, y + 8, cw[j + 2] - 14, 24, ACC if j in (1, 5, 6) else STROKE2, "none")
                s.text(cx + 12, y + 25, c, 11, ACC if j in (1, 5, 6) else TEXT)
            else:
                s.text(cx + 12, y + 25, "-", 11, DIM)
    ye = y0 + 20 + 16 * rh + 24
    s.text(32, ye, "tests counted from tests/EXPECTED_TESTS.txt INV_n.* entries. ASan/UBSan and TSan run the same ctest suite (CMake presets asan, tsan).", 11, MUTED)
    s.text(32, ye + 18, "CrashFs: tests/crash cut sweeps; INV_1.CrashAtEveryBoundary loops seeds 1..200. LazyFS: docs/testing/crash-report.md, mode live, 20 of 20 seeds, 0 lost acks.", 11, MUTED)
    s.text(32, ye + 36, "neg. control: VESTA_TEST_OMIT_SYNC drops the batch fdatasync; INV_1.NegativeControlLostAck must fail the sweep. INV-13..15 are v1.1; INV-16 has no test file in tree yet.", 11, MUTED)
    s.save(path)


def results_root():
    here = os.path.dirname(os.path.abspath(__file__))
    return os.path.join(here, "..", "..", "benchmarks", "results")


def latest_file(*parts):
    root = results_root()
    if not os.path.isdir(root):
        return None
    found = []
    for d in os.listdir(root):
        p = os.path.join(root, d, *parts)
        if os.path.isfile(p):
            found.append((os.path.getmtime(p), d, p))
    if not found:
        return None
    found.sort()
    return found[-1][2]


def load_json(path):
    if not path:
        return None
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def hero_stats():
    stats = []
    bench = load_json(latest_file("bench_commit.json"))
    if bench:
        by_batch = {}
        for b in bench.get("benchmarks", []):
            if b.get("aggregate_name") != "mean":
                continue
            m = re.search(r"queued_records:(\d+)", b.get("name", ""))
            if m and "records/s" in b:
                by_batch[int(m.group(1))] = b
        if by_batch:
            hi = max(by_batch)
            b = by_batch[hi]
            stats.append((f"{b['records/s']:,.0f}", f"records/s, batch of {hi}"))
            if "syncs/batch" in b:
                stats.append((f"{b['syncs/batch']:g}", f"fdatasync per batch of {hi}"))
            lo = min(by_batch)
            if lo != hi:
                stats.append((f"{by_batch[lo]['records/s']:,.0f}", f"records/s, batch of {lo}"))
    lz = load_json(latest_file("lazyfs", "summary.json"))
    if lz and lz.get("mode") == "live" and "seeds_passed" in lz:
        stats.append((f"{lz['seeds_passed']}/{lz['seeds']}", "LazyFS seeds passed"))
        stats.append((str(lz.get("total_lost_acks", lz.get("lost_acks", 0))), f"acknowledged writes lost of {lz.get('total_acked', '?')}"))
    return stats


def hero(path):
    stats = hero_stats()
    h = 560 if stats else 440
    s = Svg(1600, h, "")
    s.text(64, 112, "vesta", 56, TEXT, bold=True)
    s.text(64, 156, "crash-safe versioned state for AI agents", 20, MUTED)
    s.text(64, 196, "a confirmed write is never lost; an unconfirmed write is never silently doubled.", 14, ACC)
    nodes = [
        ("Asio I/O threads", "frame decode, strict JSON"),
        ("bounded queue", "per-tenant, BUSY on overflow"),
        ("writer thread", "CAS, op-ID retry window"),
        ("WAL group commit", "one fdatasync per batch"),
        ("publish", "linearization point"),
        ("ACK", "reply to client"),
    ]
    x0, y, w, gap, nh = 64, 250, 200, 56, 72
    for i, (a, b) in enumerate(nodes):
        x = x0 + i * (w + gap) - (i * 0)
        acc = i in (3, 4)
        s.rect(x, y, w - 0, nh, ACC if acc else STROKE2, BG, sw=1)
        s.text(x + 14, y + 30, a, 13, TEXT, bold=True)
        s.text(x + 14, y + 52, b, 11, ACC if acc else MUTED)
        if i < len(nodes) - 1:
            s.line(x + w, y + nh // 2, x + w + gap, y + nh // 2, acc=i in (2, 3, 4))
    s.text(x0 + 3 * (w + gap), y - 14, "durable before visible", 11, ACC)
    if stats:
        ys = 400
        s.line(64, ys - 28, 1536, ys - 28, False, arrow=False, stroke=STROKE)
        cw = (1536 - 64) / len(stats)
        for i, (big, small) in enumerate(stats):
            cx = 64 + i * cw
            s.text(cx, ys + 28, big, 36, TEXT, bold=True)
            s.text(cx, ys + 56, small, 12, MUTED)
        s.text(64, h - 28, "numbers read from benchmarks/results at generation time", 10, DIM)
    s.save(path)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "assets/readme"
    os.makedirs(out, exist_ok=True)
    hero(os.path.join(out, "hero.svg"))
    system(os.path.join(out, "system.svg"))
    wal_format(os.path.join(out, "wal-format.svg"))
    group_commit(os.path.join(out, "group-commit.svg"))
    recovery(os.path.join(out, "recovery.svg"))
    proof(os.path.join(out, "proof.svg"))


if __name__ == "__main__":
    main()
