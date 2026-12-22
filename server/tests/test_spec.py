"""The declaration, the firmware and this package agree. Invented values only."""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

from hapanel_ha import Spec, valid_name, valid_uri
from hapanel_ha.cli import main as cli

REPO = Path(__file__).resolve().parents[2]
ID = "a1b2c3d4e5f6"
VIEWS = ["Home", "Cameras", "Living room"]
SPEC = Spec()


def test_header_is_generated_from_the_spec():
    r = subprocess.run([sys.executable, str(REPO / "tools" / "gen_ha_mqtt.py"), "--check"], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr


def test_commands_match_the_firmware_rules():
    p = SPEC.parse_command
    assert p("brightness", "40").value == 40 and p("brightness", " 40.0 ").value == 40
    assert p("volume", "101") is None and p("volume", "-1") is None and p("volume", "loud") is None
    assert p("screen", "off").value == 0 and p("screen", "maybe") is None
    assert p("view", "Living room").text == "Living room" and p("view", "") is None and p("view", "a\nb") is None
    assert p("view", "x" * 41) is None
    assert p("say", "  Dinner is ready  ").text == "Dinner is ready"
    assert p("play", "https://example.com/a.wav") and p("play", "ftp://example.com/a.wav") is None
    assert p("play", "http://example.com/a b.wav") is None
    assert p("wake", "PRESS") and p("snapshot", None)
    assert p("stop", "PRESS")
    assert p("microphone", "ON") is None and p("listen", "ON") is None


def test_names_and_uris():
    assert valid_uri("mqtt://192.168.1.50:1883") and valid_uri("mqtts://broker.example.com:8883")
    assert not valid_uri("mqtt://user:secret@192.168.1.50") and not valid_uri("mqtt://192.168.1.50:0")
    assert valid_name("Kitchen panel") and not valid_name("") and not valid_name(" x") and not valid_name("x" * 41)
    with pytest.raises(ValueError):
        SPEC.topic("A1B2C3D4E5F6", "state")


def test_python_discovery_passes_its_own_check():
    for camera in (False, True):
        msg = SPEC.discovery(ID, "Kitchen panel", "0.6.0", VIEWS, camera)
        assert SPEC.check_discovery(msg, camera) == []
    off = SPEC.discovery(ID, "Kitchen panel", "0.6.0", VIEWS, False)
    assert off["cmps"]["camera"] == {"p": "camera"} and off["cmps"]["snapshot"] == {"p": "button"}


def test_check_catches_a_leaking_camera():
    on = SPEC.discovery(ID, "Kitchen panel", "0.6.0", VIEWS, True)
    assert any("camera" in p for p in SPEC.check_discovery(on, camera=False))


MESSAGES = os.environ.get("HAPANEL_MESSAGES")


@pytest.mark.skipif(not MESSAGES, reason="run through test/host/run_ha_mqtt.sh (needs the C messages)")
def test_firmware_messages_equal_the_python_ones():
    d = Path(MESSAGES)
    for camera, name in ((False, "discovery-camera-off.json"), (True, "discovery-camera-on.json")):
        fw = json.loads((d / name).read_text())
        assert SPEC.check_discovery(fw, camera) == []
        assert fw == SPEC.discovery(ID, "Kitchen panel", "0.6.0", VIEWS, camera)
    fw = json.loads((d / "discovery-via-ha.json").read_text())
    assert fw == SPEC.discovery(ID, "Kitchen panel", "0.6.0", VIEWS, True, availability=False)
    state = json.loads((d / "state.json").read_text())
    assert state == Spec.state("Cameras", True, 140, 45, False)


def test_cli_topics(capsys):
    assert cli(["topics", ID]) == 0
    out = capsys.readouterr().out
    assert f"homeassistant/device/hapanel/{ID}/config" in out and f"hapanel/{ID}/cmd/view" in out


def test_cli_send_refuses_a_bad_command_before_connecting(capsys):
    assert cli(["--broker", "mqtt://192.0.2.1:1883", "send", ID, "volume", "200"]) == 2
