"""Set up the throwaway Home Assistant of test/ha/camera.sh: onboard it, add the moving camera twice (camera.yard, an
ordinary H.264 stream camera, and camera.yard_panel, the same as MJPEG for the panel) and a dashboard with a camera card.
The generated password and a token go to --state (keep it out of the repository)."""
import argparse, asyncio, json, secrets, time
from dashboard import states, ws
from setup import CLIENT, call

def main():
    a = argparse.ArgumentParser()
    a.add_argument("--ha", required=True)
    a.add_argument("--state", required=True)
    args = a.parse_args()
    base = args.ha
    for _ in range(90):
        try:
            call(base, "/api/onboarding")
            break
        except Exception:
            time.sleep(2)
    password = secrets.token_urlsafe(18)
    code = call(base, "/api/onboarding/users", {"client_id": CLIENT, "name": "Test", "username": "test",
                                                "password": password, "language": "en"})["auth_code"]
    token = call(base, "/auth/token", {"grant_type": "authorization_code", "code": code, "client_id": CLIENT}, form=True)["access_token"]
    call(base, "/api/onboarding/core_config", {}, token)
    call(base, "/api/onboarding/analytics", {}, token)
    call(base, "/api/onboarding/integration", {"client_id": CLIENT, "redirect_uri": CLIENT + "cb"}, token)
    token = asyncio.run(ws(base, token, [{"type": "auth/long_lived_access_token", "client_name": "camera test", "lifespan": 2}]))[0]
    for _ in range(120):
        time.sleep(2)
        try:
            if "camera.yard_panel" in states(base, token):
                break
        except Exception:
            pass
    else:
        raise SystemExit("camera.yard_panel did not appear")
    # The ordinary camera: Home Assistant's "generic" integration, added as in its user interface.
    flow = call(base, "/api/config/config_entries/flow", {"handler": "generic", "show_advanced_options": False}, token)
    r = call(base, f"/api/config/config_entries/flow/{flow['flow_id']}", FORM, token)
    if r.get("type") == "form" and r.get("step_id") == "user_confirm":
        r = call(base, f"/api/config/config_entries/flow/{flow['flow_id']}", {"confirmed_ok": True}, token)
    if r.get("type") != "create_entry":
        raise SystemExit(f"generic: {r}")
    for _ in range(30):
        cams = sorted(s for s in states(base, token) if s.startswith("camera."))
        if len(cams) >= 3:
            break
        time.sleep(1)
    other = next(c for c in cams if "yard" not in c and "demo" not in c)
    asyncio.run(ws(base, token, [
        {"type": "config/entity_registry/update", "entity_id": other, "new_entity_id": "camera.yard", "name": "Yard"},
        {"type": "lovelace/config/save", "config": {"views": [{"title": "Cameras", "cards": [
            {"type": "picture-entity", "entity": "camera.yard"},
            {"type": "picture-entity", "entity": "camera.demo_camera"},
            {"type": "entities", "entities": ["light.bed_light", "light.ceiling_lights"]}]}]}}]))
    json.dump({"ha": base, "username": "test", "password": password, "token": token}, open(args.state, "w"))
    print("cameras:", cams)


FORM = {"stream_source": "rtsp://hapanel-cam-go2rtc:8554/yard", "advanced": {"framerate": 2, "verify_ssl": False, "rtsp_transport": "tcp"}}

if __name__ == "__main__":
    main()
