#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
[ ! -d /usr/data/opencreator ] || sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-wireguard "OC WireGuard" 8792 --update
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
[ ! -d /usr/data/opencreator ] || sh "$PLUGIN_DIR/scripts/oc-peer.sh" soc --update || true    # what is missing on both sides
oc_setup
oc_sbc --update
rm -f "$OC_PEER_OUT"
exit 0
