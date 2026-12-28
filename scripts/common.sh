#!/bin/sh
# Shared by install.sh and update.sh
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_wireguard_data"
ICON="M12,1L3,5V11C3,16.55 6.84,21.74 12,23C17.16,21.74 21,16.55 21,11V5L12,1M12,7C13.4,7 14.8,8.1 14.8,9.5V11C15.4,11 16,11.6 16,12.3V15.8C16,16.4 15.4,17 14.7,17H9.2C8.6,17 8,16.4 8,15.7V12.2C8,11.6 8.6,11 9.2,11V9.5C9.2,8.1 10.6,7 12,7M12,8.2C11.2,8.2 10.5,8.7 10.5,9.5V11H13.5V9.5C13.5,8.7 12.8,8.2 12,8.2Z"
MODS="wgcompat udp_tunnel libchacha poly1305-mips libchacha20poly1305 libcurve25519-generic libcurve25519 wireguard"

soc_ip() {
    _s="$(sed -n 's/^soc_ip=//p' "$DATA_DIR/config" 2>/dev/null | head -n 1)"
    [ -n "$_s" ] || _s="$(ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1)"
    echo "$_s"
}

oc_iptables() {
    IPT=""
    for c in /opt/sbin/iptables /usr/sbin/iptables /sbin/iptables; do [ -x "$c" ] && { IPT="$c"; break; }; done
    if [ -z "$IPT" ] && [ -x /opt/bin/opkg ]; then
        echo "[OC WireGuard] Installing iptables (Entware)..."
        /opt/bin/opkg update >/dev/null 2>&1 || true
        /opt/bin/opkg install iptables >/dev/null 2>&1 || true
        [ -x /opt/sbin/iptables ] && IPT=/opt/sbin/iptables
    fi
    if [ -z "$IPT" ]; then
        echo "[OC WireGuard] WARNING: iptables missing: the VPN works, but user roles are NOT enforced."
        return 0
    fi
    # real test: a chain with a tcp/port rule (the "tcp" match must work)
    "$IPT" -N OCWG_TEST 2>/dev/null || true
    if "$IPT" -A OCWG_TEST -p tcp --dport 8792 -j RETURN 2>/dev/null; then
        echo "[OC WireGuard] iptables OK ($IPT): user roles enforced."
    else
        echo "[OC WireGuard] tcp match missing in iptables, trying the Entware extensions..."
        /opt/bin/opkg install iptables-mod-extra iptables-mod-tcpudp >/dev/null 2>&1 || true
        if "$IPT" -A OCWG_TEST -p tcp --dport 8792 -j RETURN 2>/dev/null; then
            echo "[OC WireGuard] iptables OK ($IPT): user roles enforced."
        else
            echo "[OC WireGuard] WARNING: iptables cannot add tcp rules: user roles are NOT enforced."
        fi
    fi
    "$IPT" -F OCWG_TEST 2>/dev/null; "$IPT" -X OCWG_TEST 2>/dev/null
    return 0
}

oc_setup() {
    # Creator 5 only (also in tunneled mode, where oc-plugin reports mode "sbc": no "modes" in the manifest)
    [ -d /usr/data/opencreator ] ||
        { echo "[OC WireGuard] ERROR: this plugin is for the Creator 5; on the SBC: oc-plugin install https://github.com/pappicio/oc-tunneled-wireguard"; exit 1; }
    mkdir -p "$DATA_DIR"
    chmod 700 "$DATA_DIR"

    BIN="$PLUGIN_DIR/scripts/oc-wireguard"
    [ -f "$BIN" ] || { echo "[OC WireGuard] ERROR: native binary missing: $BIN (run 'make' first)."; exit 1; }

    # Kernel modules: built for this exact kernel, refuse anything else.
    KREL="$(uname -r)"
    if [ "$KREL" != "5.10.186+" ]; then
        echo "[OC WireGuard] ERROR: modules are built for kernel 5.10.186+, this printer runs $KREL."
        exit 1
    fi
    for m in $MODS; do
        [ -f "$PLUGIN_DIR/modules/$m.ko" ] || { echo "[OC WireGuard] ERROR: missing modules/$m.ko"; exit 1; }
    done
    chmod 644 "$PLUGIN_DIR"/modules/*.ko 2>/dev/null || true

    # iptables (Entware) for the user roles: install if missing, then a real test
    oc_iptables

    # The web page is read by the daemon (root) but keep it readable anyway.
    chmod 755 "$PLUGIN_DIR" "$PLUGIN_DIR/web" 2>/dev/null || true
    chmod 644 "$PLUGIN_DIR"/web/* 2>/dev/null || true

    # static SoC IP and WireGuard port: from the settings, else detected / default
    SOC_IP="$(soc_ip)"
    WG_PORT="$(sed -n 's/^port=//p' "$DATA_DIR/config" 2>/dev/null | head -n 1)"
    [ -n "$WG_PORT" ] || WG_PORT=51820

    # Mainsail menu by IP: the .local names do not work from the VPN. Never write in the plugin folder itself (it is a
    # git checkout: a changed file stops the next oc-plugin update).
    if [ -x "$PYTHON" ] && [ -f "$PLUGIN_DIR/scripts/oc_navi.py" ]; then
        OC_NAVI_HOST="$SOC_IP" "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC WireGuard" 8792 "/" "$ICON" 93 ||
            echo "[OC WireGuard] WARNING: Mainsail menu not changed."
    else
        echo "[OC WireGuard] WARNING: oc_navi.py or Python missing, Mainsail menu not added."
    fi

    echo "[OC WireGuard] Settings: http://${SOC_IP:-<SoC IP>}:8792/ (first visit: create the admin)"
    echo "[OC WireGuard] Mandatory: static IP on the SoC (${SOC_IP:-?}) and on the SBC."
    echo "[OC WireGuard] Router: forward UDP $WG_PORT from WAN to ${SOC_IP:-<SoC IP>}:$WG_PORT, then set the public IP or DDNS as Endpoint in the page."

    # After an update the old daemon keeps running: stop it, the supervisor starts the new one.
    pkill -f "scripts/oc-wireguard" 2>/dev/null || true
}

# ------------------------------------------------------------------
# SBC (tunneled mode) over SSH, same flow as opencreator-mdns:
# copies sbc/oc-tunneled-wireguard-route to ~/oc-tunneled-wireguard-route on the SBC and runs
# its bootstrap: oc-plugin (if missing) -> oc-tunneled-mdns (if missing) ->
# oc-plugin install ~/oc-tunneled-wireguard-route. Skipped with OC_WG_NO_PEER=1.
# ------------------------------------------------------------------
# "version SoC-IP SBC-IP" of the SBC part installed last, written only when its installation worked
oc_sbc_wanted() { echo "$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$SRC/opencreator-plugin.json") $(soc_ip) $1"; }
# true if that is still what is needed, and the Mode Monitor of the SBC confirms that this version is there
oc_sbc_current() {
    [ -n "$1" ] && [ -x "$PYTHON" ] && [ "$(cat "$DATA_DIR/sbc_done" 2>/dev/null)" = "$(oc_sbc_wanted "$1")" ] || return 1
    "$PYTHON" -I - "$1" "$SRC/opencreator-plugin.json" 2>/dev/null <<'EOF'
import json, sys, urllib.request
want = json.load(open(sys.argv[2]))
with urllib.request.urlopen("http://%s:8765/api/sbc-plugins" % sys.argv[1], timeout=8) as r:
    there = {p.get("id"): p.get("version") for p in json.load(r)["plugins"]}
sys.exit(there.get(want["id"]) != want["version"])
EOF
}

# oc_sbc [--update]: an update does nothing when the SBC part is already right, an install always does it again
oc_sbc() {
    SRC="$PLUGIN_DIR/sbc/oc-tunneled-wireguard-route"
    SBC_HOSTNAME="opencreatorsbc.local"
    SBC_DEFAULT_USER="${OC_WG_SBC_USER:-pi}"
    MANUAL="copy $SRC to ~/oc-tunneled-wireguard-route on the SBC, then there: sh ~/oc-tunneled-wireguard-route/scripts/bootstrap.sh"

    [ "${OC_WG_NO_PEER:-}" != 1 ] || return 0
    [ -f "$SRC/scripts/bootstrap.sh" ] || { echo "[OC WireGuard] WARNING: SBC part missing in the plugin"; return 0; }
    if ( : < /dev/tty ) 2>/dev/null; then HAVE_TTY=1; else HAVE_TTY=0; fi
    if [ "$HAVE_TTY" != 1 ]; then echo "[OC WireGuard] No terminal: SBC part skipped. By hand: $MANUAL"; return 0; fi

    say() { printf '%s\n' "$*" > /dev/tty; printf '%s\n' "$*"; }
    ask() { printf '%s' "$1" > /dev/tty; ANSWER=""; read -r ANSWER < /dev/tty || ANSWER=""; [ -n "$ANSWER" ] || ANSWER="${2:-}"; }

    known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }    # answers given to oc-peer.sh
    [ "$(known PEER)" != no ] || { echo "[OC WireGuard] No SBC."; return 0; }

    say ""
    say "===== SBC (tunneled mode) ====="
    # static IP saved in the plugin settings first, mDNS only as a fallback
    SBC_IP="$(known HOST)"
    [ -n "$SBC_IP" ] || SBC_IP="$(sed -n 's/^sbc_host=//p' "$DATA_DIR/config" 2>/dev/null | head -n 1)"
    echo "$SBC_IP" | grep -Eq '^[0-9]{1,3}(\.[0-9]{1,3}){3}$' ||
        SBC_IP="$("$PLUGIN_DIR/scripts/oc-wireguard" --resolve "${SBC_IP:-$SBC_HOSTNAME}" 2>/dev/null || true)"
    if [ "${1:-}" = --update ] && oc_sbc_current "$SBC_IP"; then
        say "[OK] SBC $SBC_IP: oc-tunneled-wireguard-route is up to date."
        return 0
    fi
    # Linked (oc-plugin link): the Mode Monitor of the SBC installs it, no SSH and no password
    SETUP="$(dirname "$PLUGIN_DIR")/api-server/scripts/oc_setup.py"
    if [ -n "$SBC_IP" ] && [ -f "$SETUP" ] && [ -n "$(soc_ip)" ] && "$PYTHON" -I "$SETUP" check "$SBC_IP" 2>/dev/null; then
        say "Installing oc-tunneled-wireguard-route on the SBC $SBC_IP, without SSH..."
        REF="$(git -C "$PLUGIN_DIR" rev-parse --abbrev-ref HEAD 2>/dev/null || true)"
        case "$REF" in main|HEAD) REF="" ;; esac
        if "$PYTHON" -I "$SETUP" install oc-wireguard ${REF:+--ref "$REF"} "OC_WG_CREATOR_IP=$(soc_ip)" > /dev/tty 2>&1; then
            oc_sbc_wanted "$SBC_IP" > "$DATA_DIR/sbc_done" 2>/dev/null || true
            say "[OK] SBC part installed: route 10.87.92.0/24 via $(soc_ip) kept alive by oc-tunneled-wireguard-route."
            return 0
        fi
        say "It did not work: going on with SSH."
    fi
    if [ -n "$SBC_IP" ]; then
        say "SBC: $SBC_IP"
        ask "Install/update oc-tunneled-wireguard-route on the SBC over SSH? [Y/n]: " "y"
    else
        say "No SBC answering as $SBC_HOSTNAME."
        ask "Is an SBC used for tunneled mode? [y/N]: " "n"
    fi
    case "$ANSWER" in y|Y|yes|YES|Yes|s|S|si|SI) ;; *) say "SBC part skipped."; return 0 ;; esac

    SSH_HOST="$(known HOST)"
    [ -n "$SSH_HOST" ] || { ask "SBC IP address [$SBC_IP]: " "$SBC_IP"; SSH_HOST="$ANSWER"; }
    [ -n "$SSH_HOST" ] || { say "ERROR: IP address is required. By hand: $MANUAL"; return 0; }
    SSH_PORT="$(known PORT)"; [ -n "$SSH_PORT" ] || { ask "SSH port [22]: " "22"; SSH_PORT="$ANSWER"; }
    SSH_USER="$(known USER)"; [ -n "$SSH_USER" ] || { ask "SSH username [$SBC_DEFAULT_USER]: " "$SBC_DEFAULT_USER"; SSH_USER="$ANSWER"; }
    if ! echo "$SSH_PORT" | grep -Eq '^[0-9]+$' || [ "$SSH_PORT" -lt 1 ] || [ "$SSH_PORT" -gt 65535 ]; then
        say "ERROR: invalid SSH port."; return 0
    fi
    case "$SSH_USER" in ''|*[!A-Za-z0-9._-]*) say "ERROR: invalid user."; return 0;; esac
    command -v ssh >/dev/null 2>&1 || { say "ERROR: ssh client missing. By hand: $MANUAL"; return 0; }

    # Creator address as seen from the SBC (fallback when mDNS is not there yet)
    # static SoC IP from the plugin settings (the daemon saves it at first start)
    CREATOR_IP="$(soc_ip)"
    [ -n "$CREATOR_IP" ] || { say "ERROR: SoC IP unknown: set it in the plugin page and reinstall."; return 0; }
    say "SoC static IP for the SBC route: $CREATOR_IP"

    # One SSH connection only (one password): the SBC plugin (a few KB) travels inside
    # the command as gzip+base64, the SBC unpacks it and runs the bootstrap with a tty.
    b64() { if command -v base64 >/dev/null 2>&1; then base64 | tr -d '\n'
            else "$PYTHON" -c 'import base64,sys;sys.stdout.write(base64.b64encode(sys.stdin.buffer.read()).decode())'; fi; }
    PAYLOAD="$( (cd "$SRC" && tar -cf - .) | gzip -c | b64 )"
    [ -n "$PAYLOAD" ] || { say "ERROR: cannot pack the SBC part. By hand: $MANUAL"; return 0; }
    REMOTE_DIR='oc-tunneled-wireguard-route'
    RUN_CMD="rm -rf $REMOTE_DIR && mkdir -p $REMOTE_DIR && echo $PAYLOAD | base64 -d | tar -xzf - -C $REMOTE_DIR && sh $REMOTE_DIR/scripts/bootstrap.sh $CREATOR_IP"

    say "Connecting to $SSH_USER@$SSH_HOST:$SSH_PORT (password is not stored)"
    say ">>> SSH: enter the SBC password, then the sudo password if asked"
    if ssh -tt -p "$SSH_PORT" -l "$SSH_USER" "$SSH_HOST" "$RUN_CMD" < /dev/tty > /dev/tty 2>&1; then
        oc_sbc_wanted "$SSH_HOST" > "$DATA_DIR/sbc_done" 2>/dev/null || true
        say "[OK] SBC part installed: route 10.87.92.0/24 via $CREATOR_IP kept alive by oc-tunneled-wireguard-route."
    else
        say "ERROR: SBC installation failed (SSH, sudo or oc-plugin error). By hand: $MANUAL"
    fi
}
