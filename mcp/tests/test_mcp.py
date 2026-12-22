"""The MCP server, through a real MCP client over stdio, against a fake panel that speaks the console protocol. The
real firmware is checked with the same client code by test/emulator (scenario agent)."""
import asyncio, base64, hashlib, hmac, io, json, os, signal, socketserver, struct, subprocess, sys, threading, time, wave
from pathlib import Path

import pytest
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

from hapanel_mcp import speech, text

KEY = "0123456789abcdef0123456789abcdef"
JPG = b"\xff\xd8" + bytes(range(256)) * 200 + b"\xff\xd9"
PCM = struct.pack("<20000h", *[(i * 37) % 2000 - 1000 for i in range(20000)])


class Fake(socketserver.ThreadingTCPServer):
    allow_reuse_address = daemon_threads = True

    def __init__(self, outcome="ready"):
        super().__init__(("127.0.0.1", 0), Handler)
        self.outcome, self.calls, self.polls, self.id, self.wire = outcome, [], 0, 0, b""
        self.say_error = ""
        self.presence, self.brightness = [], 80
        self.photos, self.photos_said, self.photos_room = [], [], 300_000
        self.wear = {"set": "auto", "now": "", "names": ["santa_hat", "party_hat"]}
        self.look = {"id": 0, "kind": "look", "state": "none", "paused": False, "left": -1, "sent": 0, "picture": {"n": 0, "bytes": 0, "width": 0, "height": 0}}


class Handler(socketserver.StreamRequestHandler):
    def out(self, s):
        self.wfile.write(s if isinstance(s, bytes) else s.encode() + b"\n")

    def handle(self):
        srv, nonce = self.server, os.urandom(32)
        self.out(f"NONCE {nonce.hex()} 2")
        if self.rfile.readline().decode().split()[1] != hmac.new(KEY.encode(), nonce, hashlib.sha256).hexdigest():
            return self.out("ERR authentication")
        self.out("AUTHENTICATED")
        skey = hmac.new(KEY.encode(), b"session" + nonce, hashlib.sha256).digest()
        box = AESGCM(hmac.new(skey, b"agent-seal", hashlib.sha256).digest())
        up, n = b"", 0
        while line := self.rfile.readline().decode().rstrip("\n"):
            n += 1
            ctr, mac, cmd = line.split(" ", 2)
            assert ctr == str(n) and mac == hmac.new(skey, f"{n} {cmd}".encode(), hashlib.sha256).hexdigest()
            w = cmd.split()
            if w[:2] == ["AGENT", "BEGIN"]:
                up = b""; self.out("OK")
            elif w[:2] == ["AGENT", "PUT"]:
                blob = self.rfile.read(int(w[3]) + 28)
                srv.wire += blob
                up += box.decrypt(blob[:12], blob[12:], f"put {w[2]} {w[3]}".encode())
                self.out(f"ACK {len(up)}")
            elif cmd in ("AGENT SHOW", "AGENT SAY", "AGENT LISTEN", "AGENT PLAY", "AGENT ASK"):
                if w[1] == "ASK" and srv.outcome == "old":
                    self.out("ERR unknown-command"); continue
                srv.calls.append((w[1], up if w[1] == "PLAY" else json.loads(up)))
                if w[1] == "LISTEN" and srv.outcome in ("denied-recently", "muted"):
                    self.out(f"ERR {srv.outcome}"); continue
                srv.id += 1; srv.polls = 0
                self.out(f"OK {srv.id}")
            elif w[:2] == ["AGENT", "WEAR"]:
                srv.wear["set"] = srv.wear["now"] = w[2]; self.out("OK")
            elif w[:2] == ["AGENT", "BRIGHTNESS"]:
                srv.brightness = int(w[2]) if w[2:] else srv.brightness; self.out(f"OK {srv.brightness}")
            elif cmd == "AGENT FOCUS":
                srv.presence.append(cmd); self.out("OK")
            elif w[:2] in (["AGENT", "HERE"], ["AGENT", "BYE"]):
                srv.presence.append(cmd); self.out("OK")
            elif cmd == "AGENT STATE":
                srv.polls += 1
                last = srv.calls[-1][0] if srv.calls else ""
                state = "asking" if srv.polls < 2 else srv.outcome
                bad = last == "SAY" and srv.say_error
                if srv.polls > 1 and srv.look["state"] == "asking" and srv.outcome != "asking":
                    srv.look.update(state=srv.outcome, left=60)
                if srv.look["state"] in ("sent", "watching"):   # a watch: another picture each time it is looked at
                    srv.look["picture"] = {"n": srv.look["picture"]["n"] + 1 if srv.look["state"] == "watching" else 1, "bytes": len(JPG), "width": 1280, "height": 720}
                self.out(json.dumps({"listen": {"id": srv.id, "state": state, "bytes": len(PCM)},
                                     "ask": {"id": srv.id, "state": state, "choice": 2 if state == "picked" else 0}, "message": {"id": 1, "state": "showing"},
                                     "speaker": {"id": srv.id, "state": "failed" if bad else "done", "error": srv.say_error}, "look": srv.look, "camera": True, **({"wear": srv.wear} if srv.wear else {})}))
            elif cmd in ("AGENT LOOK", "AGENT WATCH"):
                srv.calls.append((w[1], json.loads(up)))
                if srv.outcome in ("camera-off", "refused-recently", "picture-waits", "unknown-command"):
                    self.out(f"ERR {srv.outcome}"); continue
                srv.id += 1; srv.polls = 0
                srv.look.update(id=srv.id, kind=w[1].lower(), state="asking")
                self.out(f"OK {srv.id}")
            elif w[:2] == ["AGENT", "PIC"]:
                assert (int(w[2]), int(w[3])) == (srv.look["id"], srv.look["picture"]["n"])
                part, nn = JPG[int(w[4]):int(w[4]) + 16384], os.urandom(12)
                self.out(f"BLOB {len(part)}")
                sealed = nn + box.encrypt(nn, part, f"pic {w[2]} {w[3]} {w[4]} {len(part)}".encode())
                srv.wire += sealed
                self.out(sealed)
            elif w[:2] == ["AGENT", "PHOTOS"]:
                self.photo(srv, w[2:], up, box)
            elif w[:2] == ["AGENT", "GET"]:
                part = PCM[int(w[3]):int(w[3]) + 4096]
                nn = os.urandom(12)
                self.out(f"BLOB {len(part)}")
                self.out(nn + box.encrypt(nn, part, f"get {w[2]} {w[3]} {len(part)}".encode()))
            elif w[:2] in (["AGENT", "DROP"], ["AGENT", "CANCEL"]):
                srv.calls.append((w[1], w[2])); self.out("OK")
                if srv.look["id"] == int(w[2]):
                    srv.look["state"] = "fetched" if w[1] == "DROP" else "stopped"
            else:
                self.out("ERR unknown-command")


    def photo(self, srv, w, up, box):
        """AGENT PHOTOS, as main/photo_api.c answers it."""
        srv.photos_said.append(" ".join(w))
        free = srv.photos_room - sum(len(j) for _, j in srv.photos)
        at = next((i for i, (n, _) in enumerate(srv.photos) if len(w) > 1 and n == w[1]), None)
        if not w:
            self.out(json.dumps({"photos": len(srv.photos), "list": 1, "builtin": {"photos": len(srv.photos), "total": srv.photos_room, "free": free},
                                 "card": {"state": "off", "photos": 0, "total": 0, "free": 0, "skipped": 0}, "show": {"state": "stopped", "photo": ""},
                                 "settings": {"interval": 15}}))
        elif w[0] == "LIST":
            f = int(w[1])
            self.out(json.dumps({"photos": len(srv.photos), "list": 1, "from": f, "items": [
                {"name": n, "where": "builtin", "bytes": len(j), "width": 1024, "height": 600} for n, j in srv.photos[f:f + 2]]}))
        elif w[0] == "ADD":
            if at is not None or len(up) > free:
                return self.out("ERR exists" if at is not None else "ERR full")
            srv.photos.append((w[1], up)); self.out(f"OK builtin {len(up)} 1024 600")
        elif w[0] in ("GET", "DELETE", "MOVE", "SHOW") and at is None:
            self.out("ERR no-photo")
        elif w[0] == "GET":
            part, nn = srv.photos[at][1][int(w[2]):int(w[2]) + 4096], os.urandom(12)
            self.out(f"BLOB {len(part)}"); self.out(nn + box.encrypt(nn, part, f"photo {w[1]} {w[2]} {len(part)}".encode()))
        else:
            if w[0] == "DELETE":
                del srv.photos[at]
            self.out("ERR bad-value" if w[:2] == ["SET", "interval"] and int(w[2]) < 5 else "OK")


@pytest.fixture
def fake(tmp_path):
    made = []

    def make(outcome="ready"):
        f = Fake(outcome)
        threading.Thread(target=f.serve_forever, daemon=True).start()
        made.append(f)
        return f
    yield make
    for f in made:
        f.shutdown(); f.server_close()


def call(fake, tmp_path, tool, args, key=KEY, **env):
    kf = tmp_path / "key"
    kf.write_text(key + "\n")

    async def go():
        p = StdioServerParameters(command=sys.executable, args=["-m", "hapanel_mcp.server"], env={
            "PATH": os.environ["PATH"], "HAPANEL_HOST": "127.0.0.1", "HAPANEL_PORT": str(fake.server_address[1]),
            "HAPANEL_KEY_FILE": str(kf), "HAPANEL_NAME": "Claude", **env})
        async with stdio_client(p) as (r, w), ClientSession(r, w) as s:
            await s.initialize()
            assert {t.name for t in (await s.list_tools()).tools} == {"notify", "speak", "listen", "ask", "play_wav", "panel_status", "show_dashboard",
                                                                       "look", "watch", "watch_picture", "watch_stop", "photos_list", "photos_add",
                                                                       "photos_delete", "photos_move", "photos_show", "photos_get", "photos_settings",
                                                                       "mascot_wear", "brightness"}
            if isinstance(tool, list):
                return [await s.call_tool(t, a) for t, a in tool]
            return await s.call_tool(tool, args)
    return asyncio.run(asyncio.wait_for(go(), 40))


def test_notify_shows_and_asks_for_the_panels_sound_and_nothing_readable_crosses_the_network(fake, tmp_path):
    f = fake()
    r = call(f, tmp_path, "notify", {"message": "# Done\n- it\u2019s **ready**", "title": "Build"})
    assert not r.isError, r
    assert f.calls == [("SHOW", {"from": "Claude", "title": "Build", "text": "# Done\n- it's **ready**", "sound": True})]
    assert b"ready" not in f.wire


def test_listen_returns_the_words(fake, tmp_path):
    f = fake()
    r = call(f, tmp_path, "listen", {"reason": "Deploy?", "max_seconds": 500}, HAPANEL_STT_COMMAND="echo yes please")
    assert not r.isError and "yes please" in r.content[0].text and len(r.content) == 1
    assert f.calls[0] == ("LISTEN", {"from": "Claude", "text": "Deploy?", "seconds": 60, "expires": 0})
    assert f.calls[-1][0] == "DROP"


def test_listen_returns_the_exact_audio(fake, tmp_path):
    r = call(fake(), tmp_path, "listen", {"reason": "x", "include_audio": True}, HAPANEL_STT_COMMAND="echo hi")
    with wave.open(io.BytesIO(base64.b64decode(r.content[1].data))) as w:
        assert w.getframerate() == 16000 and w.readframes(10**6) == PCM


@pytest.mark.parametrize("outcome,words", [("denied", "Deny"), ("denied-recently", "Deny"), ("expired", "Nobody"), ("silent", "nothing was said"), ("muted", "muted")])
def test_listen_without_consent_returns_no_audio(fake, tmp_path, outcome, words):
    r = call(fake(outcome), tmp_path, "listen", {"reason": "x"})
    assert not r.isError and words in r.content[0].text and len(r.content) == 1


def test_ask_returns_the_chosen_text(fake, tmp_path):
    f = fake("picked")
    r = call(f, tmp_path, "ask", {"question": "Caf\u00e9\nor bar?", "choices": ["Caf\u00e9", "B\u00e4r", "Neither"]})
    assert not r.isError and r.content[0].text == "B\u00e4r"   # as it was given, not as the panel wrote it
    assert f.calls == [("ASK", {"from": "Claude", "text": "Cafe or bar?", "choices": ["Cafe", "Bar", "Neither"], "expires": 120})]
    assert b"bar" not in f.wire


@pytest.mark.parametrize("outcome,words,error", [("dismissed", "dismissed", False), ("expired", "expired", False), ("old", "update the panel", True)])
def test_ask_without_an_answer(fake, tmp_path, outcome, words, error):
    r = call(fake(outcome), tmp_path, "ask", {"question": "x?", "choices": ["a", "b"]})
    assert r.isError == error and words in r.content[0].text


@pytest.mark.parametrize("q,choices", [("x?", ["a"]), ("x?", list("abcdefg")), ("x?", ["a", " "]), ("x?", ["a", "b" * 41]), ("x" * 201, ["a", "b"])])
def test_ask_refuses_what_does_not_fit(fake, tmp_path, q, choices):
    f = fake("picked")
    assert call(f, tmp_path, "ask", {"question": q, "choices": choices}).isError and not f.calls


def test_ask_is_taken_back_when_the_client_gives_up(fake, tmp_path):
    from hapanel_mcp import server
    from hapanel_mcp.panel import Panel
    f = fake("asking")

    async def go():
        t = asyncio.create_task(server.ask("x?", ["a", "b"]))
        await asyncio.sleep(1.5)
        t.cancel()
        with pytest.raises(asyncio.CancelledError):
            await t
    old, server.panel = server.panel, lambda: Panel("127.0.0.1", KEY, f.server_address[1], "Claude")
    try:
        asyncio.run(go())
    finally:
        server.panel = old
    assert f.calls[-1] == ("CANCEL", "1")


def test_what_the_mascot_wears(fake, tmp_path):
    f = fake()
    tells, on, no = call(f, tmp_path, [("mascot_wear", {}), ("mascot_wear", {"what": "Santa hat"}), ("mascot_wear", {"what": "crown"})], None)
    assert "Set to auto; wearing nothing" in tells.content[0].text and "santa_hat, party_hat" in tells.content[0].text
    assert "wearing santa_hat" in on.content[0].text and f.wear["set"] == "santa_hat"
    assert no.isError and "there is no crown" in no.content[0].text
    f.wear = None
    old = call(f, tmp_path, "mascot_wear", {})
    assert old.isError and "update the panel" in old.content[0].text


def test_brightness(fake, tmp_path):
    f = fake()
    now, dim, no = call(f, tmp_path, [("brightness", {}), ("brightness", {"percent": 35}), ("brightness", {"percent": 0})], None)
    assert "80" in now.content[0].text and "35" in dim.content[0].text and no.isError and f.brightness == 35
    settings_file(tmp_path, f.server_address[1])
    assert cli(tmp_path, "brightness", HOME=str(tmp_path)).stdout == "35\n"
    assert cli(tmp_path, "brightness", "60", HOME=str(tmp_path)).stdout == "60\n" and f.brightness == 60
    assert cli(tmp_path, "brightness", "0", HOME=str(tmp_path)).returncode == 2


def test_look_returns_the_picture_that_was_sent(fake, tmp_path):
    f = fake("sent")
    r = call(f, tmp_path, "look", {"reason": "The label\u2019s\nserial number?"})
    assert not r.isError, r
    assert r.content[0].type == "image" and r.content[0].mimeType == "image/jpeg" and base64.b64decode(r.content[0].data) == JPG
    assert "1280 x 720, 50 KB, received 20" in r.content[1].text
    verb, req = f.calls[0]
    here = f.presence[0].split()
    assert (verb, req["text"], req["expires"], req["from"], req["client"]) == ("LOOK", "The label's serial number?", 120, "Claude", here[2])
    assert f.calls[-1] == ("DROP", "1") and b"serial" not in f.wire and JPG[2:300] not in f.wire


@pytest.mark.parametrize("outcome,words", [("refused", "Not now"), ("expired", "Nobody"), ("cancelled", "cancelled"), ("failed", "did not work"),
                                           ("camera-off", "turned off"), ("refused-recently", "Not now"), ("picture-waits", "waiting=true")])
def test_look_without_a_picture(fake, tmp_path, outcome, words):
    r = call(fake(outcome), tmp_path, "look", {"reason": "x"})
    assert not r.isError and len(r.content) == 1 and words in r.content[0].text


def test_look_needs_a_reason_and_a_panel_that_can(fake, tmp_path):
    f = fake("unknown-command")
    a, b = call(f, tmp_path, [("look", {}), ("look", {"reason": "x"})], None)
    assert a.isError and "say why" in a.content[0].text and b.isError and "update the panel" in b.content[0].text


def test_a_picture_the_person_took_is_fetched_without_a_prompt(fake, tmp_path):
    f = fake()
    none = call(f, tmp_path, "look", {"waiting": True})
    assert "No picture" in none.content[0].text and not f.calls
    f.look.update(id=1 << 30, kind="show", state="sent")
    r = call(f, tmp_path, "look", {"waiting": True})
    assert base64.b64decode(r.content[0].data) == JPG and f.calls == [("DROP", str(1 << 30))]


def test_a_watch_gives_new_pictures_until_it_is_stopped(fake, tmp_path):
    f = fake("watching")
    r = call(f, tmp_path, [("watch_picture", {}), ("watch", {"reason": "The build", "minutes": 99, "every_seconds": 1}), ("watch_picture", {}),
                           ("watch_picture", {}), ("watch_stop", {}), ("watch_picture", {})], None)
    assert r[0].isError and "no watch" in r[0].content[0].text
    assert "Allowed for 30 min, with a picture every 2 s" in r[1].content[0].text
    assert f.calls[0][0] == "WATCH" and (f.calls[0][1]["minutes"], f.calls[0][1]["every"]) == (30, 2)
    a, b = (x.content[1].text for x in r[2:4])
    assert "1 min 0 s left" in a and "Picture" in b and a != b and base64.b64decode(r[3].content[0].data) == JPG
    assert f.calls[-1] == ("CANCEL", "1") and r[5].isError


def test_a_watch_that_was_stopped_on_the_panel(fake, tmp_path):
    f = fake("watching")

    async def go():
        from hapanel_mcp import server
        await server.watch("x", 1, 2)
        f.look["state"] = "stopped"
        return await server.watch_picture()
    from hapanel_mcp import server
    from hapanel_mcp.panel import Panel
    old, server.panel = server.panel, lambda: Panel("127.0.0.1", KEY, f.server_address[1], "Claude")
    try:
        r = asyncio.run(go())
    finally:
        server.panel = old
    assert len(r) == 1 and "pressed Stop" in r[0].text


def test_look_is_taken_back_when_the_client_gives_up(fake, tmp_path):
    from hapanel_mcp import server
    from hapanel_mcp.panel import Panel
    f = fake("asking")

    async def go():
        t = asyncio.create_task(server.look("x"))
        await asyncio.sleep(1.5)
        t.cancel()
        with pytest.raises(asyncio.CancelledError):
            await t
    old, server.panel = server.panel, lambda: Panel("127.0.0.1", KEY, f.server_address[1], "Claude")
    try:
        asyncio.run(go())
    finally:
        server.panel = old
    assert f.calls[-1] == ("CANCEL", "1")


CLI_ENV = {"PATH": os.environ["PATH"], "PYTHONPATH": str(Path(__file__).parents[1]), "HOME": "/nonexistent"}


def script(fake, tmp_path, *args, key=KEY, port=None):
    kf = tmp_path / "key"
    kf.write_text(key + "\n")
    return subprocess.Popen([sys.executable, "-m", "hapanel_mcp.cli", "ask", *args], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            env={**CLI_ENV, "HAPANEL_HOST": "127.0.0.1", "HAPANEL_PORT": str(port or fake.server_address[1]), "HAPANEL_KEY_FILE": str(kf)})


def test_the_script_prints_the_choice_and_shows_it(fake, tmp_path):
    f = fake("picked")
    p = script(f, tmp_path, "Lunch?", "Pizza", "Salad", "Skip it", "--name", "Kitchen", "--expires", "30")
    assert p.communicate(timeout=30) == ("Salad\n", "") and p.returncode == 0
    assert f.calls == [("ASK", {"from": "Kitchen", "text": "Lunch?", "choices": ["Pizza", "Salad", "Skip it"], "expires": 30}),
                       ("SHOW", {"from": "Kitchen", "title": "", "text": "# You chose: Salad", "sound": False, "expires": 5})]


@pytest.mark.parametrize("outcome,code,words", [("dismissed", 3, "dismissed"), ("expired", 4, "no answer in time"), ("old", 1, "update the panel")])
def test_the_script_without_an_answer(fake, tmp_path, outcome, code, words):
    f = fake(outcome)
    p = script(f, tmp_path, "Lunch?", "Pizza", "Salad")
    out, err = p.communicate(timeout=30)
    assert (out, p.returncode) == ("", code) and words in err and "SHOW" not in [c[0] for c in f.calls]


def test_the_script_with_wrong_arguments_or_no_panel(fake, tmp_path):
    p = script(None, tmp_path, "Lunch?", "Pizza", port=1)
    assert p.communicate(timeout=30)[0] == "" and p.returncode == 2
    p = script(None, tmp_path, "Lunch?", "Pizza", "Salad", port=1)
    out, err = p.communicate(timeout=30)
    assert (out, p.returncode) == ("", 1) and "cannot reach the panel" in err


def test_a_stopped_script_takes_its_question_back(fake, tmp_path):
    f = fake("asking")
    p = script(f, tmp_path, "Lunch?", "Pizza", "Salad")
    end = time.time() + 20
    while f.polls < 2 and time.time() < end:
        time.sleep(0.1)
    p.send_signal(signal.SIGTERM)
    assert p.communicate(timeout=20)[0] == "" and p.returncode == 143
    assert f.calls[-1] == ("CANCEL", "1")


def test_speak_falls_back_to_this_computer(fake, tmp_path):
    f = fake()
    f.say_error = "Not signed in"
    exe = tmp_path / "espeak-ng"
    exe.write_text("#!/bin/sh\ncat >/dev/null\nprintf 'RIFFxxxxWAVE' > \"$3\"\n")
    exe.chmod(0o755)
    r = call(f, tmp_path, "speak", {"words": "hello"}, PATH=f"{tmp_path}:{os.environ['PATH']}")
    assert not r.isError, r
    assert [c[0] for c in f.calls] == ["SAY", "PLAY"]


def test_a_wrong_key_is_said_plainly(fake, tmp_path):
    r = call(fake(), tmp_path, "notify", {"message": "x"}, key="wrong")
    assert r.isError and "refused the key" in r.content[0].text


def test_the_dashboard_hears_who_is_connected(fake, tmp_path):
    f = fake()
    r = call(f, tmp_path, "notify", {"message": "x", "sound": False}, HAPANEL_NAME="")
    assert not r.isError and f.calls[0][1]["from"] == "MCP client"   # this client library's default name says nothing
    here = f.presence[0].split(" ", 4)
    assert here[:2] == ["AGENT", "HERE"] and len(here[2]) == 8 and int(here[3]) > 1.7e9 and here[4] == "MCP client", f.presence
    assert f.presence[-1] == f"AGENT BYE {here[2]}"


def test_show_dashboard(fake, tmp_path):
    f = fake()
    r = call(f, tmp_path, "show_dashboard", {})
    assert not r.isError and "AGENT FOCUS" in f.presence, f.presence


def test_the_key_from_the_environment(fake, tmp_path):
    """As the configuration the panel itself writes has it."""
    f = fake()
    r = call(f, tmp_path, "notify", {"message": "x", "sound": False}, HAPANEL_KEY=KEY, key="wrong")
    assert not r.isError and f.calls[0][0] == "SHOW", r


def test_whisper_runs_through_uv_when_asked(tmp_path, monkeypatch):
    uv = tmp_path / "uv"
    uv.write_text("#!/bin/sh\nfor a; do last=$a; done\nhead -c 4 \"$last\"\n")   # the last argument is the recording
    uv.chmod(0o755)
    monkeypatch.setenv("PATH", f"{tmp_path}:{os.environ['PATH']}")
    monkeypatch.setitem(sys.modules, "faster_whisper", None)
    monkeypatch.delenv("HAPANEL_STT_COMMAND", raising=False)
    assert speech.transcribe(PCM) is None   # nothing is installed unless asked for
    monkeypatch.setenv("HAPANEL_WHISPER", "auto")
    assert speech.transcribe(PCM) == "RIFF"


def test_text_for_the_panel():
    assert text.markdown("caf\u00e9 \u2192 `x` [a](http://b)") == "cafe -> x a (http://b)"
    assert text.markdown("| a | b |\n|---|---|\n| 1 | 2 |") == "a  \u2022  b\n1  \u2022  2"
    assert text.markdown("- one\n- *two* <b>") == "- one\n- two (b)"
    assert text.markdown("---") == "---"
    assert len(text.markdown("\u00b0" * 5000).encode()) <= 4000
    assert text.one_line("a\nb\t c") == "a b c"


# ---------------------------------------------------------------- photos
def test_photos(fake, tmp_path):
    from PIL import Image
    Image.effect_noise((900, 1200), 60).convert("RGB").save(tmp_path / "My Holiday (1).png")
    (tmp_path / "broken.jpg").write_bytes(b"\xff\xd8 no")
    f = fake()
    added, listed, got, _, _, settings, bad, gone, left = call(f, tmp_path, [
        ("photos_add", {"paths": [str(tmp_path)]}), ("photos_list", {}), ("photos_get", {"name": "My-Holiday-1.jpg"}),
        ("photos_show", {"action": "next"}), ("photos_move", {"name": "My-Holiday-1.jpg", "place": 1}),
        ("photos_settings", {"shuffle": True, "screen_saver": "photos clock"}), ("photos_settings", {"interval_seconds": 1}),
        ("photos_delete", {"names": ["My-Holiday-1.jpg"]}), ("photos_delete", {"names": ["My-Holiday-1.jpg"]})], None)
    a = json.loads(added.content[0].text)["photos"]
    assert "not a picture" in a[1]["error"] and a[0]["name"] == "My-Holiday-1.jpg" and a[0]["bytes"] < 200_000, a
    assert json.loads(listed.content[0].text)["items"][0]["width"] == 1024
    jpg = base64.b64decode(got.content[0].data)
    assert Image.open(io.BytesIO(jpg)).size == (450, 600)
    assert not settings.isError and "SET shuffle on" in f.photos_said and "SET saver photos-clock" in f.photos_said and "MOVE My-Holiday-1.jpg 0" in f.photos_said
    assert bad.isError and "interval" in bad.content[0].text and not gone.isError and left.isError and "no photo" in left.content[0].text


def test_a_photo_is_made_ready():
    from PIL import Image
    from hapanel_mcp import pictures

    def make(size, fmt, mode="RGB", **kw):
        im, out = Image.new(mode, size, "red"), io.BytesIO()
        im.paste("blue", (0, 0, size[0] // 2, size[1] // 2))   # the top left quarter
        im.save(out, fmt, **kw)
        return out.getvalue()
    exif = Image.Exif()
    exif[0x0112], exif[0x010F] = 6, "SecretCamera"   # lies on its side: turn it to the right
    exif.get_ifd(0x8825)[2] = (12.0, 34.0, 56.0)
    out = pictures.prepare(make((1200, 800), "JPEG", exif=exif, comment=b"a comment", quality=95))
    im = Image.open(io.BytesIO(out))
    assert im.size == (400, 600) and im.getpixel((390, 10))[2] > 200 and im.getpixel((10, 10))[0] > 200   # upright, all of it
    assert b"Exif" not in out and b"SecretCamera" not in out and b"comment" not in out and "progression" not in im.info and not im.getexif()
    assert Image.open(io.BytesIO(pictures.prepare(make((3000, 2000), "PNG")))).size == (1024, 600)     # 3:2 fills the screen
    assert Image.open(io.BytesIO(pictures.prepare(make((4000, 3000), "JPEG")))).size == (800, 600)     # 4:3 keeps its edges
    assert Image.open(io.BytesIO(pictures.prepare(make((300, 200), "PNG")))).size == (300, 200)        # never blown up
    clear = Image.open(io.BytesIO(pictures.prepare(make((200, 200), "PNG", "RGBA")))).size
    assert clear == (200, 200)
    noisy = io.BytesIO()
    Image.effect_noise((2048, 1200), 90).save(noisy, "PNG")
    assert len(pictures.prepare(noisy.getvalue(), 120_000)) < len(pictures.prepare(noisy.getvalue(), 10_000_000))
    for junk in (b"", b"nonsense", make((900, 600), "JPEG")[:300], make((8, 8), "PNG")):
        with pytest.raises(ValueError):
            pictures.prepare(junk)


def test_heic():
    pillow_heif = pytest.importorskip("pillow_heif")
    from PIL import Image
    from hapanel_mcp import pictures
    out = io.BytesIO()
    pillow_heif.from_pillow(Image.new("RGB", (1536, 900), "green")).save(out)
    assert Image.open(io.BytesIO(pictures.prepare(out.getvalue()))).size == (1024, 600)


def test_photo_names():
    from hapanel_mcp.pictures import name_for
    assert name_for("/x/été à la mer.HEIC") == "ete-a-la-mer.jpg" and name_for("../../..") == "photo.jpg" and name_for("日本.png") == "photo.jpg"
    assert name_for("a.png", ["A.jpg", "a-2.jpg"]) == "a-3.jpg" and len(name_for("x" * 90 + ".jpg")) == 32


def cli(tmp_path, *args, **env):
    return subprocess.run([sys.executable, "-m", "hapanel_mcp.cli", *map(str, args)], capture_output=True, text=True, timeout=60, env={**CLI_ENV, **env})


def settings_file(home, port):
    d = home / ".config" / "hapanel"
    d.mkdir(parents=True)
    (d / "key").write_text(KEY)
    (d / "esp32dash.env").write_text(f"# the display\nHAPANEL_HOST=127.0.0.1\nHAPANEL_PORT={port}\nHAPANEL_KEY_FILE=~/.config/hapanel/key\n")


def test_cli_photos(fake, tmp_path):
    from PIL import Image
    d = tmp_path / "pics" / "sub"
    d.mkdir(parents=True)
    for i in range(3):
        Image.new("RGB", (1024, 600), (i * 80, 0, 0)).save(d / f"p{i}.png")
    (d / "notes.txt").write_text("no")
    f = fake()
    settings_file(tmp_path, f.server_address[1])

    def go(*args):
        return cli(tmp_path, "photos", *args, HOME=str(tmp_path))
    r = go("add", tmp_path / "pics", "--start")
    assert r.returncode == 0 and len(f.photos) == 3 and "3 of 3 added" in r.stderr and f.photos_said[-1] == "START", r
    r = go("list")
    assert r.returncode == 0 and r.stdout.splitlines()[2].startswith("p2.jpg\tbuiltin"), r
    assert go("delete", "p1.jpg").returncode == 0 and [n for n, _ in f.photos] == ["p0.jpg", "p2.jpg"]
    r = go("delete", "p1.jpg")
    assert r.returncode == 1 and "no photo with that name" in r.stderr
    assert go("show", "p2.jpg").returncode == 0 and f.photos_said[-1] == "SHOW p2.jpg"
    assert go("next").returncode == 0 and f.photos_said[-1] == "NEXT"
    r = go("set", "clock=on", "saver=photos-clock")
    assert r.returncode == 0 and "SET clock on" in f.photos_said and "SET saver photos-clock" in f.photos_said and "interval=15" in r.stdout, r
    f.photos_room = 0
    r = go("add", d / "p0.png")
    assert r.returncode == 1 and "no room" in r.stderr and "0 of 1 added" in r.stderr, r
    assert go("add", tmp_path / "gone").returncode == 1
    for wrong in ((), ("add",), ("delete",), ("list", "x"), ("set", "clock"), ("set", "colour=red"), ("set", "clock=on\nSTOP")):
        assert go(*wrong).returncode == 2, wrong


def test_cli_which_display(fake, tmp_path):
    f = fake()
    settings_file(tmp_path, f.server_address[1])
    r = cli(tmp_path, "show", "Hello", "--name", "Me", "--expires", "9", HOME=str(tmp_path))
    assert r.returncode == 0 and f.calls[-1] == ("SHOW", {"from": "Me", "title": "", "text": "Hello", "sound": False, "expires": 9}), r
    n = len(f.calls)   # a display named in the environment is not mixed with the file's key
    r = cli(tmp_path, "show", "Hello", HOME=str(tmp_path), HAPANEL_HOST="127.0.0.1")
    assert r.returncode == 1 and "HAPANEL_KEY" in r.stderr and len(f.calls) == n
    r = cli(tmp_path, "status")
    assert r.returncode == 1 and "HAPANEL_HOST" in r.stderr and "Traceback" not in r.stderr
