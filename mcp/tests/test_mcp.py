"""The MCP server, through a real MCP client over stdio, against a fake panel that speaks the console protocol. The
real firmware is checked with the same client code by test/emulator (scenario agent)."""
import asyncio, base64, hashlib, hmac, io, json, os, socketserver, struct, sys, threading, wave

import pytest
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

from hapanel_mcp import speech, text

KEY = "0123456789abcdef0123456789abcdef"
PCM = struct.pack("<20000h", *[(i * 37) % 2000 - 1000 for i in range(20000)])


class Fake(socketserver.ThreadingTCPServer):
    allow_reuse_address = daemon_threads = True

    def __init__(self, outcome="ready"):
        super().__init__(("127.0.0.1", 0), Handler)
        self.outcome, self.calls, self.polls, self.id, self.wire = outcome, [], 0, 0, b""
        self.say_error = ""
        self.presence = []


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
            elif cmd in ("AGENT SHOW", "AGENT SAY", "AGENT LISTEN", "AGENT PLAY"):
                srv.calls.append((w[1], up if w[1] == "PLAY" else json.loads(up)))
                if w[1] == "LISTEN" and srv.outcome in ("denied-recently", "muted"):
                    self.out(f"ERR {srv.outcome}"); continue
                srv.id += 1; srv.polls = 0
                self.out(f"OK {srv.id}")
            elif cmd == "AGENT FOCUS":
                srv.presence.append(cmd); self.out("OK")
            elif w[:2] in (["AGENT", "HERE"], ["AGENT", "BYE"]):
                srv.presence.append(cmd); self.out("OK")
            elif cmd == "AGENT STATE":
                srv.polls += 1
                last = srv.calls[-1][0] if srv.calls else ""
                state = "asking" if srv.polls < 2 else srv.outcome
                bad = last == "SAY" and srv.say_error
                self.out(json.dumps({"listen": {"id": srv.id, "state": state, "bytes": len(PCM)}, "message": {"id": 1, "state": "showing"},
                                     "speaker": {"id": srv.id, "state": "failed" if bad else "done", "error": srv.say_error}, "camera": False}))
            elif w[:2] == ["AGENT", "GET"]:
                part = PCM[int(w[3]):int(w[3]) + 4096]
                nn = os.urandom(12)
                self.out(f"BLOB {len(part)}")
                self.out(nn + box.encrypt(nn, part, f"get {w[2]} {w[3]} {len(part)}".encode()))
            elif w[:2] in (["AGENT", "DROP"], ["AGENT", "CANCEL"]):
                srv.calls.append((w[1], w[2])); self.out("OK")
            else:
                self.out("ERR unknown-command")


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
            assert {t.name for t in (await s.list_tools()).tools} == {"notify", "speak", "listen", "play_wav", "panel_status", "show_dashboard"}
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
