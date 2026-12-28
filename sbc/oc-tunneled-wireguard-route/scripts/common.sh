#!/bin/sh
# Shared settings for the SBC side
VPN_NET="10.87.92.0/24"
OLD_NET="10.8.0.0/24"      # up to 0.1.2: also the one of OpenVPN, so its route goes only if it is ours, via the Creator
SUDOERS="/etc/sudoers.d/oc-tunneled-wireguard-route"
# fixed path: sudoers matches it literally, the startup item may have a different PATH
for IP_BIN in /usr/sbin/ip /sbin/ip /usr/bin/ip /bin/ip; do [ -x "$IP_BIN" ] && break; done

is_ipv4() { echo "$1" | grep -Eq '^[0-9]{1,3}(\.[0-9]{1,3}){3}$'; }

# Creator IP: the static SoC IP passed by the Creator installer (mandatory)
creator_ip() {
    _ip="$(cat "$PLUGIN_DIR/creator_ip" 2>/dev/null || true)"
    is_ipv4 "$_ip" && echo "$_ip"
}
