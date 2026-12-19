#!/usr/bin/env python3
"""Add or remove this plugin's link in the Mainsail menu (.theme/navi.json).

usage: oc_navi.py add|remove TITLE PORT PATH ICON POSITION
Never fails the installer: problems are only reported.
"""
import ipaddress
import json
import os
import shutil
import sys
from datetime import datetime
from urllib.parse import urlparse

HOST = os.environ.get("OC_NAVI_HOST") or "opencreatorsoc.local"
NAVI = os.environ.get("NAVI", "/usr/data/opencreator/klipper/config/.theme/navi.json")


def parts(item):
    try:
        url = urlparse(str(item.get("href", "")))
        return url, url.hostname, url.port
    except ValueError:
        return None, None, None


def is_ipv4(host):
    try:
        ipaddress.IPv4Address(host)
        return True
    except ValueError:
        return False


def save(items):
    mode = 0o644
    if os.path.isfile(NAVI):
        mode = os.stat(NAVI).st_mode & 0o777
        shutil.copy2(NAVI, NAVI + ".bak." + datetime.now().strftime("%Y%m%d-%H%M%S"))
    temp = NAVI + ".tmp"
    with open(temp, "w", encoding="utf-8") as f:
        json.dump(items, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.chmod(temp, mode)
    os.replace(temp, NAVI)


def main():
    action, title, port, path, icon, position = sys.argv[1:7]
    port = int(port)
    items = []
    if os.path.isfile(NAVI):
        with open(NAVI, "r", encoding="utf-8") as f:
            text = f.read()
        if text.strip():
            items = json.loads(text)
        if not isinstance(items, list):
            raise ValueError("navi.json is not a list")

    if action == "remove":
        kept = []
        for item in items:
            if isinstance(item, dict):
                _, host, item_port = parts(item)
                if host and item_port == port:   # this plugin's port, whatever host was written
                    continue
            kept.append(item)
        if len(kept) != len(items):
            save(kept)
            print("Menu entry removed: " + title)
        return

    if not os.path.isdir(os.path.dirname(os.path.dirname(NAVI))):
        print("Klipper config folder not found, menu entry skipped.")
        return

    present = changed = False
    for item in items:
        if not isinstance(item, dict):
            continue
        url, host, item_port = parts(item)
        if item_port == port and host:
            present = True
            if host != HOST:           # other host (old name or address): use the configured one
                item["href"] = url._replace(netloc="%s:%d" % (HOST, port)).geturl()
                changed = True
        elif item.get("title") == title:
            present = True

    if not present:
        items.append({
            "title": title,
            "href": "http://%s:%d%s" % (HOST, port, path),
            "target": "_blank",
            "icon": icon,
            "position": int(position),
        })
        changed = True

    if changed:
        os.makedirs(os.path.dirname(NAVI), exist_ok=True)
        save(items)
        print("Menu entry written: " + title)
    else:
        print("Menu entry already present: " + title)


try:
    main()
except Exception as exc:
    print("WARNING: Mainsail menu not changed: %s" % exc)
