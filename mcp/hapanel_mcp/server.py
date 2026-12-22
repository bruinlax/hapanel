"""The MCP server (stdio). Settings come from the environment: HAPANEL_HOST, HAPANEL_KEY or HAPANEL_KEY_FILE,
and HAPANEL_NAME (by default, what the MCP client calls itself). The panel writes them itself: Connect on its Dashboard."""
import base64, os, secrets, sys, time
from contextlib import asynccontextmanager
from functools import partial
from pathlib import Path

import anyio
from mcp.server.fastmcp import FastMCP
from mcp.types import AudioContent, ImageContent, TextContent

from . import pictures, speech, text
from .panel import HERE_S, PanelError, from_env

client = {"id": secrets.token_hex(4), "name": ""}
watching = {"id": 0, "n": 0, "every": 0}   # the watch this program started, and the last picture it has of it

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
    "be away from the computer, speak to say it aloud, ask for a choice they can tap, and listen to hear a spoken answer. listen shows a prompt "
    "and records only after someone presses Allow on the panel, so ask only when an answer is needed, and take a no as a no. "
    "The panel has a camera at its front: look asks the person to hold something up and returns the picture they send; watch asks "
    "for a picture every few seconds for a few minutes, to follow what they work on (then watch_picture, watch_stop). "
    "When they say they put a picture on the panel for you, call look with waiting=true. "
    "It is a picture frame too: the photos_ tools add, show and manage its photos, its slideshow and its screen saver."))

ENDED = {"denied": "They pressed Deny. Do not ask again unless they bring it up.",
         "expired": "Nobody answered before the prompt expired: they may not be there.",
         "cancelled": "The recording was cancelled on the panel.",
         "silent": "They pressed Allow, but nothing was said.",
         "failed": "The panel could not record (it may have been busy with another voice request).",
         "muted": "The panel's microphone is muted (on the panel, in Settings). Do not ask them to unmute it for you."}


def panel():
    name = text.one_line(os.environ.get("HAPANEL_NAME") or client["name"] or "MCP client", 32)
    return from_env(name)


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
async def mascot_wear(what: str = "") -> str:
    """What the panel's mascot wears on its head, for example a Santa hat. The panel keeps the choice; the person can change it
    in its Settings, so change it only when they ask.

    what: "auto" (by itself on holidays, nothing on other days), "off", or a name; empty only tells what there is.
    """
    p = panel()
    what = "_".join(what.lower().split())
    now = (await run(p.state)).get("wear")
    if not now:
        raise PanelError("this panel's firmware has nothing for the mascot to wear: update the panel")
    if what:
        if what not in ("auto", "off", *now["names"]):
            raise PanelError(f"there is no {what}: auto, off, {', '.join(now['names'])}")
        await run(p.wear, what)
        now = (await run(p.state))["wear"]
    return f"Set to {now['set']}; wearing {now['now'] or 'nothing'} now. There is: auto, off, {', '.join(now['names'])}."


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
async def ask(question: str, choices: list[str], allow_voice: bool = True, expires_seconds: int = 120) -> str:
    """Ask a question on the panel with a button for each choice, and wait for the tap. Returns the text of the chosen
    one; or "dismissed: ..." when they closed it (take that as a no), or "expired: ..." when nobody answered.

    question: one line, at most 200 characters. choices: 2 to 6, at most 40 characters each. No sound is played.
    expires_seconds: how long it waits (default 2 minutes); 0 waits until they answer. If you stop waiting, the
    question is taken off the screen. allow_voice: accepted, but the panel has no answer by voice yet: use listen.
    """
    try:
        q, shown = text.question(question, choices)
    except ValueError as e:
        raise PanelError(str(e)) from e
    p = panel()
    n = await run(p.ask, q, shown, max(0, min(86400, expires_seconds)))
    try:
        while (got := await run(p.answer, n)) is None:
            await anyio.sleep(0.7)
    except BaseException:   # also when the client gives up
        with anyio.CancelScope(shield=True):
            try:
                await run(p.cancel, n)
            except PanelError:
                pass
        raise
    state, choice = got
    if state == "picked":
        return choices[choice - 1]
    return {"dismissed": "dismissed: they closed the question without choosing. Do not ask again unless they bring it up.",
            "expired": "expired: nobody answered in time; they may not be there."}.get(state, f"{state}: the question was taken off the screen.")


LOOK_REFUSED = {"camera-off": "The camera is turned off for assistants in the panel's settings. Do not ask them to turn it on for you.",
                "refused-recently": "They pressed Not now a moment ago. Do not ask again unless they bring it up.",
                "picture-waits": "They have already put a picture on the panel for you: call look with waiting=true.",
                "busy": "The panel is in use for another request: try again later."}
LOOK_ENDED = {"refused": "They pressed Not now. Do not ask again unless they bring it up.",
              "expired": "Nobody answered, or no picture was sent in time: they may not be there.",
              "cancelled": "It was cancelled on the panel; no picture was sent.",
              "stopped": "The watch has ended: they pressed Stop, or its time was over. Do not ask again unless they bring it up.",
              "gone": "The panel lost touch with this program and turned the camera off.",
              "failed": "The panel's camera did not work."}


async def ask_for_camera(p, reason, expires, watch=None):
    """The id of the prompt, or the words that say why there is none."""
    reason = text.one_line(reason, 200)
    if not reason:
        raise PanelError("say why, in reason: the person sees it")
    await run(p.here, client["id"])   # the camera is turned off when this program goes away
    try:
        return await run(p.ask_to_look, reason, client["id"], max(0, min(86400, expires)), watch)
    except PanelError as e:
        if e.code in LOOK_REFUSED:
            return LOOK_REFUSED[e.code]
        raise


async def take_back(p, n):
    with anyio.CancelScope(shield=True):
        try:
            await run(p.cancel, n)
        except PanelError:
            pass


async def picture(p, look, note="", drop=True):
    jpg = await run(p.picture, look, drop)
    pic = look["picture"]
    return [ImageContent(type="image", data=base64.b64encode(jpg).decode(), mimeType="image/jpeg"),
            TextContent(type="text", text=f"{pic['width']} x {pic['height']}, {len(jpg) / 1024:.0f} KB, received {time.strftime('%Y-%m-%d %H:%M:%S')}.{note}")]


@server.tool()
async def look(reason: str = "", expires_seconds: int = 120, waiting: bool = False) -> list[ImageContent | TextContent]:
    """See something through the panel's camera. The panel shows who asks and `reason`; after Allow the person sees
    themselves live, holds the thing up, takes the picture and presses Send. Only then it is returned. Use it when seeing
    would help: a label, a part, a screen, a drawing.

    reason: one line, at most 200 characters: what to hold up, and what you want to see on it.
    expires_seconds: close the prompt if nobody answers in this time; 0 waits. If you stop waiting, it is taken back.
    waiting: true fetches a picture the person took by themselves ("Show the assistant something" on the panel) and asks
    for nothing; reason is then not needed.
    """
    p = panel()
    if waiting:
        end = time.monotonic() + max(1, min(600, expires_seconds))
        while (l := await run(p.look))["kind"] == "show" and l["state"] in ("live", "countdown", "taking", "review") and time.monotonic() < end:
            await anyio.sleep(0.7)   # they are taking it now
        if l["kind"] != "show" or l["state"] != "sent":
            return [TextContent(type="text", text="No picture is waiting on the panel.")]
        return await picture(p, l)
    n = await ask_for_camera(p, reason, expires_seconds)
    if isinstance(n, str):
        return [TextContent(type="text", text=n)]
    try:
        while (l := await run(p.look))["id"] == n and l["state"] in ("asking", "live", "countdown", "taking", "review"):
            await anyio.sleep(0.7)
        if l["id"] != n:
            raise PanelError("the request is gone: the panel restarted")
        if l["state"] != "sent":
            return [TextContent(type="text", text=LOOK_ENDED.get(l["state"], f"No picture ({l['state']})."))]
        return await picture(p, l)
    except BaseException:   # also when the client gives up
        await take_back(p, n)
        raise


@server.tool()
async def watch(reason: str, minutes: int = 10, every_seconds: int = 5) -> str:
    """Follow what the person is doing through the panel's camera for a while. They allow it once, with the time limit on
    the screen; the panel shows the live picture all along, and they can stop or pause it. Returns once they have answered.
    Then get the pictures with watch_picture, and end it with watch_stop as soon as you have seen enough.

    reason: one line, at most 200 characters: what you want to follow, and why. minutes: 1 to 30. every_seconds: the time
    between pictures, 2 or more.
    """
    p = panel()
    minutes, every = max(1, min(30, minutes)), max(2, min(1800, every_seconds))
    n = await ask_for_camera(p, reason, 120, (minutes, every))
    if isinstance(n, str):
        return n
    try:
        while (l := await run(p.look))["id"] == n and l["state"] == "asking":
            await anyio.sleep(0.7)
    except BaseException:
        await take_back(p, n)
        raise
    if l["id"] != n or l["state"] != "watching":
        return LOOK_ENDED.get(l["state"], f"No watch ({l['state']}).")
    watching.update(id=n, n=0, every=every)
    return f"Allowed for {minutes} min, with a picture every {every} s. Call watch_picture for each, and watch_stop when done."


@server.tool()
async def watch_picture() -> list[ImageContent | TextContent]:
    """The newest picture of the watch; waits for the next one if you have it already."""
    p = panel()
    if not watching["id"]:
        raise PanelError("there is no watch: start one with watch")
    end, tries = time.monotonic() + watching["every"] + 20, 0
    while True:
        l = await run(p.look)
        if l["id"] != watching["id"] or l["state"] != "watching":
            why = LOOK_ENDED.get(l["state"], "The watch has ended.") if l["id"] == watching["id"] else "The watch has ended."
            watching["id"] = 0
            return [TextContent(type="text", text=why)]
        if l["picture"]["n"] > watching["n"]:
            try:
                out = await picture(p, l, f" Picture {l['picture']['n']}, {l['left'] // 60} min {l['left'] % 60} s left.", drop=False)
                watching["n"] = l["picture"]["n"]
                return out
            except PanelError as e:   # replaced by a newer one just now
                tries += 1
                if e.code not in ("newer-picture", "no-picture") or tries > 3:
                    raise
                continue
        if time.monotonic() > end:
            return [TextContent(type="text", text="No new picture: the watch is paused, because its picture is not on the panel's screen. Try again later."
                                if l["paused"] else "No new picture yet. Try again.")]
        await anyio.sleep(0.5)


@server.tool()
async def watch_stop() -> str:
    """End the watch: the panel turns the camera off."""
    n, watching["id"] = watching["id"], 0
    if n:
        try:
            await run(panel().cancel, n)
        except PanelError as e:
            if e.code != "no-recording":   # it has ended by itself
                raise
    return "The watch has ended and the camera is off." if n else "There was no watch."


@server.tool()
async def play_wav(path: str) -> str:
    """Play a WAV file from this computer on the panel (16-bit PCM, at most 2 MB), and wait until it has played."""
    data = await run(Path(path).expanduser().read_bytes)
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise PanelError("not a WAV file")
    p = panel()
    await run(p.wait_speaker, await run(p.play, data))
    return "Played."


# ---------------------------------------------------------------- the picture frame
@server.tool()
async def photos_list() -> dict:
    """The photos on the panel in order, the room left in each store (built in, and a memory card if one is in use), what
    is shown now, and the settings."""
    p = panel()
    return {**await run(p.photos), "items": await run(p.photo_list)}


def add_photos(p, paths, where):
    info, out = p.photos(), []
    if where not in ("", "builtin", "card"):
        raise PanelError('where is "builtin", "card" or left out')
    to_card = where == "card" or not where and info["card"]["state"] == "ready"
    taken = [i["name"] for i in p.photo_list()]
    for f in pictures.files(paths):
        try:
            jpg = pictures.prepare(f.read_bytes(), pictures.CARD_BYTES if to_card else pictures.BUILTIN_BYTES)
        except (ValueError, OSError) as e:
            out.append({"file": str(f), "error": str(e)})
            continue
        name = pictures.name_for(f, taken)
        try:
            out.append({"file": str(f), "name": name, "where": p.photo_add(name, jpg, where), "bytes": len(jpg)})
            taken.append(name)
        except PanelError as e:
            out.append({"file": str(f), "error": str(e)})
            if e.code in ("full", "no-card", ""):
                break   # the next one would fare no better
    return out


@server.tool()
async def photos_add(paths: list[str], where: str = "") -> dict:
    """Put photos from this computer on the panel: files (JPEG, PNG, HEIC, WebP) or folders of them. Each is turned the right
    way up, made to fit the screen, and sent without its place, date and other metadata; the files are not changed.
    where: "builtin" (about ten photos) or "card"; left out: the memory card when one is in use."""
    p = panel()
    done = await run(add_photos, p, paths, where)
    left = await run(p.photos)
    return {"photos": done or "no pictures found there", "free": {"builtin": left["builtin"]["free"], "card": left["card"]["free"]}}


@server.tool()
async def photos_delete(names: list[str]) -> str:
    """Delete photos from the panel, by the names photos_list gives. There is no undo; the files on this computer stay."""
    p = panel()
    for i, n in enumerate(names):
        try:
            await run(p.photo_do, "DELETE", n)
        except PanelError as e:
            raise PanelError(f"{n}: {e}. Deleted before it: {i}.", e.code) from e
    return f"Deleted {len(names)}."


@server.tool()
async def photos_move(name: str, place: int) -> str:
    """Move a photo in the order of the slideshow: place 1 is the first of its store."""
    await run(panel().photo_do, "MOVE", name, max(place - 1, 0))
    return "Moved."


@server.tool()
async def photos_show(action: str = "start", name: str = "") -> str:
    """The slideshow on the panel's screen. action: start, stop, next, previous, pause, resume; or name: show that photo
    now, and go on from there."""
    if not name and action not in ("start", "stop", "next", "previous", "pause", "resume"):
        raise PanelError("action is start, stop, next, previous, pause or resume")
    await run(panel().photo_do, *(("SHOW", name) if name else (action.upper(),)))
    return "Done."


@server.tool()
async def photos_get(name: str) -> ImageContent:
    """Look at one of the panel's photos."""
    p = panel()
    photo = next((i for i in await run(p.photo_list) if i["name"] == name), None)
    if not photo:
        raise PanelError("there is no photo with that name", "no-photo")
    return ImageContent(type="image", data=base64.b64encode(await run(p.photo_get, photo)).decode(), mimeType="image/jpeg")


@server.tool()
async def brightness(percent: int | None = None) -> str:
    """The brightness of the panel's screen, the same one its own slider and Home Assistant set. percent: 1 to 100 to change it,
    left out to only read it. It is the most the screen shows: it dims below it when nobody touches it, and more at night."""
    if percent is not None and not 1 <= percent <= 100:
        raise PanelError("percent is 1 to 100")
    return f"{await run(panel().brightness, percent)} %"


@server.tool()
async def photos_settings(auto: bool | None = None, interval_seconds: int | None = None, shuffle: bool | None = None,
                          clock: bool | None = None, clock_position: str | None = None,
                          clock_size: str | None = None, screen_saver: str | None = None, screen_saver_after_seconds: int | None = None) -> dict:
    """Change how photos are shown, only what is given, and return all of the settings.
    auto: photos change by themselves; false: one stays until somebody swipes, or photos_show moves on.
    interval_seconds: 5 to 86400 (a day) for each photo. clock: the time over the photo in the slideshow. clock_position: bottom-left,
    bottom-right, top-left, top-right, center. clock_size: normal, large. screen_saver: off, photos, photos-clock (with the
    time), clock (only the time); it starts by itself after 60 to 7200 seconds without a touch."""
    p = panel()
    for key, v in (("auto", auto), ("interval", interval_seconds), ("shuffle", shuffle), ("clock", clock), ("clock_position", clock_position),
                   ("clock_size", clock_size), ("saver", screen_saver), ("saver_after", screen_saver_after_seconds)):
        if v is not None:
            try:
                await run(p.photo_do, "SET", key, ("on" if v else "off") if isinstance(v, bool) else str(v).replace(" ", "-"))
            except PanelError as e:
                raise PanelError(f"{key}: {e}", e.code) from e
    return (await run(p.photos))["settings"]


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
