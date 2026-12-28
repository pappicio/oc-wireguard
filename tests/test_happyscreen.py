"""Users on and off, who is connected, and the page of the touchscreen.   python3 -I tests/test_happyscreen.py BINARY
BINARY is built with a WireGuard that is not there:
gcc -pthread -o /tmp/ocwg src/*.c tests/wg_stub.c -lm -Wl,--wrap=wg_add_device,--wrap=wg_del_device,--wrap=wg_set_device,--wrap=wg_get_device,--wrap=ioctl,--wrap=syscall"""
import json, os, signal, subprocess, sys, tempfile, threading, time, urllib.error, urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
bad, PORT = [], 18792
screen = {"agent": None, "ask": [], "answers": [], "links": 0}


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "   %s" % (detail,)))
    if not ok: bad.append(name)


def wait(test, seconds=9):
    end = time.time() + seconds
    while time.time() < end and not test(): time.sleep(0.05)
    return test()


class Moon(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def frame(self):
        head = self.rfile.read(2); size = head[1] & 0x7F
        size = int.from_bytes(self.rfile.read(2), "big") if size == 126 else size
        mask = self.rfile.read(4)
        if head[0] & 15 != 1: self.rfile.read(size); return self.frame()
        return json.loads(bytes(b ^ mask[k & 3] for k, b in enumerate(self.rfile.read(size))))
    def tell(self, message):
        raw = json.dumps(message).encode()
        self.wfile.write(b"\x81" + (bytes([len(raw)]) if len(raw) < 126 else b"\x7e" + len(raw).to_bytes(2, "big")) + raw); self.wfile.flush()
    def do_GET(self):
        self.send_response(101); self.end_headers(); self.close_connection = True
        screen["agent"] = self.frame()["params"]; screen["links"] += 1; me = screen["links"]
        self.tell({"jsonrpc": "2.0", "result": {"connection_id": 1}, "id": 1})
        while screen["links"] == me:
            if screen["ask"]:
                self.tell(dict(screen["ask"].pop(0), jsonrpc="2.0", id=77)); screen["answers"].append(self.frame())
            time.sleep(0.02)


moon = ThreadingHTTPServer(("127.0.0.1", 0), Moon); threading.Thread(target=moon.serve_forever, daemon=True).start()
data, stub, oc = tempfile.mkdtemp(), tempfile.mkdtemp(), tempfile.mkdtemp()
os.makedirs(oc + "/bridge/cmd")
with open(oc + "/bridge/cmd/oc-happyscreen", "w") as f: f.write("#!/bin/sh\necho \"$*\" >> %s/pages\necho page $2\n" % stub)
os.chmod(oc + "/bridge/cmd/oc-happyscreen", 0o755)


def read(path):
    try:
        with open(path) as f: return f.read().split("\n")[:-1]
    except OSError: return []


def start():
    p = subprocess.Popen([sys.argv[1], "--data-dir", data, "--web-dir", ROOT + "/web", "--modules-dir", ROOT + "/modules", "--port", str(PORT)],
                         env=dict(os.environ, OC_DIR=oc, WG_STUB=stub, OC_MOONRAKER="http://127.0.0.1:%d" % moon.server_port), stderr=open(stub + "/log", "a"))
    wait(lambda: call("/api/whoami")[0] == 200, 20); return p


cookie = ""
def call(path, form=None, body=None):
    global cookie
    raw = json.dumps(body).encode() if body is not None else None if form is None else urllib.parse.urlencode(form).encode()
    r = urllib.request.Request("http://127.0.0.1:%d%s" % (PORT, path), raw, {"Cookie": cookie})
    try:
        with urllib.request.urlopen(r, timeout=20) as x:
            cookie = (x.headers.get("Set-Cookie") or cookie).split(";")[0]; return x.status, json.load(x)
    except urllib.error.HTTPError as e: return e.code, json.load(e)
    except OSError: return 0, {}


def touch(method, **params):
    count = len(screen["answers"]); screen["ask"].append({"method": method, "params": params})
    wait(lambda: len(screen["answers"]) > count); return screen["answers"][-1]


def user(id): return next(p for p in call("/api/status")[1]["peers"] if p["id"] == id)
def state(): return touch("state")["result"]
def allowed(): return set(read(stub + "/peers"))
def saved(): return {int(l.split("|")[0]): l.split("|") for l in read(data + "/peers")}
def traffic(**who):
    with open(stub + "/t", "w") as f: f.writelines("%s %d %d\n" % (key[int(k[1:])], *v) for k, v in who.items())
    os.replace(stub + "/t", stub + "/traffic")


# a list written by 0.6.5: six fields. The keys are true ones
KEYS = [subprocess.run([sys.executable, "-I", "-c", "import base64,os;print(base64.b64encode(os.urandom(32)).decode())"], capture_output=True, text=True).stdout.strip() for _ in range(3)]
with open(data + "/peers", "w") as f: f.writelines("%d|%s|%s|%s|1700000000|%s\n" % (i + 2, n, KEYS[i], KEYS[i], r) for i, (n, r) in enumerate([("Anna", "admin"), ("Tel Bruno", "full"), ("Carlo", "viewer")]))
key = {i + 2: k for i, k in enumerate(KEYS)}
service = start()
try:
    call("/api/setup", {"user": "me", "pass": "secret1"})
    call("/api/settings", {"port": 51820, "endpoint": "a.example", "dns": "", "sbc_host": "", "soc_ip": "192.168.1.9", "enabled": 1})
    check("users of 0.6.5: all enabled", [p["on"] for p in call("/api/status")[1]["peers"]] == [True] * 3 and allowed() == set(KEYS), call("/api/status"))
    check("needs the login", (lambda c: (globals().update(cookie=""), call("/api/screen")[0], call("/api/peer/enable", {"id": 3, "on": 0})[0], globals().update(cookie=c))[1:3])(cookie) == (401, 401))

    with urllib.request.urlopen(urllib.request.Request("http://127.0.0.1:%d/api/peer/conf?id=3" % PORT, None, {"Cookie": cookie})) as x: conf = x.read().decode()
    check("the VPN network", "Address = 10.87.92.3/32" in conf and "AllowedIPs = 10.87.92.0/24, 192.168.1.9/32" in conf and user(3)["ip"] == "10.87.92.3", conf)

    # off and on
    before = len(read(stub + "/calls"))
    check("disable", call("/api/peer/enable", {"id": 3, "on": 0})[0] == 200 and not user(3)["on"] and allowed() == {KEYS[0], KEYS[2]} and saved()[3][6] == "off")
    check("only he is touched", read(stub + "/calls")[before:] == ["remove"], read(stub + "/calls"))
    check("the role is kept", user(3)["role"] == "full" and saved()[3][5] == "full")
    service.terminate(); check("stops at once", service.wait(5) == 0); service = start(); call("/api/login", {"user": "me", "pass": "secret1"})
    check("still disabled after a restart", not user(3)["on"] and allowed() == {KEYS[0], KEYS[2]})
    call("/api/peer/role", {"id": 3, "role": "viewer"}); call("/api/settings", {"port": 51821, "endpoint": "a.example", "enabled": 1})
    check("nor do the other settings bring him back", allowed() == {KEYS[0], KEYS[2]} and saved()[3][5:] == ["viewer", "off"], saved())
    check("enable", call("/api/peer/enable", {"id": 3, "on": 1})[0] == 200 and allowed() == set(KEYS) and read(stub + "/calls")[-1] == "add")
    check("wrong requests", call("/api/peer/enable", {"id": 99, "on": 1})[0] == 404 and call("/api/peer/enable", {"id": 3})[0] == 400)

    # who is connected
    traffic(p2=(100, 30), p3=(100, 5000)); u = {p["id"]: p["connected"] for p in call("/api/status")[1]["peers"]}
    check("connected at first sight: a recent handshake", u == {2: True, 3: False, 4: False}, u)
    traffic(p2=(100, 30), p3=(300, 5000)); check("connected: bytes grow", user(3)["connected"])

    # the page
    s = call("/api/screen")[1]
    check("no page until it is wanted", s["on"] is False and s["items"] == [] and not read(stub + "/pages") and screen["agent"] is None, s)
    s = call("/api/screen", body={"on": True})[1]
    check("switched on: all the users", s["items"] == ["u2", "u3", "u4"] and wait(lambda: read(stub + "/pages") == ["--own install oc-wireguard"]), s)
    check("signed up to Moonraker", wait(lambda: screen["agent"]) and screen["agent"]["client_name"] == "oc_wireguard")
    b = touch("buttons")["result"]
    check("a switch for each", [(i["id"], i["kind"], i["text"], i["status"]) for i in b["items"]] == [("u2", "switch", "Anna", True), ("u3", "switch", "Tel Bruno", True), ("u4", "switch", "Carlo", True)], b)
    check("no key in there", not any(k in json.dumps(b) for k in KEYS))
    check("connected or not", b["status"]["u2"] == {"text": "Connected", "colour": "success"} and b["status"]["u4"]["text"] == "Offline, never seen"
          and b["line"] == {"text": "Connected now: 2 of 3", "colour": "success"} and b["values"] == {"u2": True, "u3": True, "u4": True}, b)
    r = touch("tap", id="u3", value=False)["result"]
    check("disabled from the screen", not r["values"]["u3"] and r["status"]["u3"]["text"] == "Disabled" and not user(3)["on"] and allowed() == {KEYS[0], KEYS[2]}, r)
    check("and enabled", touch("tap", id="u3", value=True)["result"]["values"]["u3"] and allowed() == set(KEYS))
    s = call("/api/screen", body={"items": ["u2", "u4"]})[1]
    check("without a tick he is not there", [i["id"] for i in touch("buttons")["result"]["items"]] == ["u2", "u4"]
          and "error" in touch("tap", id="u3", value=False) and user(3)["on"])
    check("one that does not exist", call("/api/screen", body={"items": ["u77"]})[0] == 400 and "error" in touch("tap", id="u77", value=False))
    rev = state()["rev"]; new = call("/api/peer/add", {"name": "Dora", "role": "viewer"})[1]["id"]
    check("a new user is enabled and ticked", user(new)["on"] and call("/api/screen")[1]["items"] == ["u2", "u4", "u%d" % new] and state()["rev"] != rev)
    call("/api/peer/del", {"id": new}); check("a deleted one goes", call("/api/screen")[1]["items"] == ["u2", "u4"] and "u%d" % new not in state()["values"])
    call("/api/peer/add", {"name": "Ezio", "role": "viewer"}); check("his number is used again: ticked as a new one", call("/api/screen")[1]["items"][-1] == "u%d" % new)
    traffic(p2=(100, 9999)); check("gone quiet: not connected any more", wait(lambda: state()["status"]["u2"]["text"].startswith("Offline, seen"), 60), state())
    call("/api/settings", {"port": 51821, "endpoint": "a.example", "enabled": 0})
    check("VPN off", "switched off" in state()["line"]["text"] and not state()["status"]["u2"]["text"] == "Connected")
    check("a tap meanwhile is kept for later", not touch("tap", id="u4", value=False)["result"]["values"]["u4"] and saved()[4][6] == "off")
    call("/api/settings", {"port": 51821, "endpoint": "a.example", "enabled": 1}); check("VPN on again", KEYS[2] not in allowed() and KEYS[0] in allowed())
    # both at once
    err = []
    def hammer():
        for k in range(600):
            if call("/api/peer/enable", {"id": 3, "on": k % 2})[0] != 200 or call("/api/screen")[0] != 200: err.append(k)
    t = threading.Thread(target=hammer); t.start(); n = 0
    while t.is_alive(): n += 1; "result" in touch("tap", id="u2", value=n % 2 == 0) or err.append("tap")
    check("web page and screen together", not err and n > 5, (err, n))
    s = call("/api/screen", body={"on": False})[1]; check("switched off: the page goes, the ticks stay", wait(lambda: read(stub + "/pages")[-1] == "--own remove oc-wireguard") and s["items"])
    check("files with keys only for root", all(os.stat(data + "/" + f).st_mode & 0o77 == 0 for f in ("peers", "config")))
finally:
    service.send_signal(signal.SIGTERM); service.wait(9)
    if bad: print("\n".join(read(stub + "/log")[-30:]))
print("ALL OK" if not bad else "%d FAILURES" % len(bad)); sys.exit(bool(bad))
