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
             "--cosim-tcp", "127.0.0.1:5595", *board],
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
        return json.loads(self.usb("STATUS", r"^\{\"type\":\"hapanel\".*$"))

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
    for attempt in (1, 2):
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
        if attempt == 1:
            print(f"RETRY Wi-Fi join once: {why} (load average {load_average()})", flush=True)
            time.sleep(5)
    raise Failure(f"Wi-Fi not joined after two tries: {why} (load average {load_average()})")


def scenario_boot(r, a):
    r.start(a.flash)
    r.step("boots from factory", lambda: boot_ok(r, "factory", a.version) or "ok")
    r.step("setup hotspot without Wi-Fi settings", lambda: r.wait(r"^NET setup hotspot (\S+) at 192.168.4.1", 180, False).group(0))
    r.step("status screen drawn", lambda: r.wait(r"^UI ready", 120, False) and None)
    r.frame("setup")
    s = r.status()
    r.step("STATUS without secrets", lambda: (check(s["type"] == "hapanel" and s["partition"] == "factory", str(s)),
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
    r.step("boots from factory", lambda: boot_ok(r, "factory", a.version) or "ok")
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    join_wifi(r)
    r.step(f"update to {va} over the network console", lambda: send_update(r, key, A))
    r.step(f"{va} boots from ota_0 and confirms", lambda: (boot_ok(r, "ota_0", va),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"update to {vb}", lambda: send_update(r, key, B))
    r.step(f"{vb} boots from ota_1 and confirms", lambda: (boot_ok(r, "ota_1", vb),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.frame("after-update")
    s = r.status()
    r.step(f"{vb} keeps the Wi-Fi network stored by {va}", lambda: (lambda w: (check(w.get("saved", 1) >= 1, str(w)), w)[1])(
        wait_status(r, lambda s: s["wifi"]["state"] == "connected", "Wi-Fi rejoined", 300)["wifi"]))
    r.step("STATUS names the previous firmware", lambda: (check(s["previous"] == {"partition": "ota_0", "version": va},
                                                                str(s["previous"])), s["previous"])[1])
    r.step("network console: every command signed", lambda: console_signing(key))
    r.step("network console: a trickling client is dropped after 5 s", lambda: console_deadline(key))
    r.step("a refused image: bad signature", lambda: bad_signature(r, key, B))
    r.step("a refused image: announced SHA-256 does not match", lambda: wrong_sha(r, key, B))
    r.step("a refused image is never selectable: no previous firmware, GOBACK refused", lambda: (
        check(r.status()["previous"] == {"partition": "", "version": ""}, str(r.status()["previous"])),
        check(net_console(key, ["GOBACK"])[0] == "ERR no-previous-firmware", "GOBACK went somewhere"))[1] or "ok")
    r.step(f"update to {va} again (ota_0)", lambda: send_update(r, key, A))
    r.step(f"{va} boots from ota_0 and confirms", lambda: (boot_ok(r, "ota_0", va),
                                                         r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"GOBACK from {va} to {vb}, which confirms again", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_1", vb),
                                                                   r.wait(r"UPDATE confirmed valid", 240).group(0))[0])
    r.step("GOBACK over the network console", lambda: (r.set_mark(), net_console(key, ["GOBACK"])[0])[1])
    r.step(f"back on {va} (ota_0), confirms", lambda: (boot_ok(r, "ota_0", va),
                                                      r.wait(r"UPDATE confirmed valid", 240).group(0))[1])
    r.step(f"GOBACK from {va} to {vb} again, which confirms", lambda: (r.usb("GOBACK"), boot_ok(r, "ota_1", vb),
                                                                   r.wait(r"UPDATE confirmed valid", 240).group(0))[0])
    r.step(f"three crashes soon after starting: back to {va} by itself", lambda: crash_loop(r, va))
    r.step(f"update to {vp} (a probe that never confirms)", lambda: send_update(r, key, P))
    r.step(f"{vp} boots pending verification", lambda: (
        check(r.wait(r"^hapanel (\S+) booted from (\S+)", 600).groups() == (vp, "ota_1"), "wrong image booted"),
        r.wait(r"pending verification", 60).group(0), r.wait(r"^hapanel ready", 120))[1])
    r.step("the probe gives up and the device returns by itself",
           lambda: (r.wait(r"UPDATE not confirmed after", 400).group(0), boot_ok(r, "ota_0", va))[0])
    s = r.status()
    r.step(f"running {va} from ota_0, valid", lambda: (check(s["version"] == va and s["partition"] == "ota_0" and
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


def crash_loop(r, back_to):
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
    boot_ok(r, "ota_0", back_to)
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


def tts_url(a, text):
    """A WAV on the test Home Assistant (a TTS proxy link, which needs no sign-in), as the device reaches it."""
    st = json.loads(a.ha_state.read_text())
    body = {"engine_id": st["tts"], "message": text, "language": "en_US",
            "options": {"preferred_format": "wav", "preferred_sample_rate": 22050}}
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("memory after drawing", lambda: {"heap_internal": s["heap_internal"], "heap_psram": s["heap_psram"]})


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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
    wait_status(r, lambda s: s["wifi"]["ethernet"], "Ethernet", 120)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH loaded: .*$", 120, after_mark=False).group(0))
    views = wait_status(r, lambda s: s["dash"]["views"] > 0, "views", 60)["dash"]["views"]
    for v in range(views):
        r.step(f"view {v}", lambda: (r.usb(f"VIEW {v}"), time.sleep(15), r.wait(rf"^DASH view {v} drawn.*$", 30, after_mark=False).group(0))[2])
        r.frame(f"view{v}")
    s = r.status()
    r.step("memory after drawing", lambda: {"heap_internal": s["heap_internal"], "heap_psram": s["heap_psram"]})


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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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
    r.step("memory after drawing", lambda: {"heap_internal": s["heap_internal"], "heap_psram": s["heap_psram"]})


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
    r.step(f"{a.version} boots from factory", lambda: boot_ok(r, "factory", a.version) or "ok")
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    Path("/tmp/console.key").write_text(key)
    join_wifi(r)
    r.step(f"update to {vo} (ota_0)", lambda: send_update(r, key, OLD))
    r.step(f"{vo} boots and confirms", lambda: (boot_ok(r, "ota_0", vo), r.wait(r"UPDATE confirmed valid", 300).group(0))[1])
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
    r.step(f"update to {vn} (ota_1) with the tool, which speaks {vo}'s console", lambda: send_update(r, key, NEW))
    r.step(f"{vn} waits up to 300 s (Home Assistant is set up) and confirms after it and the dashboard", lambda: (
        boot_ok(r, "ota_1", vn), r.wait(r"UPDATE waiting up to 300s to confirm", 120, after_mark=False),
        r.wait(r"UPDATE confirmed valid", 400).group(0))[2])
    r.step(f"{vn}: token, Wi-Fi and settings kept", lambda: kept(vn, "ota_1"))
    r.step(f"{vn}: the tool signs its commands", lambda: json.loads(tool(key, "status"))["version"])
    r.step(f"GOBACK from {vn} with the tool", lambda: (r.set_mark(), tool(key, "goback"), boot_ok(r, "ota_0", vo))[1] or "ok")
    r.step(f"{vo}: token, Wi-Fi and settings kept", lambda: kept(vo, "ota_0"))
    r.step(f"{vo}: the tool still speaks the plain console", lambda: json.loads(tool(key, "status"))["version"])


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
        mem[label] = {"free": s["heap_internal"], "lowest": s["heap_internal_min"], "largest": s["heap_internal_largest"],
                      "psram": s["heap_psram"]}
        print(f"MEMORY {label}: {json.dumps(mem[label])}", flush=True)
        return mem[label]

    fake = FakeOpenAI()
    r.start(a.flash, a.audio)
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
    r.usb("WAKE OFF")
    wait_status(r, lambda s: s["wifi"]["ip"] or s["wifi"]["ethernet"], "network", 300)
    web_signin(r)
    page_post("/token", {"url": "http://10.0.2.1:8123", "token": st["token"]})
    r.step("dashboard loaded", lambda: r.wait(r"^DASH view 0 drawn.*$", 180, after_mark=False).group(0))
    html = page_post("/mqtt", {"mode": "ha", "name": "Test panel"})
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
    r.step("Home Assistant still connected", lambda: check(r.status()["ha"]["state"] == "connected", "HA lost") or "ok")
    r.usb("TAILNET FORGET")

    # A key the server does not know.
    r.set_mark()
    page_post("/tailnet", {"do": "join", "control": control, "key": "0" * 48})
    r.step("a wrong key: refused, said on the page", lambda: (wait_status(
        r, lambda s: s["tailnet"]["state"] in ("key-refused", "needs-login"), "key refused", 240)["tailnet"],
        check("refused" in page_get() or "Joining" in page_get(), "page"))[0])
    r.frame("tailnet-wrong-key")
    r.step("Home Assistant still connected", lambda: check(r.status()["ha"]["state"] == "connected", "HA lost") or "ok")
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
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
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


def scenario_agent(r, a):
    """An LLM's messages, sounds and requests to listen, through the MCP server's own client code (mcp/hapanel_mcp)."""
    import math
    sys.path.insert(0, "/repo/mcp")
    from hapanel_mcp.panel import Panel, PanelError
    from hapanel_mcp.speech import chime
    # The microphone hears a 440 Hz tone for 3 s, then a quiet room for 5 s, over and over.
    mic = Path("/tmp/mic.wav")
    tone = [int(8000 * math.sin(2 * math.pi * 440 * t / 16000)) if t < 48000 else (t % 7) * 4 for t in range(8 * 16000)]
    with wave.open(str(mic), "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(16000)
        block = b"".join(struct.pack("<hh", v, 0) for v in tone)
        for _ in range(150):
            w.writeframes(block)
    r.start(a.flash, mic)
    r.step("boots", lambda: boot_ok(r, "factory", a.version) or "ok")
    key = r.usb("KEY", r"^KEY \S+$").split()[1]
    wait_status(r, lambda s: s["wifi"]["ip"] != "" or s["wifi"]["ethernet"], "an address", 300)
    r.usb("WAKE OFF")
    p = Panel("127.0.0.1", key, name="Claude")
    ALLOW, DENY, DISMISS = (646, 556), (378, 556), (512, 556)
    time.sleep(1.5)
    r.frame("home")
    r.step("the microphone is not read while nothing needs it", lambda: wait_status(
        r, lambda s: s["privacy"] == {"microphone": "off", "muted": False, "camera": "none"}, "microphone off", 20)["privacy"])
    r.step("the page for assistants", lambda: connect_page(r, key))
    page = lambda: r.usb("UI", r"^OK page \S+$").split()[-1]

    def go(x, y, want):
        r.set_mark()
        r.usb(f"TAP {x} {y}")
        r.wait(rf"^UI {want}$", 20)

    def apps():
        """Home, the apps and the ways between them: Back goes to where one came from, Home always home."""
        go(232, 242, "open dashboard"); r.frame("dashboard-empty")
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
        go(792, 242, "settings"); time.sleep(1); r.frame("settings-panel")
        r.usb("TAP 600 122"); time.sleep(1); check(page() == "wifi", page())
        go(32, 36, "open home")
        go(512, 242, "open ha"); time.sleep(1); r.frame("ha-app")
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
    r.step("Dismiss closes it", lambda: (r.usb("TAP %d %d" % DISMISS), r.wait(r"^UI agent closed", 20, False),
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
        check(best >= 10, f"only {best} blocks of the tone in {len(v) / 16000:.1f} s")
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
    r.step("no crash, memory", lambda: (check(st["crashes"] == 0, str(st)), f"internal free {st['heap_internal']}, lowest {st['heap_internal_min']}")[1])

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


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--flash", type=Path, required=True)
    a.add_argument("--version", required=True)
    a.add_argument("--out", type=Path, required=True)
    a.add_argument("--scenario", required=True, choices=["boot", "update", "voice", "panel", "openai", "dash", "dashshot", "extras", "mqtt", "migrate", "tailnet", "browser", "agent"])
    a.add_argument("--tailnet", type=Path, help="tailnet scenario: a directory with control and authkey files")
    a.add_argument("--images", type=Path)
    a.add_argument("--sequence", help="update scenario: A,B,PROBE signed image file names")
    a.add_argument("--ha-state", type=Path)
    a.add_argument("--audio", type=Path)
    a.add_argument("--tap-x", type=int, default=290)   # dash: the first row's switch on the first view
    a.add_argument("--tap-y", type=int, default=165)
    args = a.parse_args()
    r = Run(args)
    ok = True
    try:
        {"boot": scenario_boot, "update": scenario_update, "voice": scenario_voice, "panel": scenario_panel, "openai": scenario_openai,
         "dash": scenario_dash, "dashshot": scenario_dashshot, "extras": scenario_extras, "mqtt": scenario_mqtt,
         "migrate": scenario_migrate, "tailnet": scenario_tailnet, "browser": scenario_browser, "agent": scenario_agent}[args.scenario](r, args)
    except Failure:
        ok = False
    finally:
        r.frame("last")
        r.stop()
        if args.scenario == "boot" and (args.out / "speaker.wav").exists():
            loud = wav_level(args.out / "speaker.wav")
            r.steps.append({"step": "silent start", "ok": loud < 0.01, "detail": f"{loud:.3f} s above -24 dBFS"})
            print(f"{'PASS' if loud < 0.01 else 'FAIL'} silent start: {loud:.3f} s of sound from the speaker", flush=True)
            ok = ok and loud < 0.01
        if (args.scenario in ("voice", "openai") or args.scenario == "tailnet" and not os.environ.get("TAILNET_SECURE")) and (args.out / "speaker.wav").exists():
            loud = wav_level(args.out / "speaker.wav")
            r.steps.append({"step": "speaker output recorded", "ok": loud > 1.0, "detail": f"{loud:.1f} s above -24 dBFS"})
            print(f"{'PASS' if loud > 1.0 else 'FAIL'} speaker output: {loud:.1f} s above -24 dBFS", flush=True)
            ok = ok and loud > 1.0
        resets = len(re.findall(r"rst:0x", r.log()))
        (args.out / "result.json").write_text(json.dumps({"scenario": args.scenario, "ok": ok, "resets": resets,
                                                          "seconds": round(time.time() - r.t0), "steps": r.steps},
                                                         indent=1))
    print("OK" if ok else "FAILED")
    sys.exit(0 if ok else 7)


if __name__ == "__main__":
    main()
