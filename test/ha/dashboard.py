"""Give the throwaway test Home Assistant a dashboard to draw: Home Assistant's own demo entities (lights, switches,
covers, sensors, a camera with still pictures, thermostats, weather), one helper, test/fixtures/dashboard.json as the
default dashboard and test/fixtures/dashboard-extras.json as a second one (/panel-extras).

    uv run --isolated --with websockets python test/ha/dashboard.py --state STATE.json

Only for the test instance from test/ha/start.sh (it edits that container's configuration.yaml and restarts it).
Every name in the fixture is invented or comes from Home Assistant's demo integration.
"""
import argparse, asyncio, json, pathlib, subprocess, time, urllib.request
import websockets

FIXTURE = pathlib.Path(__file__).resolve().parents[1] / "fixtures" / "dashboard.json"
EXTRAS = FIXTURE.with_name("dashboard-extras.json")


async def ws(base, token, messages, allow_fail=()):
    out = []
    async with websockets.connect(base.replace("http", "ws", 1) + "/api/websocket", max_size=None) as s:
        await s.recv()
        await s.send(json.dumps({"type": "auth", "access_token": token}))
        assert json.loads(await s.recv())["type"] == "auth_ok"
        for i, m in enumerate(messages, 1):
            await s.send(json.dumps(dict(m, id=i)))
            while True:
                r = json.loads(await s.recv())
                if r.get("id") == i and r["type"] == "result":
                    break
            if not r["success"] and m["type"] not in allow_fail:
                raise SystemExit(f"{m['type']}: {r['error']}")
            out.append(r.get("result"))
    return out


def states(base, token):
    req = urllib.request.Request(base + "/api/states", headers={"Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return {s["entity_id"] for s in json.loads(r.read())}


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--state", required=True)
    a.add_argument("--container", default="hapanel-ha")
    args = a.parse_args()
    st = json.load(open(args.state))
    base, token = st["ha"].rstrip("/"), st["token"]
    if "light.bed_light" not in states(base, token):
        conf = subprocess.run(["docker", "exec", args.container, "cat", "/config/configuration.yaml"],
                              check=True, capture_output=True, text=True).stdout
        if "\ndemo:" not in "\n" + conf:
            subprocess.run(["docker", "exec", args.container, "sh", "-c", "printf '\\ndemo:\\n' >> /config/configuration.yaml"],
                           check=True)
        try:   # Home Assistant may close the connection before it answers
            asyncio.run(ws(base, token, [{"type": "call_service", "domain": "homeassistant", "service": "restart"}],
                           allow_fail=("call_service",)))
        except websockets.exceptions.ConnectionClosed:
            pass
        for _ in range(120):
            time.sleep(2)
            try:
                if "light.bed_light" in states(base, token):
                    break
            except Exception:
                pass
        else:
            raise SystemExit("the demo entities did not appear")
    config = json.loads(FIXTURE.read_text())
    msgs = []
    if "input_boolean.guest_mode" not in states(base, token):
        msgs.append({"type": "input_boolean/create", "name": "Guest mode"})
    msgs.append({"type": "lovelace/config/save", "config": config})
    boards = asyncio.run(ws(base, token, [{"type": "lovelace/dashboards/list"}]))[0]
    if not any(b["url_path"] == "panel-extras" for b in boards):
        msgs.append({"type": "lovelace/dashboards/create", "url_path": "panel-extras", "title": "Extras",
                     "mode": "storage", "show_in_sidebar": True, "require_admin": False})
    msgs.append({"type": "lovelace/config/save", "url_path": "panel-extras", "config": json.loads(EXTRAS.read_text())})
    asyncio.run(ws(base, token, msgs))
    print("demo entities and the fixture dashboard are in place")


if __name__ == "__main__":
    main()
