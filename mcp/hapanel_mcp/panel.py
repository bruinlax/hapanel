"""The panel's agent commands over its signed network console, or over USB (main/console.c, main/agent.c, docs/AGENT.md).

Each operation opens its own short connection: the console serves one client at a time.
"""
import base64, hashlib, hmac, json, os, socket, time

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

CHUNK = 4096
USB_CHUNK = 600   # bytes in one AGENT PUT64 line (the USB console reads lines of up to 1100 characters)
UPLOAD_MAX = 2 * 1024 * 1024
HERE_S = 45   # the panel drops a program it has not heard from for 120 s


class PanelError(Exception):
    """The panel refused, or could not be reached. `code` is its ERR word, when it gave one."""
    def __init__(self, message, code=""):
        super().__init__(message)
        self.code = code


class Session:
    def __init__(self, host, port, key, timeout=20.0):
        self.sock = None
        try:
            self.sock = socket.create_connection((host, port), timeout=timeout)
            self.f = self.sock.makefile("rb")
            hello = self._line().split()
            if len(hello) != 3 or hello[0] != "NONCE" or hello[2] != "2":
                raise PanelError("that address does not answer like a hapanel console")
            nonce = bytes.fromhex(hello[1])
            self._send(f"AUTH {hmac.new(key.encode(), nonce, hashlib.sha256).hexdigest()}\n".encode())
            if self._line() != "AUTHENTICATED":
                raise PanelError("the panel refused the key (a new one may have been made: Connect Claude on the panel)", "authentication")
            self.key = hmac.new(key.encode(), b"session" + nonce, hashlib.sha256).digest()
            self.seal = AESGCM(hmac.new(self.key, b"agent-seal", hashlib.sha256).digest())
            self.counter = 0
        except (OSError, ValueError) as e:
            self.close()
            raise PanelError(f"cannot reach the panel at {host}:{port} ({e})") from e
        except PanelError:
            self.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def close(self):
        if self.sock:
            self.sock.close()

    def _send(self, data):
        self.sock.sendall(data)

    def _line(self):
        raw = self.f.readline(8192)
        if not raw.endswith(b"\n"):
            raise PanelError("the panel closed the connection")
        return raw.decode(errors="replace").strip()

    def command(self, text, extra=b""):
        try:
            self.counter += 1
            mac = hmac.new(self.key, f"{self.counter} {text}".encode(), hashlib.sha256).hexdigest()
            self._send(f"{self.counter} {mac} {text}\n".encode() + extra)
            reply = self._line()
        except OSError as e:
            raise PanelError(f"lost the panel ({e})") from e
        if reply.startswith("ERR "):
            code = reply[4:]
            if code == "unknown-command" and text.startswith("AGENT "):
                raise PanelError("this panel's firmware has no agent commands (it needs 0.11.0 or later)", code)
            raise PanelError(f"the panel refused: {code}", code)
        return reply

    def upload(self, data):
        if not 0 < len(data) <= UPLOAD_MAX:
            raise PanelError(f"too large for the panel: {len(data)} bytes, at most {UPLOAD_MAX}")
        self.command(f"AGENT BEGIN {len(data)}")
        for at in range(0, len(data), CHUNK):
            part = data[at:at + CHUNK]
            nonce = os.urandom(12)
            sealed = nonce + self.seal.encrypt(nonce, part, f"put {at} {len(part)}".encode())
            self.command(f"AGENT PUT {at} {len(part)}", sealed)

    def request(self, verb, **fields):
        self.upload(json.dumps(fields, ensure_ascii=False).encode())
        return int(self.command(f"AGENT {verb}").split()[1])

    def recording(self, listen_id, size):
        out = b""
        while len(out) < size:
            n = int(self.command(f"AGENT GET {listen_id} {len(out)}").removeprefix("BLOB "))
            want = min(CHUNK, size - len(out))
            if n != want:
                raise PanelError("the recording changed while it was fetched")
            try:
                blob = self.f.read(n + 28)
                out += self.seal.decrypt(blob[:12], blob[12:], f"get {listen_id} {len(out)} {n}".encode())
            except (InvalidTag, ValueError, OSError) as e:
                raise PanelError("the recording did not arrive intact") from e
        return out


class SerialSession:
    """The same commands over the panel's USB port (a standard USB serial device on every system): no key, nothing
    sealed, data as base64 (AGENT PUT64 / GET64). The panel's log shares the port, so replies are picked out by their
    first word."""
    REPLY = ("OK", "ERR ", "ACK ", "BLOB64 ", '{"type"')

    def __init__(self, port, timeout=20.0):
        self.timeout = timeout
        if not isinstance(port, str):   # tests: anything with read(n) and write(b)
            self.s = port
            return self._clear()
        try:
            import serial
        except ImportError as e:
            raise PanelError("USB needs pyserial: add --with pyserial to the command") from e
        self.timeout = timeout
        try:
            self.s = serial.Serial(find_usb_port() if port in ("", "auto") else port, 115200, timeout=0.3, write_timeout=5)
        except (OSError, serial.SerialException) as e:
            raise PanelError(f"cannot open the panel's USB port ({e})") from e
        self._clear()

    def _clear(self):
        """End whatever someone half typed, and drop its answer and the log so far."""
        self.s.write(b"\n")
        end = time.monotonic() + 0.4
        while time.monotonic() < end:
            self.s.read(4096)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def close(self):
        if hasattr(self.s, "close"):
            self.s.close()

    def command(self, text, extra=b""):
        assert not extra
        self.s.write(text.encode() + b"\n")
        end, buf = time.monotonic() + self.timeout, b""
        while time.monotonic() < end:
            buf += self.s.read(4096)
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode(errors="replace").strip()
                if not line.startswith(self.REPLY):
                    continue   # the panel's log
                if line.startswith("ERR "):
                    code = line[4:].split()[0]
                    raise PanelError(f"the panel refused: {code}", code)
                return line
        raise PanelError("no answer from the panel over USB")

    def upload(self, data):
        if not 0 < len(data) <= UPLOAD_MAX:
            raise PanelError(f"too large for the panel: {len(data)} bytes, at most {UPLOAD_MAX}")
        self.command(f"AGENT BEGIN {len(data)}")
        for at in range(0, len(data), USB_CHUNK):
            self.command(f"AGENT PUT64 {at} {base64.b64encode(data[at:at + USB_CHUNK]).decode()}")

    def request(self, verb, **fields):
        self.upload(json.dumps(fields, ensure_ascii=False).encode())
        return int(self.command(f"AGENT {verb}").split()[1])

    def recording(self, listen_id, size):
        out = b""
        while len(out) < size:
            _, n, b64 = self.command(f"AGENT GET64 {listen_id} {len(out)}").split(" ", 2)
            part = base64.b64decode(b64)
            if len(part) != int(n) or not part:
                raise PanelError("the recording changed while it was fetched")
            out += part
        return out


def find_usb_port():
    """The first Espressif USB serial device (vendor 0x303A): the panel."""
    try:
        from serial.tools import list_ports
    except ImportError as e:
        raise PanelError("USB needs pyserial: add --with pyserial to the command") from e
    ports = [p.device for p in list_ports.comports() if p.vid == 0x303A]
    if not ports:
        raise PanelError("no panel found on USB: is the cable in, and is it a data cable?")
    return ports[0]


class Panel:
    def __init__(self, host, key, port=3232, name="An agent", serial=None):
        """serial: a USB serial port, or "auto"; then host and key are not used."""
        self.host, self.port, self.key, self.name, self.serial = host, port, key, name[:32], serial

    def session(self):
        return SerialSession(self.serial) if self.serial is not None else Session(self.host, self.port, self.key)

    def state(self):
        with self.session() as s:
            return json.loads(s.command("AGENT STATE"))

    def status(self):
        with self.session() as s:
            return json.loads(s.command("STATUS"))

    def show(self, text, title="", sound=False):
        with self.session() as s:
            return s.request("SHOW", **{"from": self.name, "title": title, "text": text, "sound": sound})

    def here(self, client_id):
        """This program runs and can use the panel: the Dashboard shows its name. Said again every HERE_S."""
        with self.session() as s:
            s.command(f"AGENT HERE {client_id} {int(time.time())} {self.name}")

    def focus(self):
        """The Dashboard to the front, and the screen on."""
        with self.session() as s:
            s.command("AGENT FOCUS")

    def bye(self, client_id):
        with self.session() as s:
            s.command(f"AGENT BYE {client_id}")

    def say(self, text):
        with self.session() as s:
            return s.request("SAY", **{"from": self.name, "text": text})

    def play(self, wav):
        with self.session() as s:
            s.upload(wav)
            return int(s.command("AGENT PLAY").split()[1])

    def ask_to_listen(self, reason, seconds, expires=0):
        """expires: seconds until an unanswered prompt closes; 0 waits for an answer."""
        with self.session() as s:
            return s.request("LISTEN", **{"from": self.name, "text": reason, "seconds": seconds, "expires": expires})

    def cancel(self, listen_id):
        with self.session() as s:
            s.command(f"AGENT CANCEL {listen_id}")

    def fetch(self, listen_id, size):
        """The recording as 16-bit mono PCM; the panel wipes its copy."""
        with self.session() as s:
            pcm = s.recording(listen_id, size)
            s.command(f"AGENT DROP {listen_id}")
            return pcm

    def wait_speaker(self, sound_id, timeout=300.0, poll=0.7):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            s = self.state()["speaker"]
            if s["id"] != sound_id:
                return   # something newer plays: ours is over
            if s["state"] == "failed":
                raise PanelError(f"the panel could not play it: {s['error']}", "speaker")
            if s["state"] != "busy":
                return
            time.sleep(poll)
        raise PanelError("the panel is still playing")
