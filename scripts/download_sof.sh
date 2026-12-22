#!/usr/bin/env bash
# One-click resumable downloader and extractor for StackOverflow Posts XML dump (SOF.bin, ~100-130 GiB uncompressed).
# Usage:
#   bash scripts/download_sof.sh /data/bepro [--torrent] [--cleanup] [--max-gib 0]
#
# Examples:
#   bash scripts/download_sof.sh /data/bepro
#   bash scripts/download_sof.sh /data/bepro --torrent --cleanup
#   bash scripts/download_sof.sh /data/bepro --max-gib 100   # optional deterministic prefix cap on record boundary

set -euo pipefail

OUT_DIR="${1:-}"
if [[ -z "$OUT_DIR" || "$OUT_DIR" == "-h" || "$OUT_DIR" == "--help" ]]; then
  cat <<'EOF'
Usage:
  bash scripts/download_sof.sh <output_dir> [options]

Options:
  --torrent        Use Internet Archive BitTorrent via aria2c (often faster than HTTP)
  --cleanup        Remove downloaded .7z archive after verifying SOF.bin
  --max-gib <N>    Optional size cap in GiB (0 = full uncompressed Posts.xml, default: 0)
                   Truncates cleanly at an XML newline boundary if N > 0.
  --url <URL>      Override direct HTTP URL (default: archive.org stackoverflow.com-Posts.7z)

Output:
  <output_dir>/SOF.bin           Uncompressed StackOverflow Posts XML stream
  <output_dir>/SOF.manifest.txt  Provenance, exact byte count, and SHA-256 checksum
EOF
  exit 0
fi
shift

USE_TORRENT=0
CLEANUP=0
MAX_GIB=0
HTTP_URL="https://archive.org/download/stackexchange/stackoverflow.com-Posts.7z"
TORRENT_URL="https://archive.org/download/stackexchange/stackexchange_archive.torrent"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --torrent) USE_TORRENT=1; shift ;;
    --cleanup) CLEANUP=1; shift ;;
    --max-gib)
      MAX_GIB="${2:-0}"
      shift 2
      ;;
    --url)
      HTTP_URL="${2:-$HTTP_URL}"
      shift 2
      ;;
    *)
      echo "Error: Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

mkdir -p "$OUT_DIR"
WORK_DIR="$OUT_DIR/.sof_work"
mkdir -p "$WORK_DIR"

echo "=== [1/4] Checking tools and disk space ==="
SEVENZ=""
if command -v 7zz >/dev/null 2>&1; then
  SEVENZ="7zz"
elif command -v 7z >/dev/null 2>&1; then
  SEVENZ="7z"
elif command -v 7za >/dev/null 2>&1; then
  SEVENZ="7za"
else
  echo "Error: 7z / 7zz / 7za not found. Install on Ubuntu/Debian: sudo apt-get update && sudo apt-get install -y p7zip-full aria2" >&2
  exit 1
fi

AVAIL_KB=$(df -Pk "$OUT_DIR" | awk 'NR==2 {print $4}')
AVAIL_GIB=$((AVAIL_KB / 1024 / 1024))
echo "Target directory: $OUT_DIR (Available: ${AVAIL_GIB} GiB)"
if [[ "$AVAIL_GIB" -lt 160 && "$MAX_GIB" -eq 0 ]]; then
  echo "Warning: Less than 160 GiB free (${AVAIL_GIB} GiB). Full archive (~25 GiB) + extracted Posts.xml (~100-130 GiB) needs ~160 GiB." >&2
  echo "Tip: Free space or pass --max-gib 80 (uses streaming extraction without needing full 130 GiB)." >&2
fi

ARCHIVE_PATH="$WORK_DIR/stackoverflow.com-Posts.7z"

echo "=== [2/4] Downloading stackoverflow.com-Posts.7z (resumable) ==="
if [[ "$USE_TORRENT" -eq 1 ]]; then
  if ! command -v aria2c >/dev/null 2>&1; then
    echo "Error: --torrent requires aria2c (install: sudo apt-get install -y aria2)" >&2
    exit 1
  fi
  TORRENT_FILE="$WORK_DIR/stackexchange_archive.torrent"
  curl -fL -C - -o "$TORRENT_FILE" "$TORRENT_URL"
  # Find the file index of stackoverflow.com-Posts.7z inside the torrent
  FILE_IDX=$(aria2c -S "$TORRENT_FILE" | awk -F'|' '/stackoverflow\.com-Posts\.7z/ {gsub(/ /,"",$1); print $1; exit}')
  if [[ -z "$FILE_IDX" ]]; then
    echo "Error: Could not find stackoverflow.com-Posts.7z inside torrent." >&2
    exit 1
  fi
  echo "Found torrent index $FILE_IDX for stackoverflow.com-Posts.7z"
  aria2c --dir="$WORK_DIR" --select-file="$FILE_IDX" --seed-time=0 --continue=true \
         --file-allocation=none --max-connection-per-server=8 "$TORRENT_FILE"
  FOUND_7Z=$(find "$WORK_DIR" -name "stackoverflow.com-Posts.7z" | head -n 1)
  if [[ -n "$FOUND_7Z" && "$FOUND_7Z" != "$ARCHIVE_PATH" ]]; then
    mv "$FOUND_7Z" "$ARCHIVE_PATH"
  fi
else
  if command -v aria2c >/dev/null 2>&1; then
    aria2c -c -x 16 -s 16 -k 16M --file-allocation=none --retry-wait=5 --max-tries=0 \
           -d "$WORK_DIR" -o "stackoverflow.com-Posts.7z" "$HTTP_URL"
  elif command -v wget >/dev/null 2>&1; then
    wget -c --tries=0 --retry-connrefused --waitretry=5 -O "$ARCHIVE_PATH" "$HTTP_URL"
  elif command -v curl >/dev/null 2>&1; then
    curl -fL -C - --retry 999 --retry-delay 5 -o "$ARCHIVE_PATH" "$HTTP_URL"
  else
    echo "Error: Need aria2c, wget, or curl installed." >&2
    exit 1
  fi
fi

if [[ ! -s "$ARCHIVE_PATH" ]]; then
  echo "Error: Archive download missing or empty: $ARCHIVE_PATH" >&2
  exit 1
fi
ARCHIVE_BYTES=$(stat -c%s "$ARCHIVE_PATH" 2>/dev/null || stat -f%z "$ARCHIVE_PATH")
echo "Archive ready: $ARCHIVE_PATH (${ARCHIVE_BYTES} bytes)"

echo "=== [3/4] Extracting uncompressed Posts.xml -> $OUT_DIR/SOF.bin ==="
OUT_BIN="$OUT_DIR/SOF.bin"
TMP_BIN="$WORK_DIR/SOF.bin.tmp"
rm -f "$TMP_BIN"

if [[ "$MAX_GIB" -gt 0 ]]; then
  MAX_BYTES=$((MAX_GIB * 1024 * 1024 * 1024))
  echo "Streaming extraction capped at <= ${MAX_GIB} GiB (${MAX_BYTES} bytes) on XML line boundary..."
  "$SEVENZ" x -so "$ARCHIVE_PATH" Posts.xml | python3 - "$TMP_BIN" "$MAX_BYTES" <<'PY'
import sys

out_path = sys.argv[1]
limit = int(sys.argv[2])
written = 0
buf_size = 8 * 1024 * 1024

with open(out_path, "wb") as out:
    stdin = sys.stdin.buffer
    while written < limit:
        chunk = stdin.read(min(buf_size, limit - written))
        if not chunk:
            break
        if written + len(chunk) >= limit:
            nl = chunk.rfind(b"\n")
            if nl != -1:
                out.write(chunk[: nl + 1])
                written += nl + 1
            else:
                out.write(chunk)
                written += len(chunk)
            break
        out.write(chunk)
        written += len(chunk)

print(f"Extracted {written} bytes ({written / (1024**3):.2f} GiB) cleanly at line boundary.")
PY
else
  "$SEVENZ" x -y -o"$WORK_DIR" "$ARCHIVE_PATH" Posts.xml
  mv "$WORK_DIR/Posts.xml" "$TMP_BIN"
fi

mv "$TMP_BIN" "$OUT_BIN"
FINAL_BYTES=$(stat -c%s "$OUT_BIN" 2>/dev/null || stat -f%z "$OUT_BIN")
FINAL_GIB=$(awk -v b="$FINAL_BYTES" 'BEGIN {printf "%.4f", b / 1073741824.0}')

echo "=== [4/4] Writing manifest and checksum ==="
if command -v sha256sum >/dev/null 2>&1; then
  SHA256=$(sha256sum "$OUT_BIN" | awk '{print $1}')
else
  SHA256=$(shasum -a 256 "$OUT_BIN" | awk '{print $1}')
fi

MANIFEST="$OUT_DIR/SOF.manifest.txt"
cat > "$MANIFEST" <<EOF
dataset=SOF
source_url=${HTTP_URL}
mode=$( [[ "$USE_TORRENT" -eq 1 ]] && echo "torrent" || echo "http" )
max_gib_cap=${MAX_GIB}
archive_bytes=${ARCHIVE_BYTES}
output_file=${OUT_BIN}
output_bytes=${FINAL_BYTES}
output_gib=${FINAL_GIB}
sha256=${SHA256}
created_utc=$(date -u +"%Y-%m-%dT%H:%M:%SZ")
EOF

if [[ "$CLEANUP" -eq 1 ]]; then
  rm -rf "$WORK_DIR"
  echo "Cleaned up temporary archive directory $WORK_DIR."
else
  echo "Kept archive in $WORK_DIR (pass --cleanup to remove it)."
fi

echo "DONE! Ready for BePro-J:"
cat "$MANIFEST"
