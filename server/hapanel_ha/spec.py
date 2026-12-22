"""The panel's Home Assistant MQTT surface, from the one declaration (spec/ha-mqtt.json).

Builds the same topics and messages as the firmware (main/ha_mqtt.c) and checks commands the same way, so a server,
an automation tool or a test can talk to a panel, or stand in for one, without the hardware.
"""
from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass
from importlib import resources
from pathlib import Path

_ID = re.compile(r"^[0-9a-f]{12}$")
_URI = re.compile(r"^mqtts?://[A-Za-z0-9.-]{1,253}(:(\d{1,5}))?$")


def _spec_text() -> str:
    packaged = resources.files("hapanel_ha").joinpath("ha-mqtt.json")
    if packaged.is_file():
        return packaged.read_text()
    return (Path(__file__).resolve().parents[2] / "spec" / "ha-mqtt.json").read_text()   # a source checkout


@dataclass(frozen=True)
class Command:
    kind: str
    value: int = 0
    text: str = ""


class Spec:
    def __init__(self, data: dict | None = None):
        self.data = data if data is not None else json.loads(_spec_text())
        self.root = self.data["topic_root"]
        self.prefix = self.data["discovery_prefix"]
        self.commands = {c["name"]: c for c in self.data["commands"]}
        self.entities = list(self.data["entities"])

    # ------------------------------------------------------------ topics
    def topic(self, panel_id: str, leaf: str) -> str:
        _check_id(panel_id)
        return f"{self.root}/{panel_id}/{leaf}"

    def command_topic(self, panel_id: str, name: str) -> str:
        if name not in self.commands:
            raise ValueError(f"unknown command {name!r}")
        return self.topic(panel_id, f"cmd/{name}")

    def discovery_topic(self, panel_id: str) -> str:
        _check_id(panel_id)
        return f"{self.prefix}/device/{self.root}/{panel_id}/config"

    # ------------------------------------------------------------ commands (same rules as panel_cmd_parse)
    def parse_command(self, name: str, payload: str | bytes | None) -> Command | None:
        spec = self.commands.get(name)
        if spec is None:
            return None
        if isinstance(payload, bytes):
            try:
                payload = payload.decode()
            except UnicodeDecodeError:
                return None
        payload = payload or ""
        kind = spec["payload"]
        if kind == "none":
            return Command(name)
        if kind == "on_off":
            if payload.upper() in ("ON", "OFF"):
                return Command(name, 1 if payload.upper() == "ON" else 0)
            return None
        if kind == "int":
            try:
                v = float(payload.strip())
            except ValueError:
                return None
            if not math.isfinite(v) or abs(v) > 1e6:
                return None
            n = int(v - 0.5) if v < 0 else int(v + 0.5)
            return Command(name, n) if spec.get("min", 0) <= n <= spec.get("max", 0) else None
        text = payload.strip()
        limit = min(spec.get("max") or 300, 300)
        if not text or len(text.encode()) > limit or any(ord(c) < 0x20 or ord(c) == 0x7F for c in text):
            return None
        if kind == "url":
            if not (re.match(r"^https?://.", text)) or " " in text:
                return None
        return Command(name, 0, text)

    # ------------------------------------------------------------ messages (same as ha_mqtt_discovery / ha_mqtt_state)
    def discovery(self, panel_id: str, name: str, sw_version: str | None, views: list[str], camera: bool,
                  availability: bool = True) -> dict:
        _check_id(panel_id)
        if not valid_name(name):
            raise ValueError("a panel name is 1 to 40 printable characters")
        dev = {"ids": [f"{self.root}_{panel_id}"], "name": name, "mf": "hapanel", "mdl": "hapanel"}
        origin = {"name": "hapanel"}
        if sw_version:
            dev["sw"] = sw_version
            origin["sw"] = sw_version
        views = [v for v in views if v]
        cmps = {}
        for e in self.entities:
            c = {"p": e["platform"]}
            removed = (e.get("only_with_camera") and not camera) or (e.get("options") == "views" and not views)
            if not removed:
                light = e["platform"] == "light"
                c.update({"name": e["name"], "uniq_id": f"{self.root}_{panel_id}_{e['key']}"})
                if e.get("icon"):
                    c["ic"] = e["icon"]
                if e.get("command"):
                    c["cmd_t"] = self.topic(panel_id, f"cmd/{e['command']}")
                if e.get("state_field"):
                    c["stat_t"] = self.topic(panel_id, "state")
                    c["stat_val_tpl" if light else "val_tpl"] = "{{ value_json.%s }}" % e["state_field"]
                if light:
                    c["pl_on"], c["pl_off"] = "ON", "OFF"
                if e.get("brightness_command"):
                    c["bri_cmd_t"] = self.topic(panel_id, f"cmd/{e['brightness_command']}")
                    c["bri_stat_t"] = self.topic(panel_id, "state")
                    c["bri_val_tpl"] = "{{ value_json.%s }}" % e["brightness_field"]
                    c["bri_scl"] = 100
                if "min" in e and "max" in e:
                    c.update({"min": e["min"], "max": e["max"], "mode": "slider"})
                if e.get("unit"):
                    c["unit_of_meas"] = e["unit"]
                if e["platform"] == "button":
                    c["pl_prs"] = "PRESS"
                if e.get("image"):
                    c["t"] = self.topic(panel_id, e["image"])
                if e.get("options") == "views":
                    c["options"] = list(views)
            cmps[e["key"]] = c
        msg = {"dev": dev, "o": origin}
        if availability:
            msg["avty_t"] = self.topic(panel_id, "status")
        msg["cmps"] = cmps
        return msg

    @staticmethod
    def state(view: str = "", screen_on: bool = True, brightness: int = 100, volume: int = 50,
              camera_live: bool = False) -> dict:
        clamp = lambda v: max(0, min(100, int(v)))   # noqa: E731
        return {"view": view or "", "screen": "ON" if screen_on else "OFF", "brightness": clamp(brightness),
                "volume": clamp(volume), "camera": "ON" if camera_live else "OFF"}

    # ------------------------------------------------------------ checks
    def check_discovery(self, msg: dict, camera: bool) -> list[str]:
        """Problems with a discovery message a panel sent (empty list = fine)."""
        problems = []
        cmps = msg.get("cmps") or {}
        keys = {e["key"] for e in self.entities}
        if set(cmps) != keys:
            problems.append(f"components {sorted(cmps)} != declared {sorted(keys)}")
        ident = (msg.get("dev") or {}).get("ids") or [""]
        panel_id = ident[0].removeprefix(f"{self.root}_")
        if not _ID.match(panel_id):
            problems.append(f"device id {ident[0]!r} is not {self.root}_<12 hex digits>")
            return problems
        for e in self.entities:
            c = cmps.get(e["key"]) or {}
            if c.get("p") != e["platform"]:
                problems.append(f"{e['key']}: platform {c.get('p')!r} != {e['platform']!r}")
            hidden = e.get("only_with_camera") and not camera
            if hidden and set(c) != {"p"}:
                problems.append(f"{e['key']}: announced while the camera is not allowed")
            if not hidden and e.get("command") and len(c) > 1 and c.get("cmd_t") != self.topic(panel_id, f"cmd/{e['command']}"):
                problems.append(f"{e['key']}: command topic {c.get('cmd_t')!r}")
        text = json.dumps(msg).lower()
        for word in ("microphone", "mic_", "listen", "audio_in"):
            if word in text:
                problems.append(f"mentions {word!r}: the microphone is never exposed")
        return problems


def valid_name(name: str) -> bool:
    return bool(name) and len(name.encode()) <= 40 and not name[0].isspace() and \
        not any(ord(c) < 0x20 or ord(c) == 0x7F for c in name)


def valid_uri(uri: str) -> bool:
    m = _URI.match(uri or "")
    return bool(m) and (m.group(2) is None or 1 <= int(m.group(2)) <= 65535)


def _check_id(panel_id: str) -> None:
    if not _ID.match(panel_id or ""):
        raise ValueError(f"a panel id is 12 lower-case hex digits (its MAC address), not {panel_id!r}")
