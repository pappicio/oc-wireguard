#!/bin/sh
# Shared settings for the SBC side
VPN_NET="10.8.0.0/24"
SUDOERS="/etc/sudoers.d/oc-tunneled-wireguard"
# fixed path: sudoers matches it literally, the startup item may have a different PATH
for IP_BIN in /usr/sbin/ip /sbin/ip /usr/bin/ip /bin/ip; do [ -x "$IP_BIN" ] && break; done

is_ipv4() { echo "$1" | grep -Eq '^[0-9]{1,3}(\.[0-9]{1,3}){3}$'; }

# Creator IP: the static SoC IP passed by the Creator installer (mandatory)
creator_ip() {
    _ip="$(cat "$PLUGIN_DIR/creator_ip" 2>/dev/null || true)"
    is_ipv4 "$_ip" && echo "$_ip"
}
