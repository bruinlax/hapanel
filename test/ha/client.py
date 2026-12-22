"""Host-side client for the Home Assistant protocol hapanel speaks, to prove the loop without the device.

    uv run --isolated --with websockets python test/ha/client.py --state STATE speak "Jarvis. What time is it?" out.wav
    uv run --isolated --with websockets python test/ha/client.py --state STATE turn in.wav [--skip-wake SECONDS]

speak: TTS as 16 kHz mono 16-bit WAV through POST /api/tts_get_url, as the firmware fetches answers.
turn:  one voice turn as the firmware runs it: assist_pipeline/run stt -> intent at 16 kHz, audio as binary frames
       prefixed with the handler id, an empty frame to finish; then the answer through tts_get_url (WAV) and
       /api/tts_proxy. Prints the events, the transcript, the answer and timings.
"""
import argparse, asyncio, json, sys, time, urllib.request, wave
import websockets


def http(state, path, body=None, auth=True):
    headers = {"Content-Type": "application/json"}
    if auth:
        headers["Authorization"] = f"Bearer {state['token']}"
    req = urllib.request.Request(state["ha"] + path, data=json.dumps(body).encode() if body is not None else None,
                                 headers=headers)
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read(), r.headers.get("Content-Type")


def tts_wav(state, text, engine, language, voice):
    body = {"engine_id": engine, "message": text, "language": language,
            "options": {"preferred_format": "wav", "preferred_sample_rate": 16000, "preferred_sample_channels": 1,
                        "preferred_sample_bytes": 2}}
    if voice:
        body["options"]["voice"] = voice
    r, _ = http(state, "/api/tts_get_url", body)
    path = json.loads(r)["path"]
    data, ctype = http(state, path, auth=False)
    return data, ctype


async def pipeline(s, n):
    await s.send(json.dumps({"id": n, "type": "assist_pipeline/pipeline/get"}))
    while True:
        r = json.loads(await s.recv())
        if r.get("id") == n:
            return r["result"]


async def connect(state):
    s = await websockets.connect(state["ha"].replace("http", "ws", 1) + "/api/websocket", max_size=None)
    await s.recv()
    await s.send(json.dumps({"type": "auth", "access_token": state["token"]}))
    assert json.loads(await s.recv())["type"] == "auth_ok"
    return s


async def speak(state, text, out):
    s = await connect(state)
    p = await pipeline(s, 1)
    await s.close()
    data, ctype = tts_wav(state, text, p["tts_engine"], p["tts_language"], p["tts_voice"])
    open(out, "wb").write(data)
    with wave.open(out) as w:
        print(f"{out}: {ctype}, {w.getframerate()} Hz, {w.getnchannels()} ch, {w.getnframes() / w.getframerate():.2f} s")


async def turn(state, wav_path, skip):
    with wave.open(wav_path) as w:
        assert w.getframerate() == 16000 and w.getnchannels() == 1 and w.getsampwidth() == 2, "need 16 kHz mono 16-bit"
        pcm = w.readframes(w.getnframes())
    pcm = pcm[int(skip * 16000) * 2:]
    s = await connect(state)
    t0 = time.time()
    await s.send(json.dumps({"id": 2, "type": "assist_pipeline/run", "start_stage": "stt", "end_stage": "intent",
                             "input": {"sample_rate": 16000}}))
    handler, heard, answer = None, "", ""
    ms = lambda: int((time.time() - t0) * 1000)
    while handler is None:
        r = json.loads(await s.recv())
        if r.get("type") == "event" and r["event"]["type"] == "run-start":
            handler = r["event"]["data"]["runner_data"]["stt_binary_handler_id"]
        elif r.get("type") == "result" and not r["success"]:
            raise SystemExit(r["error"])
    print(f"{ms():6d} ms run-start (handler {handler})")
    frame = 1024
    for off in range(0, len(pcm), frame):   # real-time pace, as from a microphone
        await s.send(bytes([handler]) + pcm[off:off + frame])
        await asyncio.sleep(frame / 2 / 16000)
    await s.send(bytes([handler]))
    while True:
        r = json.loads(await s.recv())
        if r.get("type") != "event":
            continue
        e = r["event"]
        print(f"{ms():6d} ms {e['type']}")
        if e["type"] == "stt-end":
            heard = e["data"]["stt_output"]["text"]
        elif e["type"] == "intent-end":
            answer = e["data"]["intent_output"]["response"]["speech"]["plain"]["speech"]
        elif e["type"] == "error":
            raise SystemExit(f"error {e['data']}")
        elif e["type"] == "run-end":
            break
    p = await pipeline(s, 3)
    await s.close()
    data, ctype = tts_wav(state, answer, p["tts_engine"], p["tts_language"], p["tts_voice"])
    print(f"{ms():6d} ms answer audio {len(data)} bytes {ctype}")
    print(json.dumps({"heard": heard, "answer": answer}))


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--state", required=True)
    sub = a.add_subparsers(dest="cmd", required=True)
    sp = sub.add_parser("speak"); sp.add_argument("text"); sp.add_argument("out")
    tp = sub.add_parser("turn"); tp.add_argument("wav"); tp.add_argument("--skip-wake", type=float, default=0.0)
    args = a.parse_args()
    state = json.load(open(args.state))
    if args.cmd == "speak":
        asyncio.run(speak(state, args.text, args.out))
    else:
        asyncio.run(turn(state, args.wav, args.skip_wake))


if __name__ == "__main__":
    main()
