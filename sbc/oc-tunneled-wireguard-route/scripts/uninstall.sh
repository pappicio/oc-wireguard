#!/bin/sh
# The route keeper is stopped by oc-plugin. Removes the route and the sudo rule.
set -u
PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$PLUGIN_DIR/scripts/common.sh"
sudo -n "$IP_BIN" route del "$VPN_NET" 2>/dev/null || true
if ( : < /dev/tty ) 2>/dev/null; then
    sudo rm -f "$SUDOERS" < /dev/tty
else
    sudo -n rm -f "$SUDOERS"
fi || echo "warning: remove by hand: $SUDOERS"
echo "Route $VPN_NET and sudo rule removed."
