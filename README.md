# OpenCreator WireGuard (oc-wireguard)

WireGuard VPN inside the Creator 5 kernel. Native C daemon, web page on port 8792.

![The page: status, users and roles](docs/page.png)

> **Disclaimer**
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

**Here or on the SBC?** The same VPN server exists for the SBC too: [oc-tunneled-wireguard](https://github.com/pappicio/oc-tunneled-wireguard),
where it works with the printer off and nothing runs on the Creator 5. Only one of the two is installed. If there is an SBC the installer
asks which one; on a printer with 256 MB of memory it proposes the SBC, but this one takes about 0.6 MB and works there too. Users, roles
and keys can be copied, and the QR codes stay good.

SBC part of this one (tunneled mode): `sbc/oc-tunneled-wireguard-route` keeps the route 10.87.92.0/24 via the Creator (up to 0.7.0 it was
called `oc-tunneled-wireguard`: the update changes it by itself).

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

The VPN gives access to 10.87.92.1 (the printer). Roles, spectator page, LAN access and
tunneled mode come in the next phases.

The VPN network is `10.87.92.0/24` (0.7.0). It was `10.8.0.0/24`, the one that OpenVPN uses too: after the update from an
older version every user has to **scan his QR code again**, once. Names, roles and keys stay.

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

## Users on and off, and on the touchscreen (0.7.0)

Each user has a tick, **Enabled**: without it he stays in the list with his QR code, but he can no longer connect. New
users are enabled. Turning one on or off does not touch the connection of the others.

With [HappyScreen](https://opencreatorcfw.github.io/happyscreen/) 0.8.0 or newer (and API Server 1.30.0 or newer) the
touchscreen can have a **WireGuard** page. Turn on **Add to HappyScreen** in the web page and tick the users you want there,
on the right; it is saved at once and off until you want it. Each user has a switch and, next to it, whether he is connected
now. On the screen: **Settings**, **HappyPlugins**, or hold a widget on the home screen and add **WireGuard**.

Who can touch the screen, or reach Moonraker, can use those switches: on the LAN everybody, over the VPN the users with
**Full control** and **Admin**. No key, QR code or password is on that page.

Tests, on a PC: see the first lines of `tests/test_happyscreen.py`.

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- Entware `iptables` for the user roles, and the Mainsail menu entry
- on the SBC, over SSH (it asks first): `oc-tunneled-wireguard-route`, which keeps the VPN route. At every install; at an update only if it is missing or old, or if the IP of the Creator or of the SBC changed

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old, or for its own part described above.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
