#!/bin/sh
# Run on the SBC by scripts/oc_setup.py of the Mode Monitor, from a copy of this repository, when the Creator asks for it.
[ ! -d /usr/data/opencreator ] || { echo "ERROR: this is the Creator"; exit 1; }
exec sh "$(dirname "$0")/../sbc/oc-tunneled-wireguard-route/scripts/bootstrap.sh" "${OC_WG_CREATOR_IP:-}"
