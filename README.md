# OpenCreator WireGuard (oc-wireguard)

WireGuard VPN inside the Creator 5 kernel. Native C daemon, web page on port 8792.

SBC part (tunneled): sbc/oc-tunneled-wireguard is copied over SSH by install.sh and installed there with oc-plugin; it keeps the route 10.8.0.0/24 via the Creator.

Phase 1: admin login, users (peers) with QR code and .conf, port / endpoint / DNS settings,
RAM usage shown on the page.

## Build (Ubuntu VM)

    make CROSS_COMPILE=/home/ubuntu/ingenic-toolchain/mips-xburst2-linux-toolchain-r6.0.0/bin/mips-xburst2-linux-gnu-

Copy the 8 kernel modules into `modules/` (see modules/README.md) and `oc_navi.py` from oc-wled into `scripts/`.

## Use

0. Mandatory: static IP on the Creator 5 (SoC) and on the SBC.
1. Open http://<SoC IP>:8792/ and create the admin.
2. Add a user: the QR code opens, scan it with the WireGuard app.
3. Router: forward the UDP port (default 51820) to the SoC IP; set the public IP / DDNS as endpoint (mandatory).

The VPN gives access to 10.8.0.1 (the printer). Roles, spectator page, LAN access and
tunneled mode come in the next phases.
