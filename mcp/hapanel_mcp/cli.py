"""esp32dash: use a hapanel display from a shell or a script. It speaks the same API as the MCP server in this package.

  esp32dash ask "Lunch?" "Pizza" "Salad" "Skip it"     a question with 2 to 6 choices; prints the one that was tapped
  esp32dash show "Build finished" --expires 30         a message (light markdown)
  esp32dash photos add ~/Pictures/summer beach.heic    files, and folders of them (JPEG, PNG, HEIC, WebP)
  esp32dash photos list | delete NAME... | show NAME | start | stop | next | previous | pause | resume
  esp32dash photos set clock=on saver=photos-clock     how photos are shown; with nothing after it: the settings now
  esp32dash wear auto|off|NAME                         the mascot's hat
  esp32dash brightness 60                              the screen's brightness, 1 to 100; without a number: what it is now
  esp32dash dashboard                                  the Dashboard to the front
  esp32dash status

Which display, from the environment, or as NAME=value lines in ~/.config/hapanel/esp32dash.env:
  HAPANEL_HOST and HAPANEL_KEY_FILE   over the network (or HAPANEL_KEY; HAPANEL_PORT if it is not 3232)
  HAPANEL_SERIAL=auto                 over USB instead, with no key (or a port, such as /dev/ttyACM0)

Exit code: 0 done, 1 the display could not be used or a photo was not added, 2 wrong arguments; for ask also 3 dismissed,
4 no answer in time."""
import argparse, json, os, signal, sys, time
from pathlib import Path

from . import text
from .panel import PanelError, from_env

SHOWN_S = 5   # how long the display shows what was chosen
SETTINGS = {"auto": "change photos by itself: on, off (firmware 0.15.1)", "interval": "seconds for each photo, 5 to 86400", "shuffle": "on, off", "clock": "the time over the photo in the slideshow: on, off",
            "clock_position": "bottom-left, bottom-right, top-left, top-right, center", "clock_size": "normal, large",
            "saver": "the screen saver: off, photos, photos-clock, clock", "saver_after": "seconds without a touch, 60 to 7200"}
SHOW = ("start", "stop", "next", "previous", "pause", "resume")


def say(words):
    print(words, file=sys.stderr)


def load_settings():
    """What the environment does not set, from the settings file. A display chosen in the environment is used alone."""
    if any(os.environ.get(f"HAPANEL_{n}") for n in ("HOST", "SERIAL")):
        return
    try:
        lines = (Path.home() / ".config/hapanel/esp32dash.env").read_text().splitlines()
    except FileNotFoundError:
        return
    except OSError as e:
        raise PanelError(f"cannot read the settings file: {e.strerror}") from e
    for line in lines:
        name, eq, value = line.strip().partition("=")
        if eq and name.startswith("HAPANEL_"):
            os.environ.setdefault(name, value.strip().strip("\"'"))


def ask(args):
    """Whatever ends the wait early takes the question off the screen."""
    panel = from_env(text.one_line(args.name, 32))
    n = panel.ask(*text.question(args.question, args.choice), args.expires)
    try:
        while (got := panel.answer(n)) is None:
            time.sleep(0.5)
    except BaseException:
        try:
            panel.cancel(n)
        except PanelError:
            pass
        raise
    state, choice = got
    if state != "picked":
        say({"dismissed": "dismissed on the display", "expired": "no answer in time"}.get(state, f"the question was closed ({state})"))
        return {"dismissed": 3, "expired": 4}.get(state, 1)
    chosen = args.choice[choice - 1]
    print(chosen, flush=True)
    try:
        panel.show(f"# You chose: {text.plain(chosen)}", expires=SHOWN_S)
    except PanelError as e:
        say(f"answered, but the display did not show it: {e}")
    return 0


def show(args):
    from_env(text.one_line(args.name, 32)).show(args.text, title=args.title, sound=args.sound, expires=args.expires)


def wear(args):
    from_env("esp32dash").wear(args.what)


def brightness(args):
    print(from_env("esp32dash").brightness(args.percent))


def dashboard(args):
    from_env("esp32dash").focus()


def status(args):
    print(json.dumps(from_env("esp32dash").status(), indent=2))


def size(n):
    return f"{n / 1e9:.1f} GB" if n >= 1e9 else f"{n / 1e6:.1f} MB" if n >= 1e6 else f"{n / 1000:.0f} KB"


def photos_list(args):
    panel = from_env("Photos")
    info, items = panel.photos(), panel.photo_list()
    for i in items:
        print(f"{i['name']}\t{i['where']}\t{size(i['bytes'])}" + ("\tcannot be shown" if i.get("bad") else ""))
    b, c = info["builtin"], info["card"]
    say(f"{len(items)} photos. Built in: {size(b['free'])} of {size(b['total'])} free. Memory card: "
        + (f"{size(c['free'])} of {size(c['total'])} free." if c["state"] == "ready" else c["state"] + "."))


def photos_add(args):
    """Each photo is turned the right way up, made to fit the screen, and sent without its place, date and other metadata."""
    from . import pictures
    panel, found = from_env("Photos"), pictures.files(args.path)
    if not found:
        raise ValueError("no pictures there")
    to_card = args.to == "card" or not args.to and panel.photos()["card"]["state"] == "ready"
    taken, added = [i["name"] for i in panel.photo_list()], 0
    for f in found:
        try:
            name = pictures.name_for(f, taken)
            jpg = pictures.prepare(f.read_bytes(), pictures.CARD_BYTES if to_card else pictures.BUILTIN_BYTES)
            went = panel.photo_add(name, jpg, args.to)
        except (ValueError, OSError) as e:
            say(f"{f}: {e}")
        except PanelError as e:
            say(f"{f}: {e}")
            if e.code in ("full", "no-card", ""):
                break   # the next one would fare no better
        else:
            taken.append(name)
            added += 1
            print(f"{f} -> {name} ({size(len(jpg))}, {'memory card' if went == 'card' else 'built in'})")
    say(f"{added} of {len(found)} added.")
    if args.start and added:
        panel.photo_do("START")
    return 0 if added == len(found) else 1


def photos_delete(args):
    panel = from_env("Photos")
    for name in args.name:
        panel.photo_do("DELETE", name)
        print(f"deleted {name}")


def photos_do(args):
    from_env("Photos").photo_do(args.do.upper(), *([args.name] if args.do == "show" else []))


def photos_set(args):
    panel = from_env("Photos")
    for pair in args.setting:
        key, _, value = pair.partition("=")
        try:
            panel.photo_do("SET", key, value)
        except PanelError as e:
            raise PanelError(f"{pair}: {e} ({SETTINGS[key]})", e.code) from e
    for key, value in panel.photos()["settings"].items():
        print(f"{key}={('off', 'on')[value] if isinstance(value, bool) else value}")


def setting(pair):
    key, eq, value = pair.partition("=")
    if key not in SETTINGS or not eq or not value or value.split() != [value]:
        raise argparse.ArgumentTypeError(f"{pair!r}: give NAME=value, where NAME is one of {', '.join(SETTINGS)}")
    return pair


def seconds(value):
    if not value.isdigit() or int(value) > 86400:
        raise argparse.ArgumentTypeError("0 to 86400 seconds")
    return int(value)


def percent(value):
    if not value.isdigit() or not 1 <= int(value) <= 100:
        raise argparse.ArgumentTypeError("1 to 100")
    return int(value)


def parser():
    a = argparse.ArgumentParser(prog="esp32dash", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subs = a.add_subparsers(required=True, metavar="COMMAND")

    def command(where, name, run, words, **more):
        c = where.add_parser(name, help=words, description=words, **more)
        c.set_defaults(run=run)
        return c
    who = os.environ.get("HAPANEL_NAME") or "A script"
    c = command(subs, "ask", ask, "ask a question and print the choice that was tapped")
    c.add_argument("question", help=f"at most {text.QUESTION_MAX} characters")
    c.add_argument("choice", nargs="+", help=f"2 to {text.CHOICES_MAX} answers, at most {text.CHOICE_MAX} characters each")
    c.add_argument("--name", default=who, help="who asks, as the display shows it")
    c.add_argument("--expires", type=seconds, default=120, metavar="SECONDS", help="close it after this time (default 120; 0: wait for an answer)")
    c = command(subs, "show", show, "show a message")
    c.add_argument("text", help="light markdown")
    c.add_argument("--title", default="")
    c.add_argument("--name", default=who, help="who says it, as the display shows it")
    c.add_argument("--sound", action="store_true", help="with the display's notification sound")
    c.add_argument("--expires", type=seconds, default=0, metavar="SECONDS", help="close it after this time (default: it stays until dismissed)")
    c = command(subs, "wear", wear, "what the mascot wears")
    c.add_argument("what", help="auto (on holidays), off, or a name such as santa_hat")
    c = command(subs, "brightness", brightness, "the screen's brightness, the same one its slider sets; prints it")
    c.add_argument("percent", nargs="?", type=percent, help="1 to 100, to change it")
    command(subs, "dashboard", dashboard, "bring the Dashboard to the front")
    command(subs, "status", status, "the display's state, as JSON")
    photos = subs.add_parser("photos", help="the picture frame and screen saver").add_subparsers(required=True, metavar="COMMAND")
    c = command(photos, "add", photos_add, "put photos on the display; your files are not changed")
    c.add_argument("path", nargs="+", help="pictures, and folders of them")
    c.add_argument("--to", choices=("builtin", "card"), default="", help="which store (default: the memory card when one is in use)")
    c.add_argument("--start", action="store_true", help="then start the slideshow")
    command(photos, "list", photos_list, "what is on the display, and how much more fits")
    c = command(photos, "delete", photos_delete, "delete photos from the display, by the names list gives")
    c.add_argument("name", nargs="+")
    c = command(photos, "show", photos_do, "show one photo now")
    c.add_argument("name")
    c.set_defaults(do="show")
    for do in SHOW:
        command(photos, do, photos_do, f"the slideshow: {do}").set_defaults(do=do)
    c = command(photos, "set", photos_set, "change how photos are shown, and print the settings", formatter_class=argparse.RawDescriptionHelpFormatter,
                epilog="settings:\n" + "\n".join(f"  {k:15} {v}" for k, v in SETTINGS.items()))
    c.add_argument("setting", nargs="*", type=setting, metavar="NAME=value")
    return a


def main():
    a = parser()
    args = a.parse_args()
    if args.run is ask:
        try:
            text.question(args.question, args.choice)
        except ValueError as e:
            a.error(str(e))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    try:
        load_settings()
        return args.run(args) or 0
    except (PanelError, ValueError) as e:
        say(f"esp32dash: {e}")
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
