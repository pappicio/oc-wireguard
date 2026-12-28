#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
# one is enough: stop if the SBC has its own
[ ! -d /usr/data/opencreator ] || sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-wireguard "OC WireGuard" 8792
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
[ ! -d /usr/data/opencreator ] || sh "$PLUGIN_DIR/scripts/oc-peer.sh" soc || true    # what is missing on both sides
# here or on the SBC?
if [ -d /usr/data/opencreator ] && ! OC_SBC_NOTE="There the VPN works with the printer off too" \
        sh "$PLUGIN_DIR/scripts/oc-side.sh" choose oc-tunneled-wireguard "OC WireGuard" 8792 --any-size; then
    rm -f "$OC_PEER_OUT"
    if [ -s "$DATA_DIR/peers" ]; then
        N="The users of this printer can go there too, with the same QR codes. On the SBC: sh ~/printer_data/plugins/oc-tunneled-wireguard/scripts/copy-users.sh"
        ( echo "$N" > /dev/tty ) 2>/dev/null || echo "$N"
    fi
    exit 1
fi
oc_setup
oc_sbc
rm -f "$OC_PEER_OUT"
exit 0
