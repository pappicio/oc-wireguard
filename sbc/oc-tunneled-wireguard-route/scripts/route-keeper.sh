#!/bin/sh
# oc-plugin startup item: keeps "VPN_NET via <Creator>" alive (checks every 30 s).
PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$PLUGIN_DIR/scripts/common.sh"

LAST=""
while :; do
    IP="$(creator_ip || true)"
    if [ -n "$IP" ]; then
        CUR="$("$IP_BIN" -4 route show "$VPN_NET" 2>/dev/null | sed -n 's/.* via \([0-9.]*\).*/\1/p' | head -n 1)"
        if [ "$CUR" != "$IP" ]; then
            if sudo -n "$IP_BIN" route replace "$VPN_NET" via "$IP"; then
                echo "[oc-tunneled-wireguard-route] route $VPN_NET via $IP"
            else
                echo "[oc-tunneled-wireguard-route] sudo refused: reinstall the plugin"
            fi
        elif [ "$LAST" != "$IP" ]; then
            echo "[oc-tunneled-wireguard-route] route $VPN_NET via $IP already present"
        fi
        LAST="$IP"
    elif [ -n "$LAST" ] || [ -z "${WARNED:-}" ]; then
        echo "[oc-tunneled-wireguard-route] static SoC IP missing: reinstall from oc-wireguard on the Creator 5"
        WARNED=1; LAST=""
    fi
    sleep 30
done
