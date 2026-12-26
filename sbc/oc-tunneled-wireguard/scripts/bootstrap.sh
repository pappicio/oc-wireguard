#!/bin/sh
# Run on the SBC (as the normal user) by the Creator's oc-wireguard installer:
#   sh ~/oc-tunneled-wireguard/scripts/bootstrap.sh <CREATOR_IP>
# 1. OC plugin manager for SBC (oc-plugin) if missing
# 2. oc-tunneled-mdns if missing
# 3. oc-tunneled-wireguard from this local folder (reinstalled if already there)
set -eu

PM_URL="${OC_PM_URL:-https://github.com/pappicio/oc-plugin-manager-for-SBC-.git}"
PM_DIR="$HOME/oc-plugin-manager-for-SBC"
MDNS_URL="${OC_MDNS_SBC_URL:-https://github.com/pappicio/oc-tunneled-mdns.git}"
SRC="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
have() { [ -d "$HOME/printer_data/plugins/$1" ] || [ -d "$HOME/opencreator-plugins/$1" ] || [ -d "${OC_PLUGINS_DIR:-/nonexistent}/$1" ]; }

OC_WG_CREATOR_IP="${1:-}"
OC_NO_PEER=1
OC_MDNS_NO_PEER=1        # the mDNS plugin must not offer to install on the Creator: we come from there
OC_MDNS_CREATOR_IP="$OC_WG_CREATOR_IP"
export OC_NO_PEER OC_WG_CREATOR_IP OC_MDNS_NO_PEER OC_MDNS_CREATOR_IP
PATH="/usr/local/bin:$PATH"; export PATH

[ "$(id -u)" != 0 ] || { echo "ERROR: log in as the normal user (e.g. pi), not root"; exit 1; }

if ! command -v oc-plugin >/dev/null 2>&1; then
    echo ">>> oc-plugin not found: installing OC plugin manager for SBC"
    command -v git >/dev/null 2>&1 || { echo ">>> installing git"; sudo apt-get update; sudo apt-get install -y git; }
    if [ -d "$PM_DIR/.git" ]; then git -C "$PM_DIR" pull --ff-only; else rm -rf "$PM_DIR"; git clone "$PM_URL" "$PM_DIR"; fi
    sh "$PM_DIR/install.sh"
    command -v oc-plugin >/dev/null 2>&1 || { echo "ERROR: oc-plugin install failed"; exit 1; }
else
    echo ">>> oc-plugin OK"
fi

if have oc-tunneled-mdns; then
    echo ">>> oc-tunneled-mdns OK"
else
    echo ">>> installing oc-tunneled-mdns"
    oc-plugin install "$MDNS_URL" || echo "WARNING: oc-tunneled-mdns not installed (the route still works with the saved Creator IP)"
fi

if have oc-tunneled-wireguard; then
    echo ">>> oc-tunneled-wireguard already installed: reinstalling from $SRC"
    oc-plugin remove oc-tunneled-wireguard || true
fi
echo ">>> installing oc-tunneled-wireguard"
oc-plugin install "$SRC"
echo ">>> SBC done"
