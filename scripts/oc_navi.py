#!/usr/bin/env python3
"""The links of the plugins in the Mainsail menu (.theme/navi.json), by IP.

usage: oc_navi.py add|remove TITLE PORT PATH ICON POSITION
       oc_navi.py refresh           names to IP, and the IP that changed since the last time
Never fails the installer: problems are only reported. The same file is in every plugin.
"""
import json
import os
import shutil
import sys
from datetime import datetime
from urllib.parse import urlparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oc_net  # noqa: E402

NAVI = os.environ.get("NAVI") or ("/usr/data/opencreator/klipper/config/.theme/navi.json" if oc_net.PRINTER
                                  else os.path.expanduser("~/printer_data/config/.theme/navi.json"))


def last_file():
    return os.path.join(os.path.dirname(NAVI), ".oc-navi-ip.json")      # {name: IP written last}


def parts(item):
    try:
        url = urlparse(str(item.get("href", "")))
        return url, (url.hostname or "").lower(), url.port
    except (ValueError, AttributeError):
        return None, "", None


def load(path, kind):
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except FileNotFoundError:
        return kind()
    data = json.loads(text) if text.strip() else kind()
    if not isinstance(data, kind):
        raise ValueError("%s is not a %s" % (os.path.basename(path), kind.__name__))
    return data


def write(path, data, mode=0o644):
    temp = path + ".tmp"
    with open(temp, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.chmod(temp, mode)
    os.replace(temp, path)


def save(items):
    mode = 0o644
    if os.path.isfile(NAVI):
        mode = os.stat(NAVI).st_mode & 0o777
        shutil.copy2(NAVI, NAVI + ".bak." + datetime.now().strftime("%Y%m%d-%H%M%S"))
    write(NAVI, items, mode)


def last():
    try:
        return load(last_file(), dict)
    except (OSError, ValueError):
        return {}


def at(url, ip):
    return url._replace(netloc=ip + (":%d" % url.port if url.port else "")).geturl()


def refresh(items):
    """True if something changed. Links to other hosts are not touched."""
    old, new, move, changed = last(), {}, {}, False
    for name in (oc_net.OTHER, oc_net.MINE):
        ip = oc_net.known(name)
        if not ip:
            if old.get(name):
                new[name] = old[name]
            continue
        new[name] = move[name] = ip
        if old.get(name) and old[name] != ip:
            move[old[name]] = ip
    for item in items:
        url, host, _ = parts(item)
        if host in move and host != move[host]:
            item["href"] = at(url, move[host])
            changed = True
    if new != old and os.path.isdir(os.path.dirname(NAVI)):
        write(last_file(), new)
    return changed


def main(argv):
    action = argv[0]
    items = load(NAVI, list)
    if action == "refresh":
        if items and refresh(items):
            save(items)
            print("Menu links updated.")
        return
    title, port, path, icon, position = (argv[1:] + ["", "", "0"])[:5] if len(argv) < 6 else argv[1:6]
    port = int(port)
    me = oc_net.own()

    if action == "remove":
        gone = {oc_net.MINE, me, last().get(oc_net.MINE)}
        kept = [i for i in items if not (parts(i)[2] == port and parts(i)[1] in gone)]
        if len(kept) != len(items):
            save(kept)
            print("Menu entry removed: " + title)
        return

    if not os.path.isdir(os.path.dirname(os.path.dirname(NAVI))):
        print("Klipper config folder not found, menu entry skipped.")
        return
    present, changed = False, refresh(items)
    for item in items:
        url, host, item_port = parts(item)
        if item_port == port and host:
            present = True
            # another IP, or the plugin when it was on the other machine
            if me and host != me and (oc_net.IPV4.match(host) or host in (oc_net.MINE, oc_net.OTHER)):
                item["href"] = at(url, me)
                changed = True
        elif isinstance(item, dict) and item.get("title") == title:
            present = True
    if not present:
        items.append({"title": title, "href": "http://%s:%d%s" % (me or oc_net.MINE, port, path), "target": "_blank", "icon": icon,
                      "position": int(position)})
        changed = True
    if changed:
        os.makedirs(os.path.dirname(NAVI), exist_ok=True)
        save(items)
        refresh(items)          # remembers the address
        print("Menu entry written: " + title)
    else:
        print("Menu entry already present: " + title)


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except Exception as exc:
        print("WARNING: Mainsail menu not changed: %s" % exc)
