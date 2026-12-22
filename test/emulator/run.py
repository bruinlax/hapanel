#!/usr/bin/env python3
"""Run hapanel in esp-emu (inside the hapanel-emu image) and check a scenario. Started by test/emulator/emulate.sh.

    run.py --flash FLASH.bin --out DIR --scenario boot|update|voice [--images DIR] [--ha-state FILE] [--audio FILE]

The ESP32-P4 runs its ROM, the bootloader and the app from FLASH; an ESP32-C6 emulator runs esp_hosted's slave as the
Wi-Fi co-processor; esp-emu's dsi-view writes what the firmware sends the panel to PNG files; a register device answers
as the GT911 touch controller and another as the ES8311 codec. The USB console is this process's pipe to the P4.

Networks: Ethernet is esp-emu's user network 10.0.2.0/24 (the P4 gets 10.0.2.2; 10.0.2.1 is this container's
127.0.0.1, so a test Home Assistant sharing this network namespace is http://10.0.2.1:8123). The device's network
console (3232) and web page (80) are forwarded to 127.0.0.1:3232 and 127.0.0.1:8080. Wi-Fi is the C6's link to
esp-emu's soft AP (SSID "myssid") on 10.0.3.0/24.

Scenarios:
  boot    no network settings: the setup screen; then Wi-Fi from the USB console; the status screen; STATUS.
  update  factory -> update A (ota_0, confirms) -> update B (ota_1, confirms) -> GOBACK (ota_0) -> a probe that never
          confirms (ota_1) -> back to ota_0 by itself.
  voice   sign in to the test Home Assistant through the device's own page (OAuth, as a phone would), then the
          spoken "Jarvis" turns from --audio; SAY and PLAY; the speaker output is recorded and checked.
Writes DIR/p4.log, DIR/c6.log, DIR/frame-*.png, DIR/result.json. Exit 0 when every step passed.
"""
import argparse, hashlib, hmac, http.cookiejar, json, os, re, select, socket, struct, subprocess, sys, threading, time, urllib.error, urllib.parse, urllib.request, wave
from pathlib import Path

GT911 = "0:0x5d,width=2,fill=0,reg=0x8140=0x39,reg=0x8141=0x31,reg=0x8142=0x31"
ES8311 = "0:0x18,width=1,fill=0"
PANIC = re.compile(r"abort\(\) was called|Guru Meditation|ESP_ERROR_CHECK failed|Backtrace:")
SSID, PASSWORD = "myssid", "mypassword"   # esp-emu's built-in test access point


class Run:
    def __init__(self, args):
        self.args, self.out = args, args.out
        self.out.mkdir(parents=True, exist_ok=True)
        self.steps, self.t0, self.procs = [], time.time(), []
        self.log_path = self.out / "p4.log"
        self.mark = 0

    extra = ()   # more options for the P4's emulator

    # ---- processes
    def start(self, flash, audio_in=None):
        sock = Path("/tmp/hosted.sock")
        sock.unlink(missing_ok=True)
        self.procs.append(subprocess.Popen(
            ["esp-emu", "--chip", "esp32c6", "--firmware", "/opt/c6/merged_flash.bin", "--elf", "/opt/c6/network_adapter.elf",
             "--hosted", f"bridge:slave:{sock}", "--net", "user,net=10.0.3.0/24", "--wifi-ssid", SSID,
             "--wifi-password", PASSWORD], stdin=subprocess.DEVNULL, stdout=open(self.out / "c6.log", "wb"),
            stderr=subprocess.STDOUT))
        self.panel = self.out / "panel.png"
        self.procs.append(subprocess.Popen(
            [sys.executable, "/opt/esp-emu-src/tools/cosim-tcp.py", "5595", "dsi-view", "--out", str(self.panel),
             "--every", "0.5"], stdout=open(self.out / "dsi.log", "wb"), stderr=subprocess.STDOUT))
        end = time.time() + 15
        while not sock.exists() and time.time() < end:
            time.sleep(0.2)
        board = ["--i2c-dev", GT911, "--i2c-dev", ES8311, "--i2s-instance", "1", "--i2s-wav", str(self.out / "speaker.wav")]
        if audio_in:
            board += ["--i2s-wav-in", str(audio_in)]
        self.p4 = subprocess.Popen(
            ["esp-emu", "--chip", "esp32p4", "--firmware", str(flash), "--psram-size", "32M", "--hosted",
             f"bridge:host:{sock}", "--hosted-reset-gpio", "54", "--net",
             "user,net=10.0.2.0/24,hostfwd=tcp:127.0.0.1:3232-:3232,hostfwd=tcp:127.0.0.1:8080-:80",
             "--cosim-tcp", "127.0.0.1:5595", *board, *self.extra],
            stdin=subprocess.PIPE, stdout=open(self.log_path, "wb"), stderr=subprocess.STDOUT)
        self.procs.append(self.p4)

    def stop(self):
        for p in reversed(self.procs):
            p.terminate()
        for p in self.procs:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    # ---- the P4 console
    def log(self):
        try:
            return self.log_path.read_text(errors="replace")
        except FileNotFoundError:
            return ""

    def since(self):
        return self.log()[self.mark:]

    panic_from = 0   # a crash the test caused itself is before this point in the log

    def set_mark(self):
        self.mark = len(self.log())

    def wait(self, pattern, timeout, after_mark=True):
        rx = re.compile(pattern, re.M)
        end = time.time() + timeout
        while time.time() < end:
            base = self.mark if after_mark else 0
            m = rx.search(self.log()[base:])
            if m:
                if after_mark:
                    self.mark = base + m.end()   # the next wait starts after this line
                return m
            if PANIC.search(self.log()[self.panic_from:]):
                raise Failure("panic")
            if self.p4.poll() is not None:
                raise Failure("emulator exited")
            time.sleep(0.5)
        raise Failure(f"timeout waiting for /{pattern}/")

    def usb(self, line, reply=r"^(OK|ERR|KEY|\{).*$", timeout=60):
        self.set_mark()
        self.p4.stdin.write(line.encode() + b"\n")
        self.p4.stdin.flush()
        return self.wait(reply, timeout).group(0).strip()

    def status(self):
        for more in (2, 1, 0):   # while it starts, a log line can land in the middle of this one
            try:
                return json.loads(self.usb("STATUS", r"^\{\"type\":\"hapanel\".*$"))
            except ValueError:
                if not more:
                    raise

    def frame(self, name):
        time.sleep(1.5)   # a fresh capture after the last change
        for _ in range(20):   # dsi-view rewrites the file in place; skip a half-written one
            data = self.panel.read_bytes() if self.panel.exists() else b""
            if data.startswith(b"\x89PNG") and data.endswith(b"IEND\xaeB`\x82"):
                (self.out / f"frame-{name}.png").write_bytes(data)
                return
            time.sleep(0.2)

    # ---- bookkeeping
    def step(self, name, fn):
        t = time.time()
        try:
            detail = fn()
            self.steps.append({"step": name, "ok": True, "s": round(time.time() - t, 1), "detail": detail})
            print(f"PASS {name} ({time.time() - t:.0f} s) {detail if detail is not None else ''}", flush=True)
            return detail
        except Failure as e:
            self.steps.append({"step": name, "ok": False, "s": round(time.time() - t, 1), "detail": str(e)})
            print(f"FAIL {name}: {e}", flush=True)
            raise


class Failure(Exception):
    pass


def check(cond, msg):
    if not cond:
        raise Failure(msg)


# ---------------------------------------------------------------- network console (the same as tools/update.py)
def net_console(key, commands, timeout=30, raw=False):
    """Commands over the network console, signed as tools/update.py signs them. raw=True sends them as given
    (to prove that unsigned or replayed lines are refused)."""
    s = socket.create_connection(("127.0.0.1", 3232), timeout=timeout)
    f = s.makefile("rwb")
    nonce = bytes.fromhex(f.readline().decode().split()[1])
    f.write(f"AUTH {hmac.new(key.encode(), nonce, hashlib.sha256).hexdigest()}\n".encode()); f.flush()
    check(f.readline().strip() == b"AUTHENTICATED", "network console refused the key")
    skey = hmac.new(key.encode(), b"session" + nonce, hashlib.sha256).digest()
    replies = []
    for i, c in enumerate(commands, 1):
        line = c if raw else f"{i} {hmac.new(skey, f'{i} {c}'.encode(), hashlib.sha256).hexdigest()} {c}"
        f.write(line.encode() + b"\n"); f.flush()
        replies.append(f.readline().decode().strip())
    s.close()
    return replies


def console_signing(key):
    """Signed commands work; an unsigned one, a replayed counter or a forged MAC end the session; the OpenAI base
    address cannot be changed over the network."""
    ok = net_console(key, ["HELP", "UI"])
    check(ok[0].startswith("OK commands") and ok[1].startswith("OK page"), str(ok))
    check(net_console(key, ["UI"], raw=True)[0] == "ERR unsigned-command", "an unsigned command ran")
    check(net_console(key, ["1 " + "0" * 64 + " UI"], raw=True)[0] == "ERR unsigned-command", "a forged MAC ran")
    check(net_console(key, ["AICONFIG base https://attacker.example/v1"])[0] == "ERR base-only-from-usb",
          "the OpenAI address changed over the network")
    return "signed ok; unsigned, forged and base change refused"


def boot_ok(r, slot, version, timeout=600):
    m = r.wait(r"^hapanel (\S+) booted from (\S+)", timeout)
    check(m.group(1) == version and m.group(2) == slot, f"booted {m.group(1)} from {m.group(2)}")
    r.wait(r"^hapanel ready", 120)


def started(r, version):
    """The first start of a flash image: ota_0, or factory for images made before there was a factory image of its own.
    r.slots: where the first and the second update go from there."""
    got, slot = r.wait(r"^hapanel (\S+) booted from (\S+)", 600).groups()
    check(got == version and slot in ("factory", "ota_0"), f"booted {got} from {slot}")
    r.slots = ("ota_0", "ota_1") if slot == "factory" else ("ota_1", "ota_0")
    r.wait(r"^hapanel ready", 120)
    return slot


def full_app(flash):
    """The full image in a flash image, with what follows it: in ota_0, or in factory when that slot is empty."""
    return flash[0x320000:0x920000] if flash[0x320000:0x320001] == b"\xe9" else flash[0x20000:0x320000]


def wait_status(r, pred, what, timeout):
    end = time.time() + timeout
    while time.time() < end:
        s = r.status()
        if pred(s):
            return s
        time.sleep(5)
    raise Failure(f"timeout: {what}; last {json.dumps(s)[:300]}")


# ---------------------------------------------------------------- scenarios
def load_average():
    try:
        return open("/proc/loadavg").read().split()[0]
    except OSError:
        return "?"


def join_wifi(r, timeout=300):
    """Wi-Fi from the USB console, tried twice. The emulated handshake and DHCP are timing-sensitive: on a loaded
    machine the firmware's own join can time out ("No answer from the network") although nothing is wrong with it.
    The second failure is reported as a failure, with the reason the firmware gave and the machine's load."""
    tries = int(os.environ.get("JOIN_TRIES", 2))
    for attempt in range(1, tries + 1):
        r.usb(f"WIFI {SSID.encode().hex()} {PASSWORD.encode().hex()}")
        end = time.time() + timeout
        s = r.status()
        while time.time() < end:
            s = r.status()
            if s["wifi"]["state"] == "connected":
                return s
            if s["wifi"]["join"] == "failed":
                break
            time.sleep(5)
        why = s["wifi"].get("join_message") or s["wifi"].get("detail") or "no connection in time"
        if attempt < tries:
            print(f"RETRY Wi-Fi join: {why} (load average {load_average()})", flush=True)
            time.sleep(5)
    raise Failure(f"Wi-Fi not joined after {tries} tries: {why} (load average {load_average()})")


def scenario_boot(r, a):
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    r.step("setup hotspot without Wi-Fi settings", lambda: r.wait(r"^NET setup hotspot (\S+) at 192.168.4.1", 180, False).group(0))
    r.step("status screen drawn", lambda: r.wait(r"^UI ready", 120, False) and None)
    r.frame("setup")
    s = r.status()
    r.step("STATUS without secrets", lambda: (check(s["type"] == "hapanel" and s["partition"] in ("factory", "ota_0"), str(s)),
                                             check(PASSWORD not in json.dumps(s), "password in STATUS"), s["wifi"])[2])
    s = r.step("joins Wi-Fi from the USB console", lambda: join_wifi(r)["wifi"])
    WEB.r = r
    # F1: nobody asked for a code yet, so there is none to guess (it used to be made whenever the screen refreshed).
    r.step("no code until someone asks at the panel; Show code makes one", lambda: (
        check(not re.search(r"WEB new code", r.log()), "a code was made without a touch"),
        check("no code to enter" in Web().login("123456"), "a code existed without anyone asking for one"),
        r.usb("OPEN ha"), tap(r, 850, 504), r.wait(r"^WEB new code shown on the panel", 20, after_mark=False).group(0))[2])
    r.frame("signin-code")
    r.step("setup page: the code first, then forms with a session", lambda: web_guard(r))
    r.step("setup page served", lambda: (lambda b: (check("Connect to Home Assistant" in b and "/profile/security" in b, b[:200]), "ok")[1])(
        WEB.get()))
    r.frame("signin")
    r.step("a token check does not hold the web server", lambda: token_job_nonblocking(r))
    r.step("no Wi-Fi password in the log", lambda: check(PASSWORD not in r.log(), "password logged") or "ok")
    r.step("no voice card at startup", lambda: check("UI voice card" not in r.log(), "a voice card showed with no turn") or "none")


def send_update(r, key, image):
    r.set_mark()   # the next boot is after this
    out = subprocess.run([sys.executable, "/repo/tools/update.py", "update", str(image), "--host", "127.0.0.1",
                          "--key-file", "/tmp/console.key"], capture_output=True, text=True, timeout=1800)
    (r.out / "update.log").open("a").write(out.stdout + out.stderr)
    check(out.returncode == 0 and "COMMITTED" in out.stdout, (out.stdout + out.stderr)[-300:])
    return out.stdout.strip().splitlines()[-2]


def scenario_update(r, a):
    imgs = {p.name: p for p in a.images.iterdir()}
    A, B, P = (imgs[n] for n in a.sequence.split(","))
    va, vb, vp = (re.search(r"v(\d+\.\d+\.\d+)", x.name).group(1) for x in (A, B, P))
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    one, two = r.slots
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    join_wifi(r)
    r.step(f"update to {va} over the network console", lambda: send_update(r, key, A))
    r.step(f"{va} boots from {one} and confirms", lambda: (boot_ok(r, one, va),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"update to {vb}", lambda: send_update(r, key, B))
    r.step(f"{vb} boots from {two} and confirms", lambda: (boot_ok(r, two, vb),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.frame("after-update")
    s = r.status()
    r.step(f"{vb} keeps the Wi-Fi network stored by {va}", lambda: (lambda w: (check(w.get("saved", 1) >= 1, str(w)), w)[1])(
        wait_status(r, lambda s: s["wifi"]["state"] == "connected", "Wi-Fi rejoined", 300)["wifi"]))
    r.step("STATUS names the previous firmware", lambda: (check(s["previous"] == {"partition": one, "version": va},
                                                                str(s["previous"])), s["previous"])[1])
    r.step("network console: every command signed", lambda: console_signing(key))
    r.step("network console: a trickling client is dropped after 5 s", lambda: console_deadline(key))
    r.step("a refused image: bad signature", lambda: bad_signature(r, key, B))
    r.step("a refused image: announced SHA-256 does not match", lambda: wrong_sha(r, key, B))
    r.step("a refused image is never selectable: no previous firmware, GOBACK refused", lambda: (
        check(r.status()["previous"] == {"partition": "", "version": ""}, str(r.status()["previous"])),
        check(net_console(key, ["GOBACK"])[0] == "ERR no-previous-firmware", "GOBACK went somewhere"))[1] or "ok")
    r.step(f"update to {va} again ({one})", lambda: send_update(r, key, A))
    r.step(f"{va} boots from {one} and confirms", lambda: (boot_ok(r, one, va),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"GOBACK from {va} to {vb}, which confirms again", lambda: (r.usb("GOBACK"), boot_ok(r, two, vb),
                                                                   r.wait(r"UPDATE confirmed valid", 240).group(0))[0])
    r.step("GOBACK over the network console", lambda: (r.set_mark(), net_console(key, ["GOBACK"])[0])[1])
    r.step(f"back on {va} ({one}), confirms", lambda: (boot_ok(r, one, va),
                                                      r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"GOBACK from {va} to {vb} again, which confirms", lambda: (r.usb("GOBACK"), boot_ok(r, two, vb),
                                                                   r.wait(r"UPDATE confirmed valid", 240).group(0))[0])
    r.step(f"three crashes soon after starting: back to {va} by itself", lambda: crash_loop(r, va, one))
    r.step(f"update to {vp} (a probe that never confirms)", lambda: send_update(r, key, P))
    r.step(f"{vp} boots pending verification", lambda: (
        check(r.wait(r"^hapanel (\S+) booted from (\S+)", 600).groups() == (vp, two), "wrong image booted"),
        r.wait(r"pending verification", 60).group(0), r.wait(r"^hapanel ready", 120))[1])
    r.step("the probe gives up and the device returns by itself",
           lambda: (r.wait(r"UPDATE not confirmed after", 400).group(0), boot_ok(r, one, va))[0])
    s = r.status()
    r.step(f"running {va} from {one}, valid", lambda: (check(s["version"] == va and s["partition"] == one and
                                                            s["ota_state"] == "valid", str(s)), s["ota_state"])[1])


def bad_signature(r, key, image):
    data = bytearray(image.read_bytes())
    data[1000] ^= 0xFF                            # one changed byte in the app; the signature no longer matches
    bad = Path("/tmp/bad-signed.bin")
    bad.write_bytes(bytes(data))
    out = subprocess.run([sys.executable, "/repo/tools/update.py", "update", str(bad), "--host", "127.0.0.1",
                          "--key-file", "/tmp/console.key"], capture_output=True, text=True, timeout=1800)
    check(out.returncode != 0 and "signature-invalid" in out.stdout + out.stderr, (out.stdout + out.stderr)[-300:])
    return "ERR signature-invalid"


def wrong_sha(r, key, image):
    out = subprocess.run([sys.executable, "/repo/tools/update.py", "update", str(image), "--host", "127.0.0.1",
                          "--key-file", "/tmp/console.key", "--wrong-sha"], capture_output=True, text=True, timeout=1800)
    check(out.returncode != 0 and "sha256-mismatch" in out.stdout + out.stderr, (out.stdout + out.stderr)[-300:])
    return "ERR sha256-mismatch"


def crash_loop(r, back_to, slot):
    boots = r.status()["rtc_boots"]
    for n in (1, 2, 3):
        if n > 1:   # the first time it is up already
            r.wait(r"^hapanel ready", 180)
            now = r.status()["rtc_boots"]
            check(now == boots + n - 1, f"rtc_boots {now} after {n - 1} crashes (was {boots}): RTC memory not kept")
        time.sleep(5)
        r.set_mark()
        r.panic_from = 1 << 40   # this crash is the test's own
        r.usb("CRASHTEST", r"^OK crashing")
        r.wait(r"^hapanel (\S+) booted from (\S+)", 180)
        r.panic_from = r.mark
        if n < 3:
            r.wait(rf"UPDATE crash {n} in a row", 60)
    r.wait(r"UPDATE crash loop: going back to", 60)
    boot_ok(r, slot, back_to)
    r.wait(r"UPDATE confirmed valid", 240)   # until then a new update is refused
    return f"back on {back_to}"


def sign_in(r, a):
    st = json.loads(a.ha_state.read_text())
    web_signin(r)
    location = WEB.redirect("/ha", {"url": "http://10.0.2.1:8123"})
    q = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(location).query))
    check(location.startswith("http://10.0.2.1:8123/auth/authorize?") and q["client_id"] == "http://10.0.2.2/"
          and q["redirect_uri"] == "http://10.0.2.2/auth/callback", location)

    def post(path, body):
        req = urllib.request.Request("http://127.0.0.1:8123" + path, data=json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
        return json.loads(urllib.request.urlopen(req, timeout=30).read())
    # What the browser does on Home Assistant's sign-in page.
    flow = post("/auth/login_flow", {"client_id": q["client_id"], "handler": ["homeassistant", None],
                                     "redirect_uri": q["redirect_uri"]})
    res = post(f"/auth/login_flow/{flow['flow_id']}", {"client_id": q["client_id"], "username": st["username"],
                                                        "password": st["password"]})
    check(res.get("type") == "create_entry", str(res)[:200])
    cb = f"/auth/callback?code={urllib.parse.quote(res['result'])}&state={urllib.parse.quote(q['state'])}"
    browser = Web()   # a fresh browser: the session cookie does not come along on Home Assistant's redirect
    body = browser.get(cb)
    for _ in range(30):   # the exchange runs in a job; the result page reloads itself until it is done
        if "Signing in" not in body:
            break
        time.sleep(1)
        body = browser.get("/auth/result")
    check("Signed in. The panel" in body, body[-300:])
    replay = browser.get(cb)
    for _ in range(30):
        if "Signing in" not in replay:
            break
        time.sleep(1)
        replay = browser.get("/auth/result")
    check("Signed in. The panel" not in replay, "the device accepted the same sign-in twice")
    return "authorization code exchanged"


def tts_url(a, text, fmt="wav"):
    """A WAV (or an MP3) on the test Home Assistant (a TTS proxy link, which needs no sign-in), as the device reaches
    it. Home Assistant converts Piper's speech to MP3 with its own ffmpeg: generated audio, nothing from elsewhere."""
    st = json.loads(a.ha_state.read_text())
    options = {"preferred_format": fmt, "preferred_sample_rate": 22050} if fmt == "wav" else {"preferred_format": fmt}
    body = {"engine_id": st["tts"], "message": text, "language": "en_US", "options": options}
    req = urllib.request.Request("http://127.0.0.1:8123/api/tts_get_url", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json", "Authorization": f"Bearer {st['token']}"})
    path = json.loads(urllib.request.urlopen(req, timeout=60).read())["path"]
    return "http://10.0.2.1:8123" + path


def wav_level(path):
    """Seconds of the recorded speaker output louder than about -24 dBFS (esp-emu records the I2S transmitter)."""
    with wave.open(str(path)) as w:
        n, ch = w.getnframes(), w.getnchannels()
        data = w.readframes(n)
        rate = w.getframerate()
    samples = struct.unpack(f"<{len(data) // 2}h", data[: len(data) // 2 * 2])
    loud = sum(1 for x in samples if abs(x) > 2000) / max(1, ch)
    return loud / rate


def scenario_voice(r, a):
    r.start(a.flash, a.audio)
    r.step("boots", lambda: started(r, a.version))
    r.usb(f"WIFI {SSID.encode().hex()} {PASSWORD.encode().hex()}")
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF")
    r.frame("wake-off")
    r.step("sign in through the device page (OAuth)", lambda: sign_in(r, a))
    r.step("connected to Home Assistant", lambda: wait_status(r, lambda s: s["ha"]["state"] == "connected",
                                                              "HA connected", 180)["ha"])
    r.frame("connected")
    r.step("SAY through Home Assistant TTS", lambda: (r.usb("SAY The panel can speak."),
                                                      r.wait(r"^SAY spoken$", 300).group(0))[1])
    r.step("PLAY a WAV URL", lambda: (r.usb("PLAY " + tts_url(a, "Playing a link.")),
                                      r.wait(r"^PLAY done.*$", 120).group(0))[1])
    r.step("TONES", lambda: (r.usb("TONES"), r.wait(r"^PLAY tones done", 120).group(0))[1])
    r.step("PLAY an MP3 URL, decoded as it downloads", lambda: (
        r.usb("PLAY " + tts_url(a, "This sentence arrives as an MP3 file.", "mp3")),
        r.wait(r"^PLAY mp3 \d+ Hz, \d channel\(s\)$", 120).group(0),
        r.wait(r"^PLAY done: [1-9]\d* ms of mp3, first sound after \d+ ms$", 120).group(0))[1:])
    long_mp3 = tts_url(a, "This is a long sentence that keeps going, so that there is time to stop it before it "
                          "ends. It goes on, and on, and on, about nothing in particular, for quite a while.", "mp3")
    r.step("STOP ends what plays", lambda: (
        r.usb("PLAY " + long_mp3), r.wait(r"^PLAY mp3 ", 120).group(0), time.sleep(1.5), r.usb("STOP"),
        r.wait(r"^PLAY done \(stopped\): \d+ ms of mp3, .*$", 10).group(0))[-1])
    # Privacy: with the screen turned off (as Home Assistant's "screen" switch does), recording lights it again so
    # the recording indicator is seen.
    r.usb("SCREEN OFF")
    r.step("screen off from Home Assistant: dark", lambda: wait_status(
        r, lambda s: s["clock"]["backlight"] == 0, "backlight 0", 10)["clock"])
    r.usb("WAKE ON")
    r.set_mark()
    m = r.step("wake word heard", lambda: r.wait(r"^VOICE wake word detected", 900).group(0))
    r.step("recording while the screen is off: lit, indicator visible", lambda: r.wait(
        r"^SCREEN backlight 30$", 20).group(0))
    r.frame("recording")
    r.step("voice turn completes", lambda: r.wait(r"^VOICE turn(:| failed).*$", 600).group(0))
    r.usb("SCREEN ON")
    r.step("the answer was played", lambda: r.wait(r"^VOICE answer spoken.*$", 300).group(0))
    s = r.status()
    r.frame("answered")
    r.step("transcript and answer shown, timings in STATUS", lambda: (
        check(s["voice"]["last"]["heard_chars"] > 0 and s["voice"]["last"]["answer_chars"] > 0 and
              s["voice"]["last"]["done_ms"] > 0, str(s["voice"])), s["voice"]["last"])[1])
    r.step("no transcript or answer text in the log", lambda: check(
        not re.search(r"what time", r.log(), re.I), "transcript in the log") or "ok")

    # A Home Assistant whose voice assistant has no speech-to-text: the failure is said in plain words.
    st = json.loads(a.ha_state.read_text())
    replies = ha_ws(st["token"], [
        {"type": "assist_pipeline/pipeline/create", "name": "No speech to text", "language": "en",
         "conversation_engine": "conversation.home_assistant", "conversation_language": "en", "stt_engine": None,
         "stt_language": None, "tts_engine": None, "tts_language": None, "tts_voice": None,
         "wake_word_entity": None, "wake_word_id": None},
        {"type": "assist_pipeline/pipeline/list"}])
    no_stt = replies[0]["result"]["id"]
    preferred = replies[1]["result"]["preferred_pipeline"]
    ha_ws(st["token"], [{"type": "assist_pipeline/pipeline/set_preferred", "pipeline_id": no_stt}])
    try:
        r.step("no speech-to-text in Home Assistant: said in plain words", lambda: (r.usb("ASK"), r.wait(
            r"^VOICE turn failed: Home Assistant has no speech-to-text set up \| (stt-provider-missing|validation-error)$", 120).group(0))[1])
        r.frame("no-stt")
        r.step("STATUS carries the words and Home Assistant's code", lambda: (lambda v: (check(
            v["error"] == "Home Assistant has no speech-to-text set up" and v["error_code"] in ("stt-provider-missing", "validation-error"), str(v)),
            v)[1])(r.status()["voice"]["last"]))
    finally:
        ha_ws(st["token"], [{"type": "assist_pipeline/pipeline/set_preferred", "pipeline_id": preferred},
                            {"type": "assist_pipeline/pipeline/delete", "pipeline_id": no_stt}])


def ha_ws(token, messages, host="127.0.0.1", port=8123):
    """A minimal websocket client for the test Home Assistant (this container shares its network): authenticate,
    send each message, return each reply."""
    import base64, os
    sock = socket.create_connection((host, port), timeout=30)
    key = base64.b64encode(os.urandom(16)).decode()
    sock.sendall((f"GET /api/websocket HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
    f = sock.makefile("rb")
    while f.readline() not in (b"\r\n", b""):
        pass

    def send(obj):
        data = json.dumps(obj).encode()
        mask = os.urandom(4)
        head = b"\x81" + (bytes([0x80 | len(data)]) if len(data) < 126 else b"\xfe" + struct.pack(">H", len(data)))
        sock.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv():
        b0, b1 = f.read(2)
        n = b1 & 0x7f
        if n == 126:
            n = struct.unpack(">H", f.read(2))[0]
        elif n == 127:
            n = struct.unpack(">Q", f.read(8))[0]
        return json.loads(f.read(n))

    recv()   # auth_required
    send({"type": "auth", "access_token": token})
    check(recv()["type"] == "auth_ok", "test Home Assistant refused the token")
    out = []
    for i, m in enumerate(messages, 1):
        send({"id": i, **m})
        while True:
            reply = recv()
            if reply.get("id") == i and reply.get("type") == "result":
                check(reply.get("success"), f"{m['type']}: {reply}")
                out.append(reply)
                break
    sock.close()
    return out


class Web:
    """The setup page as a phone uses it: the code the panel shows, a session cookie, the form token in every form,
    POSTs from the page's own origin. Redirects are followed (cookie kept); after /token and Test again the page
    reloads itself until the outcome is known, and so does this."""
    BASE = "http://127.0.0.1:8080"   # forwarded to the panel's port 80
    HOST = "10.0.2.2"                 # the panel's own address: the page answers to no other Host
    ORIGIN = "http://10.0.2.2"
    r = None

    def __init__(self):
        self.jar = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar))
        self.csrf = ""

    def _open(self, req, opener=None):
        try:
            b = (opener or self.opener).open(req, timeout=90).read().decode()
        except urllib.error.HTTPError as e:
            if e.code in (301, 302, 303):
                raise
            b = e.read().decode()
        m = re.search(r"name=csrf value=([0-9a-f]{32})", b)
        if m:
            self.csrf = m.group(1)
        return b

    def get(self, path="/", host=HOST):
        return self._open(urllib.request.Request(self.BASE + path, headers={"Host": host}))

    def login(self, code=None):
        if code is None:
            code = self.r.usb("WEBCODE", r"^(OK code \d{6}|ERR.*)$").split()[-1]
        return self.post("/login", {"code": code}, csrf=False)

    def request(self, path, fields, csrf=True, origin=ORIGIN, host=HOST):
        if csrf:
            fields = {**fields, "csrf": self.csrf}
        return urllib.request.Request(self.BASE + path, data=urllib.parse.urlencode(fields).encode(),
                                      headers={"Host": host, **({"Origin": origin} if origin else {})})

    def post(self, path, fields, csrf=True, origin=ORIGIN, host=HOST):
        b = self._open(self.request(path, fields, csrf, origin, host))
        end = time.time() + 30
        while "Checking the connection" in b and time.time() < end:
            time.sleep(1)
            b = self.get()
        return b

    def redirect(self, path, fields):
        """POST and return the Location of the redirect (not followed)."""
        class NoRedirect(urllib.request.HTTPRedirectHandler):
            def redirect_request(self, *x):
                return None
        opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar), NoRedirect)
        try:
            self._open(self.request(path, fields), opener)
        except urllib.error.HTTPError as e:
            check(e.code == 303, f"device answered {e.code}")
            return e.headers["Location"]
        raise Failure("no redirect from the device page")


WEB = Web()


def page_post(path, fields):
    return WEB.post(path, fields)


def page_get():
    return WEB.get()


def web_signin(r):
    WEB.r = r
    b = WEB.login()
    check("name=csrf" in b and "Connect to" in b, b[-400:])
    return "signed in with the panel's code"


def web_guard(r):
    """Nothing but the code page without the code; no code exists until asked for in person; forms need the session,
    its form token, the page's origin and the panel's own Host; wrong codes are slowed and locked out without
    taking the code from its owner; the QR link fills the code in but does not sign in."""
    WEB.r = r
    anon = Web()
    b = anon.get()
    check("Enter the code shown on the panel" in b and SSID not in b and "Connect to" not in b and "name=token" not in b,
          b[-400:])
    b = anon.post("/token", {"url": "http://10.66.0.1:8123", "token": "x" * 40}, csrf=False)
    check("Enter the code shown on the panel" in b, "a form was accepted without the code")
    check(r.status()["ha"]["state"] == "not-signed-in", "Home Assistant changed without the code")
    # F1: another host name (DNS rebinding) gets nothing, not even the code page.
    for host in ("attacker.example", "10.0.2.2.attacker.example"):
        try:
            b = anon.get("/", host=host)
        except urllib.error.HTTPError as e:
            b = e.read().decode()
        check("by the panel's address" in b and "Enter the code" not in b, f"Host {host} was served")
    # F8: the network console cannot make or show a code.
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    check(net_console(key, ["WEBCODE"])[0] == "ERR usb-only", "WEBCODE answered over the network")
    code = r.usb("WEBCODE", r"^OK code \d{6}$").split()[-1]
    wrong = f"{(int(code) + 1) % 1000000:06d}"
    t = time.time()
    check("not the code on the panel" in anon.login(wrong), "a wrong code was accepted")
    check(time.time() - t < 2, "a wrong code held the web server")   # F2: no sleeping in the handler
    check("Wait a second" in anon.login(wrong), "a second wrong try came at once")
    time.sleep(1.2)
    b = WEB.login(code)
    check("name=csrf" in b and "Connect to" in b, b[-400:])
    again = anon.login(code)
    check("expired or was used" in again and "name=csrf" not in again, "a code worked twice")
    b = WEB.post("/assistant", {"use": "ha"}, csrf=False)
    check("did not come from this page" in b, "a form without the form token was accepted")
    r.set_mark()
    b = WEB.post("/assistant", {"use": "ha"}, origin="http://attacker.example")
    check("did not show that this form came from the panel" in b, "a form from another origin was accepted")
    r.wait(r'^WEB refused a form: not from this page \(Origin "http://attacker.example".*$', 10)
    # A sign-in whose Origin is "null" (what browsers send under Referrer-Policy: no-referrer) is refused in its own
    # words, not as an empty form, and the page tells browsers to send their real Origin.
    nb = Web().post("/login", {"code": "000000"}, csrf=False, origin="null")
    check("did not show that this came from the panel" in nb, nb[-300:])
    r.wait(r'^WEB refused a sign-in: not from this page \(Origin "null".*$', 10)
    try:
        b = WEB.post("/assistant", {"use": "ha"}, origin="http://attacker.example", host="attacker.example")
    except urllib.error.HTTPError as e:
        b = e.read().decode()
    check("by the panel's address" in b, "a form for another host name was accepted")
    b = WEB.post("/assistant", {"use": "ha"})
    check("Home Assistant now answers" in b, b[-300:])
    # Five wrong codes lock guessing out (the right code too) without ending the code; a touch gives a usable one.
    new = r.usb("WEBCODE", r"^OK code \d{6}$").split()[-1]
    for i in range(5):
        b = anon.login(f"{(int(new) + 1 + i) % 1000000:06d}")
        time.sleep(1.1)
    check("Too many wrong codes. Wait 1 minute" in b, b[-300:])
    check("Too many wrong codes" in anon.login(new), "the right code worked during the lockout")
    # F2: the QR link (and an <img> on another site) fills the code in, it does not sign in or use the code up.
    link = Web()
    code = r.usb("WEBCODE", r"^OK code \d{6}$").split()[-1]   # a touch: a fresh code, the lockout over
    b = link.get(f"/?code={code}")
    check(f"value='{code}'" in b and "name=csrf" not in b, "the QR link signed in by itself")
    b = link.post("/login", {"code": code}, csrf=False)
    check("name=csrf" in b and "Connect to" in b, "the code from the QR link did not work")
    check("Enter the code shown on the panel" in WEB.get(), "the earlier session stayed open")
    WEB.jar, WEB.opener, WEB.csrf = link.jar, link.opener, link.csrf
    return "no code until asked; Host, session, form token, origin, pace and lockout enforced"


def console_deadline(key):
    """F5: a client that trickles a byte now and then cannot hold the challenge phase past 5 s."""
    s = socket.create_connection(("127.0.0.1", 3232), timeout=30)
    s.recv(100)   # NONCE ...
    t = time.time()
    closed = False
    for _ in range(15):
        try:
            s.sendall(b"A")
        except OSError:
            closed = True
            break
        r, _, _ = select.select([s], [], [], 1.0)
        if r:   # "ERR authentication" and the end of the connection
            closed = True
            break
    held = time.time() - t
    s.close()
    check(closed and held < 8, f"the console was held {held:.0f} s")
    check(net_console(key, ["HELP"])[0].startswith("OK commands"), "the console did not come back")
    return f"dropped after {held:.0f} s"


def slow_server(port, delay):
    """A Home Assistant that takes delay seconds to answer anything (in this container, 10.0.2.1 to the panel)."""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", port))
    srv.listen(4)
    def serve():
        while True:
            c, _ = srv.accept()
            threading.Thread(target=lambda c=c: (time.sleep(delay), c.close()), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()


def token_job_nonblocking(r):
    """F7: checking a token waits on Home Assistant in a job, not in the web server: the page still answers.
    (A slow server, not an absent address: the emulator's network stalls whole while it connects to one.)"""
    slow_server(18999, 25)
    def timed(what, fn):
        t = time.time()
        try:
            v = fn()
        except Exception as e:
            raise Failure(f"{what}: {e!r} after {time.time() - t:.1f} s")
        return v, time.time() - t
    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *x):
            return None
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(WEB.jar), NoRedirect)
    def post():
        try:
            opener.open(WEB.request("/token", {"url": "http://10.0.2.1:18999", "token": "x" * 60}), timeout=10)
        except urllib.error.HTTPError as e:
            return e.code
    code, took = timed("POST /token", post)
    check(code == 303 and took < 5, f"POST /token answered {code} after {took:.1f} s")
    _, took = timed("another visitor's page", lambda: urllib.request.urlopen(urllib.request.Request(
        WEB.BASE + "/", headers={"Host": WEB.HOST}), timeout=10).read())
    check(took < 3, f"the web server took {took:.1f} s during the token check")
    b, took = timed("the signed-in page", lambda: WEB.get())
    check("Checking the connection" in b or "could not reach" in b, b[-300:])
    end = time.time() + 60
    while "Checking the connection" in b and time.time() < end:
        time.sleep(1)
        b = WEB.get()
    check("could not reach Home Assistant" in b, b[-300:])
    return "page answered during the check; then the outcome"


def tap(r, x, y, page=None, timeout=20):
    r.usb(f"TAP {x} {y}")
    if page:
        end = time.time() + timeout
        while time.time() < end:
            if r.usb("UI", r"^OK page \S+$") == f"OK page {page}":
                return page
            time.sleep(1)
        raise Failure(f"tap {x},{y} did not open {page}")


def open_settings(r, section="panel"):
    r.usb(f"OPEN settings {section}")
    return tap(r, 1000, 590, "settings")   # an empty corner


def scenario_panel(r, a):
    """The token sign-in from the phone page, and Wi-Fi from the touch screen."""
    st = json.loads(a.ha_state.read_text())
    token = st["token"]
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    join_wifi(r)
    web_signin(r)
    body = WEB.get()
    (r.out / "page.html").write_text(body)   # emulate.sh runs paste_check.js on it
    r.step("phone page offers the token route first", lambda: check(
        body.index("Open my Home Assistant profile") < body.index("Sign in in the browser") and "name=token" in body and "/profile/security" in body, body[:300]) or "ok")
    r.step("token: unreachable address explained", lambda: (lambda b: (check("could not reach" in b, b[-400:]), "ok")[1])(
        page_post("/token", {"url": "http://10.0.2.1:9", "token": token})))
    r.step("token: a wrong token explained", lambda: (lambda b: (check("refused that token" in b, b[-400:]), "ok")[1])(
        page_post("/token", {"url": "http://10.0.2.1:8123", "token": token[:-4] + "AAAA"})))
    r.step("token: not a token explained", lambda: (lambda b: (check("does not look like an access token" in b, b[-400:]), "ok")[1])(
        page_post("/token", {"url": "http://10.0.2.1:8123", "token": "hello there"})))
    r.step("token: pasted with spaces and line breaks, address without http:// and with a slash", lambda: (
        lambda b: (check("class='box ok' id=result>Connected to Home Assistant at http://10.0.2.1:8123 as Test. Token saved." in b
                         and token not in b, b[-600:]), "ok")[1])(
        page_post("/token", {"url": "10.0.2.1:8123/", "token": "\n  " + token + " \r\n"})))
    r.step("connected to Home Assistant with the token", lambda: wait_status(
        r, lambda s: s["ha"]["state"] == "connected" and s["ha"]["websocket"], "HA connected", 120)["ha"])
    r.frame("token-connected")
    r.step("SAY works with the token", lambda: (r.usb("SAY Connected."), r.wait(r"^SAY spoken$", 300).group(0))[1])
    r.step("once connected, the page leads with it and folds the form behind Change", lambda: (lambda b: (check(
        "Connected &middot; http://10.0.2.1:8123 &middot; as Test" in b and "<details class=box id=change>" in b and
        "Test again" in b, b[:1500]), "ok")[1])(page_get()))
    r.step("Test again reports the connection", lambda: (lambda b: (check(
        "class='box ok' id=result>Connected to Home Assistant at http://10.0.2.1:8123 as Test." in b, b[:800]), "ok")[1])(
        page_post("/hatest", {"x": "1"})))
    r.step("a wrong token while connected: red, and the form is open", lambda: (lambda b: (check(
        "class='box err' id=result>" in b and "refused that token" in b and "<details class=box id=change open>" in b,
        b[:1500]), "ok")[1])(page_post("/token", {"url": "http://10.0.2.1:8123", "token": token[:-4] + "AAAA"})))
    r.step("browser sign-in can use a different address for the phone", lambda: (lambda b: b)(
        signin_redirect()))
    r.usb("REBOOT", r"^OK.*$")
    r.set_mark()
    r.step("after a restart: still connected (token kept)", lambda: (r.wait(r"^hapanel ready", 300), wait_status(
        r, lambda s: s["ha"]["state"] == "connected", "HA connected", 240)["ha"])[1])
    r.step("token never in the log, STATUS or page", lambda: check(
        token not in r.log() and token not in json.dumps(r.status()) and
        token not in WEB.get(), "token shown") or "ok")

    # ---- Wi-Fi from the touch screen
    r.step("cog opens settings", lambda: open_settings(r))
    r.frame("settings")
    r.step("Wi-Fi row opens the list", lambda: tap(r, 600, 122, "wifi"))
    r.step("scan finds the network", lambda: r.wait(r"^NET scan: \d+ networks?", 60).group(0))
    r.frame("wifi-list")
    r.step("tap the connected network, then Forget", lambda: (tap(r, 300, 166), time.sleep(2), tap(r, 394, 373),
        wait_status(r, lambda s: s["wifi"]["saved"] == 0, "forgotten", 60)["wifi"])[3])
    time.sleep(8)
    r.usb("TAP 650 36")   # rescan button on the Wi-Fi page header
    time.sleep(10)
    r.frame("wifi-forgotten")
    r.step("tap the network: password screen", lambda: tap(r, 300, 166, "password"))
    r.frame("password")
    r.step("a wrong password: plain feedback", lambda: (r.usb("TYPE " + b"wrongpass123".hex()), tap(r, 830, 124, "wifi"),
        wait_status(r, lambda s: s["wifi"]["join"] == "failed", "join failed", 90)["wifi"]["join_message"])[2])
    r.frame("wifi-wrong-password")
    r.step("the right password joins and is saved", lambda: (tap(r, 300, 166, "password"),
        r.usb("TYPE " + PASSWORD.encode().hex()), tap(r, 830, 124, "wifi"),
        wait_status(r, lambda s: s["wifi"]["state"] == "connected" and s["wifi"]["saved"] == 1 and
                    s["wifi"]["join"] == "ok", "joined", 120)["wifi"])[3])
    r.frame("wifi-joined")
    r.step("no Wi-Fi password in the log", lambda: check(PASSWORD not in r.log() and "wrongpass123" not in r.log(),
                                                         "password logged") or "ok")


def signin_redirect():
    loc = WEB.redirect("/ha", {"url": "http://10.0.2.1:8123", "signin": "home.example.com/"})
    q = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(loc).query))
    check(loc.startswith("http://home.example.com/auth/authorize?") and q["redirect_uri"] == "http://10.0.2.2/auth/callback", loc)
    return loc.split("?")[0]


# ---------------------------------------------------------------- a fake OpenAI service for the openai scenario
FAKE_KEY = "sk-test-0123456789abcdefghijklmnop"   # an example value; no real key is used anywhere


class FakeOpenAI:
    """/v1/models, /v1/audio/transcriptions and /v1/chat/completions, as the panel uses them. Scripted: the first turn
    is a question answered with speech; the second asks for the kitchen light, so the model calls home_assistant."""

    def __init__(self, port=18090):
        import http.server, threading, base64, io
        self.requests, self.uploads, self.chats = [], [], []
        tone = io.BytesIO()
        with wave.open(tone, "wb") as w:   # 1.2 s of a 24 kHz tone, as the answer's speech
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(24000)
            w.writeframes(b"".join(struct.pack("<h", int(8000 * __import__("math").sin(i * 2 * 3.14159 * 330 / 24000)))
                                   for i in range(int(24000 * 1.2))))
        self.answer_b64 = base64.b64encode(tone.getvalue()).decode()
        fake = self

        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def reply(self, code, obj):
                b = json.dumps(obj).encode()
                self.send_response(code); self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)

            def authorized(self):
                fake.requests.append((time.time(), self.command, self.path))
                if self.headers.get("Authorization") != f"Bearer {FAKE_KEY}":
                    self.reply(401, {"error": {"message": "Incorrect API key provided", "type": "invalid_request_error"}})
                    return False
                return True

            def do_GET(self):
                if self.authorized():
                    self.reply(200, {"object": "list", "data": [{"id": "gpt-audio-1.5"}]})

            def do_POST(self):
                body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                if not self.authorized():
                    return
                if self.path == "/v1/audio/transcriptions":
                    i = body.find(b"RIFF")
                    rate = struct.unpack("<I", body[i + 24:i + 28])[0]
                    ch = struct.unpack("<H", body[i + 22:i + 24])[0]
                    size = struct.unpack("<I", body[i + 40:i + 44])[0]
                    model = re.search(rb'name="model"\r\n\r\n([^\r]*)', body).group(1).decode()
                    fake.uploads.append({"rate": rate, "channels": ch, "seconds": size / 2 / max(rate, 1), "model": model})
                    text = ["What time is it?", "Turn on the kitchen light."][min(len(fake.uploads), 2) - 1]
                    self.reply(200, {"text": text})
                elif self.path == "/v1/chat/completions":
                    req = json.loads(body)
                    fake.chats.append(req)
                    msgs = req["messages"]
                    last_user = [m for m in msgs if m["role"] == "user"][-1]["content"]
                    if "kitchen" in last_user and msgs[-1]["role"] != "tool":
                        msg = {"role": "assistant", "content": None, "tool_calls": [{"id": "call_1", "type": "function",
                               "function": {"name": "home_assistant", "arguments": json.dumps({"command": "turn on the kitchen light"})}}]}
                    else:
                        said = "Done." if msgs[-1]["role"] == "tool" else "It is noon."
                        msg = {"role": "assistant", "content": None, "audio": {"id": "audio_1", "data": fake.answer_b64,
                               "expires_at": 0, "transcript": said}}
                    self.reply(200, {"id": "chatcmpl-1", "object": "chat.completion", "model": req["model"],
                                     "choices": [{"index": 0, "message": msg, "finish_reason": "stop"}]})
                else:
                    self.reply(404, {"error": {"message": "not here"}})

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()


def scenario_openai(r, a):
    """The OpenAI assistant against a fake OpenAI service: key on the phone page, two spoken turns, one of them a home
    command that goes to Home Assistant's conversation API."""
    fake = FakeOpenAI()
    st = json.loads(a.ha_state.read_text())
    r.start(a.flash, a.audio)
    r.step("boots", lambda: started(r, a.version))
    r.usb("WAKE OFF")
    join_wifi(r)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    wait_status(r, lambda s: s["ha"]["state"] == "connected", "HA connected", 120)
    r.step("API address is plain config", lambda: r.usb("AICONFIG base http://10.0.2.1:18090/v1"))
    body = WEB.get()
    r.step("phone page: who answers, and the privacy line", lambda: check(
        "Home Assistant answers." in body and 'what you say after "Jarvis" is sent to OpenAI' in body.replace("&quot;", '"')
        and "name=key" in body, body[-600:]) or "ok")
    r.step("a wrong key is refused in plain words", lambda: (lambda b: (check("OpenAI refused that key" in b, b[-300:]), "ok")[1])(
        page_post("/aikey", {"key": "sk-test-wrongwrongwrongwrongwrong"})))
    r.step("the key, pasted with spaces, is checked and saved", lambda: (lambda b: (
        check("Key saved" in b and FAKE_KEY not in b and "OpenAI key saved." in b and "Remove key" in b, b[-400:]), "ok")[1])(
        page_post("/aikey", {"key": "  " + FAKE_KEY + "\n"})))
    r.step("STATUS: OpenAI answers", lambda: (lambda v: (check(v["assistant"] == "openai" and v["openai_key"], str(v)), v["assistant"])[1])(
        r.status()["voice"]))
    r.frame("openai-status")
    open_settings(r)
    r.frame("openai-settings")
    tap(r, 32, 32, "status")   # back
    n0 = len(fake.requests)
    time.sleep(20)
    r.step("nothing is sent before the wake word", lambda: check(len(fake.requests) == n0, str(fake.requests[n0:])) or "ok")
    r.usb("WAKE ON")
    for turn, what in ((1, "a question"), (2, "a home command")):
        r.set_mark()
        r.step(f"turn {turn} ({what}): wake word", lambda: r.wait(r"^VOICE wake word detected", 900).group(0))
        r.step(f"turn {turn}: the answer is spoken", lambda: r.wait(r"^VOICE (answer spoken.*|turn failed.*)$", 300).group(0))
        r.usb("WAKE OFF") if turn == 2 else None
    s = r.status()
    r.frame("openai-answered")
    up = fake.uploads
    r.step("uploads were 16 kHz mono WAV, cut at the end of speech", lambda: (check(
        len(up) == 2 and all(u["rate"] == 16000 and u["channels"] == 1 and 0.5 < u["seconds"] < 12 and
                             u["model"] == "gpt-transcribe" for u in up), str(up)), [round(u["seconds"], 1) for u in up])[1])
    c = fake.chats
    r.step("chat: the Jarvis prompt, the tool, WAV answers", lambda: check(
        all(x["model"] == "gpt-audio-1.5" and x["audio"]["format"] == "wav" and x["messages"][0]["role"] == "system"
            and "Jarvis" in x["messages"][0]["content"] and x["tools"][0]["function"]["name"] == "home_assistant" for x in c),
        json.dumps(c)[:400]) or f"{len(c)} chat calls")
    r.step("the home command went to Home Assistant and back to the model", lambda: (lambda t: (check(
        len(c) == 3 and t["role"] == "tool" and t["tool_call_id"] == "call_1" and len(t["content"]) > 3 and
        "did not answer" not in t["content"], json.dumps(c[-1]["messages"][-3:])[:400]), t["content"][:80])[1])(c[-1]["messages"][-1]))
    r.step("the second turn remembers the first", lambda: check(
        any(m["role"] == "assistant" and m.get("content") == "It is noon." for m in c[1]["messages"]), json.dumps(c[1]["messages"])[:400]) or "ok")
    r.step("heard and answer shown", lambda: (check(s["voice"]["last"]["heard_chars"] > 0 and s["voice"]["last"]["answer_chars"] > 0,
                                                    str(s["voice"]["last"])), s["voice"]["last"])[1])
    r.step("key, words and audio never in the log", lambda: check(
        FAKE_KEY not in r.log() and "kitchen" not in r.log().lower() and "noon" not in r.log().lower(), "leaked") or "ok")
    r.step("back to Home Assistant from the console", lambda: (r.usb("ASSISTANT HA"),
        check(r.status()["voice"]["assistant"] == "home-assistant", "still openai"), "ok")[2])
    r.step("remove the key on the phone page", lambda: (lambda b: (check("Key removed" in b and "name=key" in b, b[-300:]),
        check(not r.status()["voice"]["openai_key"], "key still there"), "ok")[2])(page_post("/aikey/remove", {"x": "1"})))


def ha_get(st, path):
    req = urllib.request.Request("http://127.0.0.1:8123" + path, headers={"Authorization": f"Bearer {st['token']}"})
    return json.loads(urllib.request.urlopen(req, timeout=30).read())


def ha_state(st, entity):
    return ha_get(st, "/api/states/" + entity)["state"]


def ha_service(st, domain, service, entity):
    req = urllib.request.Request(f"http://127.0.0.1:8123/api/services/{domain}/{service}",
                                 data=json.dumps({"entity_id": entity}).encode(), method="POST",
                                 headers={"Authorization": f"Bearer {st['token']}", "Content-Type": "application/json"})
    urllib.request.urlopen(req, timeout=30).read()


def wait_ha(st, entity, want, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        if ha_state(st, entity) == want:
            return want
        time.sleep(0.5)
    raise Failure(f"{entity} stayed {ha_state(st, entity)}, wanted {want}")


def scenario_dash(r, a):
    """The test Home Assistant's default dashboard (test/ha/dashboard.py: demo entities, test/fixtures/dashboard.json)
    drawn on the panel: views, live states, a toggle from the screen, camera pictures, markdown templates."""
    st = json.loads(a.ha_state.read_text())
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    # Over the emulated Ethernet: Wi-Fi is proven by the other scenarios, and this one is about the screen.
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("connected to Home Assistant", lambda: wait_status(
        r, lambda s: s["ha"]["state"] == "connected" and s["ha"]["websocket"], "HA connected", 120)["ha"])
    r.step("dashboard loaded: 2 views, the entities' states", lambda: (r.wait(r"^DASH loaded: 2 views, 18 entities, 1 markdown", 120,
        after_mark=False).group(0), wait_status(r, lambda s: s["dash"]["views"] == 2 and s["dash"]["entities"] >= 18, "dashboard", 60)["dash"])[1])
    ha_service(st, "light", "turn_off", "light.bed_light")
    r.step("first view drawn with its pictures", lambda: (r.wait(r"^DASH view 0 drawn: \d+ cards", 60, after_mark=False),
        wait_status(r, lambda s: s["dash"]["pictures"] == 3, "pictures", 30)["dash"])[1])
    r.step("camera pictures fetched and decoded", lambda: (r.wait(r"^DASH picture \d+: \d+ bytes, shown at .*$", 60,
        after_mark=False).group(0), check(not re.search(r"^DASH picture \d+: (HTTP|.*could not)", r.log(), re.M),
        re.findall(r"^DASH picture.*$", r.log(), re.M)[:3]))[0])
    r.usb("OPEN ha"); time.sleep(3)   # the panel starts on Home
    r.frame("dash-home")
    r.step("a change in Home Assistant shows on the screen", lambda: (ha_service(st, "switch", "turn_off", "switch.decorative_lights"),
        wait_ha(st, "switch.decorative_lights", "off"))[1])
    r.frame("dash-switch-off")
    r.step("the switch on the screen toggles the light", lambda: (r.usb(f"TAP {a.tap_x} {a.tap_y}"),
        r.wait(r"^DASH light.toggle done$", 30).group(0), wait_ha(st, "light.bed_light", "on"))[2])
    r.frame("dash-light-on")
    r.step("tapping a row opens its details", lambda: (r.usb("TAP 120 213"), time.sleep(2), "ok")[2])
    r.frame("dash-more-info")
    r.usb("TAP 1000 580")   # the backdrop closes it
    r.step("the second view", lambda: (r.usb("VIEW 1"), r.wait(r"^DASH view 1 drawn: \d+ cards", 30).group(0))[1])
    r.frame("dash-more")
    r.step("swipe back to the first view", lambda: (r.usb("VIEW 0"), r.wait(r"^DASH view 0 drawn", 30).group(0))[1])
    r.set_mark()
    r.usb("CLOCK")
    r.step("the clock shows Home Assistant's time", lambda: r.wait(r"^CLOCK shown.*$", 30, after_mark=False).group(0))
    time.sleep(8)
    r.frame("dash-clock")
    r.set_mark()
    r.usb("TAP 512 300")
    time.sleep(4)
    r.frame("dash-after-clock")
    r.step("a tap on the clock goes back to the dashboard", lambda: check("CLOCK shown" not in r.since(), "clock again") or "ok")
    r.step("no token or picture data in the log", lambda: check(st["token"] not in r.log(), "token logged") or "ok")
    s = r.status()
    r.step("memory after drawing", lambda: {"heap_usable": s["heap_usable"], "heap_psram": s["heap_psram"]})


def ha_call(st, domain, service, data):
    req = urllib.request.Request(f"http://127.0.0.1:8123/api/services/{domain}/{service}", data=json.dumps(data).encode(),
                                 method="POST", headers={"Authorization": f"Bearer {st['token']}",
                                                          "Content-Type": "application/json"})
    urllib.request.urlopen(req, timeout=30).read()


def panel_entities(st):
    """The panel's entities in Home Assistant, by platform (they appear through MQTT discovery)."""
    found = {}
    for e in ha_get(st, "/api/states"):
        eid = e["entity_id"]
        if e["attributes"].get("friendly_name", "").startswith("Test panel") or "test_panel" in eid:
            found[eid.split(".")[0]] = eid
    return found


def scenario_mqtt(r, a):
    """The panel as a device in Home Assistant: first through Home Assistant's own sign-in, then through an own
    broker (MQTT_BROKER, a throwaway Mosquitto). The test Home Assistant must have the MQTT integration."""
    st = json.loads(a.ha_state.read_text())
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH view 0 drawn.*$", 120, after_mark=False).group(0))
    r.step("off by default", lambda: check(r.status()["mqtt"] == "off", r.status()["mqtt"]))
    html = page_post("/mqtt", {"mode": "ha", "name": "Test panel"})
    r.step("setup page: through Home Assistant", lambda: check("Saved" in html, re.sub(r"<[^>]+>", " ", html)[-300:]))
    r.step("connected through Home Assistant",
           lambda: wait_status(r, lambda s: s["mqtt"] == "connected (through Home Assistant)", "mqtt", 90)["mqtt"])

    def appeared():
        end = time.time() + 60
        while time.time() < end:
            f = panel_entities(st)
            if {"select", "light", "number", "button"} <= set(f):
                return f
            time.sleep(2)
        raise Failure(f"entities: {panel_entities(st)}")
    ents = r.step("the panel appears in Home Assistant as a device", appeared)
    sel = ents["select"]
    r.step("its view list is the dashboard's", lambda: check(ha_get(st, "/api/states/" + sel)["attributes"]["options"]
                                                             == ["Home", "More"], ha_get(st, "/api/states/" + sel)))
    r.set_mark()
    ha_call(st, "select", "select_option", {"entity_id": sel, "option": "More"})
    r.step("the View select drives the dashboard", lambda: r.wait(r"^DASH view 1 drawn.*$", 30).group(0))
    r.step("and reports back", lambda: wait_ha(st, sel, "More"))
    ha_call(st, "number", "set_value", {"entity_id": ents["number"], "value": 30})
    r.step("Volume", lambda: wait_status(r, lambda s: s["voice"]["volume"] == 30, "volume", 30)["voice"]["volume"])
    ha_call(st, "light", "turn_off", {"entity_id": ents["light"]})
    r.step("Screen off", lambda: wait_ha(st, ents["light"], "off"))
    ha_call(st, "button", "press", {"entity_id": ents["button"]})
    r.step("Wake screen", lambda: wait_ha(st, ents["light"], "on"))
    if "notify" in ents:
        r.set_mark()
        ha_call(st, "notify", "send_message", {"entity_id": ents["notify"], "message": "Hello from a test"})
        r.step("Say speaks", lambda: r.wait(r"^SAY spoken.*$", 60).group(0))
    broker = os.environ.get("MQTT_BROKER")
    if broker:
        html = page_post("/mqtt", {"mode": "broker", "uri": f"mqtt://{broker}", "user": "panel",
                                   "pass": os.environ.get("MQTT_PASS", ""), "name": "Test panel"})
        r.step("setup page: own broker", lambda: check("Saved" in html and os.environ.get("MQTT_PASS", "x") not in
                                                       re.sub(r"placeholder='[^']*'", "", html), "password echoed?"))
        r.step("connected to the broker", lambda: wait_status(r, lambda s: s["mqtt"] == "connected", "mqtt", 90)["mqtt"])
        r.set_mark()
        ha_call(st, "select", "select_option", {"entity_id": sel, "option": "Home"})
        r.step("the View select through the broker", lambda: r.wait(r"^DASH view 0 drawn.*$", 30).group(0))
    if os.environ.get("MQTT_LEAVE_ON"):
        # The last will: restart without a clean stop; the broker says "offline" when the panel comes back (or
        # its keepalive runs out), then the panel says "online" again.
        r.set_mark()
        try:
            r.usb("REBOOT", timeout=5)
        except Failure:
            pass   # it restarts before answering
        r.step("back on the broker after a restart", lambda: r.wait(r"^.*mqtt: connected$", 180).group(0))
        return
    page_post("/mqtt", {"mode": "off"})
    r.step("turned off", lambda: wait_status(r, lambda s: s["mqtt"] == "off", "mqtt", 30)["mqtt"])
    r.step("no token or password in the log", lambda: check(st["token"] not in r.log() and
                                                             (not os.environ.get("MQTT_PASS") or os.environ["MQTT_PASS"] not in r.log()), "leaked"))


def scenario_dashshot(r, a):
    """Whatever the test Home Assistant's default dashboard is: draw every view, take a picture of each, and check
    nothing crashed (for trying layouts without writing checks)."""
    st = json.loads(a.ha_state.read_text())
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH loaded: .*$", 120, after_mark=False).group(0))
    views = wait_status(r, lambda s: s["dash"]["views"] > 0, "views", 60)["dash"]["views"]
    for v in range(views):
        r.step(f"view {v}", lambda: (r.usb(f"VIEW {v}"), time.sleep(15), r.wait(rf"^DASH view {v} drawn.*$", 30, after_mark=False).group(0))[2])
        r.frame(f"view{v}")
    s = r.status()
    r.step("memory after drawing", lambda: {"heap_usable": s["heap_usable"], "heap_psram": s["heap_psram"]})


# Where the extras dashboard's controls are on the 1024 x 600 screen (masonry, three columns; see frame extras-climate).
EXTRAS_PLUS = (293, 294)       # the first thermostat's +
EXTRAS_NEXT_VIEW = (172, 390)  # the "Weather view" button
EXTRAS_BACK = (848, 330)       # the "Back to More" button
EXTRAS_HISTORY = (848, 110)    # the "History" button on the second view
EXTRAS_CHOICE = (816, 206)     # Settings: the Dashboard list
EXTRAS_DEFAULT = (700, 262)    # and its first entry, Default


def scenario_extras(r, a):
    """The second dashboard of the test Home Assistant (test/fixtures/dashboard-extras.json): choosing it on the
    setup page (kept after a restart), thermostats (- and + change the target), weather with its forecast, and taps
    that navigate to another view, to another dashboard, and to a page that is not a dashboard."""
    st = json.loads(a.ha_state.read_text())
    ha_call(st, "climate", "set_temperature", {"entity_id": "climate.heatpump", "temperature": 20})
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("the default dashboard first", lambda: r.wait(r"^DASH loaded: 2 views.*$", 120, after_mark=False).group(0))
    r.step("the setup page lists Home Assistant's dashboards", lambda: (lambda b: (check(
        "action=/dashboard" in b and "value='panel-extras'>Extras</option>" in b and "value='' selected>Default" in b, b[-900:]),
        "ok")[1])(WEB.get()))
    r.step("a dashboard that is not Home Assistant's is refused", lambda: (lambda b: (check(
        "is not one of Home Assistant&#39;s dashboards" in b, b[:900]), "ok")[1])(page_post("/dashboard", {"board": "nope-nope"})))
    r.set_mark()
    r.step("choose Extras on the setup page", lambda: (lambda b: (check("now shows Extras" in b, b[-300:]),
        r.wait(r"^DASH loaded panel-extras: 2 views, \d+ entities.*$", 60).group(0))[1])(page_post("/dashboard", {"board": "panel-extras"})))
    r.step("its first view drawn", lambda: r.wait(r"^DASH view 0 drawn.*$", 60).group(0))
    r.step("the forecast arrives", lambda: (r.wait(r"^DASH forecast weather.demo_weather_south: 5 days$", 60, after_mark=False).group(0),
        wait_status(r, lambda s: s["dash"]["forecast"] == 5 and s["dash"]["dashboard"] == "panel-extras", "forecast", 60)["dash"])[1])
    r.usb("OPEN ha")
    time.sleep(3)
    r.frame("extras-climate")
    r.set_mark()
    r.step("+ twice on the thermostat: one change to 21", lambda: (r.usb(f"TAP {EXTRAS_PLUS[0]} {EXTRAS_PLUS[1]}"), time.sleep(0.4),
        r.usb(f"TAP {EXTRAS_PLUS[0]} {EXTRAS_PLUS[1]}"), r.wait(r"^DASH climate.set_temperature done$", 30).group(0),
        wait_attr(st, "climate.heatpump", "temperature", 21.0), check(len(re.findall(r"^DASH thermostat 0 set", r.since(), re.M)) == 1,
        "more than one change sent"))[4])
    time.sleep(5)
    r.frame("extras-thermostat-21")
    r.set_mark()
    r.step("a tap navigates to the other view", lambda: (r.usb(f"TAP {EXTRAS_NEXT_VIEW[0]} {EXTRAS_NEXT_VIEW[1]}"),
        r.wait(r"^DASH view 1 drawn.*$", 30).group(0))[1])
    time.sleep(3)
    r.frame("extras-weather")
    r.set_mark()
    r.step("a page that is not a dashboard: nothing happens", lambda: (r.usb(f"TAP {EXTRAS_HISTORY[0]} {EXTRAS_HISTORY[1]}"),
        r.wait(r"^DASH navigate: /history is not one of Home Assistant's dashboards$", 30).group(0))[1])
    r.usb("VIEW 0")
    r.wait(r"^DASH view 0 drawn.*$", 30)
    r.set_mark()
    r.step("a tap navigates to the default dashboard's More view", lambda: (r.usb(f"TAP {EXTRAS_BACK[0]} {EXTRAS_BACK[1]}"),
        r.wait(r"^DASH loaded: 2 views.*$", 60).group(0), r.wait(r"^DASH view 1 drawn.*$", 30).group(0))[2])
    r.frame("extras-back-to-more")
    r.step("navigating does not change the choice", lambda: check(
        "value='panel-extras' selected>Extras" in WEB.get(), "choice changed") or "ok")
    r.usb("REBOOT", r"^OK.*$")
    r.set_mark()
    r.step("after a restart: the chosen dashboard again", lambda: (r.wait(r"^hapanel ready", 300),
        r.wait(r"^DASH loaded panel-extras: 2 views.*$", 240).group(0))[1])
    r.step("Settings shows the choice", lambda: open_settings(r, "ha"))
    time.sleep(3)
    r.frame("extras-settings")
    r.set_mark()
    r.usb(f"TAP {EXTRAS_CHOICE[0]} {EXTRAS_CHOICE[1]}")   # opens the list
    time.sleep(2)
    r.frame("extras-settings-list")
    r.step("choose the default dashboard in Settings", lambda: (r.usb(f"TAP {EXTRAS_DEFAULT[0]} {EXTRAS_DEFAULT[1]}"),
        r.wait(r"^DASH chosen: the default dashboard$", 30).group(0), r.wait(r"^DASH loaded: 2 views.*$", 60).group(0))[2])
    web_signin(r)
    r.step("the setup page shows the choice", lambda: check("value='' selected>Default" in WEB.get(), "not Default") or "ok")
    r.set_mark()
    r.step("and changes it", lambda: (lambda b: (check("now shows Extras" in b, b[-300:]),
        r.wait(r"^DASH loaded panel-extras: 2 views.*$", 60).group(0))[1])(page_post("/dashboard", {"board": "panel-extras"})))
    r.step("a dashboard Home Assistant makes itself (the map): said plainly", lambda: (page_post("/dashboard", {"board": "map"}),
        wait_status(r, lambda s: "made by Home Assistant itself" in s["dash"]["problem"], "problem", 60)["dash"]["problem"])[1])
    page_post("/dashboard", {"board": ""})
    s = r.status()
    r.step("memory after drawing", lambda: {"heap_usable": s["heap_usable"], "heap_psram": s["heap_psram"]})


def wait_attr(st, entity, attr, want, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        v = ha_get(st, "/api/states/" + entity)["attributes"].get(attr)
        if v == want:
            return v
        time.sleep(0.5)
    raise Failure(f"{entity} {attr} stayed {v}, wanted {want}")


def tool(key, *args):
    """tools/update.py against the emulated board (it speaks the plain and the signed console)."""
    out = subprocess.run([sys.executable, "/repo/tools/update.py", *args, "--host", "127.0.0.1", "--key-file",
                          "/tmp/console.key"], capture_output=True, text=True, timeout=1800)
    check(out.returncode == 0, (out.stdout + out.stderr)[-300:])
    return out.stdout


def scenario_migrate(r, a):
    """Across the console protocol change: an older firmware (the flash image, OLD) in ota_0, then the new one
    (--sequence OLD,NEW signed) in ota_1, then GOBACK to OLD. The Home Assistant token, Wi-Fi and settings must survive
    both ways, and tools/update.py must talk to both firmwares."""
    imgs = {p.name: p for p in a.images.iterdir()}
    OLD, NEW = (imgs[n] for n in a.sequence.split(",")[:2])
    vo, vn = (re.search(r"v(\d+\.\d+\.\d+)", x.name).group(1) for x in (OLD, NEW))
    st = json.loads(a.ha_state.read_text())
    r.start(a.flash)
    r.step(f"{a.version} boots", lambda: started(r, a.version))
    one, two = r.slots
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    join_wifi(r)
    r.step(f"update to {vo} ({one})", lambda: send_update(r, key, OLD))
    r.step(f"{vo} boots and confirms", lambda: (boot_ok(r, one, vo), r.wait(r"UPDATE confirmed valid", 300).group(0))[1])
    # A page from before 0.8.0 has no code: its forms take a token directly. Later ones ask for the code first.
    WEB.r = r
    r.step(f"{vo}: token on the phone page", lambda: ("Enter the code" in WEB.get() and WEB.login(), WEB.post(
        "/token", {"url": "http://10.0.2.1:8123", "token": st["token"]}), wait_status(
        r, lambda s: s["ha"]["state"] == "connected", "HA connected", 180)["ha"])[2])
    r.step(f"{vo}: settings (volume 37, wake word off)", lambda: [
        tool(key, "command", c) for c in ("VOLUME 37", "WAKE OFF")][-1].strip())

    def kept(version, slot):
        s = wait_status(r, lambda s: s["wifi"]["state"] == "connected", "Wi-Fi rejoined", 300)
        check(s["version"] == version and s["partition"] == slot, f"{s['version']} {s['partition']}")
        check(s["wifi"]["saved"] >= 1 and s["wifi"]["state"] == "connected", str(s["wifi"]))
        check(s["voice"]["volume"] == 37 and not s["voice"]["wake_word"], str(s["voice"]))
        s = wait_status(r, lambda s: s["ha"]["state"] == "connected", "HA connected", 240)
        return {"ha": s["ha"]["state"], "wifi": s["wifi"]["state"], "volume": s["voice"]["volume"], "slot": slot}
    r.step(f"update to {vn} ({two}) with the tool, which speaks {vo}'s console", lambda: send_update(r, key, NEW))
    r.step(f"{vn} waits up to 300 s (Home Assistant is set up) and confirms after it and the dashboard", lambda: (
        boot_ok(r, two, vn), r.wait(r"UPDATE waiting up to 300s to confirm", 120, after_mark=False),
        r.wait(r"UPDATE confirmed valid", 400).group(0))[2])
    r.step(f"{vn}: token, Wi-Fi and settings kept", lambda: kept(vn, two))
    r.step(f"{vn}: the tool signs its commands", lambda: json.loads(tool(key, "status"))["version"])
    r.step(f"GOBACK from {vn} with the tool", lambda: (r.set_mark(), tool(key, "goback"), boot_ok(r, one, vo))[1] or "ok")
    r.step(f"{vo}: token, Wi-Fi and settings kept", lambda: kept(vo, one))
    r.step(f"{vo}: the tool still speaks the plain console", lambda: json.loads(tool(key, "status"))["version"])


def scenario_cable(r, a):
    """An update over the cable (docs/CABLE_UPDATE.md) of a display whose firmware has another update key: --flash is that
    firmware, --sequence NEW-signed. esptool talks to the emulated chip's download mode, with the commands of the
    document. NVS is kept, the old firmware stays as the way back, and signed network updates work afterwards."""
    import shutil
    new = next(p for p in a.images.iterdir() if p.name == a.sequence.split(",")[0])
    app = new.with_name(new.name.replace("-signed", ""))
    vn = re.search(r"v(\d+\.\d+\.\d+)", new.name).group(1)
    st = json.loads(a.ha_state.read_text())
    sys.path.insert(0, "/repo/tools")
    import cable_slot as cs
    # The board: the old firmware running from ota_0 with an older one in ota_1, as after two network updates.
    old = a.flash.read_bytes().ljust(0x1000000, b"\xff")
    image = bytearray(old)
    old_app = full_app(old)
    for at in cs.SLOTS.values():
        image[at:at + len(old_app)] = old_app
    for sector, seq in ((1, 2), (0, 3)):
        at = cs.OTADATA + sector * cs.SECTOR
        image[at:at + 32] = struct.pack("<I20sII", seq, b"\xff" * 20, 2, cs.crc(seq))
    flash = Path("/tmp/board.bin")
    flash.write_bytes(image)
    dump = Path("/tmp/dump.bin")

    def control(line):
        with socket.create_connection(("127.0.0.1", 5556), timeout=60) as c:
            c.sendall(line.encode() + b"\n")
            return c.makefile().readline().strip()

    def boot(slot, version):
        r.extra = ["--control-tcp", "127.0.0.1:5556"]
        r.log_path = r.out / f"p4-{len(list(r.out.glob('p4-*.log')))}.log"
        r.mark = 0
        r.start(flash)
        boot_ok(r, slot, version)
        return "ok"

    def halt():
        """Pull the cable: the flash as it is now, and how much sound came out since this start."""
        said = control(f"read-region 0 0x1000000 {dump}")
        check(dump.exists() and dump.stat().st_size == 0x1000000, said)
        r.stop(); r.procs = []
        shutil.copy(dump, flash)
        loud = wav_level(r.out / "speaker.wav") if (r.out / "speaker.wav").exists() else 0
        check(loud < 0.01, f"{loud:.3f} s of sound")
        return "silent"

    def esptool(*commands):
        """The commands on one download-mode session."""
        dl = subprocess.Popen(["esp-emu", "--chip", "esp32p4", "--firmware", str(flash), "--strap-mode", "0x04", "--uart-tcp",
                               "127.0.0.1:5557", "--control-tcp", "127.0.0.1:5556", "--psram-size", "32M"],
                              stdin=subprocess.DEVNULL, stdout=open(r.out / "download.log", "ab"), stderr=subprocess.STDOUT)
        try:
            time.sleep(3)
            text = ""
            for i, c in enumerate(commands):
                p = subprocess.run(["esptool", "--chip", "esp32p4", "--port", "socket://127.0.0.1:5557", "--before",
                                    "no-reset" if i == 0 else "no-reset-no-sync", "--after", "no-reset-stub", *c], capture_output=True, text=True,
                                   timeout=1500, env=dict(os.environ, ESPTOOL_USB_VID_PID="303a:1001"))
                text += f"$ esptool {' '.join(c)}\n{p.stdout}{p.stderr}\n"
                (r.out / "esptool.log").open("a").write(text)
                check(p.returncode == 0, text[-600:])
            dump.unlink(missing_ok=True)
            control(f"read-region 0 0x1000000 {dump}")
        finally:
            dl.kill(); dl.wait()
        shutil.copy(dump, flash)
        return text

    def kept(slot, version):
        s = wait_status(r, lambda s: s["wifi"]["state"] == "connected" and s["ha"]["state"] == "connected", "Wi-Fi and HA again", 300)
        check(s["version"] == version and s["partition"] == slot, f"{s['version']} {s['partition']}")
        check(s["voice"]["volume"] == 37 and not s["voice"]["wake_word"] and s["agents"]["sound"].lower() == "none", str(s)[:400])
        check(r.usb("KEY", r"^KEY \S+$").split()[1] == key, "another console key")
        return {k: s[k] for k in ("version", "partition", "previous") if k in s}

    r.step(f"{a.version} runs from ota_0", lambda: boot("ota_0", a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    r.wait(r"^NET setup hotspot (\S+) at 192.168.4.1", 180, False)
    join_wifi(r)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    for c in ("VOLUME 37", "WAKE OFF", "SOUND none"):
        r.usb(c)
    r.step("Wi-Fi, Home Assistant, volume, sound and wake word are set", lambda: kept("ota_0", a.version))
    r.step("silent", halt)
    before = flash.read_bytes()

    r.step("read the table and the boot choice", lambda: esptool(["read-mac"], ["read-flash", "0x10000", "0x1000", "/tmp/table.bin"],
        ["read-flash", "0x18000", "0x2000", "/tmp/otadata-before.bin"])[:0] or "ok")
    plan = r.step("plan", lambda: subprocess.run([sys.executable, "/repo/tools/cable_slot.py", "/tmp/table.bin", "/tmp/otadata-before.bin",
        str(app)], capture_output=True, text=True, check=True).stdout.strip())
    check("write the app to ota_1: 0x920000" in plan, plan)
    at = re.search(r"otadata-new.bin to (0x\w+)", plan).group(1)
    r.step("write the app and verify it", lambda: esptool(["write-flash", "0x920000", str(app)], ["verify-flash", "0x920000", str(app)])[-200:])
    r.step("write the boot choice and verify it", lambda: esptool(["write-flash", at, "/tmp/otadata-new.bin"],
        ["verify-flash", at, "/tmp/otadata-new.bin"])[-120:])

    def untouched():
        now, size = flash.read_bytes(), -(-app.stat().st_size // 4096) * 4096
        spans = [(0, int(at, 16)), (int(at, 16) + 4096, 0x920000), (0x920000 + size, 0x1000000)]
        # (what follows the app in its last 64 KB block may be erased)
        bad = [hex(x) for lo, hi in spans for x in range(lo, hi, 4096) if now[x:x + 4096] != before[x:x + 4096] and not 0x920000 <= x < 0x920000 + size + 0x10000]
        check(not bad, f"changed elsewhere: {bad[:8]}")
        return "NVS, bootloader, table, the running firmware and its boot entry are byte for byte the same"
    r.step("nothing else was written", untouched)
    r.step(f"{vn} starts from ota_1 and confirms itself", lambda: (boot("ota_1", vn), r.wait(r"UPDATE confirmed valid", 400, after_mark=False).group(0))[1])
    r.step(f"{vn}: everything kept", lambda: kept("ota_1", vn))
    r.frame("after-cable")
    r.step("GOBACK over USB", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_0", a.version), kept("ota_0", a.version))[2])
    # (before that, a restart or another GOBACK would mark it as failed)
    r.step(f"{a.version} confirms itself", lambda: wait_status(r, lambda s: s["ota_state"] == "valid", "confirmed", 400)["ota_state"])
    r.step(f"GOBACK again: {vn}", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_1", vn), wait_status(
        r, lambda s: s["ota_state"] == "valid", "confirmed", 400), kept("ota_1", vn))[3])
    r.step("silent through all of it", halt)
    keep = flash.read_bytes()
    r.step("the go-back by cable: the old boot choice written back", lambda: esptool(["write-flash", "0x18000", "/tmp/otadata-before.bin"])[-80:])
    r.step(f"{a.version} runs again", lambda: (boot("ota_0", a.version), kept("ota_0", a.version))[1])

    def refused():
        out = subprocess.run([sys.executable, "/repo/tools/update.py", "update", str(new), "--host", "127.0.0.1", "--key-file",
                              "/tmp/console.key"], capture_output=True, text=True, timeout=1800)
        check("signature-invalid" in out.stdout + out.stderr, (out.stdout + out.stderr)[-300:])
        return "signature-invalid"
    r.step(f"{a.version} refuses our signature (why the cable is needed)", refused)
    r.step("silent", halt)
    flash.write_bytes(keep)
    r.step(f"{vn} again", lambda: boot("ota_1", vn))
    r.step("wait for the network", lambda: kept("ota_1", vn))
    r.step(f"{vn} takes our signed network update", lambda: send_update(r, key, new))
    r.step("and starts it from ota_0", lambda: (boot_ok(r, "ota_0", vn), kept("ota_0", vn))[1])
    r.step("silent", halt)
    shutil.copy(r.log_path, r.out / "p4.log")


def scenario_tailnet(r, a):
    """Tailscale against a throwaway Headscale (test/tailnet/start.sh): off by default; refusals; a wrong key and an
    unreachable server; joining from the phone page; what a tailnet peer can reach; memory with the tunnel up at
    idle, during a Home Assistant voice turn, an OpenAI turn and with the MQTT device link on; a restart without
    the key; off and forget. Needs an image built with test/tailnet/insecure.sdkconfig (the private CA)."""
    control = (a.tailnet / "control").read_text().strip()
    key = (a.tailnet / "authkey").read_text().strip()
    st = json.loads(a.ha_state.read_text())
    mem = {}

    def measure(label):
        s = r.status()
        mem[label] = {"free": s["heap_usable"], "lowest": s["heap_usable_min"], "largest": s["heap_usable_largest"],
                      "psram": s["heap_psram"]}
        print(f"MEMORY {label}: {json.dumps(mem[label])}", flush=True)
        return mem[label]

    fake = FakeOpenAI()
    r.start(a.flash, a.audio)
    r.step("boots", lambda: started(r, a.version))
    r.usb("WAKE OFF")
    wait_status(r, lambda s: s["wifi"]["ip"] or s["wifi"]["ethernet"], "network", 300)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH view 0 drawn.*$", 180, after_mark=False).group(0))
    if not os.environ.get("TAILNET_NO_MQTT"):   # (it needs a broker and Home Assistant's MQTT integration)
        page_post("/mqtt", {"mode": "ha", "name": "Test panel"})
        r.step("MQTT device link on", lambda: wait_status(r, lambda s: s["mqtt"].startswith("connected"), "mqtt", 90)["mqtt"])
    r.step("Tailscale is off by default", lambda: (lambda s: (check(s["tailnet"]["state"] == "off", str(s["tailnet"])),
        check("Remote access (Tailscale)" in page_get() and "Join a tailnet" in page_get(), "no tailnet box"), "ok")[2])(r.status()))
    time.sleep(30)
    r.step("memory, tunnel off (dashboard + MQTT)", lambda: measure("off"))
    r.step("an http:// server is refused", lambda: (lambda b: (check("must use https" in b, b[-300:]), "ok")[1])(
        page_post("/tailnet", {"do": "join", "control": "http://headscale.example.com", "key": key})))
    r.step("a server on another port is refused", lambda: (lambda b: (check("standard https port" in b, b[-300:]), "ok")[1])(
        page_post("/tailnet", {"do": "join", "control": "https://headscale.example.com:8443", "key": key})))
    r.step("a short key is refused", lambda: (lambda b: (check("does not look like an auth key" in b, b[-300:]), "ok")[1])(
        page_post("/tailnet", {"do": "join", "control": control, "key": "abc"})))

    if os.environ.get("TAILNET_SECURE"):   # a release image: the test server's private-CA certificate is refused
        page_post("/tailnet", {"do": "join", "control": control, "key": key})
        time.sleep(60)
        r.step("release image: the private-CA certificate is refused, never connected", lambda: (lambda s: (check(
            s["tailnet"]["state"] == "error" and not s["tailnet"]["ip"] and "No matching trusted root" in r.log(),
            str(s["tailnet"])), s["tailnet"])[1])(r.status()))
        r.usb("TAILNET FORGET")
        return

    # A server that does not answer on 443: the panel says so and keeps trying; nothing else is disturbed.
    r.set_mark()
    page_post("/tailnet", {"do": "join", "control": "https://10.0.2.1", "key": "0" * 48})
    r.step("unreachable server: said, and retried", lambda: (r.wait(r"^TAILNET cannot reach the control server.*$", 120),
        wait_status(r, lambda s: s["tailnet"]["state"] == "error", "error", 60)["tailnet"])[1])
    r.step("the page says it cannot reach it", lambda: check("Cannot reach (still trying)" in page_get(), "not said") or "ok")
    r.step("Home Assistant is connected (joining opens it again)", lambda: wait_status(r, lambda s: s["ha"]["state"] == "connected", "HA", 90)["ha"]["state"])
    r.usb("TAILNET FORGET")

    # A key the server does not know.
    r.set_mark()
    page_post("/tailnet", {"do": "join", "control": control, "key": "0" * 48})
    r.step("a wrong key: refused, said on the page", lambda: (wait_status(
        r, lambda s: s["tailnet"]["state"] in ("key-refused", "needs-login"), "key refused", 240)["tailnet"],
        check("refused" in page_get() or "Joining" in page_get(), "page"))[0])
    r.frame("tailnet-wrong-key")
    r.step("Home Assistant is connected (joining opens it again)", lambda: wait_status(r, lambda s: s["ha"]["state"] == "connected", "HA", 90)["ha"]["state"])
    r.usb("TAILNET FORGET")

    r.step("join from the phone page (key pasted with spaces)", lambda: (lambda b: (check("Joining" in b and key not in b, b[-300:]), "ok")[1])(
        page_post("/tailnet", {"do": "join", "control": control + "/", "key": " " + key + "\n"})))
    r.step("connected with a tailnet address", lambda: wait_status(
        r, lambda s: s["tailnet"]["state"] == "connected" and s["tailnet"]["ip"].startswith("100."), "tailnet", 420)["tailnet"])
    ip = r.status()["tailnet"]["ip"]
    (r.out / "tailnet-ip.txt").write_text(ip)

    def peer():
        end = time.time() + 300
        while time.time() < end and not (r.out / "peer.txt").exists():
            time.sleep(2)
        check((r.out / "peer.txt").exists(), "the peer did not report")
        return (r.out / "peer.txt").read_text()
    txt = r.step("the peer's checks ran", lambda: peer()[:0] or "done")
    txt = (r.out / "peer.txt").read_text()
    r.step("the peer pings the panel over the tailnet", lambda: check("pong from" in txt, txt[:300]) or "pong")
    r.step("the peer gets the same guarded page (the code page, nothing else)", lambda: check(
        "Enter the code shown on the panel" in txt and "name=token" not in txt and "Join a tailnet" not in txt, txt[-600:]) or "ok")
    r.step("a form without the panel's code is refused over the tailnet", lambda: check(
        "POST-REFUSED" in txt, txt[-600:]) or "ok")
    r.step("the network console answers only with its challenge, an unsigned command is refused", lambda: check(
        "CONSOLE-UNSIGNED-REFUSED" in txt, txt[-600:]) or "ok")
    r.step("open TCP ports over the tailnet: 80 and the console only", lambda: (lambda m: (check(
        m and m.group(1).split() == ["80", "3232"], m.group(0) if m else txt[-300:]), m.group(1))[1])(re.search(r"OPEN:([ 0-9]*)", txt)))
    peers = len((a.tailnet / "peers").read_text().split())

    def ask(name, address, timeout=900):   # emulate.sh does it, from the other side
        (r.out / f"got-{name}").unlink(missing_ok=True)
        (r.out / "want.tmp").write_text(address)
        (r.out / "want.tmp").rename(r.out / f"want-{name}")
        end = time.time() + timeout
        while time.time() < end:
            if (r.out / f"got-{name}").exists():
                return (r.out / f"got-{name}").read_text().strip()
            time.sleep(1)
        raise Failure(f"no answer from the other side: {name}")
    check(peers == 1 or "Peer table full" not in r.log(), "a peer was refused")
    (r.out / "console.key").write_text(r.usb("KEY", r"^KEY \S+$").split()[1])
    r.step("the computer listed last uses the assistant's commands over the tunnel", lambda: (lambda t: (check(
        "'state': 'showing'" in t and "Last computer" in t, t), t)[1])(ask("agent", ip)))
    if peers > 1:
        r.step(f"each of the other {peers - 1} clients reaches the console too", lambda: (lambda t: (check(
            t.startswith(f"{peers - 1} of {peers - 1};"), t), t)[1])(ask("everyone", ip, 1800)))
    r.step("the phone page shows the address", lambda: check(ip in page_get(), "address not on the page") or ip)
    time.sleep(60)
    r.step("memory, tunnel up, idle", lambda: measure("up-idle"))

    # A Home Assistant voice turn with the tunnel up.
    r.set_mark()
    r.usb("WAKE ON")
    r.step("HA voice turn: wake word", lambda: r.wait(r"^VOICE wake word detected", 900).group(0))
    r.step("HA voice turn: answer spoken", lambda: r.wait(r"^VOICE (answer spoken.*|turn failed.*)$", 300).group(0))
    r.usb("WAKE OFF")
    r.step("memory after an HA voice turn", lambda: measure("up-ha-voice"))
    # An OpenAI turn (the fake service) with the tunnel up.
    r.usb("AICONFIG base http://10.0.2.1:18090/v1")
    r.step("OpenAI key saved", lambda: (lambda b: (check("Key saved" in b, b[-300:]), "ok")[1])(page_post("/aikey", {"key": FAKE_KEY})))
    r.set_mark()
    r.usb("WAKE ON")
    r.step("OpenAI turn: wake word", lambda: r.wait(r"^VOICE wake word detected", 900).group(0))
    r.step("OpenAI turn: answer spoken", lambda: r.wait(r"^VOICE (answer spoken.*|turn failed.*)$", 300).group(0))
    r.usb("WAKE OFF")
    r.step("memory after an OpenAI turn", lambda: measure("up-openai"))
    r.step("tunnel still up", lambda: check(r.status()["tailnet"]["state"] == "connected", "tunnel down") or "ok")
    page_post("/aikey/remove", {"x": "1"})
    open_settings(r)
    r.frame("tailnet-settings")
    tap(r, 32, 32, "status")

    r.usb("REBOOT", r"^OK.*$")
    r.set_mark()
    r.step("after a restart: back on the tailnet without the auth key", lambda: (r.wait(r"^hapanel ready", 300), wait_status(
        r, lambda s: s["tailnet"]["state"] == "connected" and s["tailnet"]["ip"] == ip and s["ha"]["state"] == "connected",
        "tailnet again", 420)["tailnet"])[1])
    time.sleep(60)
    r.step("memory after a restart, tunnel up, idle", lambda: measure("up-after-restart"))
    r.step("after the restart: the computer listed last reaches it again", lambda: (lambda t: (check(
        "'state': 'showing'" in t, t), t)[1])(ask("agent2", ip)))
    web_signin(r)
    page_post("/tailnet", {"do": "off"})
    time.sleep(20)
    r.step("memory, turned off after being up", lambda: measure("off-after-up"))
    for i in range(3):   # on and off again: what MicroLink's tasks and buffers took must come back each time
        page_post("/tailnet", {"do": "join", "control": control, "key": key})
        wait_status(r, lambda s: s["tailnet"]["state"] == "connected", "tailnet again", 300)
        page_post("/tailnet", {"do": "off"})
        time.sleep(10)
    time.sleep(20)
    r.step("memory, off after 3 more on/off cycles (no leak)", lambda: (lambda m: (check(
        m["free"] > mem["off-after-up"]["free"] - 2048, f'{m} vs {mem["off-after-up"]}'), m)[1])(measure("off-after-cycles")))
    page_post("/tailnet", {"do": "join", "control": control, "key": key})
    wait_status(r, lambda s: s["tailnet"]["state"] == "connected", "tailnet again", 300)
    r.step("auth key never in the log, STATUS or page", lambda: check(
        key not in r.log() and key not in json.dumps(r.status()) and key not in page_get(), "key shown") or "ok")
    r.step("turn off from the phone page", lambda: (lambda b: (check("Remote access is off" in b, b[-300:]),
        wait_status(r, lambda s: s["tailnet"]["state"] == "off" and not s["tailnet"]["ip"], "off", 60)["tailnet"])[1])(
        page_post("/tailnet", {"do": "off"})))
    r.step("forget from the console", lambda: r.usb("TAILNET FORGET"))
    if (a.tailnet / "control2").exists():   # another tailnet: nothing of the first one may be left
        def second():
            page_post("/tailnet", {"do": "join", "control": (a.tailnet / "control2").read_text().strip(),
                                   "key": (a.tailnet / "authkey2").read_text().strip()})
            s = wait_status(r, lambda s: s["tailnet"]["state"] == "connected" and s["tailnet"]["ip"].startswith("100.100."), "second tailnet", 420)
            return s["tailnet"]
        ip2 = r.step("join a second control server", second)["ip"]
        time.sleep(20)
        pong = ask("nodes", ip)
        def fresh():
            one, two = (json.loads((r.out / f"{h}.json").read_text()) for h in ("hapanel-headscale", "hapanel-headscale2"))
            keys = lambda nodes: {n[k] for n in nodes for k in ("machine_key", "node_key", "disco_key")}
            check(len(two) == 1 and not keys(one) & keys(two), "an identity key is known to both servers")
            mine = [n for n in one if n["name"].startswith("hapanel-") or n["given_name"].startswith("hapanel-")]
            check(mine and not mine[0].get("online"), f"still online at the first server: {mine}")
            check("pong" not in pong, pong)
            return f"new machine, node and disco keys; offline at the first server; the old address: {pong[:80]}"
        r.step("nothing of the first tailnet is left", fresh)
        r.usb("REBOOT", r"^OK.*$")
        r.set_mark()
        r.step("after a restart: the second tailnet only", lambda: (r.wait(r"^hapanel ready", 300), wait_status(
            r, lambda s: s["tailnet"]["state"] == "connected" and s["tailnet"]["ip"] == ip2, "second again", 420)["tailnet"])[1])
        r.usb("TAILNET FORGET")
        web_signin(r)
    page_post("/mqtt", {"mode": "off"})
    (r.out / "memory.json").write_text(json.dumps(mem, indent=1))


def scenario_browser(r, a):
    """The setup page in real browsers (test/emulator/browser_check.py in Playwright's image, run by emulate.sh in the
    same network namespace): Chromium, WebKit (Safari's engine, as on an iPhone) and Firefox sign in through the
    actual form, use guarded forms (the dashboard picker, who answers), sign out, use the QR link's prefilled code,
    and sign in to Home Assistant in the browser and come back by the result page's link. A scripted client sends
    whatever headers it is told to; a browser sends what browsers send (0.8.0-0.10.0 broke on exactly that)."""
    import http.server
    st = json.loads(a.ha_state.read_text())
    fake = FakeOpenAI()
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ip"] or s["wifi"]["ethernet"], "network", 300)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH view 0 drawn.*$", 180, after_mark=False).group(0))
    r.step("the dashboard list has a second dashboard", lambda: check(
        "value='panel-extras'" in page_get(), "no dashboard list on the page") or "ok")
    r.usb("AICONFIG base http://10.0.2.1:18090/v1")   # an OpenAI key saved, so the page offers the assistant choice
    r.step("OpenAI key saved (fake service)", lambda: r.usb(f"AIKEY {FAKE_KEY.encode().hex()}", r"^(OK|ERR).*$"))
    page_post("/signout", {"x": "1"})
    r.set_mark()

    results = {}
    done = threading.Event()

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *x):
            pass

        def reply(self, code, text):
            b = text.encode()
            self.send_response(code)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            if self.path == "/webcode":   # what a person reads off the screen after tapping Show code
                return self.reply(200, r.usb("WEBCODE", r"^(OK code \d{6}|ERR.*)$").split()[-1])
            if self.path == "/ready":
                return self.reply(200, "ready")
            self.reply(404, "")

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0"))
            results.update(json.loads(self.rfile.read(n)))
            self.reply(200, "ok")
            done.set()

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 18100), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    (r.out / "browser-ready.txt").write_text("ready")
    r.step("the browsers ran", lambda: check(done.wait(1500), "no report from browser_check.py") or "reported")
    srv.shutdown()
    for step in results.get("steps", []):
        r.step(f"{step['browser']}: {step['name']}", lambda step=step: check(step["ok"], step["detail"]) or step["detail"])
    r.step("browsers were checked", lambda: check(
        {"chromium", "webkit"} <= {x["browser"] for x in results.get("steps", [])}, str(results)[:300]) or "ok")
    r.step("no form from a real browser was refused for its origin", lambda: check(
        not re.search(r"^WEB refused .*not from this page.*$", r.log(), re.M),
        (re.search(r"^WEB refused .*not from this page.*$", r.log(), re.M) or [""])[0]) or "ok")
    r.step("the code is never in the log", lambda: check(not re.search(r"code=\d{6}", r.log()), "code in the log") or "ok")


def connect_page(r, key):
    """The page for assistants: needs the code; its configuration names the MCP server the panel hands out by its hash and
    carries a key for AGENT commands and STATUS only; a new key ends the old one; a phone's message is shown."""
    import html
    from hapanel_mcp.panel import Panel, PanelError
    WEB.r = r
    for path in ("/connect", "/connect/mcp.json"):
        b = Web().get(path)
        check("Enter the code shown on the panel" in b and "HAPANEL_KEY" not in b, f"{path} without the code: {b[-300:]}")
    code = r.usb("WEBCODE", r"^OK code \d{6}$").split()[-1]
    b = WEB.get(f"/connect?code={code}")
    check("name=go value=connect" in b and f"value='{code}'" in b, b[-400:])
    b = WEB.post("/login", {"code": code, "go": "connect", "tz": "America/Los_Angeles"}, csrf=False)
    if "Add an assistant" not in b:   # the redirect names the panel's port 80, which is 8080 here
        b = WEB.get("/connect")
    check("Add an assistant" in b and "None yet." in b and "HAPANEL_KEY" not in b, b[-400:])

    def add(name):
        where = WEB.redirect("/connect/new", {"name": name})
        kid = re.search(r"show=([0-9a-f]{8})", where).group(1)
        b = WEB.get(f"/connect?show={kid}")
        check(f"<b>{name}</b>" in b and f"{name}: its configuration" in b, b[-600:])
        config = json.loads(html.unescape(re.search(r"<textarea readonly[^>]*>(.*?)</textarea>", b, re.S).group(1)))
        check(json.loads(WEB.get(f"/connect/mcp.json?id={kid}")) == config, "the file is not what the page shows")
        return kid, config

    kid, config = add("Laptop")
    s = config["mcpServers"]["hapanel"]
    check(s["env"]["HAPANEL_HOST"] == WEB.HOST and f"http://{WEB.HOST}/hapanel_mcp.zip" in s["args"][-1], str(s)[:300])
    compile(s["args"][-1], "launcher", "exec")
    z = urllib.request.urlopen(urllib.request.Request(WEB.BASE + "/hapanel_mcp.zip", headers={"Host": WEB.HOST}), timeout=60).read()
    check(hashlib.sha256(z).hexdigest() in s["args"][-1], "the configuration names another MCP server")
    mine = s["env"]["HAPANEL_KEY"]
    check(mine != key, "the page hands out the console key")
    check(Panel("127.0.0.1", mine).state()["type"] == "agent", "the agents' key does not work")
    said = net_console(mine, ["STATUS", "REBOOT", "TAP 5 5", "SIGNOUT", "VOLUME 1", "HELP"])
    check('"type":"hapanel"' in said[0] and all(x == "ERR agent-key-only" for x in said[1:]), str(said)[-300:])
    WEB.get("/connect")
    r.set_mark()
    b = WEB.post("/message", {"title": "Hi", "text": "It\u2019s **ready**\r\n- one"})
    check("The panel shows it" in b, b[-300:])
    r.wait(r"^UI agent message", 20)
    r.frame("phone-message")
    r.usb("TAP 512 556")
    r.wait(r"^UI agent closed", 20)
    def refused(k):
        try:
            Panel("127.0.0.1", k).state()
            raise Failure("a removed key still works")
        except PanelError as e:
            check(e.code == "authentication", str(e))

    kid2, config2 = add("Desk")
    other = config2["mcpServers"]["hapanel"]["env"]["HAPANEL_KEY"]
    check(other != mine, "two assistants share a key")
    b = WEB.post("/connect/remove", {"id": kid})
    check("Removed" in b and "Laptop" not in b and "Desk" in b, b[-600:])
    refused(mine)
    check(Panel("127.0.0.1", other).state()["type"] == "agent", "removing one removed the other")
    b = WEB.post("/agentkey", {})
    check("Every assistant is disconnected" in b and "None yet." in b, b[-400:])
    refused(other)
    check(mine not in r.log() and other not in r.log() and key not in r.log().replace(f"KEY {key}", ""), "a key in the log")
    return "code needed; a key each; hash matches; message shown; one removed alone, then all"


def trouble(r):
    bad = re.findall(r"^.*(?:task_wdt|Guru Meditation|abort\(\)|stack overflow|MASCOT the faces are not).*$", r.log(), re.M)
    check(not bad, str(bad[:3]))


def scenario_mascot(r, a):
    """The mascot on the Dashboard for two minutes, and touch, a prompt, a message and the microphone sign beside it."""
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF")
    p = Panel("127.0.0.1", key, name="Claude")
    page = lambda: r.usb("UI", r"^OK page \S+$").split()[-1]
    said = lambda s: {k: s[k] for k in ("heap_usable", "heap_usable_min", "heap_usable_largest", "lvgl_stack", "mascot")}
    print("HOME", json.dumps(said(r.status())), flush=True)
    r.usb("OPEN dashboard")
    time.sleep(12)
    r.frame("asleep")
    print("ASLEEP", json.dumps(said(r.status())), flush=True)
    p.here("0badcafe")

    def poke():
        """Three touches: three different animations. More: annoyed, then angry. Left alone: calm again."""
        time.sleep(3)
        got = []
        for i in range(9):
            seen = len(r.log())
            for _ in range(3):   # a tap lasts 150 ms: a busy emulator can miss it
                r.usb("TAP 312 250")
                time.sleep(1)
                m = re.search(r"MASCOT touched: (\S+)", r.log()[seen:])
                if m:
                    break
            check(m, f"touch {i + 1} did nothing")
            got.append(m.group(1))
            if i in (3, 8):
                r.frame("annoyed" if i == 3 else "angry")
        check(got[0] != got[1] != got[2] and got[3] == "annoyed" and got[-1] == "angry", str(got))
        seen = len(r.log()); r.usb("TAP 40 300"); time.sleep(2)
        check("MASCOT touched" not in r.log()[seen:], "a touch beside him counted")
        time.sleep(10); r.frame("calm")
        return " ".join(got)
    r.step("touching him", poke)

    def strolls():
        end, seen, i = time.time() + 125, [], 0
        while time.time() < end:
            time.sleep(8)
            i += 1
            r.frame(f"awake-{i:02}")
            s = r.status()
            check(s["app"] == "dashboard" and not s["clock"]["showing"] and s["crashes"] == 0 and s["rtc_boots"] == 1, str(s))
            seen.append(said(s))
            if i % 5 == 0:
                p.here("0badcafe")
        for x in seen:
            print("AWAKE", json.dumps(x), flush=True)
        shots = {(r.out / f"awake-{n:02}.png").read_bytes() if (r.out / f"awake-{n:02}.png").exists() else (r.out / f"frame-awake-{n:02}.png").read_bytes() for n in range(1, i + 1)}
        check(len(shots) > i // 2, "he hardly moves")
        fps = [x["mascot"]["fps"] for x in seen]
        return f"{i} looks, {len(shots)} different pictures, {min(fps)} to {max(fps)} fps"
    r.step("two minutes awake", strolls)
    r.step("no watchdog or memory trouble", lambda: trouble(r) or "ok")

    def touch():
        r.usb("TAP 908 24"); time.sleep(1.5); check(page() != "status", "the cog did not open Settings")
        r.usb("TAP 96 36"); time.sleep(1.5); check(page() == "status", "Back did not go to the Dashboard")
        r.set_mark(); r.usb("TAP 32 24"); r.wait(r"^UI open home$", 20)
        r.usb("OPEN dashboard"); time.sleep(1)
        return "the cog, Back and Home"
    r.step("touch", touch)

    def prompt():
        r.set_mark()
        n = p.ask_to_listen("Shall I deploy to production?", 20)
        r.wait(r"^UI agent ask", 20); time.sleep(2.5); r.frame("ask")
        r.usb("TAP 646 556"); r.wait(r"^UI agent recording", 20)
        s = r.status()
        check(s["privacy"]["microphone"] == "recording" and re.search(r"^PRIVACY microphone recording$", r.log(), re.M), str(s["privacy"]))
        time.sleep(1.5); r.frame("recording")
        p.cancel(n); r.wait(r"^UI agent closed", 30)
        wait_status(r, lambda s: s["privacy"]["microphone"] == "off", "microphone off", 20)
        return "asked, Allow, red microphone, cancelled, off"
    r.step("a prompt and the microphone sign", prompt)

    def message():
        r.set_mark(); p.show("All 214 tests passed.\n\nReady to deploy.", "Build finished")
        r.wait(r"^UI agent message", 20); time.sleep(4); r.frame("message")
        r.usb("TAP 512 556"); r.wait(r"^UI agent closed", 20)
        for face in ("side_eye", "walk", "wave"):
            with p.session() as c:
                c.command(f"AGENT FACE {face}")
            time.sleep(3 if face != "wave" else 0.5); r.frame(face)
        return p.state()["face"]
    r.step("a message, then a face by name", message)
    p.bye("0badcafe")
    time.sleep(8); r.frame("asleep-again")
    print("AFTER", json.dumps(said(r.status())), flush=True)
    r.step("no trouble at the end", lambda: trouble(r) or "ok")
    r.stop(); r.procs = []
    loud = wav_level(r.out / "speaker.wav") if (r.out / "speaker.wav").exists() else 0
    r.step("silent from the start to the end", lambda: (check(loud < 0.01, f"{loud} s"), f"{loud:.3f} s of sound")[1])


def scenario_wear(r, a):
    """What the mascot wears: by the day, chosen, kept; and what it costs to draw. On an older image: only the cost, bare."""
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF"); r.usb("OPEN dashboard"); r.usb("ZONE America/Los_Angeles")
    p = Panel("127.0.0.1", key, name="Claude")
    say = lambda line: r.usb("AGENT " + line, r"^(OK|ERR).*$")
    worn = lambda: p.state().get("wear")
    here = lambda epoch: say(f"HERE 0badcafe {epoch} Claude")

    def cost(label):
        for face in ("hello", "walk"):
            say(f"FACE {face} hold"); time.sleep(15)   # he walks back first
            got = []
            for _ in range(10):
                time.sleep(3.2); got.append(r.status()["mascot"])
            here(0)
            print("COST", label, face, "ms", sorted(x["ms"] for x in got), "most", max(x["most_ms"] for x in got), "fps", sorted(x["fps"] for x in got), flush=True)
        say("FACE CLEAR")
    s = r.status()
    print("MEMORY", {k: s[k] for k in s if k.startswith("heap") or k.startswith("lvgl")}, flush=True)
    if not worn():
        here(1797962400); time.sleep(2); cost("bare, older image")
        return
    r.step("nothing while the date is not known", lambda: check(worn()["set"] == "auto" and worn()["now"] == "", str(worn())) or worn())
    here(1798347600); time.sleep(1)   # 27 December 05:00 in UTC; the first time it is told, it keeps

    def zones():
        r.usb("ZONE Europe/London"); check(worn()["now"] == "", "London: the 27th")
        r.usb("ZONE America/Los_Angeles"); check(worn()["now"] == "santa_hat", "Los Angeles: still the 26th")
        return "none on the 27th in London, the Santa hat on the 26th in Los Angeles"
    r.step("the day is the panel's own", zones)
    time.sleep(1); r.frame("hat")
    cost("santa")
    say("WEAR off"); r.step("off", lambda: check(worn()["now"] == "", str(worn())) or "ok")
    cost("off")
    r.step("a name it does not have", lambda: check(say("WEAR crown") == "ERR nothing-like-that", "taken") or "refused")
    say("WEAR auto")
    n = p.show("All 214 tests passed.", "Build finished"); time.sleep(4); r.frame("hat-message")
    r.usb("TAP 512 556"); time.sleep(2)

    def by_touch():
        r.usb("OPEN settings dashboard"); time.sleep(2)
        r.frame("settings")
        r.usb("TAP 870 372"); time.sleep(2); r.frame("settings-open")
        r.usb("TAP 870 520"); time.sleep(2); r.frame("settings-picked")
        check(worn()["set"] == "santa_hat", str(worn()))
        return "the Santa hat, by touch"
    r.step("Settings", by_touch)
    say("WEAR party_hat"); time.sleep(1)
    r.usb("OPEN dashboard"); time.sleep(3); r.frame("party")
    at = len(r.log()); r.usb("REBOOT")
    end = time.time() + 600
    while "UI ready" not in r.log()[at:] and time.time() < end:
        time.sleep(1)
    time.sleep(5)
    r.step("kept after a restart", lambda: check(json.loads(r.usb("AGENT STATE", r"^\{\"type\":\"agent\".*$"))["wear"]["set"] == "party_hat", "forgotten") or "party_hat")
    r.step("no trouble at the end", lambda: trouble(r) or "ok")


def scenario_upgrade(r, a):
    """From the firmware in --flash, running from ota_1, to --sequence by a signed network update, and GOBACK.
    With --tailnet (both images built with test/tailnet/insecure.sdkconfig) the panel joins it first and must stay joined."""
    new = next(p for p in a.images.iterdir() if p.name == a.sequence.split(",")[0])
    vn = re.search(r"v(\d+\.\d+\.\d+(?:-\w+)?)-signed", new.name).group(1)
    sys.path.insert(0, "/repo/tools")
    import cable_slot as cs
    old = a.flash.read_bytes().ljust(0x1000000, b"\xff")
    image, app = bytearray(old), full_app(old)
    for at in cs.SLOTS.values():
        image[at:at + len(app)] = app
    for sector, seq in ((0, 3), (1, 4)):
        at = cs.OTADATA + sector * cs.SECTOR
        image[at:at + 32] = struct.pack("<I20sII", seq, b"\xff" * 20, 2, cs.crc(seq))
    flash = Path("/tmp/board.bin")
    flash.write_bytes(image)
    valid = lambda v: wait_status(r, lambda s: s["ota_state"] == "valid" and s["version"] == v, "confirmed", 400)
    r.start(flash)
    r.step(f"{a.version} runs from ota_1", lambda: boot_ok(r, "ota_1", a.version) or "ok")
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    wait_status(r, lambda s: s["wifi"]["ip"] != "", "an address", 300)   # over the emulator's cable: no Wi-Fi handshake to time
    r.usb("VOLUME 37")
    joined = lambda ip="100.": wait_status(r, lambda s: s["tailnet"]["state"] == "connected" and s["tailnet"]["ip"].startswith(ip), "tailnet", 420)["tailnet"]
    if a.tailnet:
        sys.path.insert(0, "/repo/mcp")
        from hapanel_mcp.panel import Panel
        hint = lambda: Panel("127.0.0.1", key, name="Clock").here("0badcafe")   # no time servers here: a program's hello tells the time
        hint()
        web_signin(r)
        page_post("/tailnet", {"do": "join", "control": (a.tailnet / "control").read_text().strip(), "key": (a.tailnet / "authkey").read_text().strip()})
        ip = r.step("joins a tailnet", joined)["ip"]
    r.step(f"it takes the signed {vn}", lambda: send_update(r, key, new))
    r.step(f"{vn} starts from ota_0 and confirms itself", lambda: (boot_ok(r, "ota_0", vn), valid(vn))[1]["previous"])
    r.step("volume and key kept", lambda: (check(r.status()["voice"]["volume"] == 37, "volume"), check(
        r.usb("KEY", r"^KEY \S+$").split()[1] == key, "key"), "kept")[2])
    if a.tailnet:
        r.step(f"{vn} is on the tailnet again, same address, no key", lambda: (hint(), joined(ip))[1])
    r.set_mark()
    r.step(f"GOBACK to {a.version}", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_1", a.version), valid(a.version))[2]["previous"])
    if a.tailnet:
        r.step(f"{a.version} is on the tailnet again too", lambda: (hint(), joined(ip))[1])
    r.step("no trouble", lambda: trouble(r) or "ok")
    r.stop(); r.procs = []
    loud = wav_level(r.out / "speaker.wav") if (r.out / "speaker.wav").exists() else 0
    r.step("silent through all three starts", lambda: (check(loud < 0.01, f"{loud} s"), f"{loud:.3f} s of sound")[1])


def scenario_factory(r, a):
    """What is left when the update slots fail: the full image crashes three times with nothing in the other slot, the
    factory image takes over with the same settings and can be reached, and an update leads back to the full one."""
    new = next(p for p in a.images.iterdir() if p.name == a.sequence.split(",")[0])
    vn = re.search(r"v(\d+\.\d+\.\d+)", new.name).group(1)
    r.start(a.flash)
    r.step("the full image starts from ota_0", lambda: (check(started(r, a.version) == "ota_0", "not from ota_0"), "ok")[1])
    r.step("it has the wake word", lambda: (lambda v: (check(v["wake_word"] and v["model"] != "none", str(v)), v["model"])[1])(
        wait_status(r, lambda s: s["voice"]["model"] != "none", "the wake word model", 60)["voice"]))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    r.usb("VOLUME 37")
    join_wifi(r)
    r.step("three crashes: the factory image", lambda: crash_loop(r, a.version, "factory"))
    r.step("same Wi-Fi, volume and key; no wake word", lambda: (lambda s: (
        check(s["voice"]["volume"] == 37 and not s["voice"]["wake_word"] and s["wifi"]["saved"] >= 1, str(s)),
        check(r.usb("KEY", r"^KEY \S+$").split()[1] == key, "key"), s["partition"])[2])(
        wait_status(r, lambda s: s["wifi"]["state"] == "connected", "Wi-Fi rejoined", 300)))
    r.step("the phone page answers", lambda: (check("hapanel" in WEB.get().lower(), "no page"), "ok")[1])
    r.step("it can go back to the full image", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_0", a.version))[1] or "ok")
    r.step("the wake word is on again", lambda: wait_status(r, lambda s: s["voice"]["wake_word"], "wake word", 60)["voice"]["model"])
    def crash_unconfirmed():
        r.set_mark()
        r.panic_from = 1 << 40   # this crash is the test's own
        r.usb("CRASHTEST", r"^OK crashing")
        boot_ok(r, "factory", a.version)
        r.panic_from = r.mark
        return "ok"
    r.step("one crash before it has confirmed itself: the factory image", crash_unconfirmed)
    r.step(f"the factory image takes the signed {vn}", lambda: (wait_status(
        r, lambda s: s["wifi"]["ip"] != "", "an address", 300), send_update(r, key, new))[1])
    r.step(f"{vn} starts from ota_0 and confirms itself", lambda: (boot_ok(r, "ota_0", vn),
                                                                r.wait(r"UPDATE confirmed valid", 400).group(0))[1])


class Mcp:
    """The MCP server as an assistant runs it: a real client over stdio, kept open; call() returns a future."""
    def __init__(self, key):
        import asyncio, concurrent.futures
        self.loop, self.up = asyncio.new_event_loop(), concurrent.futures.Future()

        async def live():
            from mcp import ClientSession, StdioServerParameters
            from mcp.client.stdio import stdio_client
            p = StdioServerParameters(command=sys.executable, args=["-m", "hapanel_mcp.server"], env={
                "PATH": os.environ["PATH"], "PYTHONPATH": os.environ["PYTHONPATH"], "HAPANEL_HOST": "127.0.0.1", "HAPANEL_KEY": key, "HAPANEL_NAME": "Claude"})
            self.end = asyncio.Event()
            async with stdio_client(p) as (rd, wr), ClientSession(rd, wr) as s:
                await s.initialize()
                await s.list_tools()
                self.session = s
                self.up.set_result(True)
                await self.end.wait()
        self.thread = threading.Thread(target=lambda: self.loop.run_until_complete(live()), daemon=True)
        self.thread.start()
        self.up.result(60)

    def call(self, tool, **args):
        import asyncio
        return asyncio.run_coroutine_threadsafe(self.session.call_tool(tool, args), self.loop)

    def close(self):
        self.loop.call_soon_threadsafe(self.end.set)
        self.thread.join(20)


def scenario_look(r, a):
    """The camera for assistants, through the MCP server: the sensor is a register file that says it is an OV02C10, and
    the pictures are the emulated MIPI receiver's colour bars (blue, red, ... as it makes them)."""
    import base64, io
    from PIL import Image, ImageStat
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel, PanelError
    r.extra = ("--i2c-dev", "0:0x36,width=2,fill=0,reg=0x300a=0x56,reg=0x300b=0x02", "--csi-fps", "15")
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF"); r.usb("OPEN dashboard")
    p = Panel("127.0.0.1", key, name="Claude")
    NOT_NOW, ALLOW, TAKE, IN_3, CANCEL = (378, 556), (646, 556), (920, 149), (920, 315), (920, 474)
    AGAIN, SEND, STOP, PAUSE, THROW, LEAVE = (920, 129), (920, 295), (844, 368), (844, 526), (338, 381), (686, 381)
    press = lambda at: r.usb("TAP %d %d" % at)
    camera = lambda: r.status()["privacy"]["camera"]
    said = lambda what, t=60: r.wait(rf"^AGENT {what}", t).group(0)

    def went(at, what, t=60):
        r.set_mark()
        r.p4.stdin.write(b"TAP %d %d\n" % at); r.p4.stdin.flush()
        return said(what, t)

    def off():
        r.wait(r"^PRIVACY camera off", 30)
        log = r.log()
        check(log.rindex("CAMERA off") < log.rindex("PRIVACY camera off"), "the sign went before the camera")
        check(camera() == "off", "still on")

    check(camera() == "off" and "CAMERA on" not in r.log(), "the camera ran at the start")
    before = r.status()
    m = Mcp(key)
    time.sleep(3)
    r.frame("look-dashboard")

    def prompt(f="look", want="look asking", **args):
        r.set_mark()
        t = m.call(f, **args)
        said(want)
        r.wait(r"^UI agent look", 20, False)
        return t

    def one():
        t = prompt(reason="Hold up the label on the back of the router, so that I can read its serial number. Both lines under the bar code matter, and the small print at the bottom too, if the light in the room allows it.")
        time.sleep(1.5); r.frame("look-ask")
        check(net_console(key, ["TAP %d %d" % ALLOW])[0] == "OK", "tap refused")
        r.wait(r"^AGENT a remote tap does not count for the camera", 20)
        check("CAMERA on" not in r.log() and p.look()["state"] == "asking", "a network tap opened it")
        went(ALLOW, "look live")
        r.wait(r"^PRIVACY camera on", 20); r.wait(r"^CAMERA on", 30)
        check(camera() == "on", "STATUS says off")
        time.sleep(4); r.frame("look-live")
        try:
            p.picture(dict(p.look(), picture={"n": 1, "bytes": 100}))
            raise Failure("a picture before Send")
        except PanelError as e:
            check(e.code == "no-picture", str(e))
        went(IN_3, "look countdown"); time.sleep(0.2); r.frame("look-countdown")
        said("look review"); off(); r.frame("look-review")
        went(AGAIN, "look live"); r.wait(r"^CAMERA on", 30); time.sleep(3)
        went(TAKE, "look review"); time.sleep(1)
        check(not t.done() and p.look()["picture"]["bytes"] == 0, "it told of a picture before Send")
        went(SEND, "look sent"); t0 = time.time()
        got = t.result(60)
        took = time.time() - t0
        said("look fetched"); r.frame("look-sent")
        check(not got.isError and got.content[0].type == "image", str(got)[:300])
        jpg = base64.b64decode(got.content[0].data)
        (r.out / "picture.jpg").write_bytes(jpg)
        im = Image.open(io.BytesIO(jpg)).convert("RGB")
        check(im.size == (1280, 720) and max(ImageStat.Stat(im).stddev) > 20, f"{im.size}, {ImageStat.Stat(im).stddev}")
        # On the panel the live picture is mirrored, and the still one is not.
        def bars(name, at):
            f = Image.open(r.out / f"frame-{name}.png").convert("RGB").crop((at[0], at[1], at[0] + 800, at[1] + 450)).resize((32, 18))
            return list(f.getdata())
        sent = list(im.resize((32, 18)).getdata())
        flip = [sent[y * 32 + 31 - x] for y in range(18) for x in range(32)]
        far = lambda a, b: sum(abs(x - y) for c, d in zip(a, b) for x, y in zip(c, d)) / len(a) / 3
        still, live = bars("look-review", (16, 64)), bars("look-live", (16, 64))
        check(far(still, sent) < 12, f"the still picture is not the one that was sent: {far(still, sent):.0f}")
        mirror = f"still {far(still, sent):.0f} (turned {far(still, flip):.0f}), live {far(live, flip):.0f} (not turned {far(live, sent):.0f})"
        return f"{got.content[1].text}; {took:.1f} s from Send; difference: {mirror}"
    r.step("look: asked, allowed by touch, taken, sent", one)

    def no():
        t = prompt(reason="Once more?")
        time.sleep(0.5); press(NOT_NOW)
        a1 = t.result(30).content[0].text
        a2 = m.call("look", reason="Please?").result(30).content[0].text
        check("Not now" in a1 and "a moment ago" in a2, f"{a1} / {a2}")
        r.frame("look-refused")
        end = r.status()["uptime_s"] + 32   # by the board's clock: the emulator can be slower than real time
        while r.status()["uptime_s"] < end: time.sleep(1)
        t = prompt(reason="A quick one?", expires_seconds=4)
        check("Nobody" in t.result(40).content[0].text, "not expired")
        t = prompt(reason="And now?")
        time.sleep(2); went(ALLOW, "look live"); r.wait(r"^CAMERA on", 30); time.sleep(1)
        went(CANCEL, "look cancelled"); off()
        check("cancelled" in t.result(30).content[0].text, "not cancelled")
        return "refused, not asked again, expired, cancelled"
    r.step("look: every way to say no", no)

    def watch():
        t = prompt("watch", "watch asking", reason="I follow the soldering and tell you when a joint looks cold.", minutes=2, every_seconds=2)
        time.sleep(1.5); r.frame("watch-ask")
        went(ALLOW, "watch watching"); r.wait(r"^CAMERA on", 30)
        check("Allowed for 2 min" in t.result(30).content[0].text, "not allowed")
        words = []
        for _ in range(3):
            got = m.call("watch_picture").result(60)
            check(got.content[0].type == "image", str(got)[:300])
            words.append(got.content[1].text)
        time.sleep(1); r.frame("watch")
        r.set_mark(); r.usb("SCREEN OFF"); off()                       # nothing to be seen: no camera
        n = p.look()["picture"]["n"]; time.sleep(6)
        check(p.look()["paused"] and p.look()["picture"]["n"] == n, "a picture with the screen off")
        r.set_mark(); r.usb("SCREEN ON"); r.wait(r"^CAMERA on", 30)
        r.set_mark(); p.show("Lunch is ready", "Kitchen"); off()        # a message comes in front
        check(p.look()["paused"], "not paused"); r.set_mark(); press((512, 556)); r.wait(r"^CAMERA on", 30)
        went(PAUSE, "watch watching aside"); off(); time.sleep(1); r.frame("watch-aside")
        r.set_mark(); press((680, 540)); r.wait(r"^CAMERA on", 30); time.sleep(1)
        t0 = time.time(); went(STOP, "watch stopped"); off()
        took = time.time() - t0; r.frame("watch-stopped")
        end = m.call("watch_picture").result(30).content[0].text
        check("pressed Stop" in end, end)
        return f"{words}; off {took:.1f} s after Stop"
    r.step("watch: pictures, pauses, Stop", watch)

    def shown():
        time.sleep(3)
        went((680, 540), "show live"); r.wait(r"^CAMERA on", 30); time.sleep(3); r.frame("show-live")
        went(TAKE, "show review"); time.sleep(1); went(SEND, "show sent"); time.sleep(1); r.frame("show-waits")
        went(LEAVE, "show sent aside"); time.sleep(1); r.frame("show-aside")
        told = m.call("look", reason="Anything?").result(30).content[0].text
        got = m.call("look", waiting=True).result(30)
        check("waiting=true" in told and got.content[0].type == "image", told)
        said("show fetched"); r.frame("show-fetched")
        check("No picture" in m.call("look", waiting=True).result(30).content[0].text, "still there")
        return got.content[1].text
    r.step("a picture the person shows", shown)

    def alone():
        """The assistant goes away during a watch: the camera goes off."""
        time.sleep(9)
        t = prompt("watch", "watch asking", reason="x", minutes=1)
        board_wait(r, 1.5); went(ALLOW, "watch watching"); r.wait(r"^CAMERA on", 30); t.result(30)
        r.set_mark(); m.close(); said("watch gone"); off()
        return "off"
    r.step("the assistant goes away", alone)

    def memory():
        r.usb("OPEN settings dashboard"); time.sleep(1); r.frame("look-settings")
        st = r.status()
        check(st["crashes"] == 0 and not re.search(r"soldering|serial number", r.log()), "a crash, or words in the log")
        low = [int(x) for x in re.findall(r"camera closed, lowest usable internal RAM (\d+)", r.log())]
        free = lambda s: (s["heap_usable"], s["heap_psram"])
        return f"usable internal, PSRAM free before {free(before)}, after {free(st)}; lowest while it ran {min(low)}; ever {st['heap_usable_min']}"
    r.step("memory", memory)


# ---------------------------------------------------------------- photos (docs/PHOTOS.md), in four parts
def picture(kind, size=(2400, 1600), fmt="JPEG", **kw):
    """A made-up photo: hills under a sky, light or dark, with some grain, and a red mark in its top left corner."""
    import io, random
    from PIL import Image, ImageDraw, ImageFilter
    rnd, (w, h) = random.Random(kind), size
    sky, land = {"light": ((250, 250, 245), (225, 232, 215)), "dark": ((8, 10, 28), (4, 14, 10)), "tall": ((250, 170, 90), (60, 40, 70))}.get(
        kind, (tuple(rnd.randrange(60, 230) for _ in range(3)), tuple(rnd.randrange(20, 160) for _ in range(3))))
    im = Image.new("RGB", size, sky)
    d = ImageDraw.Draw(im)
    for layer in range(5):
        y, pts = h * (0.45 + layer * 0.11), [(0, h)]
        for x in range(0, w + 41, 40):
            y += rnd.randrange(-h // 60, h // 60 + 1)
            pts.append((x, y))
        d.polygon(pts + [(w, h)], fill=tuple(max(0, c - layer * 9 + rnd.randrange(8)) for c in land))
    grain = Image.frombytes("L", (w // 4, h // 4), rnd.randbytes((w // 4) * (h // 4))).resize(size)
    im = Image.blend(im, grain.convert("RGB"), 0.05).filter(ImageFilter.GaussianBlur(1))
    ImageDraw.Draw(im).rectangle((w // 40, h // 6, w // 10, h // 4), fill="red")
    out = io.BytesIO()
    im.save(out, fmt, **kw)
    return out.getvalue()


def photos_start(r, a, fresh=True):
    """Up, with the panel's client; the time is not known yet (p.here gives it)."""
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    r.key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF"); r.usb("SOUND none")
    p = Panel("127.0.0.1", r.key, name="Claude")
    s = p.photos()
    check(not fresh or (s["photos"] == 0 and s["settings"]["saver"] == "off" and not s["settings"]["clock"] and s["card"]["state"] == "off"), f"not as installed: {s}")
    return p


def memory_words(s):
    return {k: s[k] for k in ("heap_usable", "heap_usable_min", "heap_usable_largest", "heap_psram", "lvgl_stack")}


def refused_with(fn, code):
    from hapanel_mcp.panel import PanelError
    try:
        fn()
    except PanelError as e:
        check(e.code == code, f"{e.code} instead of {code}")
        return code
    raise Failure(f"not refused ({code})")


def until(fn, want, timeout=40):
    end = time.time() + timeout
    while (got := fn()) != want:
        if time.time() > end:
            raise Failure(f"{got} instead of {want}")
        time.sleep(0.7)
    return got


def at_mark(r, x=60, y=100):
    """The colour on the screen at a place, once it is drawn."""
    from PIL import Image
    r.frame("probe")
    with Image.open(r.out / "frame-probe.png") as im:
        return im.convert("RGB").getpixel((x, y))


def scenario_photos(r, a):
    """The Photos app with its own storage: empty, adding through the MCP server, the list, the slideshow, deleting."""
    from hapanel_mcp import pictures
    p = photos_start(r, a)
    before = r.status()
    now = lambda: p.photos()["show"]
    d = Path("/tmp/pics"); d.mkdir()
    r.frame("photos-home")

    def empty():
        r.set_mark(); r.usb("TAP 632 242"); r.wait(r"^UI open photos$", 20); time.sleep(1); r.frame("photos-empty")
        refused_with(lambda: p.photo_do("START"), "no-photos")
        r.usb("TAP 512 410"); time.sleep(1); check(r.usb("UI", r"^OK page \S+$").endswith("phone"), "no QR code"); r.frame("photos-phone")
        r.usb("OPEN home")
        return "says how; opens the QR code"
    r.step("no photos yet", empty)

    from PIL import Image
    exif = Image.Exif(); exif[0x0112] = 6; exif[0x010F] = "SecretCamera"; exif.get_ifd(0x8825)[2] = (12.0, 34.0, 56.0)
    (d / "a light day.jpg").write_bytes(picture("light"))
    (d / "b-night.jpg").write_bytes(picture("dark"))
    (d / "c-tall.jpg").write_bytes(picture("tall", (2000, 1500), exif=exif))   # lies on its side
    (d / "d-wide.png").write_bytes(picture("d", (1600, 1000), "PNG"))
    (d / "broken.jpg").write_bytes(b"\xff\xd8 no")
    m = Mcp(r.key)

    def add():
        got = json.loads(m.call("photos_add", paths=[str(d)]).result(300).content[0].text)
        ok = [x["name"] for x in got["photos"] if "name" in x]
        check(ok == ["a-light-day.jpg", "b-night.jpg", "c-tall.jpg", "d-wide.jpg"], str(got))
        for i in p.photo_list():   # read back: what was sent, byte for byte, with nothing of the EXIF
            sent = pictures.prepare(next(f for f in d.iterdir() if pictures.name_for(f) == i["name"]).read_bytes())
            back = p.photo_get(i)
            check(back == sent and b"Secret" not in back and b"Exif" not in back, f"{i} came back different")
        check([(i["width"], i["height"]) for i in p.photo_list()] == [(1024, 600), (1024, 600), (450, 600), (1024, 600)], str(p.photo_list()))
        check("SecretCamera" not in r.log() and "a-light" not in r.log(), "a name in the log")
        return [i["bytes"] for i in p.photo_list()]
    r.step("four added through the MCP server; read back the same", add)

    def grid():
        r.usb("OPEN photos list"); time.sleep(8); r.frame("photos-list")
        r.usb("TAP 160 220"); time.sleep(1); r.frame("photos-one")
        return "ok"
    r.step("the list, and one photo's page", grid)

    def move():
        r.usb("TAP 509 442")   # Later
        until(lambda: [i["name"] for i in p.photo_list()][:2], ["b-night.jpg", "a-light-day.jpg"])
        r.usb("TAP 780 442")   # Close
        m.call("photos_move", name="a-light-day.jpg", place=1).result(60)
        check([i["name"] for i in p.photo_list()] == ["a-light-day.jpg", "b-night.jpg", "c-tall.jpg", "d-wide.jpg"], str(p.photo_list()))
        return "on the display, and through the MCP server"
    r.step("a photo is moved", move)

    def show():
        p.photo_do("SET", "interval", 3600)
        r.usb("OPEN photos"); until(now, {"state": "showing", "photo": "a-light-day.jpg"}); r.frame("photos-landscape")
        c = at_mark(r); check(c[0] > 225 and c[1] < 40 and c[2] < 40, f"the red mark is not where it was in the photo: {c}")
        dark = lambda: at_mark(r, 500, 60)
        sky = dark()
        check(all(abs(a - b) < 10 for a, b in zip(sky, (243, 243, 238))), f"the light sky is not as in the photo: {sky}")
        went = lambda what, name, state="showing": (r.usb(what), until(now, {"state": state, "photo": name}))
        went("TAP 1000 300", "b-night.jpg"); r.frame("photos-dark")
        check(all(abs(a - b) < 10 for a, b in zip(dark(), (15, 17, 34))), f"the dark sky is not as in the photo: {dark()}")
        went("SWIPE 800 300 300 300", "c-tall.jpg"); r.frame("photos-portrait")
        went("SWIPE 300 300 800 300", "b-night.jpg"); went("TAP 30 300", "a-light-day.jpg")
        went("TAP 30 300", "d-wide.jpg"); went("TAP 1000 300", "a-light-day.jpg")
        bar = lambda what, name, state="showing": (buttons(r), went(what, name, state))
        buttons(r); r.frame("photos-controls"); buttons(r)
        went("TAP 220 524", "a-light-day.jpg", "paused"); r.frame("photos-paused")
        bar("TAP 308 524", "b-night.jpg", "paused"); bar("TAP 220 524", "b-night.jpg")
        r.set_mark(); r.usb("SWIPE 512 150 512 500"); r.wait(r"^UI open home$", 20)
        check(now()["state"] == "stopped", "still showing")
        return "taps, swipes, pause, leaving"
    r.step("the slideshow by hand", show)

    def by_api():
        names = {i["name"] for i in p.photo_list()}
        m.call("photos_show", name="c-tall.jpg").result(60); until(now, {"state": "showing", "photo": "c-tall.jpg"})
        m.call("photos_show", action="pause").result(60); check(now()["state"] == "paused", str(now()))
        m.call("photos_show", action="next").result(60); until(now, {"state": "paused", "photo": "d-wide.jpg"})
        said = json.loads(m.call("photos_settings", interval_seconds=5, shuffle=True).result(60).content[0].text)
        check(said["interval"] == 5 and said["shuffle"], str(said))
        m.call("photos_show", action="resume").result(60)
        seen, end = set(), time.time() + 240
        while seen != names and time.time() < end:
            seen.add(now()["photo"]); time.sleep(1)
        check(seen == names, f"only {seen}")
        check(r.status()["clock"]["showing"] is False, "a clock over the show")
        m.call("photos_show", action="stop").result(60); check(now()["state"] == "stopped", str(now()))
        for k, v in (("interval", 4), ("interval", "x"), ("shuffle", "maybe"), ("saver", "yes"), ("saver_after", 5), ("clock_position", "left")):
            refused_with(lambda: p.photo_do("SET", k, v), "bad-value")
        refused_with(lambda: p.photo_do("SET", "colour", 1), "unknown-setting")
        refused_with(lambda: p.photo_do("NEXT"), "not-showing")
        return "show, pause, next, 5 s each shuffled, stop; wrong values refused"
    r.step("the slideshow through the MCP server", by_api)

    def over():
        p.photo_do("SET", "interval", 3600); p.photo_do("START"); until(lambda: now()["state"], "showing")
        r.set_mark(); p.show("Lunch is ready", "Kitchen"); r.wait(r"^UI agent message", 20); r.frame("photos-message")
        r.usb("TAP 512 556"); r.wait(r"^UI agent closed", 20); until(lambda: now()["state"], "showing")
        r.set_mark(); n = p.ask("Lunch?", ["Pizza", "Salad"]); r.wait(r"^UI agent", 20); board_wait(r, 1.5); r.frame("photos-question"); p.cancel(n)
        until(lambda: now()["state"], "showing")
        return "both appear, and the photo comes back"
    r.step("a message and a question over the slideshow", over)

    def memory():
        p.photo_do("SET", "interval", 5); time.sleep(40)
        show = r.status()
        r.usb("OPEN photos list"); time.sleep(8); in_list = r.status()
        r.usb("OPEN home"); time.sleep(8); after = r.status()
        for what, s in (("before", before), ("slideshow", show), ("list", in_list), ("after", after)):
            print("MEMORY", what, json.dumps(memory_words(s)), flush=True)
        check(show["heap_usable"] > before["heap_usable"] - 12000, "the slideshow keeps internal RAM")
        check(after["heap_psram"] > before["heap_psram"] - 200000, "PSRAM not given back")
        return "see MEMORY"
    r.step("memory", memory)

    def delete():
        r.usb("OPEN photos list"); time.sleep(6)
        r.usb("TAP 160 220"); time.sleep(1); r.usb("TAP 645 442"); time.sleep(1); r.frame("photos-delete")
        check(len(p.photo_list()) == 4, "deleted before it was confirmed")
        r.usb("TAP 667 442"); time.sleep(1.5); check(len(p.photo_list()) == 4, "Keep deleted it"); r.frame("photos-kept")
        r.usb("TAP 160 220"); time.sleep(1); r.usb("TAP 645 442"); time.sleep(1); r.usb("TAP 385 442")
        until(lambda: [i["name"] for i in p.photo_list()], ["b-night.jpg", "c-tall.jpg", "d-wide.jpg"]); time.sleep(5); r.frame("photos-deleted")
        said = m.call("photos_delete", names=["c-tall.jpg", "d-wide.jpg", "nope.jpg"]).result(60)
        check(said.isError and "nope.jpg" in said.content[0].text and len(p.photo_list()) == 1, str(said))
        p.photo_do("START"); until(lambda: now()["state"], "showing"); p.photo_do("DELETE", "b-night.jpg")   # the one on the screen, the last
        until(lambda: now()["state"], "stopped"); time.sleep(1); r.frame("photos-all-gone")
        return "asked first; Keep keeps; through the MCP server; the last one while it is shown"
    r.step("deleting", delete)

    def script():
        """The command people run, as its own process, on a folder."""
        key = Path("/tmp/photos.key"); key.write_text(r.key)
        def run(*args):
            c = subprocess.run([sys.executable, "-m", "hapanel_mcp.cli", "photos", *args], capture_output=True, text=True, timeout=180,
                               env={**os.environ, "PYTHONPATH": "/repo/mcp:" + os.environ.get("PYTHONPATH", ""), "HAPANEL_HOST": "127.0.0.1", "HAPANEL_KEY_FILE": str(key)})
            check(c.returncode == 0 or "broken.jpg: not a picture" in c.stderr and "4 of 5 added" in c.stderr, c.stdout + c.stderr); return c.stdout
        run("add", str(d), "--start"); until(lambda: now()["state"], "showing")
        check(len(p.photo_list()) == 4 and "c-tall.jpg" in run("list"), str(p.photo_list()))
        run("delete", "b-night.jpg"); check(len(p.photo_list()) == 3, "not deleted")
        return "a folder added and shown, listed, one deleted"
    r.step("esp32dash photos", script)
    m.close()
    trouble(r)


def scenario_photos_store(r, a):
    """What the panel refuses, how much fits, the phone page, and the power going off while photos are added."""
    from hapanel_mcp import pictures
    from PIL import Image
    import io
    r.extra = ("--control-tcp", "127.0.0.1:5599")
    p = photos_start(r, a)
    good = pictures.prepare(picture("good"))
    names = lambda: [i["name"] for i in p.photo_list()]

    def jpeg(size=(1024, 600), **kw):
        out = io.BytesIO()
        Image.effect_noise(size, 30).convert(kw.pop("mode", "RGB")).save(out, "JPEG", **kw)
        return out.getvalue()

    def refused():
        cut = bytearray(good); cut[len(cut) // 2:] = b""
        bad = bytearray(good); at = bad.index(b"\xff\xc4"); bad[at + 5:at + 21] = b"\xff" * 16   # a Huffman table that cannot be
        for data, code in ((jpeg(progressive=True), "unsupported-jpeg"), (jpeg((1025, 600)), "too-large"), (jpeg((1024, 601)), "too-large"),
                           (jpeg(mode="CMYK"), "unsupported-jpeg"), (b"GIF89a" + bytes(200), "not-a-jpeg"), (bytes(cut), "damaged"), (bytes(bad), "damaged"),
                           (good[:-2] + bytes(1 << 20) + b"\xff\xd9", "too-large")):
            refused_with(lambda: p.photo_add("x.jpg", data), code)
        for n in ("../x.jpg", "a/b.jpg", "a\\b.jpg", ".x.jpg", "x.png", "x", "order", "x" * 37 + ".jpg", "x%00.jpg"):
            refused_with(lambda: p.photo_add(n, good), "bad-name")
        refused_with(lambda: p.photo_add("x" * 60 + ".jpg", good), "bad-request")
        with p.session() as s:
            refused_with(lambda: s.command("AGENT PHOTOS ADD x.jpg"), "incomplete")
            s.command("AGENT BEGIN 5000")
            refused_with(lambda: s.command("AGENT PHOTOS ADD x.jpg"), "incomplete")
        refused_with(lambda: p.photo_add("x.jpg", good, "card"), "no-card")
        check(names() == [], str(names()))
        said = net_console(r.key, ["AGENT PHOTOS LIST"], raw=True)
        check("photos" not in said[0], f"an unsigned request was answered: {said}")
        p.photo_add("x.jpg", good); refused_with(lambda: p.photo_add("X.JPG", good), "exists")
        check(p.photo_get(p.photo_list()[0]) == good, "the first one changed")
        p.photo_do("DELETE", "x.jpg")
        gray = jpeg((640, 480), mode="L"); p.photo_add("gray.jpg", gray)
        p.photo_add("exif.jpg", jpeg((320, 240), comment=b"SecretPlace")); check(b"Secret" not in p.photo_get(p.photo_list()[1]), "a comment was kept")
        p.photo_do("SHOW", "gray.jpg"); time.sleep(4); r.frame("photos-gray")
        p.photo_do("DELETE", "gray.jpg"); p.photo_do("DELETE", "exif.jpg")
        return "16 files and names refused, nothing stored"
    r.step("what is refused", refused)

    def fill():
        sizes, free = [], p.photos()["builtin"]
        for i in range(60):
            jpg = pictures.prepare(picture(f"fill{i}"))
            try:
                p.photo_add(f"fill-{i}.jpg", jpg)
            except Exception as e:
                check(e.code == "full", str(e)); break
            sizes.append(len(jpg))
        check(len(names()) == len(sizes), str(names()))
        check(p.photo_get(p.photo_list()[0]) == pictures.prepare(picture("fill0")), "the first one changed")
        p.photo_do("MOVE", "fill-3.jpg", 0); check(names()[0] == "fill-3.jpg", "no order when full")
        p.photo_do("MOVE", "fill-3.jpg", 5); check(names()[5] == "fill-3.jpg", "no second order when full")
        return f"{len(sizes)} photos of {sum(sizes) // len(sizes)} bytes on average in {free['free']} free bytes; then full"
    r.step("until it is full", fill)

    def power():
        """The board is reset at moments all over an upload; the others are always there afterwards."""
        for n in names()[3:]:
            p.photo_do("DELETE", n)
        kept = {i["name"]: p.photo_get(i) for i in p.photo_list()}
        cuts, whole = 0, 0
        def control(line):
            with socket.create_connection(("127.0.0.1", 5599), timeout=20) as s:
                s.sendall(line.encode() + b"\n"); return s.recv(200)
        new = pictures.prepare(picture("new"))
        t0 = time.time(); p.photo_add("new.jpg", new); took = time.time() - t0; p.photo_do("DELETE", "new.jpg")
        with p.session() as s:
            t0 = time.time(); s.upload(new); sent = time.time() - t0
        for i in range(8):
            r.set_mark()
            def go():
                try:
                    p.photo_add("new.jpg", new)
                except Exception:
                    pass
            t = threading.Thread(target=go, daemon=True); t.start()
            time.sleep(sent * 0.9 + (took - sent + 0.6) * i / 7)
            control("reset")
            r.wait(r"^hapanel ready", 200); cuts += 1
            wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
            t.join(60)
            have = {x["name"]: p.photo_get(x) for x in p.photo_list()}
            check({k: v for k, v in have.items() if k != "new.jpg"} == kept, f"cut {i}: {list(have)}")
            if "new.jpg" in have:
                whole += 1; check(have["new.jpg"] == new, "half a photo is shown"); p.photo_do("DELETE", "new.jpg")
        return f"{cuts} resets: the 3 photos always there, the new one whole ({whole} times) or not at all"
    r.step("the power goes while a photo is added", power)

    def phone():
        w = WEB; w.r = r
        check("Enter the code" in w.get("/photos"), "photos without the code")
        check("fill-" not in w.get("/photos"), "names without the code")
        n = names()[0]
        def raw(path, data=None, **headers):
            q = urllib.request.Request(w.BASE + path, data=data, headers={"Host": w.HOST, **headers})
            try:
                with w.opener.open(q, timeout=90) as f:
                    return f.status, f.read()
            except urllib.error.HTTPError as e:
                return e.code, e.read()
            except (urllib.error.URLError, ConnectionError):
                return 0, b""
        check(raw(f"/photos/file?name={n}&where=builtin")[0] == 401, "a photo without the code")
        check(raw("/photos/upload?name=p.jpg", good, Origin=w.ORIGIN)[0] in (401, 0), "an upload without the code")
        code = r.usb("WEBCODE", r"^OK code \d{6}$").split()[-1]
        b = w.post("/login", {"code": code, "go": "photos"}, csrf=False)
        check("Add photos" in b and n in b, b[-300:])
        (r.out / "photos-page.html").write_text(b)
        csrf = re.search(r"CSRF='([0-9a-f]{32})'", b).group(1)
        check(raw(f"/photos/file?name={n}&where=builtin") == (200, kept_of(n)), "the photo came back different")
        check(raw("/photos/upload?name=p.jpg", good, Origin=w.ORIGIN)[0] in (403, 0), "no token")
        check(raw("/photos/upload?name=p.jpg", good, Origin="http://evil.example", **{"X-Csrf": csrf})[0] in (403, 0), "another site")
        up = lambda name, data: raw(f"/photos/upload?name={name}", data, Origin=w.ORIGIN, **{"X-Csrf": csrf})
        check(up("p.jpg", good) == (200, b"OK") and up("p.jpg", good) == (200, b"exists") and up("q.jpg", good[:900]) == (200, b"damaged"), "upload")
        check(up("..%2Fq.jpg", good)[0] in (400, 0) and up("q.jpg", bytes((1 << 20) + 1))[0] in (413, 0), "a wrong name or size")
        check(names()[-1] == "p.jpg", str(names()))
        check("Deleted." in w.post("/photos/delete", {"name": "p.jpg", "where": "builtin"}) and "p.jpg" not in names(), "not deleted")
        return "code needed for the page and the photos; upload, look, delete"
    kept_of = lambda n: p.photo_get(next(i for i in p.photo_list() if i["name"] == n))
    r.step("the page for phones", phone)

    r.usb("REBOOT"); r.wait(r"^PHOTOS (\d+) built in", 120)
    r.step("still there after a restart", lambda: (wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300), check(len(names()) == 3, str(names())), names())[2])


def scenario_photos_saver(r, a):
    """The screen saver: off as installed; each kind; a touch ends it and presses nothing; what keeps it away or closes
    it; the screen still goes off."""
    from hapanel_mcp import pictures
    p = photos_start(r, a)
    now = lambda: p.photos()["show"]["state"]
    page = lambda: r.usb("UI", r"^OK page \S+$").split()[-1]
    clock = lambda: r.status()["clock"]
    poke = lambda: (r.usb("TAP 512 300"), until(now, "stopped"))[1]
    def awake():
        """A touch where nothing is, so that the idle time starts again."""
        r.usb("TAP 512 590"); time.sleep(0.6)

    def default_off():
        r.usb("IDLE SAVER 6"); awake(); board_wait(r, 14)
        check(now() == "stopped" and not clock()["showing"], "something started by itself")
        return "14 s without a touch: nothing"
    r.step("off as installed", default_off)

    def no_photos():
        p.photo_do("SET", "saver", "photos"); p.photo_do("SET", "saver_after", 60)
        r.usb("IDLE SAVER 6"); awake(); board_wait(r, 14)
        check(now() == "stopped" and clock()["time"] == "" and not clock()["showing"], f"no photos and no time, yet {now()} {clock()}")
        p.here("0badcafe")   # brings the time
        until(lambda: clock()["time"] != "", True); until(now, "saver", 60)
        check(clock()["showing"], "not the clock"); r.frame("saver-clock-only")
        poke(); p.bye("0badcafe")
        return "without the time: nothing; with it: the clock"
    r.step("no photos stored", no_photos)
    p.photo_add("light.jpg", pictures.prepare(picture("light"))); p.photo_add("dark.jpg", pictures.prepare(picture("dark")))
    p.photo_do("SET", "interval", 3600)

    def kinds():
        p.photo_do("SET", "saver", "photos-clock")
        until(now, "saver", 60); time.sleep(3)
        first = p.photos()["show"]["photo"]; r.frame(f"saver-{first[:-4]}")
        level = clock()["backlight"]
        p.photo_do("SHOW", "dark.jpg" if first == "light.jpg" else "light.jpg"); p.photo_do("SET", "clock", "on"); time.sleep(3)
        r.frame(f"show-clock-{'dark' if first == 'light.jpg' else 'light'}")   # the slideshow with a clock, over the other one
        for corner in ("top-left", "top-right", "bottom-right", "center"):
            p.photo_do("SET", "clock_position", corner); p.photo_do("SET", "clock_size", "large"); time.sleep(1); r.frame(f"show-clock-{corner}")
        p.photo_do("SET", "clock_position", "bottom-left"); p.photo_do("SET", "clock_size", "normal")
        p.photo_do("STOP"); check(now() == "stopped", now())
        p.photo_do("SET", "saver", "clock"); until(now, "saver", 60); check(clock()["showing"], "no clock"); r.frame("saver-clock"); poke()
        p.photo_do("SET", "saver", "photos"); until(now, "saver", 60); time.sleep(2); r.frame("saver-photos"); poke()
        return f"photos with clock, clock, photos; resting backlight {level} %"
    r.step("each kind", kinds)

    def touch():
        """It covers the Dashboard, the settings and Home; the touch that ends it lands on a button and must not press it."""
        r.usb("OPEN home"); awake(); until(now, "saver", 60)
        r.set_mark(); r.usb("TAP 152 242"); until(now, "stopped"); time.sleep(1)   # where Home has the Dashboard's tile
        check("UI open" not in r.since() and r.status()["app"] == "home", "the touch opened an app")
        r.usb("OPEN settings photos"); awake(); time.sleep(1); r.frame("photos-settings"); until(now, "saver", 60)
        r.usb("TAP 96 36"); until(now, "stopped"); check(page() == "settings", f"not back in the settings: {page()}")   # where Back is
        r.usb("OPEN photos list"); awake(); until(now, "saver", 60); r.usb("TAP 160 220"); until(now, "stopped"); time.sleep(1); r.frame("saver-back-to-list")
        r.usb("OPEN home"); awake(); until(now, "saver", 60); r.usb("TAP 512 590"); until(now, "stopped")
        time.sleep(1); r.set_mark(); r.usb("TAP 152 242"); r.wait(r"^UI open dashboard$", 10); r.usb("OPEN home")   # and the next touch counts
        return "Home, the settings, the list; the touch after it counts"
    r.step("a touch goes back, and presses nothing", touch)

    def kept_away():
        r.usb("IDLE SAVER 8")
        said = []
        def not_over(what, seconds=16):
            awake(); board_wait(r, seconds); check(now() != "saver", f"it started over {what}"); said.append(what)
        n = p.show("Hello"); time.sleep(1); board_wait(r, 14); check(now() != "saver", "over a message"); said.append("a message")
        r.usb("TAP 512 556"); time.sleep(1)
        n = p.ask("Lunch?", ["Pizza", "Salad"], 0); board_wait(r, 14); check(now() != "saver", "over a question"); said.append("a question")
        p.cancel(n)
        n = p.ask_to_listen("Speak?", 10); board_wait(r, 14); check(now() != "saver", "over a request to listen"); said.append("a request to listen"); p.cancel(n)
        n = p.ask_to_listen("Speak?", 25); time.sleep(2); r.usb("TAP 646 556"); until(lambda: r.status()["voice"]["state"], "recording", 20)
        r.usb("IDLE SAVER 3"); board_wait(r, 5)   # (10 s of silence end it)
        check(now() != "saver" and r.status()["voice"]["state"] == "recording", "over a recording"); said.append("the microphone in use"); p.cancel(n); r.usb("IDLE SAVER 8"); time.sleep(2)
        r.usb("OPEN settings panel"); r.usb("TAP 600 122"); time.sleep(1); check(page() == "wifi", page()); board_wait(r, 14)
        check(now() != "saver", "over the Wi-Fi page"); said.append("the Wi-Fi page"); r.usb("OPEN home")
        return said
    r.step("what keeps it away", kept_away)

    def closed_by():
        said = []
        def over(what, fn, shown):
            awake(); until(now, "saver", 60); r.set_mark(); fn(); r.wait(shown, 30); check(now() != "saver", f"it stays with {what}"); said.append(what)
        over("a message", lambda: p.show("Lunch is ready", "Kitchen"), r"^UI agent message"); r.frame("saver-message")
        r.usb("TAP 512 556"); r.wait(r"^UI agent closed", 20); time.sleep(1); check(r.status()["app"] == "home" and now() == "stopped", "not back Home")
        ids = []
        over("a question", lambda: ids.append(p.ask("Lunch?", ["Pizza", "Salad"])), r"^UI agent"); p.cancel(ids[0])
        awake(); until(now, "saver", 60); r.usb("OPEN dashboard"); until(now, "stopped", 20); check(r.status()["app"] == "dashboard", "not the Dashboard"); said.append("an app opened from elsewhere"); r.usb("OPEN home")
        for kind in ("photos", "clock"):   # an update that arrives; nothing of it is kept
            p.photo_do("SET", "saver", kind); awake(); until(now, "saver", 60)
            n = len(r.log()); r.usb("BEGIN 100000 " + "0" * 64, r"^READY .*$")   # (asked over USB: a network session that ends would end it)
            until(lambda: "SAVER ended" in r.log()[n:], True, 20); board_wait(r, 14)
            check(not re.search(r"^SAVER (photos|clock)|^UPDATE refused", r.log()[n:], re.M), "over an update")
            r.usb("ABORT", r"^\S.*$"); said.append(f"an update ({kind})")
        p.photo_do("SET", "saver", "photos")
        return said
    r.step("what closes it", closed_by)

    def screen_off():
        r.usb("IDLE SAVER 6"); r.usb("IDLE OFF 16"); awake(); until(now, "saver", 60); check(clock()["backlight"] > 0, "dark at once")
        until(lambda: clock()["backlight"], 0, 90)
        r.set_mark(); r.usb("TAP 152 242"); until(now, "stopped"); time.sleep(1)
        check(clock()["backlight"] > 0 and "UI open" not in r.since(), "the touch that wakes it opened an app")
        r.usb("IDLE OFF 0"); r.usb("IDLE SAVER 0"); r.usb("IDLE 6"); p.photo_do("SET", "saver", "off"); awake()
        until(lambda: clock()["showing"], True, 60); check(now() == "stopped", now()); r.usb("TAP 512 300"); r.usb("IDLE 0")
        r.usb("OPEN photos"); until(now, "showing"); r.usb("IDLE 5"); r.usb("IDLE OFF 20"); awake_level = clock()["backlight"]
        until(lambda: clock()["backlight"] < awake_level and now() == "showing", True, 60)
        until(lambda: clock()["backlight"], 0, 90); r.usb("TAP 512 300"); time.sleep(2); check(now() == "showing", "not back in the slideshow")
        return "saver, then off; a touch wakes it; without a saver the clock as before; the slideshow dims, then goes off"
    r.step("the screen still goes off", screen_off)
    s = r.status(); print("MEMORY", json.dumps(memory_words(s)), flush=True); check(s["crashes"] == 0, "a crash"); trouble(r)


def buttons(r):
    """The slideshow's buttons, just brought up: any that are there go first (1.5 s after the last touch)."""
    board_wait(r, 2); r.usb("TAP 512 300"); time.sleep(.4)


def scenario_brightness(r, a):
    """The one brightness: its slider from the status bar, Settings and the slideshow; Home Assistant's way in; and the slideshow's
    own clock button and settings, and photos that stay."""
    from hapanel_mcp import pictures
    p = photos_start(r, a)
    p.here("0badcafe")
    light = lambda: r.status()["clock"]["backlight"]
    shut = lambda n: until(lambda: "BRIGHTNESS closed" in r.log()[n:], True, 40)
    SUN = "TAP 870 28"
    for n, k in (("light.jpg", "light"), ("dark.jpg", "dark")):
        p.photo_add(n, pictures.prepare(picture(k)))
    def opened(how):
        n = len(r.log()); r.usb(how); until(lambda: "BRIGHTNESS open" in r.log()[n:], True, 15); return n

    def bar():
        check(p.brightness() == 100 and light() == 100, "not 100 at first")
        n = opened(SUN); time.sleep(.5); r.usb("SWIPE 704 132 500 132"); time.sleep(1.2)
        v = p.brightness(); check(50 <= v <= 60 and light() == v, f"{v}, on the screen {light()}"); r.frame("brightness-home")
        shut(n)
        n = opened(SUN); r.usb("TAP 152 300"); shut(n); check("UI open" not in r.log()[n:] and p.brightness() == v, "the touch beside it did something")
        n = opened(SUN); r.usb("SWIPE 500 132 230 132"); time.sleep(1.2); check(p.brightness() == 10 and light() == 10, f"lowest: {p.brightness()}"); shut(n)
        return f"{v} % while and after sliding, 10 % the lowest; closes by itself, and by a touch that presses nothing"
    r.step("from the status bar", bar)

    def outside():
        n = opened(SUN); check(p.brightness(80) == 80, "set"); time.sleep(1); check(light() == 80, "not at once"); r.frame("brightness-follows")
        from PIL import Image
        im = Image.open(r.out / "frame-brightness-follows.png").convert("RGB")
        filled = lambda x: im.getpixel((x, 132))
        check(filled(560) == filled(320) != filled(690), "the slider did not move"); shut(n)
        n = opened(SUN); p.brightness(3); time.sleep(1); check(light() == 10, "too dark to find the slider"); shut(n); time.sleep(1); check(light() == 3, "3 % is what was asked")
        refused_with(lambda: p.brightness(0), "bad-value"); refused_with(lambda: p.brightness(101), "bad-value")
        r.usb("OPEN settings panel"); p.brightness(70); time.sleep(1); r.frame("brightness-settings")
        n = opened("TAP 600 366"); shut(n)
        return "an open slider follows; the row in Settings opens it"
    r.step("set by an assistant", outside)

    def show():
        now = lambda: p.photos()["show"]["photo"]
        p.photo_do("SET", "interval", 3600)
        for name in ("light.jpg", "dark.jpg"):
            p.photo_do("SHOW", name); until(now, name)
            if name == "light.jpg": buttons(r); r.frame("bar-clock-off")
            buttons(r)
            on = p.photos()["settings"]["clock"]; r.usb("TAP 540 524"); time.sleep(.4); r.frame(f"bar-{name[:-4]}"); until(lambda: p.photos()["settings"]["clock"], not on, 10); buttons(r)
            n = opened("TAP 628 524"); time.sleep(1); r.frame(f"brightness-{name[:-4]}"); shut(n)
        buttons(r); board_wait(r, 2); r.frame("bar-gone")
        return "the clock's button, and the slider over a light and a dark photo"
    r.step("the slideshow's buttons", show)

    def dims():
        """What was chosen is the ceiling; idle goes below it; the open slider shows the truth."""
        p.brightness(40); r.usb("IDLE 5"); until(lambda: light() < 40 or time.localtime().tm_hour in range(7, 19), True, 40)
        time.sleep(3); low = light(); check(low <= 40, f"{low} is above 40")
        buttons(r); n = opened("TAP 628 524"); board_wait(r, 1); check(light() == 40, f"dimmed under the slider: {light()}"); shut(n)
        r.usb("IDLE 0"); p.brightness(100)
        return f"idle {low} %"
    r.step("never above it, and true while adjusting", dims)

    def sheet():
        now = lambda: p.photos()["show"]["photo"]
        p.photo_do("SET", "auto", "off"); p.photo_do("SET", "interval", 5); at = now()
        board_wait(r, 13); check(now() == at, "it changed by itself")
        p.photo_do("NEXT"); until(now, "light.jpg" if at == "dark.jpg" else "dark.jpg"); at = now(); board_wait(r, 8); check(now() == at, "it changed after Next")
        buttons(r); r.frame("bar-auto-off"); buttons(r); r.usb("TAP 716 524"); time.sleep(1.5); r.frame("show-settings")
        r.usb("TAP 780 171"); time.sleep(1); r.frame("show-settings-choice"); r.usb("TAP 780 265"); time.sleep(1)
        check(p.photos()["settings"]["auto"], "not turned on by its row"); until(lambda: now() != at, True, 30)
        r.usb("TAP 512 590"); time.sleep(1); r.frame("show-settings-closed"); check(p.photos()["show"]["state"] == "showing", "left the show")
        p.photo_do("SET", "interval", 86400); refused_with(lambda: p.photo_do("SET", "interval", 86401), "bad-value"); refused_with(lambda: p.photo_do("SET", "auto", "maybe"), "bad-value")
        p.photo_do("SET", "auto", "off"); r.usb("OPEN settings photos"); time.sleep(1); r.frame("photos-settings")
        return "a photo stays with auto off; Next still works; the panel over the photo turns it on at once"
    r.step("photos that stay, and the panel over the photo", sheet)

    def full():
        """Everything the status bar can show at once: a Home Assistant that is away, a VPN that joins, muted, four digits of time."""
        web_signin(r)
        page_post("/token", {"url": "http://10.66.0.1:8123", "token": "x" * 40})
        page_post("/tailnet", {"do": "join", "control": "https://headscale.example.com", "key": "a" * 48}); r.usb("MUTE ON")
        r.usb("OPEN home"); time.sleep(3); r.frame("status-home")
        r.usb("OPEN settings panel"); time.sleep(2); r.frame("status-settings")
        r.usb("OPEN photos list"); time.sleep(4); r.frame("status-photos")
        r.usb("OPEN ha"); time.sleep(2); r.frame("status-ha")
        return "see the pictures"
    r.step("a full status bar", full)

    def kept():
        p.brightness(65); time.sleep(7); r.set_mark(); r.usb("REBOOT"); r.wait(r"^PHOTOS (\d+) built in", 120)
        wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
        s = p.photos()["settings"]; check(p.brightness() == 65 and not s["auto"] and s["interval"] == 86400, f"{p.brightness()} {s}")
        return "brightness and the settings"
    r.step("kept over a restart", kept)
    s = r.status(); print("MEMORY", json.dumps(memory_words(s)), flush=True); check(s["crashes"] == 0, "a crash"); trouble(r)


def wifi_kept(r, before):
    """The Wi-Fi chip shares its SD controller with the card's slot: still joined, its link never restarted, and it answers."""
    w = r.status()["wifi"]
    check(w["state"] == "connected" and all(w[k] == before[k] for k in ("link_restarts", "link_no_answer", "link_bad_reads")), f"{w} after {before}")
    join_wifi(r)   # over the same link again


def scenario_photos_nocard(r, a):
    """The card's slot turned on with nothing in it, as on a display that has never had a card: Wi-Fi must not notice."""
    from hapanel_mcp import pictures
    p = photos_start(r, a)
    def none():
        w = join_wifi(r)["wifi"]
        check(p.photo_do("CARD", "ON") == "OK none", str(p.photos()["card"]))
        for _ in range(4):
            check(p.photo_do("CARD", "LOOK") == "OK none", str(p.photos()["card"]))
        time.sleep(20); wifi_kept(r, w)
        check(p.photo_add("a.jpg", pictures.prepare(picture("light"))) == "builtin", "not built in")
        refused_with(lambda: p.photo_add("b.jpg", pictures.prepare(picture("light")), "card"), "no-card")
        r.usb("OPEN settings photos"); time.sleep(1); r.usb("SWIPE 700 550 700 60"); time.sleep(2); r.usb("SWIPE 700 550 700 60"); time.sleep(2); r.frame("card-none")
        check(p.photo_do("CARD", "OFF") == "OK off" and r.status()["crashes"] == 0, "off"); wifi_kept(r, w); trouble(r)
        return "looked 5 times; Wi-Fi stayed joined, its link never restarted, and joined again"
    r.step("no card in the slot, Wi-Fi beside it", none)


def scenario_photos_card(r, a):
    """A memory card: not looked for until it is turned on; unformatted, formatted on the display, used, full, and taken out."""
    from hapanel_mcp import pictures
    card = Path("/tmp/card.img")
    with card.open("wb") as f:
        f.truncate(64 << 20)
    r.extra = ("--sd", str(card))
    p = photos_start(r, a)
    state = lambda: p.photos()["card"]
    page = lambda n: (time.sleep(1.5), r.frame(n))
    check("CARD" not in r.log(), "the slot was touched")
    wifi = join_wifi(r)["wifi"]
    inside = pictures.prepare(picture("inside")); p.photo_add("inside.jpg", inside)

    def unformatted():
        r.usb("OPEN settings photos"); time.sleep(1)
        r.usb("SWIPE 700 550 700 60"); time.sleep(2); r.usb("SWIPE 700 550 700 60"); time.sleep(2); r.usb("SWIPE 700 550 700 60"); page("card-off")
        check(p.photo_do("CARD", "ON") == "OK unformatted", str(state()))
        time.sleep(2); r.usb("SWIPE 700 550 700 60"); page("card-unformatted")
        refused_with(lambda: p.photo_do("CARD", "FORMAT"), "bad-request"); refused_with(lambda: p.photo_add("a.jpg", inside, "card"), "no-card")
        check(card.read_bytes() == bytes(64 << 20), "something was written to a card nobody said yes to")
        wifi_kept(r, wifi)
        return "found, nothing written; Wi-Fi beside it"
    r.step("a card without a format", unformatted)

    def spot(name, n=0):
        """The middle of a button in the last row of the settings, by its colour on the screen."""
        from PIL import Image
        r.frame("probe")
        im = Image.open(r.out / "frame-probe.png").convert("RGB")
        want = {"format": (0x3a, 0x2a, 0x2a), "erase": (0x6b, 0x2b, 0x2b)}[name]
        hits = [(x, y) for y in range(80, 600, 4) for x in range(600, 1024, 4) if all(abs(c - w) < 7 for c, w in zip(im.getpixel((x, y)), want))]
        check(hits, f"no {name} button on the screen")
        xs, ys = sorted(x for x, _ in hits), sorted(y for _, y in hits)
        return xs[len(xs) // 2], ys[len(ys) // 2]

    def format_it():
        r.usb("TAP %d %d" % spot("format")); time.sleep(1.5); r.usb("SWIPE 700 550 700 60"); page("card-format")
        at = spot("erase")
        net_console(r.key, ["TAP %d %d" % at]); time.sleep(3)
        check(state()["state"] == "unformatted" and card.read_bytes() == bytes(64 << 20), "a tap from the network erased the card")
        r.usb("TAP %d %d" % at); until(lambda: state()["state"], "ready", 120); time.sleep(1); r.usb("SWIPE 700 550 700 60"); page("card-ready")
        return f"after a second yes, from a finger only: {state()['free'] >> 20} MB free"
    r.step("formatting it on the display", format_it)

    many = {f"m{i}.jpg": pictures.prepare(picture(f"m{i}"), pictures.CARD_BYTES) for i in range(12)}
    def use():
        for n, j in many.items():
            check(p.photo_add(n, j) == "card", "not on the card")
        items = p.photo_list()
        check([i["name"] for i in items] == ["inside.jpg", *sorted(many)], str(items))
        for i in items[1:4]:
            check(p.photo_get(i) == many[i["name"]], "came back different")
        p.photo_do("MOVE", "m5.jpg", 0); check(p.photo_list()[1]["name"] == "m5.jpg", "order"); p.photo_do("DELETE", "m6.jpg")
        r.usb("OPEN photos list"); time.sleep(10); r.frame("card-list")
        p.photo_do("SHOW", "m7.jpg"); until(lambda: p.photos()["show"]["photo"], "m7.jpg"); r.frame("card-show")
        r.set_mark(); r.usb("REBOOT"); r.wait(r"^CARD ready", 200)
        wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
        until(lambda: len(p.photo_list()), 12, 60); check(p.photo_list()[1]["name"] == "m5.jpg", "the order was not kept")
        wait_status(r, lambda s: s["wifi"]["state"] == "connected", "Wi-Fi again", 300)
        print("MEMORY card", json.dumps(memory_words(r.status())), flush=True)
        return "12 added, order kept, deleted, shown, found again after a restart; Wi-Fi beside it"
    r.step("photos on the card", use)

    def taken_out():
        p.photo_do("SET", "interval", 5); p.photo_do("SHOW", "m7.jpg"); until(lambda: p.photos()["show"]["photo"], "m7.jpg")
        r.set_mark(); r.usb("AGENT PHOTOS TEST PULL"); r.wait(r"^CARD taken out", 60)
        until(lambda: p.photos()["show"], {"state": "showing", "photo": "inside.jpg"}, 60); r.frame("card-taken-out")
        check(state()["state"] == "none" and len(p.photo_list()) == 1, str(state()))
        check(p.photo_add("later.jpg", inside) == "builtin", "not built in"); p.photo_do("DELETE", "later.jpg")
        r.usb("AGENT PHOTOS TEST PUT"); check(p.photo_do("CARD", "LOOK") == "OK ready" and len(p.photo_list()) == 12, str(state()))
        return "the show goes on with the built-in photo; put back and found again (simulated: the emulator cannot pull a card)"
    r.step("taken out during the show", taken_out)

    def full():
        import io
        import random
        from PIL import Image
        o = io.BytesIO(); Image.frombytes("RGB", (512, 300), random.Random(1).randbytes(512 * 300 * 3)).resize((1024, 600)).save(o, "PNG")
        big = pictures.prepare(o.getvalue(), pictures.CARD_BYTES); check(len(big) > 150_000, f"only {len(big)} bytes")   # so that the bytes run out before the 500 names do
        n = 0
        while True:
            try:
                p.photo_add(f"full-{n}.jpg", big, "card"); n += 1
            except Exception as e:
                check(e.code == "full", str(e)); break
            check(n < 600, "never full")
        check(900_000 < state()["free"] < 1_400_000 and len(p.photo_list()) == 12 + n, str(state()))
        return f"{n} more, then refused with {state()['free']} bytes left"
    if os.environ.get("CARD_FULL"):
        r.step("a full card", full)

    def off():
        r.usb("OPEN home"); check(p.photo_do("CARD", "OFF") == "OK off" and len(p.photo_list()) == 1, str(state()))
        check(r.status()["crashes"] == 0, "a crash"); trouble(r); wifi_kept(r, wifi)
        return "Wi-Fi stayed joined"
    wifi = r.status()["wifi"]
    r.step("turned off again", off)


def board_wait(r, seconds):
    """By the board's own clock: the emulated one runs slower than ours, and a prompt ignores a tap that comes too early."""
    end = r.status()["uptime_s"] + int(seconds) + 1
    while r.status()["uptime_s"] <= end:
        time.sleep(0.3)


def scenario_agent(r, a):
    """An LLM's messages, sounds and requests to listen, through the MCP server's own client code (mcp/hapanel_mcp)."""
    import math
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel, PanelError
    from hapanel_mcp.speech import chime
    # The microphone hears a 440 Hz tone for 3 s, then a quiet room for 5 s, over and over.
    mic = Path("/tmp/mic.wav")
    tone = [int(8000 * math.sin(2 * math.pi * 440 * t / 48000)) if t < 3 * 48000 else (t % 7) * 4 for t in range(8 * 48000)]
    with wave.open(str(mic), "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)   # the codec's rate, or the emulator does not feed it
        block = b"".join(struct.pack("<hh", v, 0) for v in tone)
        for _ in range(150):
            w.writeframes(block)
    r.start(a.flash, mic)
    r.step("boots", lambda: started(r, a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF")
    p = Panel("127.0.0.1", key, name="Claude")
    ALLOW, DENY, DISMISS = (646, 556), (378, 556), (512, 556)
    time.sleep(1.5)
    r.frame("home")
    r.step("the microphone is not read while nothing needs it", lambda: wait_status(
        r, lambda s: s["privacy"] == {"microphone": "off", "muted": False, "camera": "off"}, "microphone off", 20)["privacy"])
    r.step("the page for assistants", lambda: connect_page(r, key))
    page = lambda: r.usb("UI", r"^OK page \S+$").split()[-1]

    def go(x, y, want):
        r.set_mark()
        r.usb(f"TAP {x} {y}")
        r.wait(rf"^UI {want}$", 20)

    def apps():
        """Home, the apps and the ways between them: Back goes to where one came from, Home always home."""
        go(152, 242, "open dashboard"); r.frame("dashboard-empty")
        go(640, 540, "settings"); check(page() == "connect", page()); r.frame("connect")
        r.usb("TAP 96 36"); time.sleep(1); check(page() == "status", "Back did not go to the Dashboard")
        check(r.status()["agents"]["connected"] == 0 and r.status()["app"] == "dashboard", "before")
        p.here("0badcafe")
        time.sleep(1.5); r.frame("dashboard-connected")
        check({k: v for k, v in r.status()["agents"].items() if k != "sound"} == {"connected": 1, "names": "MCP: Claude (10.0.2.1)"}, str(r.status()["agents"]))
        go(908, 24, "settings"); time.sleep(1); r.frame("settings-dashboard")   # the cog: this app's section
        r.usb("TAP 96 36"); time.sleep(1); check(page() == "status", "Back did not leave the settings")
        go(32, 24, "open home"); time.sleep(1); r.frame("home-connected")
        p.bye("0badcafe")
        check(r.status()["agents"]["connected"] == 0, "BYE did not drop it")
        check(r.status()["clock"]["zone"] == "America/Los_Angeles", "the browser's zone was not taken")
        go(872, 242, "settings"); time.sleep(1); r.frame("settings-panel")
        r.usb("TAP 600 122"); time.sleep(1); check(page() == "wifi", page())
        go(32, 36, "open home")
        go(392, 242, "open ha"); time.sleep(1); r.frame("ha-app")
        go(32, 24, "open home")
        for s in ("ha", "about"):
            r.usb(f"OPEN settings {s}"); time.sleep(1); r.frame(f"settings-{s}")
        r.usb("OPEN home")
        r.set_mark()
        p.focus()   # an assistant brings the Dashboard to the front
        r.wait(r"^UI open dashboard$", 20)
        check(r.status()["app"] == "dashboard", "focus did not open the Dashboard")
        r.usb("OPEN home")
        return "home, Dashboard, connect, back, settings, Wi-Fi, home, Home Assistant, focus"
    r.step("the apps", apps)

    def refused(fn, code):
        try:
            fn()
        except PanelError as e:
            check(e.code == code, f"{e} instead of {code}")
            return code
        raise Failure(f"not refused ({code})")

    def until(want, timeout=120):
        end = time.time() + timeout
        while time.time() < end:
            s = p.state()["listen"]
            if s["state"] in want:
                return s
            time.sleep(1)
        raise Failure(f"never {want}: {s}")

    def network_tap(x, y):
        check(net_console(key, [f"TAP {x} {y}"])[0] == "OK", "tap refused")

    r.step("on USB as well", lambda: (lambda x: (check(x.startswith('{"type":"agent"'), x), "AGENT STATE answers")[1])(r.usb("AGENT STATE", r"^(ERR|\{).*$")))
    r.step("a message is shown", lambda: (p.show("# Build finished\n- **214** tests passed\n- 0 failed\n\nReady to deploy.", "Release 1.4"),
                                          r.wait(r"^UI agent message", 20, False).group(0))[1])
    r.frame("message")
    board_wait(r, 1.5)
    r.set_mark()
    r.step("Dismiss closes it", lambda: (r.usb("TAP %d %d" % DISMISS), r.wait(r"^UI agent closed", 20),
                                         check(p.state()["message"]["state"] == "dismissed", str(p.state())))[1].group(0))
    r.step("a sound plays", lambda: p.wait_speaker(p.play(chime()), 120) or "played")
    r.step("what is not a WAV is refused", lambda: refused(lambda: p.wait_speaker(p.play(b"x" * 5000), 60), "speaker"))

    r.set_mark()
    n = r.step("a request to listen shows a prompt", lambda: (p.ask_to_listen("Shall I deploy to production?", 20),
                                                              r.wait(r"^UI agent ask", 20))[0])
    r.frame("ask")
    time.sleep(1.5)
    r.step("a network TAP cannot press Allow", lambda: (network_tap(*ALLOW), r.wait(r"^AGENT a remote tap on Allow does not count", 20),
        check(p.state()["listen"]["state"] == "asking", str(p.state())),
        check("AGENT listen recording" not in r.log(), "it recorded"))[1].group(0))
    r.step("nothing to fetch before Allow", lambda: refused(lambda: p.fetch(n, 4096), "no-recording"))
    r.step("Allow records", lambda: (r.usb("TAP %d %d" % ALLOW), r.wait(r"^UI agent recording", 20, False),
                                     check(r.status()["voice"]["state"] == "recording", "the red microphone is not up"),
                                     check(r.status()["privacy"]["microphone"] == "recording", str(r.status()["privacy"])),
                                     check(re.search(r"^PRIVACY microphone recording$", r.log(), re.M), "no sign before recording"))[1].group(0))
    r.frame("listening")
    s = r.step("it ends at a pause", lambda: until(("ready",)))
    r.step("then the microphone is off again", lambda: wait_status(r, lambda s: s["privacy"]["microphone"] == "off", "off", 20)["privacy"])
    def heard():
        pcm = p.fetch(n, s["bytes"])
        v = struct.unpack(f"<{len(pcm) // 2}h", pcm)
        best = 0
        for at in range(0, len(v) - 1600, 1600):   # 100 ms blocks that are the tone: crossings at 440 Hz
            b = v[at:at + 1600]
            best += max(b) > 2000 and 80 <= sum(x < 0 <= y for x, y in zip(b, b[1:])) * 2 <= 96
        # It may begin anywhere in the 3 s of tone, or in the quiet before it.
        check(best >= 4, f"only {best} blocks of the tone in {len(v) / 16000:.1f} s")
        return f"{len(v) / 16000:.1f} s, {best / 10:.1f} s of the tone"
    r.step("the recording is what the microphone heard", heard)
    r.step("it is wiped once fetched", lambda: (check(p.state()["listen"]["bytes"] == 0, "still there"),
                                                refused(lambda: p.fetch(n, 4096), "no-recording"))[1])
    m = r.step("Cancel wipes a recording", lambda: (lambda n: (time.sleep(3), r.usb("TAP %d %d" % ALLOW), until(("recording",), 20),
        p.cancel(n), until(("cancelled",), 30), check(p.state()["listen"]["bytes"] == 0, "kept"), n)[-1])(p.ask_to_listen("Again?", 20)))
    r.step("Deny", lambda: (p.ask_to_listen("Once more?", 20), time.sleep(3), r.usb("TAP %d %d" % DENY), until(("denied",), 20))[3]["state"])
    r.step("no new prompt right after Deny", lambda: refused(lambda: p.ask_to_listen("Please?", 20), "denied-recently"))
    time.sleep(31)
    def mute():
        """Muted on the panel: the microphone is not read, a request to listen is refused, and it stays after the switch."""
        r.usb("MUTE ON", r"^OK$")
        refused(lambda: p.ask_to_listen("Muted?", 20), "muted")
        st = r.status()["privacy"]
        check(st["muted"] and st["microphone"] == "off", str(st))
        r.usb("MUTE OFF", r"^OK$")
        check(not r.status()["privacy"]["muted"], "still muted")
        return "refused while muted"
    r.step("mute", mute)

    class Link:
        """The emulator's USB console as a serial port: lines go in on its stdin, replies come out in its log."""
        def __init__(self): self.at = len(r.log())
        def write(self, b): r.p4.stdin.write(b); r.p4.stdin.flush()
        def read(self, n):
            time.sleep(0.05)
            s = r.log()[self.at:]; self.at += len(s)
            return s.encode()
        def close(self): pass

    def over_usb():
        """The same requests with no network and no key: the MCP server's USB transport."""
        u = Panel("", "", name="USB tester", serial=Link())
        n = u.show("# Over USB\nNo network, no key.", "Cable", sound=True)
        check(u.state()["message"]["state"] == "showing", "not showing")
        u.here("0badc0de")
        st = r.status()["agents"]
        check(st["connected"] >= 1 and "USB" in st["names"], str(st))
        u.bye("0badc0de")
        lid = u.ask_to_listen("Over USB?", 5)
        u.cancel(lid)
        return f"message {n}, agents {st['names']}"
    r.step("an assistant over USB", over_usb)
    def waits():
        """A prompt waits for its answer (no time unless the assistant gives one); with one, it closes by itself."""
        n = p.ask_to_listen("Take your time?", 20)
        time.sleep(40)
        check(p.state()["listen"]["state"] == "asking", "it closed by itself")
        p.cancel(n)
        until(("cancelled",), 20)
        p.ask_to_listen("Anyone?", 20, expires=10)
        return until(("expired",), 40)["state"]
    r.step("a prompt waits; one with a time closes by itself", waits)
    r.step("the way into the log: nothing that was asked", lambda: check(
        not re.search(r"deploy|Release 1.4|Anyone", r.log()), "an agent's words are in the log") or "ok")
    st = r.status()
    r.step("no crash, memory", lambda: (check(st["crashes"] == 0, str(st)), f"usable internal free {st['heap_usable']}, lowest {st['heap_usable_min']}")[1])

    def nothing_kept():
        """What an assistant put on the screen is not kept: a restart starts with none of it."""
        p.here("0badcafe")
        p.show("Kept?", "Only until a restart")
        r.wait(r"^UI agent message", 20)
        r.usb("REBOOT", r"^OK.*$")
        r.set_mark()
        r.wait(r"^hapanel ready", 300)
        time.sleep(2)
        st = p.state()
        check(st["message"] == {"id": 0, "state": "none"} and st["listen"]["id"] == 0 and st["listen"]["bytes"] == 0, str(st))
        check(r.status()["agents"]["connected"] == 0 and "UI agent message" not in r.since(), "something came back")
        r.frame("after-restart")
        return "no message, no prompt, no recording, nobody connected"
    r.step("a restart keeps nothing that was shown", nothing_kept)


def scenario_ask(r, a):
    """esp32dash ask against the panel: a choice tapped (USB) is printed and shown; a network TAP cannot choose."""
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF")
    p = Panel("127.0.0.1", key, name="Claude")
    SECOND, DISMISS = (512, 397), (925, 566)

    def script(*args):
        r.set_mark()
        s = subprocess.Popen([sys.executable, "-m", "hapanel_mcp.cli", "ask", *args], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env={**os.environ, "HAPANEL_HOST": "127.0.0.1", "HAPANEL_KEY_FILE": "/tmp/console.key", "PYTHONPATH": "/repo/mcp"})
        r.wait(r"^UI agent choices", 60)
        return s

    def ended(s, out, code):
        got = s.communicate(timeout=60)
        check(got[0] == out and s.returncode == code, f"{got} {s.returncode}")
        return f"{got[0].strip() or got[1].strip()}, exit {code}"

    def early():
        """A touch in the first second does not answer."""
        r.set_mark()
        n = p.ask("Too soon?", ["a", "b", "c"])
        r.wait(r"^UI agent choices", 20)
        r.usb("TAP %d %d" % SECOND); time.sleep(3)
        check(p.answer(n) is None, "it counted")
        p.cancel(n); r.wait(r"^UI agent closed", 20)
        return p.answer(n)[0]
    r.step("not in the first second", early)

    s = script("Lunch?", "Pizza", "Salad", "Skip it")
    r.frame("choices")
    r.step("a network TAP cannot choose", lambda: (check(net_console(key, ["TAP %d %d" % SECOND])[0] == "OK", "tap refused"),
        r.wait(r"^AGENT a remote tap on a choice does not count", 20), time.sleep(2), check(p.state()["ask"]["state"] == "asking", str(p.state())))[1].group(0))
    r.step("a tap on USB does: it is printed", lambda: (r.usb("TAP %d %d" % SECOND), ended(s, "Salad\n", 0))[1])
    r.step("STATE has the choice", lambda: (lambda x: (check(x["state"] == "picked" and x["choice"] == 2, str(x)), x)[1])(p.state()["ask"]))
    r.step("the panel shows it, then closes by itself", lambda: (r.wait(r"^UI agent message", 20, False), r.frame("chosen"), r.set_mark(),
        r.wait(r"^UI agent closed", 30))[3].group(0))
    s = script("Lunch?", "Pizza", "Salad")
    time.sleep(2)
    r.step("Dismiss", lambda: (r.usb("TAP %d %d" % DISMISS), ended(s, "", 3))[1])
    s = script("Lunch?", "Pizza", "Salad", "--expires", "6")
    r.step("no answer in time", lambda: ended(s, "", 4))
    s = script("W" * 200, *["W" * 39 + str(i) for i in range(6)])
    r.frame("widest"); s.terminate()
    r.step("a stopped script takes its question back", lambda: (ended(s, "", 143), p.state()["ask"]["state"])[1])
    r.step("the log says nothing of it", lambda: check(not re.search(r"Lunch|Salad|Pizza", r.log()), "it is in the log") or "ok")
    st = r.status()
    r.step("no crash, memory", lambda: (check(st["crashes"] == 0, str(st)), f"usable internal free {st['heap_usable']}, lowest {st['heap_usable_min']}")[1])


def mjpeg_server(pictures, port=18099):
    """An MJPEG address outside Home Assistant (http://10.0.2.1:18099/NAME): each picture, about 8 a second."""
    import http.server, threading
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            data = pictures.get(self.path[1:])
            self.send_response(200 if data else 404)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.end_headers()
            try:
                while data:
                    self.wfile.write(b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(data) + data + b"\r\n")
                    time.sleep(.12)
            except OSError:
                pass
        def log_message(self, *args):
            pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()


def lossy_server(port=18098):
    """An MJPEG address that behaves as told: how["is"] = plays, ends (at once, also what plays), refuses, or slow (a picture takes 10 s)."""
    import http.server, io, threading
    from PIL import Image, ImageDraw, ImageFont
    base = Image.open(io.BytesIO(picture("light", (1024, 576))))
    def shot():
        im = base.copy(); d = ImageDraw.Draw(im)   # as cameras do: the time at the top left
        d.text((16, 10), time.strftime("%Y-%m-%d %H:%M:%S"), font=ImageFont.load_default(size=36), fill=(255, 255, 255), stroke_width=2, stroke_fill=(0, 0, 0))
        b = io.BytesIO(); im.save(b, "JPEG", quality=70); return b.getvalue()
    how = {"is": "plays", "asked": 0}
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            how["asked"] += 1
            self.send_response(503 if how["is"] == "refuses" else 200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.end_headers()
            try:
                while how["is"] in ("plays", "slow"):
                    jpg = shot()
                    part = b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(jpg) + jpg + b"\r\n"
                    step = len(part) // 50 + 1 if how["is"] == "slow" else len(part)
                    for i in range(0, len(part), step):
                        self.wfile.write(part[i:i + step]); time.sleep(.2)
            except OSError:
                pass
        def log_message(self, *args):
            pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return how


def scenario_camera_lost(r, a):
    """Live video that goes away (test/ha/camera.sh): it ends, is refused for as long as Home Assistant takes to start again, and
    is too slow for a while. Still pictures meanwhile, and then the video again."""
    st = json.loads(a.ha_state.read_text())
    live = lambda: json.loads(r.usb("LIVE", r"^\{\"open\".*$"))
    up = lambda: r.status()["uptime_s"]
    ages = []
    def until(pred, what, board_s):
        end = up() + board_s
        while up() < end:
            s = live(); ages.append(s["age_ms"])
            if pred(s): return s
            time.sleep(.5)
        raise Failure(f"not within {board_s} s: {what}; last {live()}")
    video = lambda s: s["source"] == 0 and s["state"] == "live" and 0 <= s["age_ms"] < 1500
    stills = lambda s: s["source"] == 3 and s["state"] == "live"
    shut = forward("127.0.0.1", 18124, 8123, {"shut": False})
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:18124", "token": st["token"]})
    r.wait(r"^DASH picture 1: \d+ bytes, shown.*$", 200, after_mark=False)
    how = lossy_server()
    r.usb("OPEN ha"); time.sleep(3); r.usb("LIVE SOURCE camera.yard=http://10.0.2.1:18098/x"); r.usb("TAP 170 180")
    r.step("video", lambda: until(lambda s: video(s) and s["pictures"] > 20, "video", 60)["pictures"])
    r.usb("TAP 512 330"); time.sleep(3); r.frame("live-1-opened")

    def controls():
        check(not live()["controls"], "there without a tap")
        r.usb("TAP 512 330"); time.sleep(.3); check(any(live()["controls"] for _ in range(6)), "not there after a tap"); time.sleep(.5); r.frame("live-2-tapped")
        board_wait(r, 2); check(not live()["controls"], "still there"); r.frame("live-3-later"); return "only after a tap; gone 2 s later"
    r.step("the controls", controls); board_wait(r, 8)

    def away():
        how["is"] = "refuses"; shut(True); t = up(); time.sleep(1); r.frame("live-4-short-gap")
        s = until(lambda s: s["age_ms"] > 6000, "an old picture", 30); r.frame("live-5-after-5-s"); check(not s["controls"], "controls without a tap")
        while up() < t + 40: check(live()["open"], "closed"); time.sleep(1)
        how["is"] = "plays"; shut(False); t = up(); s = until(video, "video again", 30); check(not s["controls"], "controls without a tap")
        r.frame("live-6-back"); return f"video again {up() - t} s after everything was back"
    r.step("Home Assistant and the video both gone for 40 s", away); board_wait(r, 11)

    def ends():
        how["is"] = "ends"; time.sleep(2); how["is"] = "plays"; t = up()
        until(video, "video again", 20); return f"video again after {up() - t} s"
    r.step("a stream that ends", ends); board_wait(r, 11)

    def refused():
        how["is"] = "refuses"; how["asked"] = 0; ages.clear(); t = up()
        until(lambda s: s["source"] == 3, "still pictures", 30); time.sleep(1); r.frame("lost-stills")
        while up() < t + 90: ages.append(live()["age_ms"]); time.sleep(.5)
        s = live(); check(stills(s) and how["asked"] >= 8, f"{s} asked {how['asked']}")
        old = max(ages); check(old < 6000, f"a picture {old} ms old")
        how["is"] = "plays"; t = up(); until(video, "video again", 25)
        return f"tried {how['asked']} times in 90 s; the oldest picture was {old} ms old; video again {up() - t} s after it could"
    r.step("one that refuses for 90 s", refused); board_wait(r, 62)

    def slow():
        how["is"] = "slow"; t = up(); until(lambda s: s["source"] == 3, "still pictures", 90); a1 = up() - t
        ages.clear(); board_wait(r, 5); time.sleep(1); r.frame("slow-stills"); how["is"] = "plays"; t = up()
        until(video, "video again", 60); return f"still pictures after {a1} s; video again {up() - t} s after the link recovered"
    r.step("a slow link that recovers", slow); r.frame("lost-video-again")
    s = r.status(); r.step("no crash", lambda: check(s["crashes"] == 0, "crash") or s["heap_usable_min"])


def jpeg_kinds():
    """The same picture as JPEGs of the sizes and colour kinds cameras send."""
    import io
    from PIL import Image, ImageDraw
    def make(w, h, mode="RGB", **kw):
        im = Image.new("RGB", (w, h), (30, 90, 200))
        d = ImageDraw.Draw(im)
        d.rectangle((w // 2, 0, w, h // 2), fill=(220, 40, 30))
        d.rectangle((0, h // 2, w // 2, h), fill=(40, 180, 60))
        d.ellipse((w // 4, h // 4, w * 3 // 4, h * 3 // 4), fill=(250, 220, 40))
        d.rectangle((0, 0, w - 1, h - 1), outline=(255, 255, 255), width=3)
        b = io.BytesIO()
        im.convert(mode).save(b, "JPEG", quality=80, **kw)
        return b.getvalue()
    return {"444-odd": make(641, 363, subsampling=0), "422": make(1021, 575, subsampling=1), "420-square": make(576, 576, subsampling=2),
            "gray-odd": make(643, 481, "L"), "1080p": make(1920, 1080, subsampling=2), "progressive": make(640, 360, progressive=True)}


def scenario_camera(r, a):
    """Live video (test/ha/camera.sh): the card's still, the sheet, full screen, no idle clock meanwhile, "Still
    watching?" and its end, the stream closed at the server, the memory back, the slower sources, and two cards' stills."""
    st = json.loads(a.ha_state.read_text())
    live = lambda: json.loads(r.usb("LIVE", r"^\{\"open\".*$"))
    def until(pred, what, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            s = live()
            if pred(s):
                return s
            time.sleep(1)
        raise Failure(f"timeout: {what}; last {s}")
    def streams():   # connections to Home Assistant's port in this network namespace, by the emulated board
        n = 0
        for line in open("/proc/net/tcp").read().splitlines()[1:]:
            f = line.split()
            n += f[2].endswith(":1FBB") and f[3] == "01"
        return n
    up = lambda: r.status()["uptime_s"]
    def no_stream():   # a card's still picture may be on its way; a stream would stay
        end = time.time() + 30
        while streams() > conns:
            check(time.time() < end, f"{streams()} connections, {conns} before")
            time.sleep(.2)
        return streams()
    def rate(seconds=12):   # by the board's own clock: the emulator runs slower than real time while pictures move
        a0, t, w = live(), up(), time.time()
        while up() < t + seconds:
            time.sleep(1)
        a1, dt = live(), up() - t
        print(f"  the board's clock ran at {dt / (time.time() - w):.2f} of real time", flush=True)
        return {"a_second": round((a1["pictures"] - a0["pictures"]) / dt, 1), "passed_over": a1["dropped"] - a0["dropped"],
                "kbit_s": round((a1["kbytes"] - a0["kbytes"]) * 8 / dt), "source": a1["source"], "heap_usable": a1["heap_usable"]}
    CARD, PIC, SIZE, CLOSE = "TAP 170 180", "TAP 512 330", "TAP 720 92", "TAP 860 92"
    r.start(a.flash)
    r.step("boots", lambda: started(r, a.version))
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard and card pictures", lambda: (r.wait(r"^DASH view 0 drawn.*$", 180, after_mark=False).group(0),
        r.wait(r"^DASH picture 0: \d+ bytes, shown.*$", 90, after_mark=False).group(0))[1])
    r.step("the other cards' pictures", lambda: r.wait(r"^DASH picture 1: \d+ bytes, shown.*$", 90, after_mark=False).group(0))
    r.usb("OPEN ha"); time.sleep(3)
    r.frame("cards")
    before = r.status()
    conns = streams()
    r.step("before", lambda: {k: before[k] for k in ("heap_usable", "heap_usable_min", "heap_psram")} | {"connections": conns})
    r.set_mark()
    r.usb(CARD)
    r.step("a tap on the card opens live video", lambda: until(lambda s: s["pictures"] > 10, "pictures", 60))
    r.step("in the sheet", rate)
    r.frame("sheet")
    r.usb(PIC)
    r.step("full screen", lambda: until(lambda s: s["full"], "full screen", 10) and rate())
    r.frame("full")
    r.step("STATUS has the figures", lambda: (lambda s: (check(s["pictures_s"] > 1 and s["bytes_s"] > 10000 and s["usable_lowest"] > 0 and s["source"] == "panel", str(s)), s)[1])(r.status()["live"]))
    r.step("only the picture at first", lambda: (check(not live()["controls"], "controls"), "ok")[1])
    def controls():
        r.usb(PIC); time.sleep(.3); check(any(live()["controls"] for _ in range(6)), "a tap did not bring them"); time.sleep(.4); r.frame("full-controls")
        board_wait(r, 2); check(not live()["controls"], "still there after 2 s"); r.frame("full-bare")
        r.usb(PIC); check(any(live()["controls"] for _ in range(6)), "no controls"); r.usb(PIC)
        s = [live() for _ in range(6)][-1]; check(s["full"] and not s["controls"], "a second tap did not take them away")
        r.usb(PIC); time.sleep(.3); n = len(r.log()); r.usb("TAP 828 554"); time.sleep(3); check("BRIGHTNESS open" in r.log()[n:], "no slider"); board_wait(r, 3)
        check(live()["controls"], "gone while the slider is open"); r.frame("full-brightness")
        until(lambda s: not s["controls"], "gone after the slider", 30); return "a tap shows them, 2 s later they are gone; a second tap hides them; they stay with the slider"
    r.step("the controls", controls)
    r.usb(PIC); time.sleep(.3); r.usb("TAP 900 554")
    r.step("back to the sheet", lambda: until(lambda s: not s["full"], "the sheet", 10)["state"])
    r.usb("TAP 860 92")
    r.step("closed: the stream ends at the server", lambda: (until(lambda s: not s["open"], "closed", 10), no_stream())[1])
    r.set_mark()
    r.step("closed and opened again at once", lambda: (r.usb(CARD), time.sleep(.3), r.usb(CLOSE), r.usb(CARD),
        until(lambda s: s["open"] and s["state"] == "live" and s["pictures"] > 5, "live again", 60))[3])
    # The idle clock: 15 s without a touch. The view keeps it away; its own limit (40 s here) asks, then ends it.
    r.usb("IDLE 15"); r.usb("LIVE LIMIT 40"); r.usb(PIC); r.set_mark(); t0 = up()
    r.usb("AGENT PHOTOS SET saver photos-clock"); r.usb("IDLE SAVER 10"); n = len(r.log())   # nor the screen saver
    r.step("no clock while it plays", lambda: ([time.sleep(1) for _ in iter(lambda: up() < t0 + 25, False)], check(not re.search(r"^CLOCK shown|^SAVER", r.log()[n:], re.M), "the clock or the screen saver came"), live()["state"])[2])
    r.step("Still watching?", lambda: r.wait(r"^LIVE still watching\?", 300).group(0))
    r.usb("AGENT PHOTOS SET saver off"); r.usb("IDLE SAVER 0")
    r.frame("still-watching")
    r.usb(PIC)
    r.step("a touch goes on", lambda: r.wait(r"^LIVE still watched", 60).group(0))
    r.step("no answer: it closes, and the clock comes", lambda: (r.wait(r"^LIVE nobody answered", 500).group(0),
        r.wait(r"^CLOCK shown", 200).group(0))[1])
    r.step("nothing streams any more", no_stream)
    r.usb("LIVE LIMIT 0"); r.usb("IDLE 0"); r.usb("TAP 512 300"); time.sleep(3)
    # The camera's own stream has no pictures (a camera with only an RTSP address): stills, one after the other.
    r.usb("LIVE SOURCE camera.yard=camera.not_there")
    r.usb(CARD)
    r.step("without the panel's copy: stills", lambda: until(lambda s: s["source"] == 3 and s["pictures"] > 3, "stills", 120))
    r.step("their rate", rate)
    r.frame("stills")
    r.usb(CLOSE)
    kinds = jpeg_kinds()
    mjpeg_server(kinds)
    for k in kinds:
        def kind(k=k):
            r.usb(f"LIVE SOURCE camera.yard=http://10.0.2.1:18099/{k}")
            r.usb(CARD)
            if k == "progressive":   # the decoder cannot: another source instead
                s = until(lambda s: s["source"] != 0 and s["pictures"] > 0, k, 60)
            else:
                s = until(lambda s: s["source"] == 0 and s["pictures"] > 8, k, 40)
            r.frame("kind-" + k)
            r.usb(CLOSE)
            time.sleep(1)
            return {"source": s["source"], "pictures": s["pictures"]}
        r.step(f"JPEG kind {k}", kind)
    r.usb("LIVE SOURCE -"); time.sleep(3)
    s = r.status()
    r.step("the memory is back", lambda: (check(s["heap_usable"] > before["heap_usable"] - 6000 and s["heap_psram"] > before["heap_psram"] - 300000,
        f"{s['heap_usable']} {s['heap_psram']}"), {k: s[k] for k in ("heap_usable", "heap_usable_min", "heap_usable_largest", "heap_psram")})[1])
    # Short of internal RAM: only the video ends, with its words on the screen.
    r.usb(CARD)
    r.step("live again", lambda: until(lambda s: s["pictures"] > 5, "pictures", 60)["state"])
    r.set_mark()
    r.step("internal RAM runs short", lambda: r.usb("LIVE HOG 8000", r"^OK \d+ free"))
    r.step("the video ends", lambda: until(lambda s: s["state"] == "no memory", "no memory", 60) and no_stream())
    time.sleep(2)
    r.frame("no-memory")
    r.step("nothing else does", lambda: (time.sleep(20), (lambda s: (check(s["ha"]["state"] == "connected" and s["uptime_s"] > 60 and "Rebooting" not in r.since(),
        str(s["ha"])), s["heap_internal"])[1])(r.status()))[1])
    r.usb(CLOSE); r.usb(CARD); time.sleep(4)
    r.step("it does not start either", lambda: live()["state"] == "no memory" or check(False, str(live())))
    r.usb(CLOSE); r.usb("LIVE HOG 0"); r.usb(CARD)
    r.step("with memory again it plays", lambda: until(lambda s: s["pictures"] > 5, "pictures", 60)["state"])
    r.usb(CLOSE)
    r.step("no token in the log", lambda: check(st["token"] not in r.log(), "token logged") or "ok")


def forward(host, port=8123, to=None, gate=None):
    """127.0.0.1:port -> host:port, for a scenario in a network namespace of its own (HAPANEL_EMU_OWN_NET). While gate["shut"],
    nothing gets through, as when the other end is down."""
    pairs = []
    def pump(a, b):
        try:
            while data := a.recv(65536):
                b.sendall(data)
        except OSError:
            pass
        for x in (a, b):
            try:
                x.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def serve():
        srv = socket.create_server(("127.0.0.1", port))
        while True:
            c, _ = srv.accept()
            if gate and gate["shut"]:
                c.close(); continue
            try:
                up = socket.create_connection((host, to or port), timeout=20)
                up.settimeout(None)
            except OSError:
                c.close()
                continue
            pairs.append((c, up))
            for pair in ((c, up), (up, c)):
                threading.Thread(target=pump, args=pair, daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()

    def shut(on):
        gate["shut"] = on
        while on and pairs:
            for x in pairs.pop():
                try: x.shutdown(socket.SHUT_RDWR)
                except OSError: pass
    return shut


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--flash", type=Path, required=True)
    a.add_argument("--version", required=True)
    a.add_argument("--out", type=Path, required=True)
    a.add_argument("--scenario", required=True, choices=["boot", "update", "voice", "panel", "openai", "dash", "dashshot", "extras", "mqtt", "migrate", "tailnet", "browser", "agent", "ask", "look", "cable", "mascot", "wear", "camera", "upgrade", "factory", "photos", "photos_store", "photos_saver", "photos_card", "photos_nocard", "brightness", "camera_lost"])
    a.add_argument("--tailnet", type=Path, help="tailnet scenario: a directory with control and authkey files")
    a.add_argument("--images", type=Path)
    a.add_argument("--sequence", help="update scenario: A,B,PROBE signed image file names")
    a.add_argument("--ha-state", type=Path)
    a.add_argument("--audio", type=Path)
    a.add_argument("--tap-x", type=int, default=290)   # dash: the first row's switch on the first view
    a.add_argument("--tap-y", type=int, default=165)
    args = a.parse_args()
    if os.environ.get("HA_FORWARD"):
        forward(os.environ["HA_FORWARD"])
    r = Run(args)
    ok = True
    try:
        {"photos": scenario_photos, "photos_store": scenario_photos_store, "photos_saver": scenario_photos_saver, "photos_card": scenario_photos_card, "photos_nocard": scenario_photos_nocard, "brightness": scenario_brightness,
         "boot": scenario_boot, "mascot": scenario_mascot, "wear": scenario_wear, "camera": scenario_camera, "camera_lost": scenario_camera_lost, "upgrade": scenario_upgrade, "factory": scenario_factory, "update": scenario_update, "voice": scenario_voice, "panel": scenario_panel, "openai": scenario_openai,
         "dash": scenario_dash, "dashshot": scenario_dashshot, "extras": scenario_extras, "mqtt": scenario_mqtt,
         "migrate": scenario_migrate, "tailnet": scenario_tailnet, "browser": scenario_browser, "agent": scenario_agent, "look": scenario_look, "ask": scenario_ask, "cable": scenario_cable}[args.scenario](r, args)
    except Failure:
        ok = False
    finally:
        r.frame("last")
        r.stop()
        if (args.scenario == "boot" or args.scenario.startswith("photos")) and (args.out / "speaker.wav").exists():
            loud = wav_level(args.out / "speaker.wav")
            r.steps.append({"step": "silent", "ok": loud < 0.01, "detail": f"{loud:.3f} s above -24 dBFS"})
            print(f"{'PASS' if loud < 0.01 else 'FAIL'} silent: {loud:.3f} s of sound from the speaker", flush=True)
            ok = ok and loud < 0.01
        if (args.scenario in ("voice", "openai") or args.scenario == "tailnet" and not os.environ.get("TAILNET_SECURE")) and (args.out / "speaker.wav").exists():
            loud = wav_level(args.out / "speaker.wav")
            r.steps.append({"step": "speaker output recorded", "ok": loud > 1.0, "detail": f"{loud:.1f} s above -24 dBFS"})
            print(f"{'PASS' if loud > 1.0 else 'FAIL'} speaker output: {loud:.1f} s above -24 dBFS", flush=True)
            ok = ok and loud > 1.0
            with wave.open(str(args.out / "speaker.wav")) as w:   # esp-emu writes the header when it stops
                rate = w.getframerate()
            r.steps.append({"step": "the speaker runs at 48 kHz", "ok": rate == 48000, "detail": str(rate)})
            print(f"{'PASS' if rate == 48000 else 'FAIL'} the speaker runs at 48 kHz: {rate}", flush=True)
            ok = ok and rate == 48000
        resets = len(re.findall(r"rst:0x", r.log()))
        (args.out / "result.json").write_text(json.dumps({"scenario": args.scenario, "ok": ok, "resets": resets,
                                                          "seconds": round(time.time() - r.t0), "steps": r.steps},
                                                         indent=1))
    print("OK" if ok else "FAILED")
    sys.exit(0 if ok else 7)


if __name__ == "__main__":
    main()
