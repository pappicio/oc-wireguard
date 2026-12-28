#!/bin/sh
# oc-tunneled-wireguard-route (SBC): sudo rule for the route + first apply. Run by oc-plugin as the normal user.
set -eu
PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$PLUGIN_DIR/scripts/common.sh"

[ ! -d /usr/data/opencreator ] || { echo "ERROR: this is the SBC part; on the Creator 5 install oc-wireguard"; exit 1; }
[ "$(id -u)" != 0 ] || { echo "ERROR: don't run as root (oc-plugin runs it as your user, sudo is asked)"; exit 1; }

# Static SoC IP passed by the Creator installer: mandatory
if [ -n "${OC_WG_CREATOR_IP:-}" ] && is_ipv4 "$OC_WG_CREATOR_IP"; then
    echo "$OC_WG_CREATOR_IP" > "$PLUGIN_DIR/creator_ip"
elif ! creator_ip >/dev/null; then
    echo "ERROR: static SoC IP missing: install this plugin from oc-wireguard on the Creator 5"
    exit 1
fi

USER_NAME="$(id -un)"
TMP="$(mktemp)"
cat > "$TMP" <<EOF
# oc-tunneled-wireguard-route route keeper (oc-plugin startup item, runs as $USER_NAME)
$USER_NAME ALL=(root) NOPASSWD: $IP_BIN route replace $VPN_NET via *, $IP_BIN route del $VPN_NET
EOF
CMDS="$IP_BIN route del $OLD_NET via $(creator_ip) 2>/dev/null; visudo -cf '$TMP' >/dev/null && install -m 0440 -o root -g root '$TMP' '$SUDOERS'"
if ( : < /dev/tty ) 2>/dev/null; then
    echo ">>> oc-tunneled-wireguard-route: sudo rule for the VPN route (sudo password if asked)" > /dev/tty
    sudo sh -c "$CMDS" < /dev/tty
else
    sudo -n sh -c "$CMDS" || { rm -f "$TMP"; echo "ERROR: sudo needs a password: run 'oc-plugin install' from an SSH terminal"; exit 1; }
fi
rm -f "$TMP"
echo "sudo rule: $SUDOERS"

IP="$(creator_ip || true)"
if [ -n "$IP" ]; then
    sudo -n "$IP_BIN" route replace "$VPN_NET" via "$IP" && echo "[OK] route $VPN_NET via $IP"
else
    echo "ERROR: static SoC IP missing"; exit 1
fi
