#!/usr/bin/env python3
"""Talk to a hapanel display: read its status, update its firmware, or send it back to the previous firmware.

    tools/update.py status   --host 192.168.1.50 --key-file console.key
    tools/update.py update   dist/hapanel-v0.1.1-signed.bin --host 192.168.1.50 --key-file console.key
    tools/update.py goback   --host 192.168.1.50 --key-file console.key
    tools/update.py command  "SAY Hello there" --host ...
    tools/update.py status   --serial /dev/ttyACM0            (USB: no key needed)

The network console (TCP 3232) needs the display's console key (on USB: `KEY`). After the challenge every command
is signed with a session key and a counter (see main/console.c). Only the standard library is needed for the
network; --serial needs pyserial (uv run --with pyserial tools/update.py ...).

An update sends the app image in 1 KB chunks (several under way at once on the network), then the signature from the signed file's trailer; the display checks
the SHA-256, the signature and the image before it switches slots, then restarts. The new firmware stays only if it
starts properly (otherwise the display returns to the old one by itself within about three minutes).
"""
import argparse, hashlib, hmac, json, socket, sys, time
from pathlib import Path

WINDOW = 32
TRAILERS = (b"HAPSIG1", b"GSISIG1")   # same layout: DER signature padded to 72 bytes, its length, the magic


def split_signed(data: bytes):
    if len(data) < 80 or data[-7:] not in TRAILERS:
        raise SystemExit("not a signed image (no signature trailer): use the -signed.bin file")
    n = data[-8]
    der = data[-80:-8][:n]
    app = data[:-80]
    return app, der_to_raw(der)


def der_to_raw(der: bytes) -> bytes:
    # SEQUENCE { INTEGER r, INTEGER s } -> 32-byte r || 32-byte s
    if der[0] != 0x30:
        raise SystemExit("bad signature")
    i, out = 2, b""
    for _ in range(2):
        if der[i] != 0x02:
            raise SystemExit("bad signature")
        ln = der[i + 1]
        v = der[i + 2:i + 2 + ln].lstrip(b"\0")
        if len(v) > 32:
            raise SystemExit("bad signature")
        out += v.rjust(32, b"\0")
        i += 2 + ln
    return out


class Link:
    def __init__(self, args):
        self.buf = b""
        self.signed = False
        if args.serial:
            import serial  # pyserial
            self.ser = serial.Serial(args.serial, 115200, timeout=0.2)
            self.sock = None
            time.sleep(0.3)
            self.ser.reset_input_buffer()
        else:
            if not args.host:
                raise SystemExit("--host or --serial is needed")
            key = Path(args.key_file).read_text().strip() if args.key_file else None
            if not key:
                raise SystemExit("the network console needs --key-file")
            self.ser = None
            self.signed = False
            self.sock = socket.create_connection((args.host, args.port), timeout=20)
            hello = self.line(20).split()
            if len(hello) < 2 or hello[0] != "NONCE":
                raise SystemExit(f"unexpected greeting: {hello!r}")
            nonce = bytes.fromhex(hello[1])
            self.signed = len(hello) >= 3 and hello[2] == "2"   # firmware before 0.8.0 does not sign commands
            mac = hmac.new(key.encode(), nonce, hashlib.sha256).hexdigest()
            self.session_key = hmac.new(key.encode(), b"session" + nonce, hashlib.sha256).digest()
            self.counter = 0
            self.send(f"AUTH {mac}\n".encode())
            answer = self.line(20)
            if answer == "ERR busy":
                raise SystemExit("the panel is short of memory at the moment: try again")
            if answer != "AUTHENTICATED":
                raise SystemExit("authentication failed (wrong console key?)")

    def send(self, b: bytes):
        if self.sock:
            self.sock.sendall(b)
        else:
            self.ser.write(b)
            self.ser.flush()

    def _read(self):
        if self.sock:
            d = self.sock.recv(4096)
            if not d:
                raise EOFError
            return d
        return self.ser.read(4096)

    def line(self, timeout=20.0) -> str:
        end = time.time() + timeout
        while b"\n" not in self.buf:
            if time.time() > end:
                raise TimeoutError("no reply")
            if self.sock:
                self.sock.settimeout(max(0.1, end - time.time()))
            self.buf += self._read()
        ln, self.buf = self.buf.split(b"\n", 1)
        return ln.decode(errors="replace").strip()

    def reply(self, prefixes, timeout=20.0) -> str:
        """The next line starting with one of prefixes (USB interleaves log lines with replies)."""
        end = time.time() + timeout
        while True:
            ln = self.line(max(0.1, end - time.time()))
            if ln.startswith(prefixes) or ln.startswith("ERR"):
                return ln

    def send_command(self, text: str, extra: bytes = b""):
        """One command line (signed on the network console), then any raw bytes that follow it (DATA)."""
        if self.sock and self.signed:
            self.counter += 1
            mac = hmac.new(self.session_key, f"{self.counter} {text}".encode(), hashlib.sha256).hexdigest()
            text = f"{self.counter} {mac} {text}"
        self.send(text.encode() + b"\n" + extra)

    def command(self, text: str, prefixes=("OK", "{", "KEY")) -> str:
        self.send_command(text)
        return self.reply(prefixes)


def status(link):
    return json.loads(link.command("STATUS", ("{",)))


class Short(Exception):
    """The panel refused a correctly signed command: before 0.14.11 that is what it says when it is short of memory."""


def update(link, path: Path, expect_mac=None, wrong_sha=False, window=WINDOW):
    app, sig = split_signed(path.read_bytes())
    before = status(link)
    print(f"device {before['mac']} running {before['version']} from {before['partition']} ({before['ota_state']})")
    if expect_mac and before["mac"].lower() != expect_mac.lower():
        raise SystemExit(f"wrong device: {before['mac']}")
    sha = hashlib.sha256(app).hexdigest()
    if wrong_sha:   # tests: announce a different SHA-256; the display must refuse at COMMIT
        sha = hashlib.sha256(app + b"x").hexdigest()
    r = link.command(f"BEGIN {len(app)} {sha}", ("READY",))
    if not r.startswith("READY"):
        raise SystemExit(r)
    print(f"sending {len(app)} bytes to {r.split()[1]}")
    # On the network, WINDOW chunks go ahead of their answers: far away, waiting for each one takes most of the time.
    # They wait in the connection (TCP slows the sender down), so firmware that knows nothing of this works as well.
    sent, ahead, t0 = 0, 0, time.time()
    while sent < len(app):
        while ahead < len(app) and ahead - sent < (window if link.sock else 1) * 1024:
            chunk = app[ahead:ahead + 1024]
            link.send_command(f"DATA {len(chunk)}", chunk)
            ahead += len(chunk)
        want = min(sent + 1024, len(app))
        r = link.reply(("ACK",), 30)
        if r in ("ERR unsigned-command", "ERR busy") and window > 1:
            raise Short(f"at {sent}: {r}")
        if r != f"ACK {want}":
            raise SystemExit(f"at {sent}: {r}")
        sent = want
        if sent % (256 * 1024) < 1024 or sent == len(app):
            print(f"  {sent * 100 // len(app)}%  ({time.time() - t0:.0f} s)", flush=True)
    r = link.command(f"SIGN {sig.hex()}", ("SIGNED",))
    if r != "SIGNED":
        raise SystemExit(r)
    r = link.command("COMMIT", ("COMMITTED",))
    print(r)
    if not r.startswith("COMMITTED"):
        raise SystemExit(1)
    print("the display is restarting into the new firmware")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("action", choices=["status", "update", "goback", "command"])
    a.add_argument("arg", nargs="?")
    a.add_argument("--host")
    a.add_argument("--port", type=int, default=3232)
    a.add_argument("--key-file")
    a.add_argument("--serial")
    a.add_argument("--expect-mac")
    a.add_argument("--wrong-sha", action="store_true", help=argparse.SUPPRESS)
    args = a.parse_args()
    link = Link(args)
    if args.action == "status":
        print(json.dumps(status(link), indent=2))
    elif args.action == "update":
        if not args.arg:
            raise SystemExit("update needs the signed image")
        try:
            update(link, Path(args.arg), args.expect_mac, args.wrong_sha)
        except Short as e:
            print(f"{e}: the display is short of memory. Starting again, one piece at a time (slower)", flush=True)
            link.sock.close()
            for left in range(5, -1, -1):
                time.sleep(3)
                try:
                    link = Link(args)   # the key was right a moment ago: a refusal now is the memory again
                    break
                except (SystemExit, OSError, EOFError):
                    if not left:
                        raise
            update(link, Path(args.arg), args.expect_mac, args.wrong_sha, window=1)
    elif args.action == "goback":
        print(link.command("GOBACK"))
    else:
        print(link.command(args.arg or "HELP"))


if __name__ == "__main__":
    main()
