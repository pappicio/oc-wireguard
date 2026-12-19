#!/bin/sh
# OpenCreator WireGuard - loader for the native daemon (scripts/oc-wireguard).
set -eu

PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BIN="$PLUGIN_DIR/scripts/oc-wireguard"
DATA_DIR="/usr/data/opencreator/oc_wireguard_data"

if [ ! -f "$BIN" ]; then
    echo "[OC WireGuard] Native binary missing: $BIN (build it with 'make')." >&2
    exit 1
fi
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || true
mkdir -p "$DATA_DIR"

exec "$BIN" --data-dir "$DATA_DIR" --web-dir "$PLUGIN_DIR/web" --modules-dir "$PLUGIN_DIR/modules" --port 8792
