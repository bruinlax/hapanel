"""hapanel-ha: talk to panels over MQTT, or stand in for one.

    hapanel-ha topics ID                         the topics of panel ID (no broker needed)
    hapanel-ha send ID COMMAND [PAYLOAD]         send one command, e.g.  send a1b2c3d4e5f6 view "Front door"
    hapanel-ha fake ID --name NAME [--view V]... a fake panel: announces itself and prints the commands it gets

The broker comes from --broker (mqtt://host:port or mqtts://...), the login from --user and the environment
variable named by --password-env (default HAPANEL_MQTT_PASSWORD): a password is never a command-line argument.
send and fake need the "mqtt" extra (paho-mqtt).
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from urllib.parse import urlparse

from .spec import Spec, valid_uri


def _client(args, will=None):
    try:
        import paho.mqtt.client as mqtt
    except ImportError:
        sys.exit("this needs paho-mqtt: install hapanel-ha[mqtt]")
    if not valid_uri(args.broker):
        sys.exit("--broker must look like mqtt://192.168.1.50:1883")
    u = urlparse(args.broker)
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    if args.user:
        c.username_pw_set(args.user, os.environ.get(args.password_env))
    if u.scheme == "mqtts":
        c.tls_set()
    if will:
        c.will_set(*will, qos=1, retain=True)
    c.connect(u.hostname, u.port or (8883 if u.scheme == "mqtts" else 1883), keepalive=60)
    return c


def cmd_topics(args, spec: Spec) -> int:
    print("discovery ", spec.discovery_topic(args.id))
    for leaf in ("status", "state", "camera"):
        print(f"{leaf:<10} {spec.topic(args.id, leaf)}")
    for name, c in spec.commands.items():
        print(f"command    {spec.command_topic(args.id, name):<40} {c['payload']:<7} {c.get('what', '')}")
    return 0


def cmd_send(args, spec: Spec) -> int:
    if spec.parse_command(args.command, args.payload) is None:
        print(f"refused: {args.command!r} with that payload is not a panel command (see `topics`)", file=sys.stderr)
        return 2
    c = _client(args)
    c.loop_start()
    info = c.publish(spec.command_topic(args.id, args.command), args.payload or "", qos=1)
    info.wait_for_publish(10)
    c.loop_stop()
    c.disconnect()
    print("sent" if info.is_published() else "not sent")
    return 0 if info.is_published() else 1


def cmd_fake(args, spec: Spec) -> int:
    status = spec.topic(args.id, "status")
    c = _client(args, will=(status, "offline"))
    state = Spec.state(view=(args.view or [""])[0])

    def announce():
        c.publish(spec.discovery_topic(args.id),
                  json.dumps(spec.discovery(args.id, args.name, "fake", args.view or [], camera=False)), qos=1, retain=True)
        c.publish(spec.topic(args.id, "state"), json.dumps(state), qos=1, retain=True)

    def on_connect(client, userdata, flags, reason, props=None):
        client.publish(status, "online", qos=1, retain=True)
        client.subscribe(spec.topic(args.id, "cmd/+"), qos=1)
        client.subscribe(f"{spec.prefix}/status", qos=1)
        announce()
        print(f"fake panel {args.id} ({args.name}) online", flush=True)

    def on_message(client, userdata, msg):
        if msg.topic == f"{spec.prefix}/status":
            if msg.payload == b"online":
                announce()
            return
        name = msg.topic.rsplit("/", 1)[-1]
        cmd = spec.parse_command(name, msg.payload)
        print(f"command {name}: {'ignored (bad payload)' if cmd is None else cmd}", flush=True)
        if cmd is None:
            return
        if cmd.kind == "view" and cmd.text in (args.view or []):
            state["view"] = cmd.text
        elif cmd.kind == "screen":
            state["screen"] = "ON" if cmd.value else "OFF"
        elif cmd.kind in ("brightness", "volume"):
            state[cmd.kind] = cmd.value
        client.publish(spec.topic(args.id, "state"), json.dumps(state), qos=1, retain=True)

    c.on_connect, c.on_message = on_connect, on_message
    try:
        c.loop_forever()
    except KeyboardInterrupt:
        c.publish(status, "offline", qos=1, retain=True)
        c.disconnect()
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(prog="hapanel-ha", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--broker", default="mqtt://localhost:1883")
    p.add_argument("--user")
    p.add_argument("--password-env", default="HAPANEL_MQTT_PASSWORD")
    sub = p.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("topics"); t.add_argument("id")
    s = sub.add_parser("send"); s.add_argument("id"); s.add_argument("command"); s.add_argument("payload", nargs="?")
    f = sub.add_parser("fake"); f.add_argument("id"); f.add_argument("--name", required=True)
    f.add_argument("--view", action="append")
    args = p.parse_args(argv)
    spec = Spec()
    try:
        return {"topics": cmd_topics, "send": cmd_send, "fake": cmd_fake}[args.cmd](args, spec)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
