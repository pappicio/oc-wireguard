#!/usr/bin/env python3
"""What the other machine has (the printer seen from the SBC, or the opposite). Used by oc-side.sh.

  oc_other.py find [HOST]              prints the IP of the other machine if it answers, else exit 1
  oc_other.py has ID PORT [HOST]       prints its IP if that plugin is there, else exit 1
"""
import ipaddress
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oc_net  # noqa: E402

PRINTER = os.path.isdir("/usr/data/opencreator")
if PRINTER:
    NAME, SAVED, KEY, LIST = "opencreatorsbc.local", "/usr/data/opencreator/api-server.json", "remote_host", "/api/sbc-plugins"
else:
    NAME, SAVED, KEY, LIST = "opencreatorsoc.local", os.path.expanduser("~/printer_data/config/config.json"), "creator_ip", "/api/plugins"


def address(host):
    """IPv4 of a name. The libc of the printer does not know .local names: Avahi first."""
    try:
        return str(ipaddress.IPv4Address(host))
    except ValueError:
        pass
    for cmd in (["avahi-resolve-host-name", "-4", host], ["/opt/bin/avahi-resolve-host-name", "-4", host],
                ["resolvectl", "query", "-4", "--legend=no", host]):
        if not shutil.which(cmd[0]):
            continue
        try:
            out = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, universal_newlines=True, timeout=6).stdout
        except (OSError, subprocess.SubprocessError):
            continue
        found = re.search(r"\b\d{1,3}(?:\.\d{1,3}){3}\b", out)
        if found:
            return found.group(0)
    try:
        return socket.gethostbyname(host)
    except OSError:
        return None


def answers(ip, port):
    try:
        with socket.create_connection((ip, port), timeout=3):
            return True
    except OSError:
        return False


def candidates(given):
    """The IP given, the one of the link, the one of its name, the one saved by API Server / Mode Monitor."""
    try:
        with open(SAVED, encoding="utf-8") as f:
            saved = str(json.load(f).get(KEY) or "").strip()
    except (OSError, ValueError, AttributeError):
        saved = ""
    seen = set()
    for host in given + [oc_net.linked(), NAME, saved]:
        ip = address(host) if host else None
        if ip and ip not in seen and not ip.startswith("127."):
            seen.add(ip)
            yield ip


def has(ip, plugin, port):
    try:
        with urllib.request.urlopen("http://%s:8765%s" % (ip, LIST), timeout=8) as r:
            rows = json.load(r)["plugins"]
        # oc-tunneled-wireguard 0.1.x was only the route of the one on the printer
        return any(p.get("id") == plugin and p.get("installed", True) and not str(p.get("version")).startswith("0.1.") for p in rows)
    except Exception:
        return answers(ip, port)            # its dashboard does not answer: is the page of the plugin there?


def main(a):
    if a[:1] == ["find"]:
        for ip in candidates(a[1:]):
            if answers(ip, 8765) or answers(ip, 7125):
                print(ip)
                return 0
        return 1
    if a[:1] == ["has"] and len(a) > 2:
        for ip in candidates(a[3:]):
            if has(ip, a[1], int(a[2])):
                print(ip)
                return 0
        return 1
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
