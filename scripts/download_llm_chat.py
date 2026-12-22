#!/usr/bin/env python3
"""Download and build uncompressed LLM conversation / prompt-cache JSONL streams for BePro-J.

Default sources (both ungated public HuggingFace corpora):
  1. allenai/WildChat-1M          (~1M real human-ChatGPT multi-turn conversations)
  2. HuggingFaceH4/ultrachat_200k (~200k+ cleaned multi-turn conversations across splits)

Output modes:
  --mode raw   : One uncompressed JSONL record per conversation (low dedup, low similarity -> LLM_Chat_Raw.bin)
  --mode turns : Realistic concurrent multi-turn LLM API/prompt-cache request logs where each turn logs
                 the growing conversation prefix, interleaved across --active-sessions concurrent sessions
                 (-> LLM_Chat_Turns.bin)
  --mode both  : Build both LLM_Chat_Raw.bin and LLM_Chat_Turns.bin in a single pass over the downloaded Parquets.
"""

import argparse
import collections
import datetime
import hashlib
import json
import os
import pathlib
import random
import sys
from typing import Any, Dict, Iterable, List, Optional, Tuple


DEFAULT_DATASETS = [
    "allenai/WildChat-1M",
    "HuggingFaceH4/ultrachat_200k",
]


def normalize_messages(row: Dict[str, Any]) -> List[Dict[str, str]]:
    """Extract normalized [{role, content}, ...] turns from WildChat / UltraChat / ShareGPT rows."""
    raw = row.get("conversation") or row.get("messages") or row.get("conversations")
    if not isinstance(raw, (list, tuple)):
        return []
    out: List[Dict[str, str]] = []
    for item in raw:
        if not isinstance(item, dict):
            continue
        role = item.get("role") or item.get("from") or "unknown"
        content = item.get("content") or item.get("value") or ""
        if not isinstance(content, str):
            content = str(content)
        out.append({"role": str(role), "content": content})
    return out


def iter_conversations(parquet_files: List[pathlib.Path], dataset_id: str) -> Iterable[Dict[str, Any]]:
    import pyarrow.parquet as pq

    for pfile in sorted(parquet_files):
        pf = pq.ParquetFile(pfile)
        col_names = set(pf.schema_arrow.names)
        wanted = [
            c for c in ("conversation_hash", "prompt_id", "id", "model", "timestamp", "language",
                        "conversation", "messages", "conversations")
            if c in col_names
        ]
        for batch in pf.iter_batches(batch_size=2048, columns=wanted):
            rows = batch.to_pylist()
            for idx, row in enumerate(rows):
                msgs = normalize_messages(row)
                if not msgs:
                    continue
                cid = (
                    row.get("conversation_hash")
                    or row.get("prompt_id")
                    or row.get("id")
                    or f"{pfile.stem}:{idx}"
                )
                ts = row.get("timestamp")
                if isinstance(ts, (datetime.datetime, datetime.date)):
                    ts_str = ts.isoformat()
                elif ts is None:
                    ts_str = ""
                else:
                    ts_str = str(ts)
                yield {
                    "dataset": dataset_id,
                    "conversation_id": str(cid),
                    "model": str(row.get("model") or "unknown"),
                    "language": str(row.get("language") or ""),
                    "timestamp": ts_str,
                    "messages": msgs,
                }


class StreamWriter:
    def __init__(self, path: pathlib.Path, max_bytes: int):
        self.path = path
        self.tmp_path = path.with_suffix(path.suffix + ".tmp")
        self.max_bytes = max_bytes
        self.bytes_written = 0
        self.records_written = 0
        self.hasher = hashlib.sha256()
        self.fp = open(self.tmp_path, "wb", buffering=4 * 1024 * 1024)

    @property
    def full(self) -> bool:
        return self.max_bytes > 0 and self.bytes_written >= self.max_bytes

    def write_record(self, obj: Dict[str, Any]) -> bool:
        if self.full:
            return False
        line = (json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        if self.max_bytes > 0 and self.bytes_written + len(line) > self.max_bytes and self.records_written > 0:
            self.bytes_written = self.max_bytes  # stop cleanly on record boundary
            return False
        self.fp.write(line)
        self.hasher.update(line)
        self.bytes_written += len(line)
        self.records_written += 1
        return True

    def close_and_commit(self) -> Tuple[int, int, str]:
        self.fp.flush()
        actual_bytes = self.fp.tell()
        self.fp.close()
        self.tmp_path.replace(self.path)
        return actual_bytes, self.records_written, self.hasher.hexdigest()


def expand_turns_for_conv(conv: Dict[str, Any]) -> List[Dict[str, Any]]:
    """Expand a multi-turn conversation into sequential API request/response cache snapshots."""
    msgs = conv["messages"]
    snapshots: List[Dict[str, Any]] = []
    step = 2 if len(msgs) >= 2 else 1
    turn_idx = 0
    for end in range(step, len(msgs) + 1, step):
        turn_idx += 1
        snapshots.append({
            "dataset": conv["dataset"],
            "conversation_id": conv["conversation_id"],
            "model": conv["model"],
            "turn": turn_idx,
            "messages": msgs[:end],
        })
    if len(msgs) % step != 0:
        turn_idx += 1
        snapshots.append({
            "dataset": conv["dataset"],
            "conversation_id": conv["conversation_id"],
            "model": conv["model"],
            "turn": turn_idx,
            "messages": msgs,
        })
    return snapshots


def download_parquets(datasets: List[str], cache_dir: pathlib.Path, workers: int) -> List[Tuple[str, str, List[pathlib.Path]]]:
    from huggingface_hub import HfApi, snapshot_download

    api = HfApi()
    results: List[Tuple[str, str, List[pathlib.Path]]] = []
    for ds in datasets:
        print(f"[download] Resolving {ds} via HF_ENDPOINT={os.environ.get('HF_ENDPOINT', 'https://huggingface.co')} ...", flush=True)
        info = api.dataset_info(ds)
        rev = info.sha or "main"
        local_dir = cache_dir / ds.replace("/", "__")
        snapshot_download(
            repo_id=ds,
            repo_type="dataset",
            local_dir=str(local_dir),
            allow_patterns=["*.parquet", "**/*.parquet"],
            max_workers=workers,
        )
        pfiles = sorted(local_dir.rglob("*.parquet"))
        if not pfiles:
            raise RuntimeError(f"No parquet files downloaded for {ds} in {local_dir}")
        print(f"[download] {ds} (rev={rev[:12]}): {len(pfiles)} parquet files ready.", flush=True)
        results.append((ds, rev, pfiles))
    return results


def main() -> int:
    parser = argparse.ArgumentParser(description="Download and build LLM-Chat JSONL streams for BePro-J.")
    parser.add_argument("output_dir", type=pathlib.Path, help="Output directory for .bin and manifest files")
    parser.add_argument("--datasets", nargs="+", default=DEFAULT_DATASETS, help="HuggingFace dataset IDs")
    parser.add_argument("--mode", choices=["raw", "turns", "both"], default="both",
                        help="raw=single-record per chat (low-sim), turns=interleaved per-turn prefix logs, both=both")
    parser.add_argument("--max-gib", type=float, default=0.0,
                        help="Optional per-output cap in GiB (0 = full corpus, default: 0)")
    parser.add_argument("--active-sessions", type=int, default=64,
                        help="Concurrent active sessions for interleaving turns mode (default: 64)")
    parser.add_argument("--seed", type=int, default=20250210, help="Deterministic PRNG seed for session interleaving")
    parser.add_argument("--workers", type=int, default=8, help="Parallel download workers (default: 8)")
    parser.add_argument("--cache-dir", type=pathlib.Path, default=None, help="Parquet cache directory")
    parser.add_argument("--cleanup-cache", action="store_true", help="Delete parquet cache after building streams")
    args = parser.parse_args()

    args.output_dir.mkdir(parents=True, exist_ok=True)
    cache_dir = args.cache_dir or (args.output_dir / ".llm_chat_cache")
    cache_dir.mkdir(parents=True, exist_ok=True)

    downloaded = download_parquets(args.datasets, cache_dir, args.workers)

    max_bytes = int(args.max_gib * (1024 ** 3)) if args.max_gib > 0 else 0
    raw_writer: Optional[StreamWriter] = (
        StreamWriter(args.output_dir / "LLM_Chat_Raw.bin", max_bytes)
        if args.mode in ("raw", "both") else None
    )
    turns_writer: Optional[StreamWriter] = (
        StreamWriter(args.output_dir / "LLM_Chat_Turns.bin", max_bytes)
        if args.mode in ("turns", "both") else None
    )

    rng = random.Random(args.seed)
    active_queues: List[collections.deque] = []
    convs_seen = 0

    def emit_one_active_turn() -> None:
        if not turns_writer or turns_writer.full or not active_queues:
            return
        slot = rng.randrange(len(active_queues))
        q = active_queues[slot]
        snap = q.popleft()
        turns_writer.write_record(snap)
        if not q:
            active_queues[slot] = active_queues[-1]
            active_queues.pop()

    for ds, _rev, pfiles in downloaded:
        print(f"[process] Streaming {ds} ({len(pfiles)} parquet files)...", flush=True)
        for conv in iter_conversations(pfiles, ds):
            convs_seen += 1
            if raw_writer and not raw_writer.full:
                raw_writer.write_record(conv)
            if turns_writer and not turns_writer.full:
                snaps = expand_turns_for_conv(conv)
                if snaps:
                    active_queues.append(collections.deque(snaps))
                    while len(active_queues) >= max(1, args.active_sessions) and not turns_writer.full:
                        emit_one_active_turn()

            if convs_seen % 100000 == 0:
                raw_gb = (raw_writer.bytes_written / (1024 ** 3)) if raw_writer else 0.0
                trn_gb = (turns_writer.bytes_written / (1024 ** 3)) if turns_writer else 0.0
                print(f"  processed {convs_seen:,} convs | raw={raw_gb:.2f} GiB | turns={trn_gb:.2f} GiB", flush=True)

            raw_done = (raw_writer is None) or raw_writer.full
            turns_done = (turns_writer is None) or turns_writer.full
            if raw_done and turns_done:
                break

    # Drain remaining queued turns
    while turns_writer and not turns_writer.full and active_queues:
        emit_one_active_turn()

    manifest_lines = [
        f"created_utc={datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')}",
        f"hf_endpoint={os.environ.get('HF_ENDPOINT', 'https://huggingface.co')}",
        f"mode={args.mode}",
        f"max_gib_cap={args.max_gib}",
        f"active_sessions={args.active_sessions}",
        f"seed={args.seed}",
        f"conversations_processed={convs_seen}",
    ]
    for ds, rev, pfiles in downloaded:
        manifest_lines.append(f"source={ds} rev={rev} parquet_files={len(pfiles)}")

    if raw_writer:
        b, n, sha = raw_writer.close_and_commit()
        manifest_lines.extend([
            f"raw_file={raw_writer.path}",
            f"raw_bytes={b}",
            f"raw_gib={b / (1024 ** 3):.4f}",
            f"raw_records={n}",
            f"raw_sha256={sha}",
        ])
    if turns_writer:
        b, n, sha = turns_writer.close_and_commit()
        manifest_lines.extend([
            f"turns_file={turns_writer.path}",
            f"turns_bytes={b}",
            f"turns_gib={b / (1024 ** 3):.4f}",
            f"turns_records={n}",
            f"turns_sha256={sha}",
        ])

    manifest_path = args.output_dir / "LLM_Chat.manifest.txt"
    manifest_path.write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")

    if args.cleanup_cache:
        import shutil
        shutil.rmtree(cache_dir, ignore_errors=True)
        print(f"[cleanup] Removed parquet cache {cache_dir}", flush=True)

    print("\n=== DONE! Manifest ===")
    print(manifest_path.read_text(encoding="utf-8"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
