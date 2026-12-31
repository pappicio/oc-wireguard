#!/bin/sh
# oc-peer.sh: keeps the two sides of OpenCreator complete. The same file is in every plugin; run by install / update:
#   sh scripts/oc-peer.sh soc|sbc|any [--update]        (where the plugin runs: elsewhere it does nothing)
#
#   Creator 5 (SoC)   api-server
#   SBC               oc-plugin manager for SBC, oc-tunneled-mode-monitor
#
# The SBC can be any computer with Linux and systemd: a Raspberry, an Orange Pi, a mini PC, an old notebook. With Klipper and
# Moonraker, and the USB cable, it is there for tunneled mode; without them it runs the plugins for a printer in SoC mode.
# The first time its address, user and password are asked, once. Then the two are linked, and nothing is asked any more.
#
# The two find each other with OpenCreator's own link (oc-plugin link). The mDNS plugins are not needed any more: they are
# removed from both machines, but only when every plugin on both knows how to do without (oc_ready, no_mdns below).
#
# What is missing here is installed with oc-plugin, what is missing on the other machine over SSH. What is there is
# updated, only when its repository has a newer version; never during a print. On the Creator it asks if there is an SBC; on the SBC the Creator is always there.
#
# No loops: everything installed from here runs with OC_NO_PEER=1, and with it this script does nothing. So a plugin
# installed by another one never installs anything else, here or on the other machine.
#
# It always exits 0: a missing SBC, a wrong password or no network never stop the plugin's own installation.
# --update asks nothing when the other side is complete, or when "no SBC" was answered at the last install.
# OC_PEER_OUT=file: the answers are written there (PEER=yes|no|skip HOST= USER= PORT= SSH=1), to not ask them twice.
# KLIPPER=no there: an SBC without Klipper, so there is no config to write on it.
set -u

HERE="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
# a different file mode here is not a local change: it must never stop the next "git pull" of oc-plugin update
[ ! -d "$HERE/.git" ] || git -C "$HERE" config core.fileMode false 2>/dev/null || true

[ "${OC_NO_PEER:-}" != 1 ] && [ "${OC_MDNS_NO_PEER:-}" != 1 ] && [ "${OC_WG_NO_PEER:-}" != 1 ] || exit 0

UPDATE=0; [ "${2:-}" != --update ] || UPDATE=1
GIT="${OC_PEER_GIT:-https://github.com/pappicio}"
SOC_ROOT=/usr/data/opencreator
PATH="$PATH:/usr/local/bin:/opt/bin:/opt/sbin"; export PATH
# some routers lose an answer when the IPv4 and the IPv6 of a site are asked together: "Could not resolve host"
RES_OPTIONS="${RES_OPTIONS:-single-request-reopen timeout:2 attempts:5}"; export RES_OPTIONS

if [ -d "$SOC_ROOT" ]; then
    SIDE=soc
    PLUGINS="$SOC_ROOT/plugins"; STATE="$SOC_ROOT/.oc-peer"
    PEER_NAME=SBC; PEER_MDNS=opencreatorsbc.local; PEER_USER=pi
    PEER_API=/api/sbc-plugins
    PEER_IDS="oc-plugin-manager-for-SBC oc-tunneled-mode-monitor"
else
    SIDE=sbc
    PLUGINS="${OC_PLUGINS_DIR:-$HOME/printer_data/plugins}"; STATE="$HOME/printer_data/.oc-peer"
    # OpenCreator's own oc-plugin for the SBC uses ~/opencreator-plugins
    PLUGINS_TOO="$(dirname "$HERE") $HOME/opencreator-plugins $HOME/printer_data/plugins"
    PEER_NAME="Creator 5 (SoC)"; PEER_MDNS=opencreatorsoc.local; PEER_USER=opencreator
    PEER_API=/api/plugins
    PEER_IDS="api-server"
fi
case "${1:-any}" in any|"$SIDE") ;; *) exit 0 ;; esac
if ( : < /dev/tty > /dev/tty ) 2>/dev/null; then TTY=1; else TTY=0; fi

# oc-plugin shows the output of the scripts only at the end: what must be seen now goes to the terminal
say() { if [ "$TTY" = 1 ]; then printf '%s\n' "$*" > /dev/tty; [ ! -t 1 ] || return 0; fi; printf '%s\n' "$*"; }
ask() {
    if [ -n "$2" ]; then printf '%s [%s]: ' "$1" "$2" > /dev/tty; else printf '%s: ' "$1" > /dev/tty; fi
    ANSWER=""; read -r ANSWER < /dev/tty || ANSWER=""
    [ -n "$ANSWER" ] || ANSWER="$2"
}
# sbc_klipper yes: "no" if the Mode Monitor of the SBC says that Klipper is not on that machine
sbc_klipper() {
    [ "$1" = yes ] && [ "$SIDE" = soc ] && [ -n "${PY:-}" ] || return 0
    "$PY" -I - "$P_HOST" 2>/dev/null <<'EOF' || true
import json, sys, time, urllib.request
for wait in (2, 3, 4, 0):           # just installed: it may be starting
    try:
        with urllib.request.urlopen("http://%s:8765/api/data/sbc_klipper" % sys.argv[1], timeout=5) as r:
            print({"0": "no", "1": "yes"}.get(json.load(r)["value"].strip(), ""))
        break
    except Exception:
        time.sleep(wait)
EOF
}
remember() { printf '%s\n' "$1" > "$STATE" 2>/dev/null || true; }
finish() {
    [ -z "${OC_PEER_OUT:-}" ] || printf 'PEER=%s\nHOST=%s\nUSER=%s\nPORT=%s\nSSH=%s\nKLIPPER=%s\n' \
        "$1" "${P_HOST:-}" "${P_USER:-}" "${P_PORT:-}" "${P_SSH:-}" "$(sbc_klipper "$1")" > "$OC_PEER_OUT" 2>/dev/null || true
    exit 0
}

PY=""
for p in /usr/data/python-hf/bin/python3 python3; do
    if command -v "$p" >/dev/null 2>&1; then PY="$p"; break; fi
done

# newest: "ID=VERSION ..." of the repositories, asked once in 10 minutes (an update of all the plugins runs this many times).
# No network: empty, and nothing counts as old.
newest() {
    [ -n "$PY" ] || return 0
    "$PY" -I - "$STATE.versions" "$GIT" 2>/dev/null <<'EOF' || true
import json, os, re, sys, time, urllib.request
path, git = sys.argv[1:3]
ok = re.compile(r"^[0-9]+(\.[0-9]+)*$")
try:
    if 0 <= time.time() - os.path.getmtime(path) < 600:
        with open(path) as f:
            print(f.read().strip())
        sys.exit(0)
except OSError:
    pass
raw = git.replace("https://github.com/", "https://raw.githubusercontent.com/")
found = []
for name in ("api-server", "oc-tunneled-mode-monitor"):
    try:
        with urllib.request.urlopen("%s/%s/main/opencreator-plugin.json" % (raw, name), timeout=8) as r:
            version = str(json.loads(r.read().decode("utf-8-sig"))["version"])
        if ok.match(version):
            found.append("%s=%s" % (name, version))
    except Exception:
        if not found:
            break           # no network: not one timeout for each
print(" ".join(found))
if found:
    with open(path, "w") as f:
        f.write(" ".join(found) + "\n")
EOF
}
# older ID VERSION: true when the repository has a newer one
older() {
    [ -n "$PY" ] && [ -n "$2" ] || return 1
    # shellcheck disable=SC2086
    "$PY" -I - "$1" "$2" $NEWEST 2>/dev/null <<'EOF'
import sys
new = dict(x.split("=", 1) for x in sys.argv[3:]).get(sys.argv[1])
num = lambda v: [int(n) for n in v.split(".")]
sys.exit(not (new and num(new) > num(sys.argv[2])))
EOF
}
# probe HOST: complete | todo ID... | down      (missing or old; the dashboard on port 8765 lists the installed plugins)
probe() {
    [ -n "$PY" ] || { echo down; return 0; }
    # shellcheck disable=SC2086
    "$PY" -I - "$1" "$PEER_API" "$NEWEST" $PEER_IDS 2>/dev/null <<'EOF' || echo down
import json, sys, urllib.request
host, api, new, ids = sys.argv[1], sys.argv[2], dict(x.split("=", 1) for x in sys.argv[3].split()), sys.argv[4:]
def ask(path):
    with urllib.request.urlopen("http://%s:8765%s" % (host, path), timeout=8) as r:
        return {p.get("id"): p.get("version") for p in json.load(r)["plugins"] if p.get("installed", True)}
have = ask(api)
if api == "/api/plugins" and any(i in have and not have[i] for i in ids):
    try:
        have.update({i: v for i, v in ask("/api/plugins/report").items() if i in have and v})
    except Exception:
        pass
def old(i):
    try:
        return [int(n) for n in new[i].split(".")] > [int(n) for n in have[i].split(".")]
    except (KeyError, AttributeError, ValueError):
        return False            # not known: not old
todo = [i for i in ids if i not in have or old(i)]
print(" ".join(["todo"] + todo) if todo else "complete")
EOF
}
# the same, after an installation there: its server may be starting again
probe_again() {
    n=0
    while :; do
        got="$(probe "$1")"; n=$((n + 1))
        [ "$got" = down ] && [ "$n" -lt 6 ] || break
        sleep 3
    done
    printf '%s\n' "$got"
}
# busy HOST: true while that machine's Moonraker says a print is running
busy() {
    [ -n "$PY" ] || return 1
    "$PY" -I - "$1" 2>/dev/null <<'EOF'
import json, sys, urllib.request
with urllib.request.urlopen("http://%s:7125/printer/objects/query?print_stats=state" % sys.argv[1], timeout=4) as r:
    sys.exit(json.load(r)["result"]["status"]["print_stats"]["state"] not in ("printing", "paused"))
EOF
}
limit() { if command -v timeout >/dev/null 2>&1; then timeout "$@"; else shift; "$@"; fi; }
first_ip() { grep -Eo '[0-9]{1,3}(\.[0-9]{1,3}){3}' | grep -v '^127\.' | head -n 1; }
# link_ip: the address of the other machine in OpenCreator's link, which keeps it up to date
link_ip() {
    for d in "$PLUGINS" ${PLUGINS_TOO:-}; do
        [ -f "$d/.link.json" ] || continue
        sed -n 's/.*"address"[[:space:]]*:[[:space:]]*"\([0-9.]*\)".*/\1/p' "$d/.link.json" 2>/dev/null | first_ip
        return 0
    done
}
# IP of the other machine: the link first, then mDNS if it is there, then what the other plugins already know
find_peer() {
    ip="$(link_ip)"
    [ -z "$ip" ] || { printf '%s\n' "$ip"; return 0; }
    if command -v avahi-resolve-host-name >/dev/null 2>&1; then
        ip="$(limit 6 avahi-resolve-host-name -4 "$PEER_MDNS" 2>/dev/null | first_ip)"
    fi
    if [ -z "$ip" ] && command -v resolvectl >/dev/null 2>&1; then
        ip="$(limit 6 resolvectl query -4 --legend=no "$PEER_MDNS" 2>/dev/null | first_ip)"
    fi
    if [ -z "$ip" ] && command -v getent >/dev/null 2>&1; then
        ip="$(limit 6 getent ahostsv4 "$PEER_MDNS" 2>/dev/null | first_ip)"
    fi
    if [ -z "$ip" ]; then
        for f in "$SOC_ROOT/api-server.json" "$HOME/printer_data/config/config.json"; do
            [ -f "$f" ] || continue
            ip="$(sed -n 's/.*"\(remote_host\|creator_ip\)"[^"]*"\([^"]*\)".*/\2/p' "$f" 2>/dev/null | first_ip)"
            [ -z "$ip" ] || break
        done
    fi
    printf '%s\n' "$ip"
}

# have ID: its folder, false when it is not installed
have() {
    for d in "$PLUGINS" ${PLUGINS_TOO:-}; do [ ! -f "$d/$1/opencreator-plugin.json" ] || { printf '%s\n' "$d/$1"; return 0; }; done
    return 1
}
# need ID: installs a plugin on this machine if it is missing, updates it if it is old
need() {
    [ "$(basename "$HERE")" != "$1" ] || return 0
    if there="$(have "$1")"; then
        now="$(sed -n 's/^[[:space:]]*"version"[[:space:]]*:[[:space:]]*"\([0-9.]*\)".*/\1/p' "$there/opencreator-plugin.json" | head -n 1)"
        older "$1" "$now" || return 0
        do_it="update $1"; say ">>> $1 $now is old: updating it"
    else
        do_it="install $GIT/$1.git"; say ">>> $1 is missing here: installing it"
    fi
    ocp="$(command -v oc-plugin 2>/dev/null)" || ocp="$SOC_ROOT/plugin-manager/oc-plugin"
    [ -f "$ocp" ] || { say "WARNING: oc-plugin not found, not done: oc-plugin $do_it"; return 0; }
    # shellcheck disable=SC2086
    if [ "$TTY" = 1 ]; then
        OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 sh "$ocp" $do_it < /dev/tty > /dev/tty 2>&1
    else
        OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 sh "$ocp" $do_it < /dev/null 2>&1
    fi || say "WARNING: that did not work. By hand: oc-plugin $do_it"
}

# The SSH connection stays open for a few minutes (oc-link.sh comes after, and closes it), so that the password is asked once. OpenSSH only; the socket is in a folder that only this user can open.
SSH_KEEP=""
if ssh -V 2>&1 | grep -q OpenSSH; then
    CTL="/tmp/.oc-ssh-$(id -u)"
    mkdir -m 700 "$CTL" 2>/dev/null || true
    if [ -d "$CTL" ] && [ ! -L "$CTL" ] && [ -O "$CTL" ]; then
        SSH_KEEP="-o ControlMaster=auto -o ControlPersist=180 -o ControlPath=$CTL/%C"
    fi
fi

# After "oc-plugin link" (OpenCreator's link between the two) no SSH and no password: API Server and Mode Monitor install
# what is missing on the other machine (their scripts/oc_setup.py), or the link itself does: only plugins of the catalog.
by_link() {
    for d in "$PLUGINS" ${PLUGINS_TOO:-}; do
        for f in "$d/api-server/scripts/oc_setup.py" "$d/oc-tunneled-mode-monitor/scripts/oc_setup.py"; do
            [ -f "$f" ] && [ -n "$PY" ] && "$PY" -I "$f" check "$P_HOST" 2>/dev/null || continue
            for id in $(probe "$P_HOST"); do
                case "$id" in api-server|oc-tunneled-*) ;; *) continue ;; esac
                say ">>> installing or updating $id on the $PEER_NAME, without SSH: it can take some minutes"
                "$PY" -I "$f" install "$id" || return 1
            done
            return 0
        done
    done
    [ "$SIDE" = sbc ] || return 1
    oc-plugin --on printer list >/dev/null 2>&1 || return 1
    TODO=" $(probe "$P_HOST") "
    for id in $PEER_IDS; do
        if oc-plugin --on printer list 2>/dev/null | grep -q "^$id "; then
            case "$TODO" in *" $id "*) ;; *) continue ;; esac
            say ">>> updating $id on the Creator, through the link: it can take some minutes"
            oc-plugin --on printer update "$id" || return 1
        else
            say ">>> installing $id on the Creator, through the link: it can take some minutes"
            oc-plugin --on printer install "$id" || return 1
        fi
    done
}

# The two scripts below run on the other machine. No single quotes inside: they travel as one SSH command.
# shellcheck disable=SC2016
ON_SBC='
export OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 PATH="/usr/local/bin:$PATH"
[ ! -d /usr/data/opencreator ] || { echo "ERROR: this is the Creator, not the SBC"; exit 1; }
[ "$(id -u)" != 0 ] || { echo "ERROR: log in as the normal user (for example pi), not as root"; exit 1; }
command -v systemctl >/dev/null 2>&1 || { echo "ERROR: this Linux has no systemd: Debian, Ubuntu, Raspberry Pi OS, Armbian and Mint have it"; exit 1; }
command -v sudo >/dev/null 2>&1 || { echo "ERROR: sudo is missing here. As root: apt install sudo; usermod -aG sudo $(id -un); then log in again"; exit 1; }
echo "sudo may ask for the password of this user:"; sudo -v || { echo "ERROR: $(id -un) cannot use sudo here. As root: usermod -aG sudo $(id -un)"; exit 1; }
RC=0
if command -v oc-plugin >/dev/null 2>&1; then
    echo "[OK] oc-plugin manager for SBC"
else
    # the official one, when opencreator-tunnel is new enough to have it
    CART="$HOME/opencreator-tunnel/pi/plugin-manager/install.sh"
    if [ -f "$CART" ]; then
        echo ">>> installing the OpenCreator oc-plugin"
        for d in "$HOME"/printer_data/plugins/*/opencreator-plugin.json; do
            [ ! -f "$d" ] || export OC_PLUGINS_DIR="$HOME/printer_data/plugins"
        done
        sh "$CART" || true
    fi
fi
if ! command -v oc-plugin >/dev/null 2>&1; then
    echo ">>> installing the oc-plugin manager for SBC"
    if ! command -v git >/dev/null 2>&1; then
        command -v apt-get >/dev/null 2>&1 || { echo "ERROR: please install git, curl and python3 here, then try again"; exit 1; }
        sudo apt-get update; sudo apt-get install -y git || { echo "ERROR: git not installed"; exit 1; }
    fi
    D="$HOME/oc-plugin-manager-for-SBC"
    if [ -d "$D/.git" ]; then git -C "$D" pull --ff-only; else rm -rf "$D"; git clone "$GIT/oc-plugin-manager-for-SBC-.git" "$D"; fi
    sh "$D/install.sh"
    command -v oc-plugin >/dev/null 2>&1 || { echo "ERROR: oc-plugin manager not installed"; exit 1; }
fi
for id in oc-tunneled-mode-monitor; do
    if [ -f "$HOME/printer_data/plugins/$id/opencreator-plugin.json" ] || [ -f "$HOME/opencreator-plugins/$id/opencreator-plugin.json" ]; then
        case " $OLD " in *" $id "*) ;; *) echo "[OK] $id"; continue ;; esac
        echo ">>> updating $id"
        oc-plugin update "$id" || { echo "ERROR: $id not updated"; RC=1; }
        continue
    fi
    echo ">>> installing $id"
    oc-plugin install "$GIT/$id.git" || { echo "ERROR: $id not installed"; RC=1; }
done
exit $RC'
# shellcheck disable=SC2016
ON_SOC='
export OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 PATH="$PATH:/opt/bin:/opt/sbin:/usr/local/bin:/usr/bin:/bin"
[ -d /usr/data/opencreator ] || { echo "ERROR: OpenCreator not found, is this the Creator 5?"; exit 1; }
OCP=/usr/data/opencreator/plugin-manager/oc-plugin
[ -f "$OCP" ] || { echo "ERROR: oc-plugin not found: update OpenCreator"; exit 1; }
RC=0; SU=""
[ "$(id -u)" = 0 ] || SU="sudo env PATH=$PATH OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1 OC_API_REMOTE_HOST=$OC_API_REMOTE_HOST"
for id in api-server; do
    if [ -f "/usr/data/opencreator/plugins/$id/opencreator-plugin.json" ]; then
        case " $OLD " in *" $id "*) ;; *) echo "[OK] $id"; continue ;; esac
        echo ">>> updating $id"
        $SU sh "$OCP" update "$id" || { echo "ERROR: $id not updated"; RC=1; }
        continue
    fi
    echo ">>> installing $id"
    $SU sh "$OCP" install "$GIT/$id.git" || { echo "ERROR: $id not installed"; RC=1; }
done
exit $RC'

manual() {
    say "The plugin installation goes on. To complete the $PEER_NAME later, run here:"
    say "  sh $HERE/scripts/oc-peer.sh"
    say "or on the $PEER_NAME:"
    if [ "$SIDE" = soc ]; then
        say "  curl -fsSL https://raw.githubusercontent.com/pappicio/oc-plugin-manager-for-SBC-/main/install.sh | sh"
        say "  oc-plugin install $GIT/oc-tunneled-mode-monitor.git"
    else
        say "  oc-plugin install $GIT/api-server.git"
    fi
}

# ---- this machine: what does not depend on the other one ------------------------------------------------------
if busy 127.0.0.1; then
    say "A print is running: API Server and Mode Monitor are not checked now. When it is done: sh $HERE/scripts/oc-peer.sh"
    finish skip
fi
NEWEST="$(newest)"
[ "$SIDE" = soc ] || need oc-tunneled-mode-monitor

# ---- the other machine: is it there, and which one ------------------------------------------------------------
KNOWN="$(cat "$STATE" 2>/dev/null)"
P_HOST=""; P_USER=""; P_PORT=""; P_SSH=""; WANT=yes
if [ "$UPDATE" = 1 ] && [ "$KNOWN" = none ]; then
    echo "No SBC (answered at the last install)."
    WANT=no
elif [ "$UPDATE" = 1 ]; then
    P_HOST="$(find_peer)"
    FOUND=down; [ -z "$P_HOST" ] || FOUND="$(probe "$P_HOST")"
    case "$FOUND" in
        complete) echo "[OK] $PEER_NAME $P_HOST: complete."; WANT=full ;;
        down) [ "$KNOWN" != ok ] || { echo "$PEER_NAME not answering now: not checked."; WANT=skip; } ;;
    esac
fi
# linked, and it answers: there is nothing to ask
ASK=1
if [ "$WANT" = yes ] && [ -n "$P_HOST" ] && [ "$P_HOST" = "$(link_ip)" ]; then
    case "$FOUND" in "todo "*) ASK=0 ;; esac
fi
if [ "$WANT" = yes ] && [ -z "$P_HOST" ]; then
    P_HOST="$(link_ip)"
    if [ -n "$P_HOST" ]; then
        FOUND="$(probe "$P_HOST")"
        case "$FOUND" in complete) echo "[OK] $PEER_NAME $P_HOST: linked, complete."; WANT=full ;; down) P_HOST="" ;; *) ASK=0 ;; esac
    fi
fi
if [ "$WANT" = yes ] && [ "$TTY" != 1 ]; then
    echo "No terminal: $PEER_NAME not checked. From an SSH terminal: sh $HERE/scripts/oc-peer.sh"
    WANT=skip
fi
if [ "$WANT" = yes ]; then
    say ""
    say "===== $PEER_NAME ====="
    if [ "$SIDE" = soc ] && [ "$ASK" = 1 ]; then
        say "The plugins can also run on another computer with Linux: a Raspberry, an Orange Pi, a mini PC, an old notebook."
        say "With Klipper and the USB cable it can do tunneled mode too; without them it helps the printer in SoC mode."
        ask "Do you have one, on and on the same network?" Y/n
        case "$ANSWER" in n|N|no|NO|No) say "No SBC."; remember none; WANT=no ;; esac
    fi
fi
if [ "$WANT" = yes ]; then
    if [ "$ASK" = 0 ]; then say "Linked: $P_HOST"
    else
    if [ -z "$P_HOST" ]; then say "Looking for the $PEER_NAME..."; P_HOST="$(find_peer)"; fi
    [ -n "$P_HOST" ] || say "Not found by itself. Its address: on that machine, hostname -I; or the list of devices of your router."
    ask "$PEER_NAME IP address" "$P_HOST"; P_HOST="$ANSWER"
    case "$P_HOST" in
        ''|-*|*[!A-Za-z0-9.-]*) say "ERROR: IP address not valid."; P_HOST=""; manual; WANT=skip ;;
    esac
    fi
fi
if [ "$WANT" = yes ]; then
    if [ "$(probe "$P_HOST")" = complete ]; then
        say "[OK] $PEER_NAME $P_HOST: everything is already installed."
        WANT=full
    elif busy "$P_HOST"; then
        say "A print is running on the $PEER_NAME: nothing is installed there now. When it is done: sh $HERE/scripts/oc-peer.sh"
        WANT=skip
    elif by_link && [ "$(probe_again "$P_HOST")" = complete ]; then
        say "[OK] $PEER_NAME $P_HOST: completed, without SSH."
        WANT=full
    fi
fi
if [ "$WANT" = yes ]; then
    ask "$PEER_NAME user name" "$PEER_USER"; P_USER="$ANSWER"
    ask "SSH port" 22; P_PORT="$ANSWER"
    case "$P_USER" in ''|-*|*[!A-Za-z0-9._-]*) say "ERROR: user name not valid."; P_USER=""; WANT=skip ;; esac
    case "$P_PORT" in ''|*[!0-9]*|??????*) say "ERROR: SSH port not valid."; P_PORT=""; WANT=skip ;; esac
    command -v ssh >/dev/null 2>&1 || { say "ERROR: ssh client missing."; WANT=skip; }
    [ "$WANT" = yes ] || manual
fi

# ---- api-server: only now, so that it knows the SBC and does not ask for it -----------------------------------
if [ "$SIDE" = soc ]; then
    OC_API_REMOTE_HOST="${P_HOST:-none}"; export OC_API_REMOTE_HOST
    need api-server
fi

# ---- the other machine, over SSH ------------------------------------------------------------------------------
if [ "$WANT" = yes ]; then
    OLD="$(probe "$P_HOST")"; case "$OLD" in "todo "*) OLD="${OLD#todo }" ;; *) OLD="" ;; esac
    ME="$(ip -4 route get "$P_HOST" 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1)"
    if [ "$SIDE" = soc ]; then RUN="GIT=$GIT; OLD=\"$OLD\"; export OC_CREATOR_IP=$ME; $ON_SBC"
    else RUN="GIT=$GIT; OLD=\"$OLD\"; export OC_API_REMOTE_HOST=$ME; $ON_SOC"; fi
    say ""
    say "Connecting to $P_USER@$P_HOST:$P_PORT. The password goes to ssh only and is not stored."
    # shellcheck disable=SC2086
    if ssh $SSH_KEEP -tt -p "$P_PORT" -l "$P_USER" "$P_HOST" "sh -c '$RUN'" < /dev/tty > /dev/tty 2>&1; then
        say "[OK] $PEER_NAME: complete."
        P_SSH=1; WANT=full
    else
        say "WARNING: $PEER_NAME not completed (see the messages above)."
        manual; WANT=skip
    fi
fi

# ---- the link: from here on the two find each other by themselves, and no SSH is needed any more -------------------
# Now that there is an SSH connection, or at an install. An update does not ask again: API Server and Mode Monitor do it.
if [ "$WANT" = full ] && [ -z "$(link_ip)" ] && { [ "$P_SSH" = 1 ] || [ "$UPDATE" = 0 ]; }; then
    LINK=""
    for d in "$PLUGINS" ${PLUGINS_TOO:-}; do
        for id in api-server oc-tunneled-mode-monitor; do [ ! -f "$d/$id/scripts/oc-link.sh" ] || LINK="$d/$id/scripts/oc-link.sh"; done
    done
    if [ -n "$LINK" ]; then
        KNOWS="$(mktemp 2>/dev/null)" && {
            printf 'PEER=yes\nHOST=%s\nUSER=%s\nPORT=%s\n' "$P_HOST" "$P_USER" "$P_PORT" > "$KNOWS"
            OC_NO_PEER='' OC_LINK_YES="${P_SSH:-}" OC_PEER_OUT="$KNOWS" sh "$LINK" || true
            rm -f "$KNOWS"
        }
    fi
fi

# ---- the mDNS plugins, not needed any more -----------------------------------------------------------------------
# oc_ready: every plugin of ours on this machine has this same script, so none of them needs the names any more
oc_ready() {
    for d in "$PLUGINS" ${PLUGINS_TOO:-}; do
        for f in "$d"/*/scripts/oc-peer.sh; do
            [ -f "$f" ] || continue
            case "$f" in */opencreator-mdns/*|*/oc-tunneled-mdns/*) continue ;; esac
            grep -q '^oc_ready()' "$f" || return 1
        done
    done
}
# the board of this machine is the bridge of API Server and Mode Monitor
if [ "$SIDE" = soc ]; then BOARD="$SOC_ROOT/bridge/data"; MDNS=opencreator-mdns; PEER_ON=sbc; PEER_MDNS_ID=oc-tunneled-mdns
else BOARD="$HOME/printer_data/bridge/data"; MDNS=oc-tunneled-mdns; PEER_ON=printer; PEER_MDNS_ID=opencreator-mdns; fi
tell_peer() {
    [ -n "$PY" ] || return 0
    "$PY" -I - "$1" 2>/dev/null <<'EOF' || true
import sys, urllib.request
urllib.request.urlopen(urllib.request.Request("http://%s:8765/api/data/peer-ready" % sys.argv[1], data=b"1", method="POST"), timeout=8).read()
EOF
}
peer_has_mdns() {
    [ -n "$PY" ] || return 1
    "$PY" -I - "$1" "$PEER_API" "$PEER_MDNS_ID" 2>/dev/null <<'EOF'
import json, sys, urllib.request
with urllib.request.urlopen("http://%s:8765%s" % tuple(sys.argv[1:3]), timeout=8) as r:
    sys.exit(not any(p.get("id") == sys.argv[3] and p.get("installed", True) for p in json.load(r)["plugins"]))
EOF
}
# link_answers: the link is there and the other machine answers through it
link_answers() {
    [ -n "$PY" ] || return 1
    "$PY" -I - 2>/dev/null <<'EOF'
import json, urllib.request
with urllib.request.urlopen("http://127.0.0.1:7135/peer/status", timeout=20) as r:
    json.load(r)
EOF
}
# oc_plugin_works: an "oc-plugin install", "update" or "remove" is running now
oc_plugin_works() {
    [ -n "$PY" ] || return 1
    "$PY" -I - 2>/dev/null <<'EOF'
import glob, sys
for path in glob.glob("/proc/[0-9]*/cmdline"):
    try:
        with open(path, "rb") as f:
            args = f.read().split(b"\0")
    except OSError:
        continue
    at = [i for i, a in enumerate(args) if a.endswith(b"oc_plugin.py")]
    if at and set(args[at[0] + 1:]) & {b"install", b"update", b"remove"}:
        sys.exit(0)
sys.exit(1)
EOF
}
# no_mdns HOST: in the background, because "oc-plugin update" of all the plugins must not find one missing halfway: it waits
# for that to end. Then away from both machines. With an SBC, only if the link answers.
no_mdns() {
    trap '' HUP
    LOCK="/tmp/.oc-no-mdns-$(id -u)"
    mkdir "$LOCK" 2>/dev/null || return 0
    trap 'rmdir "$LOCK" 2>/dev/null' EXIT
    n=0
    while [ "$n" -lt 360 ]; do
        sleep "${OC_NO_MDNS_WAIT:-5}"; n=$((n + 1))
        oc_plugin_works || break
    done
    if busy 127.0.0.1; then return 0; fi
    if [ -n "$1" ] && busy "$1"; then return 0; fi
    OCP="$(command -v oc-plugin 2>/dev/null)" || OCP="$SOC_ROOT/plugin-manager/oc-plugin"
    [ -f "$OCP" ] || return 0
    export OC_NO_PEER=1 OC_MDNS_NO_PEER=1 OC_WG_NO_PEER=1
    if [ -n "$1" ]; then
        link_answers || return 0
        if sh "$OCP" --on "$PEER_ON" list 2>/dev/null | grep -q "^$PEER_MDNS_ID "; then sh "$OCP" --on "$PEER_ON" remove "$PEER_MDNS_ID"; fi
    fi
    if have "$MDNS" >/dev/null; then sh "$OCP" remove "$MDNS"; fi
}
if [ "$WANT" != skip ] && [ "$(basename "$HERE")" != "$MDNS" ] && oc_ready; then
    mkdir -p "$BOARD" 2>/dev/null || true
    echo 1 2>/dev/null > "$BOARD/oc-ready" || true
    if [ "$WANT" = no ]; then
        if have "$MDNS" >/dev/null; then
            echo "The plugin $MDNS is not needed any more: it is being removed."
            no_mdns "" < /dev/null >/dev/null 2>&1 &
        fi
    else
        tell_peer "$P_HOST"
        # an "if", not "||": the whole line would go to the background with the output of this script still open, and
        # oc-plugin, that reads it to the end, would wait for what waits for oc-plugin
        if [ -f "$BOARD/peer-ready" ] && { have "$MDNS" >/dev/null || peer_has_mdns "$P_HOST"; }; then
            no_mdns "$P_HOST" < /dev/null >/dev/null 2>&1 &
        fi
    fi
fi

case "$WANT" in
    full) remember ok; finish yes ;;
    no) finish no ;;
    *) finish skip ;;
esac
