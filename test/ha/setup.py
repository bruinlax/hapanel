"""Set up a throwaway Home Assistant for testing hapanel: onboard it, add Wyoming Whisper (speech to text) and Piper
(text to speech), and make an Assist pipeline with them the preferred one.

    uv run --isolated --with websockets python test/ha/setup.py --ha http://127.0.0.1:18123 --state /tmp/ha-state.json

Only for a test instance started by test/ha/start.sh: it creates the owner account. The generated password and an
access token go to --state (keep it out of the repository).
"""
import argparse, asyncio, json, secrets, sys, time, urllib.parse, urllib.request
import websockets

CLIENT = "http://hapanel-test.invalid/"


def call(base, path, body=None, token=None, form=False, method=None):
    data, headers = None, {}
    if body is not None:
        if form:
            data = urllib.parse.urlencode(body).encode()
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        else:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(base + path, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=60) as r:
        raw = r.read()
        return json.loads(raw) if raw else None


async def ws(base, token, messages):
    out = []
    async with websockets.connect(base.replace("http", "ws", 1) + "/api/websocket", max_size=None) as s:
        await s.recv()
        await s.send(json.dumps({"type": "auth", "access_token": token}))
        assert json.loads(await s.recv())["type"] == "auth_ok"
        for i, m in enumerate(messages, 1):
            m = dict(m, id=i)
            await s.send(json.dumps(m))
            while True:
                r = json.loads(await s.recv())
                if r.get("id") == i and r["type"] == "result":
                    break
            if not r["success"]:
                raise SystemExit(f"{m['type']}: {r['error']}")
            out.append(r["result"])
    return out


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--ha", default="http://127.0.0.1:18123")
    a.add_argument("--state", required=True)
    a.add_argument("--whisper", default="hapanel-whisper:10300")
    a.add_argument("--piper", default="hapanel-piper:10200")
    args = a.parse_args()
    base = args.ha.rstrip("/")
    for _ in range(60):
        try:
            steps = call(base, "/api/onboarding")
            break
        except Exception:
            time.sleep(2)
    else:
        raise SystemExit("Home Assistant did not answer")
    if any(s["step"] == "user" and s["done"] for s in steps):
        raise SystemExit("already onboarded: start a fresh test instance")
    password = secrets.token_urlsafe(18)
    code = call(base, "/api/onboarding/users", {"client_id": CLIENT, "name": "Test", "username": "test",
                                                "password": password, "language": "en"})["auth_code"]
    tok = call(base, "/auth/token", {"grant_type": "authorization_code", "code": code, "client_id": CLIENT}, form=True)
    token = tok["access_token"]
    call(base, "/api/onboarding/core_config", {}, token)
    call(base, "/api/onboarding/analytics", {}, token)
    call(base, "/api/onboarding/integration", {"client_id": CLIENT, "redirect_uri": CLIENT + "cb"}, token)
    for hostport in (args.whisper, args.piper):
        host, port = hostport.rsplit(":", 1)
        flow = call(base, "/api/config/config_entries/flow", {"handler": "wyoming", "show_advanced_options": False}, token)
        r = call(base, f"/api/config/config_entries/flow/{flow['flow_id']}", {"host": host, "port": int(port)}, token)
        if r.get("type") != "create_entry":
            raise SystemExit(f"wyoming {hostport}: {r}")
    # Entity ids of the new STT and TTS engines.
    for _ in range(30):
        states = call(base, "/api/states", token=token)
        # Onboarding also adds Google Translate TTS (an internet service): use only the local Wyoming engines.
        stt = [s["entity_id"] for s in states if s["entity_id"].startswith("stt.") and "whisper" in s["entity_id"]]
        tts = [s["entity_id"] for s in states if s["entity_id"].startswith("tts.") and "piper" in s["entity_id"]]
        if stt and tts:
            break
        time.sleep(1)
    else:
        raise SystemExit("no STT/TTS entities appeared")
    long_lived, pipe = asyncio.run(ws(base, token, [
        {"type": "auth/long_lived_access_token", "client_name": "hapanel test", "lifespan": 2},
        {"type": "assist_pipeline/pipeline/create", "name": "Test", "language": "en",
         "conversation_engine": "conversation.home_assistant", "conversation_language": "en",
         "stt_engine": stt[0], "stt_language": "en", "tts_engine": tts[0], "tts_language": "en_US",
         "tts_voice": "en_US-lessac-medium", "wake_word_entity": None, "wake_word_id": None},
    ]))
    asyncio.run(ws(base, long_lived, [{"type": "assist_pipeline/pipeline/set_preferred", "pipeline_id": pipe["id"]}]))
    with open(args.state, "w") as f:
        json.dump({"ha": base, "username": "test", "password": password, "token": long_lived,
                   "pipeline": pipe["id"], "stt": stt[0], "tts": tts[0]}, f)
    print(f"onboarded; stt={stt[0]} tts={tts[0]} pipeline={pipe['id']}")


if __name__ == "__main__":
    main()
