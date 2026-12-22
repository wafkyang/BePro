#!/usr/bin/env bash
# One-click server wrapper to download and process public ungated LLM-Chat datasets
# (allenai/WildChat-1M + HuggingFaceH4/ultrachat_200k) into uncompressed JSONL streams.
#
# Usage:
#   bash scripts/download_llm_chat.sh /data/bepro [--mode both|raw|turns] [--max-gib 0] [--cleanup-cache]
#
# Environment variables:
#   HF_ENDPOINT  HuggingFace mirror (default: https://hf-mirror.com; set https://huggingface.co if direct)

set -euo pipefail

if [[ $# -lt 1 || "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  cat <<'EOF'
Usage:
  bash scripts/download_llm_chat.sh <output_dir> [options forwarded to download_llm_chat.py]

Common options:
  --mode both|raw|turns   Output LLM_Chat_Raw.bin (low-sim), LLM_Chat_Turns.bin (interleaved multi-turn), or both (default: both)
  --max-gib <N>           Cap each output stream at N GiB (0 = full corpus, default: 0)
  --active-sessions <K>   Concurrent sessions for interleaving turns mode (default: 64)
  --cleanup-cache         Delete downloaded parquet cache after creating .bin streams

Examples:
  bash scripts/download_llm_chat.sh /data/bepro
  HF_ENDPOINT=https://huggingface.co bash scripts/download_llm_chat.sh /data/bepro --mode both --cleanup-cache
EOF
  exit 0
fi

OUT_DIR="$1"
shift

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export HF_ENDPOINT="${HF_ENDPOINT:-https://hf-mirror.com}"
export HF_HUB_ENABLE_HF_TRANSFER=0

VENV_DIR="$OUT_DIR/.llm_chat_venv"
PYTHON_BIN=""

if python3 -c "import huggingface_hub, pyarrow" >/dev/null 2>&1; then
  PYTHON_BIN="python3"
else
  echo "Installing lightweight Python dependencies (huggingface_hub, pyarrow) into $VENV_DIR ..."
  mkdir -p "$OUT_DIR"
  python3 -m venv "$VENV_DIR"
  "$VENV_DIR/bin/pip" install --upgrade pip >/dev/null
  "$VENV_DIR/bin/pip" install -q huggingface_hub pyarrow
  PYTHON_BIN="$VENV_DIR/bin/python"
fi

echo "Using Python: $PYTHON_BIN | HF_ENDPOINT=$HF_ENDPOINT"
exec "$PYTHON_BIN" "$SCRIPT_DIR/download_llm_chat.py" "$OUT_DIR" "$@"
