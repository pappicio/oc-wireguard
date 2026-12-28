#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"

SCREEN_CMD=/usr/data/opencreator/bridge/cmd/oc-happyscreen      # its page on the touchscreen
[ ! -x "$SCREEN_CMD" ] || "$SCREEN_CMD" --own remove oc-wireguard || true
pkill -f "scripts/oc-wireguard" 2>/dev/null || true
ip link del wg0 2>/dev/null || true
# user-role firewall chains
for IPT in /opt/sbin/iptables /usr/sbin/iptables /sbin/iptables; do
    [ -x "$IPT" ] || continue
    "$IPT" -D INPUT -i wg0 -j OCWG_IN 2>/dev/null || true
    "$IPT" -D FORWARD -i wg0 -j OCWG_FWD 2>/dev/null || true
    for c in OCWG_IN OCWG_FWD; do "$IPT" -F "$c" 2>/dev/null; "$IPT" -X "$c" 2>/dev/null; done
    break
done

if [ -x "$PYTHON" ] && [ -f "$PLUGIN_DIR/scripts/oc_navi.py" ]; then
    OC_NAVI_HOST="$(soc_ip)" "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" remove "OC WireGuard" 8792 "/" "$ICON" 93 ||
        echo "[OC WireGuard] WARNING: Mainsail menu not changed."
fi
echo "[OC WireGuard] VPN stopped. Kernel modules stay loaded until the next reboot."
echo "[OC WireGuard] On the SBC remove the route part with: oc-plugin remove oc-tunneled-wireguard-route"
echo "[OC WireGuard] Keys and users kept in $DATA_DIR (delete it to reset)."
