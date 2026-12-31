"""oc_net.py: where the other machine is, and how to ask it for something. The same file is in every plugin that needs it.

The address comes from OpenCreator's own link ("oc-plugin link"), which keeps it up to date by itself. The two names below are
only labels in the settings now: no mDNS is needed to translate them. Without the link the callers go on as before.

send() passes the commands of the bridge (POST /api/cmd/...) through that link, which signs them. If the link is missing, or
the API Server there is older than 1.36.0, they go directly as they always did."""
import io
import json
import os
import re
import socket
import urllib.error
import urllib.request
from urllib.parse import urlsplit

PRINTER = os.path.isdir("/usr/data/opencreator") if not os.environ.get("OC_HOST") else os.environ["OC_HOST"] == "printer"
NAMES = {"printer": "opencreatorsoc.local", "sbc": "opencreatorsbc.local"}
MINE, OTHER = (NAMES["printer"], NAMES["sbc"]) if PRINTER else (NAMES["sbc"], NAMES["printer"])
THERE = "oc-tunneled-mode-monitor" if PRINTER else "api-server"     # who answers on the port 8765 of the other machine
IPV4 = re.compile(r"^(?:(?:25[0-5]|2[0-4]\d|1?\d?\d)\.){3}(?:25[0-5]|2[0-4]\d|1?\d?\d)$")
# these need the address of who asks, or last longer than the 30 s of the link: always directly
DIRECT = ("oc-midi-play",)
MOST = 28           # s: the link stops waiting at 30
_open = urllib.request.build_opener(urllib.request.ProxyHandler({})).open


def link_file():
    if os.environ.get("OC_LINK_FILE"):
        return os.environ["OC_LINK_FILE"]
    here = os.path.dirname(os.path.abspath(__file__))
    up = [os.path.dirname(os.path.dirname(here)), os.path.dirname(here)]
    home = os.path.expanduser("~")
    for folder in up + ["/usr/data/opencreator/plugins"] + [os.path.join(home, p) for p in ("printer_data/plugins", "opencreator-plugins")]:
        path = os.path.join(folder, ".link.json")
        if os.path.isfile(path):
            return path
    return ""


def linked():
    """IPv4 of the other machine as the link knows it, or None."""
    try:
        with open(link_file(), encoding="utf-8") as f:
            link = json.load(f)
        address = str(link.get("address") or "")
        return address if link.get("key") and IPV4.match(address) else None
    except (OSError, ValueError, AttributeError):
        return None


def saved():
    """What API Server (printer) or Mode Monitor (SBC) wrote last: when neither the link nor the name answers. May be a name."""
    path, key = ("/usr/data/opencreator/api-server.json", "remote_host") if PRINTER else (
        os.environ.get("OC_CONFIG_FILE") or os.path.expanduser("~/printer_data/config/config.json"), "creator_ip")
    try:
        with open(path, encoding="utf-8") as f:
            return str(json.load(f).get(key) or "").strip()
    except (OSError, ValueError, AttributeError):
        return ""


def saved_ip(host):
    """For a name that did not answer: the address saved for it, or None."""
    ip = saved() if str(host or "").strip().lower() == OTHER else ""
    return ip if IPV4.match(ip) else None


def own(towards=None):
    """IPv4 of this machine, on the network of the other one."""
    for target in (towards or linked(), "192.0.2.1"):
        if not target:
            continue
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                s.connect((target, 9))
                ip = s.getsockname()[0]
            if not ip.startswith(("127.", "0.")):
                return ip
        except OSError:
            pass
    return None


def known(host):
    """IPv4 of one of the two names, without asking the network. None for any other host, or if it is not known."""
    host = str(host or "").strip().lower()
    return linked() if host == OTHER else own() if host == MINE else None


# ---------------------------------------------------------------- through the link
def base():
    url = os.environ.get("OC_PEER_URL") or "http://127.0.0.1:7135/peer"
    return url if urlsplit(url).hostname in ("127.0.0.1", "localhost") else "http://127.0.0.1:7135/peer"


def link_works():
    try:
        with _open(base() + "/status", timeout=12) as r:
            return r.status == 200
    except (OSError, ValueError):
        return False


def send(request, timeout=20):
    """Like urlopen(request), for a POST to the port 8765 of the other machine. HTTPError and OSError as usual."""
    parts = urlsplit(request.full_url)
    name = parts.path[len("/api/cmd/"):] if parts.path.startswith("/api/cmd/") else None
    if request.get_method() != "POST" or parts.hostname != linked() or name in DIRECT:
        return _open(request, timeout=timeout)
    path = parts.path + ("?" + parts.query if parts.query else "")
    if name:
        try:
            seconds = int(request.get_header("X-oc-timeout") or MOST)
        except ValueError:
            seconds = MOST
        path = "/api/peer-cmd/%s?t=%d" % (name, max(1, min(MOST, seconds)))
    signed = urllib.request.Request("%s/plugin/%s%s" % (base(), THERE, path), request.data or b"",
                                    {"Content-Type": request.get_header("Content-type") or "text/plain"}, method="POST")
    try:
        return _open(signed, timeout=MOST + 17)
    except urllib.error.HTTPError as e:
        said = e.read(1 << 20)
        # 404, 403: not passed on, or not known there: nothing was done. 502: the link itself; is it only this request?
        if e.code in (403, 404) or (e.code == 502 and not link_works()):
            return _open(request, timeout=timeout)
        raise urllib.error.HTTPError(request.full_url, e.code, said[:300].decode("utf-8", "replace") or e.reason, e.headers,
                                     io.BytesIO(said)) from None
    except urllib.error.URLError as e:
        if isinstance(e.reason, ConnectionRefusedError):        # no link service here
            return _open(request, timeout=timeout)
        raise
