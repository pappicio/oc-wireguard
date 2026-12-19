#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
oc_setup
oc_sbc
exit 0
