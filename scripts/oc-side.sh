#!/bin/sh
# oc-side.sh: printer or SBC? For the plugins made in two versions, one for each machine: only one of the two is installed.
# The same file is in both versions. Run by install.sh and update.sh:
#
#   sh scripts/oc-side.sh only   OTHER_ID "NAME" PORT [--update]   exit 1: the other version is already there, stop here
#   sh scripts/oc-side.sh choose SBC_ID   "NAME" PORT [--small-ok|--any-size] on the printer. exit 0: here
#                                                                                 exit 1: it is on the SBC, or not wanted
# "choose": a printer with 512 MB of memory asks where, if there is an SBC. One with 256 MB does not install it: it goes on
# the SBC (--small-ok: without an SBC it can stay here). An update never stops and never asks.
# --any-size: light enough for 256 MB too, it always asks where; with 256 MB the SBC is the one proposed.
# OC_SBC_NOTE: what is different on the SBC, shown with the question.
# When the other machine is the one that asked for this installation (OC_NO_PEER=1) nothing is checked: no loops.
set -u
HERE="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
GIT="${OC_PEER_GIT:-https://github.com/pappicio}"
PATH="$PATH:/usr/local/bin:/opt/bin:/opt/sbin"; export PATH
WHAT="$1"; ID="$2"; NAME="$3"; PORT="$4"; OPTION="${5:-}"
[ "${OC_NO_PEER:-}" != 1 ] || exit 0

if [ -d /usr/data/opencreator ]; then PRINTER=1; OTHER="SBC"; ME="printer"; PLUGINS=/usr/data/opencreator/plugins
else PRINTER=0; OTHER="printer"; ME="SBC"; PLUGINS="$(dirname "$HERE")"; fi
if ( : < /dev/tty > /dev/tty ) 2>/dev/null; then TTY=1; else TTY=0; fi
# oc-plugin shows the output of the scripts only at the end: what must be seen now goes to the terminal
say() { if [ "$TTY" = 1 ]; then printf '%s\n' "$*" > /dev/tty; [ ! -t 1 ] || return 0; fi; printf '%s\n' "$*"; }
ask() { printf '%s [%s]: ' "$1" "$2" > /dev/tty; ANSWER=""; read -r ANSWER < /dev/tty || ANSWER=""; [ -n "$ANSWER" ] || ANSWER="$2"; }
known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }      # answers given to oc-peer.sh
PY=python3; [ ! -x /usr/data/python-hf/bin/python3 ] || PY=/usr/data/python-hf/bin/python3
other() { "$PY" -I "$HERE/scripts/oc_other.py" "$@" 2>/dev/null; }

if [ "$WHAT" = only ]; then
    IP="$(other has "$ID" "$PORT" $(known HOST))" || exit 0
    if [ "$OPTION" = --update ]; then
        echo "NOTE: $NAME is on the $OTHER ($IP) too. One is enough: remove one of the two."
        exit 0
    fi
    say "STOP: $NAME is already installed on the $OTHER ($IP), and one is enough. Nothing was installed here."
    say "To move it to the $ME, remove it there first (the settings are kept), then install it here again:"
    say "  oc-plugin remove $ID"
    exit 1
fi

[ "$WHAT" = choose ] && [ "$PRINTER" = 1 ] || exit 0
MEM="${OC_MEM_MB:-$(awk '/^MemTotal/{print int($2/1024)}' /proc/meminfo 2>/dev/null)}"
LOW=0; [ "${MEM:-999}" -ge 300 ] || LOW=1
SMALL="$LOW"; [ "$OPTION" != --any-size ] || SMALL=0             # the kernel keeps some for itself: 512 MB show as about 470
case "$(known PEER)" in
    no) IP="" ;;
    yes) IP="$(known HOST)" ;;        # just reached: its services may still be starting
    *) IP="$(other find $(known HOST))" || IP="" ;;
esac

if [ -z "$IP" ]; then
    [ "$SMALL" = 1 ] && [ "$OPTION" != --small-ok ] || exit 0
    say "STOP: this printer has 256 MB of memory, not enough for $NAME. Nothing was installed."
    say "It runs on the SBC of a tunneled printer (Raspberry, Orange Pi...): no SBC was found."
    exit 1
fi
if [ "$TTY" = 0 ]; then
    [ "$SMALL" = 1 ] || exit 0
    say "STOP: this printer has 256 MB of memory: $NAME goes on the SBC ($IP). Run this again from a terminal."
    exit 1
fi
say ""
if [ "$SMALL" = 1 ]; then
    say "This printer has 256 MB of memory: $NAME goes on the SBC ($IP), and nothing runs here.${OC_SBC_NOTE:+ $OC_SBC_NOTE.}"
    ask "Install it on the SBC now?" Y
    case "$ANSWER" in y|Y|yes|YES|Yes|s|S|si|SI|Si) ;; *) say "$NAME was not installed."; exit 1 ;; esac
else
    [ "$LOW" = 0 ] || say "WARNING: this printer has only 256 MB of memory. $NAME is light and works here too, but the SBC is a better place."
    say "An SBC was found ($IP). Where do you want $NAME?"
    say "  1) here, on the printer"
    say "  2) on the SBC: nothing runs on the printer${OC_SBC_NOTE:+. $OC_SBC_NOTE}"
    ask "Choice" "$((LOW + 1))"
    case "$ANSWER" in 2) ;; 1) exit 0 ;; *) say "ERROR: 1 or 2. $NAME was not installed."; exit 1 ;; esac
fi

# ---- on the SBC: without a password after "oc-plugin link", else over SSH -----------------------------------------------
RC=1; F="$PLUGINS/api-server/scripts/oc_setup.py"
if [ -f "$F" ] && "$PY" -I "$F" check "$IP" >/dev/null 2>&1; then
    say ">>> installing $NAME on the SBC: it can take some minutes"
    "$PY" -I "$F" install "$ID" > /dev/tty 2>&1; RC=$?
elif command -v ssh >/dev/null 2>&1; then
    U="$(known USER)"; P="$(known PORT)"
    [ -n "$U" ] || { ask "SSH user name on the SBC" pi; U="$ANSWER"; }
    [ -n "$P" ] || { ask "SSH port" 22; P="$ANSWER"; }
    case "$U" in ''|-*|*[!A-Za-z0-9._-]*) say "ERROR: user name not valid."; exit 1 ;; esac
    case "$P" in ''|*[!0-9]*) say "ERROR: SSH port not valid."; exit 1 ;; esac
    # the connection that oc-peer.sh has just used, if it is still open: no second password
    KEEP=""; CTL="/tmp/.oc-ssh-$(id -u)"
    if [ -d "$CTL" ] && [ ! -L "$CTL" ] && [ -O "$CTL" ] && ssh -V 2>&1 | grep -q OpenSSH; then KEEP="-o ControlPath=$CTL/%C"; fi
    say "Connecting to $U@$IP:$P. The password goes to ssh only and is not stored."
    # shellcheck disable=SC2086
    ssh $KEEP -tt -p "$P" -l "$U" "$IP" "sh -c 'export OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 PATH=/usr/local/bin:\$PATH; oc-plugin install $GIT/$ID.git'" \
        < /dev/tty > /dev/tty 2>&1; RC=$?
else
    say "ERROR: no link between the two machines (oc-plugin link) and no ssh client."
fi
if [ "$RC" = 0 ]; then
    say ""
    say "[OK] $NAME is on the SBC: http://opencreatorsbc.local:$PORT/"
    say "Nothing was installed on the printer: the \"not installed\" that oc-plugin writes now is right."
else
    say "ERROR: $NAME was not installed on the SBC (see above), and not here either."
fi
exit 1
