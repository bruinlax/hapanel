"""The MCP server (stdio). Settings come from the environment: HAPANEL_HOST, HAPANEL_KEY or HAPANEL_KEY_FILE,
and HAPANEL_NAME (by default, what the MCP client calls itself). The panel writes them itself: Connect on its Dashboard."""
import base64, os, secrets, sys, time
from contextlib import asynccontextmanager
from functools import partial
from pathlib import Path

import anyio
from mcp.server.fastmcp import FastMCP
from mcp.types import AudioContent, TextContent

from . import speech, text
from .panel import HERE_S, Panel, PanelError

client = {"id": secrets.token_hex(4), "name": ""}

async def presence(known):
    """Tells the panel that this program is connected, once the MCP client has said who it is."""
    with anyio.move_on_after(5):
        await known.wait()
    while True:
        try:
            await run(panel().here, client["id"])
        except (PanelError, OSError, ValueError):
            pass   # away, or older firmware: the tools say so when they are used
        await anyio.sleep(HERE_S)


@asynccontextmanager
async def lifespan(_):
    client["known"] = anyio.Event()
    async with anyio.create_task_group() as tg:
        tg.start_soon(presence, client["known"])
        try:
            yield {}
        finally:
            tg.cancel_scope.cancel()
            with anyio.CancelScope(shield=True), anyio.move_on_after(3):
                try:
                    await run(panel().bye, client["id"])
                except (PanelError, OSError, ValueError):
                    pass


class Server(FastMCP):
    async def list_tools(self):   # the first thing a client asks: the moment its name is known
        try:
            info = self.get_context().session.client_params.clientInfo
            name = getattr(info, "title", None) or info.name
            # Library defaults ("mcp") say nothing: the panel then shows "MCP client".
            client["name"] = "" if name.lower() in ("mcp", "client", "mcp-client") else name.replace("-", " ").replace("_", " ").title()
        except (AttributeError, LookupError, ValueError):
            pass
        if "known" in client:
            client["known"].set()
        return await super().list_tools()


server = Server("hapanel", lifespan=lifespan, instructions=(
    "A touch screen with a speaker and a microphone in the user's room. Use notify to tell them something when they may "
    "be away from the computer, speak to say it aloud, and listen to hear a spoken answer. listen shows a prompt "
    "and records only after someone presses Allow on the panel, so ask only when an answer is needed, and take a no as a no."))

ENDED = {"denied": "They pressed Deny. Do not ask again unless they bring it up.",
         "expired": "Nobody answered before the prompt expired: they may not be there.",
         "cancelled": "The recording was cancelled on the panel.",
         "silent": "They pressed Allow, but nothing was said.",
         "failed": "The panel could not record (it may have been busy with another voice request).",
         "muted": "The panel's microphone is muted (on the panel, in Settings). Do not ask them to unmute it for you."}


def panel():
    name = text.one_line(os.environ.get("HAPANEL_NAME") or client["name"] or "MCP client", 32)
    if os.environ.get("HAPANEL_SERIAL"):   # over USB: a port, or "auto"
        return Panel("", "", name=name, serial=os.environ["HAPANEL_SERIAL"].strip())
    host, key, key_file = (os.environ.get(f"HAPANEL_{n}", "") for n in ("HOST", "KEY", "KEY_FILE"))
    if not host or not (key or key_file):
        raise PanelError("set HAPANEL_SERIAL (USB: a port or auto), or HAPANEL_HOST and HAPANEL_KEY or HAPANEL_KEY_FILE, for this MCP server")
    if not key:
        try:
            key = Path(key_file).expanduser().read_text().strip()
        except OSError as e:
            raise PanelError(f"cannot read the key file: {e.strerror}") from e
    return Panel(host, key, int(os.environ.get("HAPANEL_PORT", "3232")), name)


async def run(fn, *args, **kw):
    return await anyio.to_thread.run_sync(partial(fn, *args, **kw))


def say_and_wait(p, words):
    words = text.one_line(words, 1000)
    if not words:
        raise PanelError("nothing to say")
    command = speech.tts_command()
    if not command:
        try:
            p.wait_speaker(p.say(words))
            return
        except PanelError as e:
            command = speech.fallback_tts_command()
            if e.code != "speaker" or not command:
                raise
    p.wait_speaker(p.play(speech.synthesize(command, words)))


@server.tool()
async def show_dashboard() -> str:
    """Bring the panel's Dashboard (a clock, and what is connected) to the front and turn the screen on. Silent.
    A message or prompt on the screen stays; it closes to the Dashboard."""
    await run(panel().focus)
    return "The Dashboard is on the screen."


@server.tool()
async def notify(message: str, title: str = "", sound: bool = True, say: str = "") -> str:
    """Show a message on the panel until it is dismissed, replacing the one before.

    message: light markdown: # headings, - bullets, **bold**, plain lines. No images. About 4000 characters at most.
    sound: the panel plays its notification sound, so that it is noticed; the person chooses which one on the panel,
    or None for silence, and that choice wins. say: words to speak as well (keep them short).
    """
    p = panel()
    body = text.markdown(message)
    if not body:
        raise PanelError("nothing to show")
    n = await run(p.show, body, text.one_line(title), sound)
    trouble = []
    try:
        if say:
            await run(say_and_wait, p, say)
    except (PanelError, RuntimeError, OSError) as e:
        trouble.append(f" No sound: {e}.")
    return f"Message {n} is on the panel." + "".join(trouble)


@server.tool()
async def speak(words: str) -> str:
    """Say something aloud on the panel, and wait until it has been said. At most 1000 characters."""
    await run(say_and_wait, panel(), words)
    return "Said."


@server.tool()
async def listen(reason: str, say_first: str = "", max_seconds: int = 30, include_audio: bool = False, expires_seconds: int = 0) -> list[TextContent | AudioContent]:
    """Ask to hear a spoken answer. The panel shows `reason` with Allow and Deny; it records only after Allow, until
    a pause, and returns the words.

    reason: shown on the prompt: the question, or why you want to listen. say_first: words to speak before the prompt.
    max_seconds: 1 to 60. include_audio: return the recording (WAV) too.
    expires_seconds: close the prompt if nobody answers in this time; 0 (the default) waits until they answer, so
    they can take their time. If you stop waiting, the prompt is taken off the screen.
    """
    p = panel()
    if say_first:
        await run(say_and_wait, p, say_first)
    try:
        n = await run(p.ask_to_listen, text.cut(text.plain(reason), 400), max(1, min(60, max_seconds)), max(0, min(86400, expires_seconds)))
    except PanelError as e:
        if e.code == "denied-recently":
            return [TextContent(type="text", text=ENDED["denied"])]
        if e.code == "muted":
            return [TextContent(type="text", text=ENDED["muted"])]
        raise
    try:
        end = None   # while it asks, as long as it takes; once recording, the recording's limit and a margin
        while True:
            s = (await run(p.state))["listen"]
            if s["id"] != n:
                raise PanelError("another request to listen replaced this one")
            if s["state"] not in ("asking", "recording"):
                break
            if s["state"] == "recording" and end is None:
                end = time.monotonic() + 60 + 15
            if end is not None and time.monotonic() > end:
                raise PanelError("the panel did not finish listening")
            await anyio.sleep(0.7)
        if s["state"] != "ready":
            return [TextContent(type="text", text=ENDED.get(s["state"], f"The panel stopped listening ({s['state']})."))]
        pcm = await run(p.fetch, n, s["bytes"])
    except BaseException:   # also when the client gives up: take the prompt off the screen, wipe the recording
        with anyio.CancelScope(shield=True):
            try:
                await run(p.cancel, n)
            except PanelError:
                pass
        raise
    seconds = len(pcm) / 32000
    words, why = None, "no speech-to-text is set up on this computer (set HAPANEL_WHISPER=auto, install the whisper extra, or set HAPANEL_STT_COMMAND)"
    try:
        words = await run(speech.transcribe, pcm)
    except Exception as e:   # the recording is still worth returning
        why = f"speech-to-text failed: {e}"
    out = []
    if words is not None:
        out.append(TextContent(type="text", text=f"They said ({seconds:.0f} s): {words}" if words else f"{seconds:.0f} s were recorded, but no words were recognised."))
    else:
        out.append(TextContent(type="text", text=f"{seconds:.0f} s were recorded, but not turned into words: {why}. The recording is attached."))
    if include_audio or words is None:
        out.append(AudioContent(type="audio", data=base64.b64encode(speech.wav_bytes(pcm)).decode(), mimeType="audio/wav"))
    return out


@server.tool()
async def play_wav(path: str) -> str:
    """Play a WAV file from this computer on the panel (16-bit PCM, at most 2 MB), and wait until it has played."""
    data = await run(Path(path).expanduser().read_bytes)
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise PanelError("not a WAV file")
    p = panel()
    await run(p.wait_speaker, await run(p.play, data))
    return "Played."


@server.tool()
async def panel_status() -> dict:
    """Whether the panel can be reached, whether the last message was dismissed, and what it can do."""
    p = panel()
    a, s = await run(p.state), await run(p.status)
    return {"firmware": s["version"], "message": a["message"]["state"], "listening": a["listen"]["state"], "speaker": a["speaker"]["state"],
            "microphone": s["voice"]["microphone"], "volume": s["voice"]["volume"], "camera": a["camera"],
            "home_assistant": s["ha"]["state"]}


def main():
    if len(sys.argv) > 1:
        print(__doc__)
        return
    server.run()


if __name__ == "__main__":
    main()
