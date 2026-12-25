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

## User roles (0.5.0)

Each VPN user has a role:

- **Viewer**: live page only (camera, print status, temperatures), port 8792
- **Operator**: live page + pause / resume / cancel and reprint from the print history.
  The actions go through the daemon (only these, never raw G-code); reprint only of a file of the
  recent history and only with the printer idle. Port 8792 only.
- **Full control**: + Mainsail (80) and Moonraker (7125), on the Creator and on the SBC in tunneled mode,
  and the **screen** of the Creator (8085), to see and touch it
- **Admin**: everything, the management page included (users, QR codes, settings)

The screen button opens [touchscreen-server](https://github.com/pappicio/touchscreen-server-plugin) on the
Creator, in SoC and in tunneled mode. It has the name of the screen in use (HappyScreen, GrumpyScreen or
HelixScreen) and is there only when touchscreen-server is running, and only for full control and admin: who
touches the screen can do anything with the printer. On the LAN port 8085 has no password of its own.

Ports are enforced with iptables on wg0 (chains OCWG_IN / OCWG_FWD; iptables from Entware, installed
by install.sh if missing). Optional modules `nf_reject_ipv4.ko` + `ipt_REJECT.ko` in `modules/`:
forbidden ports are refused at once instead of timing out. `/live` = live page, `/admin` = management.
In tunneled mode live data, camera list and actions use the Moonraker of the SBC.
