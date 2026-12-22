#!/usr/bin/env python3
"""Pack the mascot's drawings (faces/*.json) into the binary the firmware draws from (main/routine.c).

    tools/pack_faces.py [--deflate] OUT.bin [DIR ...]

Every DIR's *.json files are read in order; a definition in a later one replaces the definition of the same name. So a
folder of your own (HAPANEL_FACES_DIR for tools/build.sh) can change the character's parts and colours and keep the rest.

A file is {"colors": {name: "#rrggbb"}, "tracks": {name: STEP}, "parts": {name: STEP}, "faces": {name: STEP},
"scenes": {name: STEP}, "wear": {name: WEAR}}. "faces" and "scenes" are what the firmware can play (main/mascot.h names the ones it needs);
"faces" are also offered by name (AGENT FACE). Units: the ball is 192 across. x to the right, y down. A body's origin is
the ground under it; a face's is where the body has its mount, 4 below the middle of the ball. Angles are degrees,
clockwise. One round of a scene lasts until everything in it is back at its start, or {"ms": n, "draw": step}. A STEP is
a name, a "$slot", or one of

    {"ellipse": [x, y, rx, ry], "color": name}          {"rect": [x, y, rx, ry], "color": name, "corner": r}
    {"keyed": [[ms, x, y, rx, ry], ...], "ms": n, "color": name}   an ellipse ("rect": true: a box) that moves and changes
                                                         size from key to key, and from the last to the first at n
    {"curve": [x, y, w, h], "thick": r, "color": name}   a line w to both sides, bent h down in the middle (up: below 0);
    {"curve": [[ms, x, y, w, h], ...], "ms": n, ...}     the same, from key to key; w 0: none
    {"morph": step}                                      the parts of a face that every face has (the same number, in the
                                                         same order): from one face to the next they move, nothing fades
    [step, step, ...]                                    all at once, in drawing order; each starts over when it ends
    {"steps": [step, ...]}                               one after another
    {"wait": ms}
    {"times": n, "do": step}
    {"hold": ms, "do": step}                             a drawing that stands still, for so long
    {"clip": step, "draw": step}                         the drawing, only where the first shape of "clip" is
    {"mount": true}                                      in a body: the face goes here
    {"keys": [[ms, value], ...], "ease": "smooth"|"linear"}   a track: a value that moves
    {"value": v}                                         a track that stands still
    {CHANNEL: track or number, ..., "draw": step}        moves a drawing. Channels, applied in the order written: x, y,
                                                         roll, scale (percent), and with the way it faces: face_x and
                                                         face_roll (times -1 for left, 0 to the viewer, 1 for right),
                                                         front_x and front_roll (only while it faces the viewer)
    {"mul": n, "of": track}                              that track, its values times n
    {"flip": step}                                       mirrored left to right
    {"use": name, "with": {slot: step}}                  a part with its $slots filled in
    {"head": true}                                       in a face: what he wears goes here, as far tilted as this place.
                                                         {"head": "bare"}: nothing, for a face that has a hat of its own; while
                                                         he wears something it then plays only when asked for by name

A WEAR is something for his head, on every face and body: {"days": ["12-01", "12-26"], "draw": step}. "days" (month-day,
both included, also over the new year) is when Automatic puts it on; without it, only when chosen. The name is what
Settings shows ("santa_hat": Santa hat). It stands still, in a face's units: the ball's middle is 0, -4, its top -100. Keep
it above -138, the top of the smallest picture, and off the eyes, below -60. test/preview/wear.sh shows it on everything.

Where it goes in a face: before the first {"morph"}, so inside whatever rolls the face; or at {"head"}; in a face with
neither, over all of it. A part called "head.FACE" is used instead of all that, added at the end of that face.
"""
import json
import math
import struct
import sys
import zlib
from datetime import date
from pathlib import Path

OPS = ("wait", "ellipse", "rect", "value", "sequence", "parallel", "apply", "keyed", "clip", "mount", "curve", "morph", "head")
CHANNELS = ("x", "y", "roll", "scale", "face_x", "face_roll", "front_x", "front_roll")
NODES, KEYS, DEPTH, WORK, SHAPES, COLORS, MAX_MS, WEAR_SHAPES = 6000, 16000, 40, 900, 128, 160, 600000, 64   # as in main/routine.h


class Packer:
    def __init__(self, doc):
        self.doc, self.nodes, self.known, self.info, self.colors, self.open = doc, [], {}, [], [], []
        self.keys, self.runs, self.still = [], {}, 1
        self.bare = False       # it has a hat of its own
        self.headless = False   # in a face, before its place for what he wears

    def fail(self, why):
        raise ValueError(f"{' > '.join(self.open)}: {why}")

    def color(self, name):
        if name not in self.doc["colors"]:
            self.fail(f"no colour {name}")
        if name not in self.colors:
            self.colors.append(name)
        return self.colors.index(name)

    def add(self, op, ms, arg=0, p0=0, params=(), motion=False, kids=()):
        eighths = [p if op in ("sequence", "parallel", "apply", "keyed", "clip", "curve", "morph") else round(p * 8) for p in params]
        packed = struct.pack("<BBHI4h", OPS.index(op), arg, p0, ms, *(e if e < 32768 else e - 65536 for e in eighths), *[0] * (4 - len(eighths)))
        if packed in self.known:
            return self.known[packed]
        got = [self.info[k] for k in kids]
        both = op in ("parallel", "apply", "clip", "morph")
        depth = 1 + max((g[2] for g in got), default=0)
        work = 1 + (sum(g[3] for g in got) if both else max((g[3] for g in got), default=0))
        shapes = 8 if op == "curve" else 1 if op in ("ellipse", "rect", "keyed") else (sum if both else max)([g[4] for g in got] or [0]) + (op == "clip")
        if not 0 < ms <= MAX_MS or depth > DEPTH or work > WORK or shapes > SHAPES or len(self.nodes) >= NODES:
            self.fail(f"over a limit: {ms} ms, depth {depth}, work {work}, {shapes} shapes, {len(self.nodes)} nodes")
        self.nodes.append(packed)
        self.info.append((ms, motion, depth, work, shapes))
        self.known[packed] = len(self.nodes) - 1
        return len(self.nodes) - 1

    def join(self, op, kids):
        if len(kids) == 1:
            return kids[0]
        a, b = self.join(op, kids[:len(kids) // 2]), self.join(op, kids[len(kids) // 2:])
        (da, ma, *_), (db, mb, *_) = self.info[a], self.info[b]
        if op == "sequence":
            if ma != mb:
                self.fail("a track and a drawing one after another")
            return self.add(op, da + db, 0, a, (b,), ma, (a, b))
        if ma or mb:
            self.fail("a track where a drawing belongs")
        return self.add(op, math.lcm(da, db), 0, a, (b,), False, (a, b))

    def track(self, v, flip, slots):
        i = self.build(v, False, slots, -1 if flip else 1)
        if not self.info[i][1]:
            self.fail("expected a track")
        return i

    def build(self, s, flip=False, slots=None, gain=1):
        """flip: a drawing is mirrored; gain: a track's values are multiplied."""
        if isinstance(s, (int, float)):
            s = {"value": s}
        if isinstance(s, str):
            if s.startswith("$"):
                if s[1:] not in (slots or {}):
                    self.fail(f"nothing given for {s}")
                step, outer = slots[s[1:]]
                return self.build(step, flip, outer, gain)
            for table in ("parts", "tracks", "faces", "scenes"):
                if s in self.doc[table]:
                    if s in self.open:
                        self.fail(f"{s} contains itself")
                    self.open.append(s)
                    i = self.build(self.doc[table][s], flip, slots, gain)
                    self.open.pop()
                    return i
            self.fail(f"nothing is called {s}")
        sign = -1 if flip else 1
        if isinstance(s, list):
            return self.join("parallel", [self.build(k, flip, slots) for k in s])
        for op in ("ellipse", "rect"):
            if op in s and "keyed" not in s:
                x, y, rx, ry = s[op]
                corner = min(255, round(s.get("corner", 0) * 8))
                return self.add(op, self.still, corner if op == "rect" else 0, self.color(s["color"]), (sign * x, y, rx, ry))
        if "head" in s:
            self.headless = False
            self.bare |= s["head"] == "bare"
            return self.add("head", 1, int(s["head"] == "bare"))
        if "morph" in s:
            head, self.headless = self.headless, False
            i = self.build(s["morph"], flip, slots)
            i = self.add("morph", self.info[i][0], 0, i, (), False, (i,))
            return self.join("parallel", [self.add("head", 1), i]) if head else i
        if "curve" in s and not isinstance(s["curve"][0], list):
            s = {**s, "curve": [[0, *s["curve"]]], "ms": self.still}
        if "keyed" in s or "curve" in s:
            keys = tuple((ms, *(round(8 * v) for v in (sign * x, y, rx, ry))) for ms, x, y, rx, ry in s.get("keyed", s.get("curve")))
            if keys[0][0] != 0 or any(a[0] >= b[0] for a, b in zip(keys, keys[1:])) or keys[-1][0] >= s["ms"] or len(self.keys) + len(keys) > KEYS:
                self.fail("its keys")
            if keys not in self.runs:
                self.runs[keys] = len(self.keys)
                self.keys += keys
            return self.add("curve" if "curve" in s else "keyed", s["ms"], round(8 * s["thick"]) if "curve" in s else int(s.get("rect", False)), self.color(s["color"]), (self.runs[keys], len(keys)))
        if "hold" in s:
            before, self.still = self.still, s["hold"]
            i = self.build(s["do"], flip, slots, gain)
            self.still = before
            if self.info[i][0] != s["hold"]:
                self.fail("hold something that moves")
            return i
        if "clip" in s:
            a, b = self.build(s["clip"], flip, slots), self.build(s["draw"], flip, slots)
            return self.add("clip", math.lcm(self.info[a][0], self.info[b][0]), 0, a, (b,), False, (a, b))
        if "mount" in s:
            return self.add("mount", 1)
        if "steps" in s:
            head, kids = self.headless, []
            for k in s["steps"]:   # only one of them shows: each has a head of its own
                self.headless = head
                kids.append(self.build(k, flip, slots, gain))
            return self.join("sequence", kids)
        if "wait" in s:
            return self.add("wait", s["wait"])
        if "times" in s:
            return self.join("sequence", [self.build(s["do"], flip, slots, gain)] * s["times"])
        if "value" in s:
            return self.add("value", self.still, 0, 0, (gain * s["value"], gain * s["value"]), True)
        if "keys" in s:
            keys, ease = s["keys"], ("linear", "smooth").index(s.get("ease", "smooth"))
            if keys[0][0] != 0:
                self.fail("the first key must be at 0 ms")
            return self.join("sequence", [self.add("value", t1 - t0, ease, 0, (gain * v0, gain * v1), True)
                                          for (t0, v0), (t1, v1) in zip(keys, keys[1:])])
        if "mul" in s:
            return self.build(s["of"], False, slots, gain * s["mul"])
        if "flip" in s:
            return self.build(s["flip"], not flip, slots)
        if "use" in s:
            return self.build(s["use"], flip, {**(slots or {}), **{k: (v, slots) for k, v in s["with"].items()}}, gain)
        if "draw" in s:
            i = self.build(s["draw"], flip, slots)
            for channel, v in reversed([(k, v) for k, v in s.items() if k != "draw"]):
                if channel not in CHANNELS:
                    self.fail(f"no channel {channel}")
                # What follows the way it faces is not mirrored: that is the same for both sides.
                t = self.track(v, flip and channel in ("x", "roll", "front_x", "front_roll"), slots)
                i = self.add("apply", math.lcm(self.info[t][0], self.info[i][0]), CHANNELS.index(channel), t, (i,), False, (t, i))
            if self.info[i][1]:
                self.fail("a track is drawn")
            return i
        self.fail(f"what is {json.dumps(s)[:80]}?")


def rgb565(text):
    v = int(text.lstrip("#"), 16)
    r, g, b = v >> 16, v >> 8 & 255, v & 255
    return round(r * 31 / 255) << 11 | round(g * 63 / 255) << 5 | round(b * 31 / 255)


def load(dirs):
    doc = {k: {} for k in ("colors", "tracks", "parts", "faces", "scenes", "wear")}
    for d in dirs:
        files = sorted(Path(d).glob("*.json"))
        if not files:
            raise ValueError(f"no .json files in {d}")
        for f in files:
            for table, names in json.loads(f.read_text()).items():
                if table not in doc:
                    raise ValueError(f"{f.name}: unknown table {table}")
                doc[table].update(names)
    return doc


def day(text):
    m, d = map(int, text.split("-"))
    date(2024, m, d)
    return m * 100 + d


def pack(doc):
    p, names, wear = Packer(doc), [], []
    for table in ("faces", "scenes", "wear"):
        for name, step in doc[table].items():
            if not 0 < len(name.encode()) < 16 or not name.replace("_", "").isalnum():
                raise ValueError(f"bad name {name}")
            p.open = [name]
            ms = step.get("ms") if isinstance(step, dict) else None
            own = doc["parts"].get("head." + name)
            p.headless, p.bare = table != "wear" and own is None, False
            i = p.build(step["draw"] if ms or table == "wear" else step)
            if own is not None:
                i = p.join("parallel", [i, p.build(own)])
            if table == "wear":
                if p.info[i][0] != 1 or p.info[i][4] > WEAR_SHAPES or name in doc["faces"] or name in doc["scenes"]:
                    p.fail(f"to wear: it moves, has more than {WEAR_SHAPES} shapes, or a name in use")
                wear.append(struct.pack("<3H", len(names), *(map(day, step["days"]) if "days" in step else (0, 0))))
            ms = ms or (p.info[i][0] if p.info[i][0] > 1 else 1000)   # one that stands still: a second
            if (ms % p.info[i][0] if ms > p.info[i][0] else ms <= 0) or ms % 10 or ms > 60000:
                p.fail(f"a round of {ms} ms")
            if p.info[i][1]:
                p.fail("a track, not a drawing")
            names.append(struct.pack("<16sHH", name.encode(), i, p.bare << 15 | ms // 10 << 1 | (table == "faces")))
    if len(p.colors) > COLORS:
        raise ValueError("too many colours")
    colors = b"".join(struct.pack("<H", rgb565(doc["colors"][name])) for name in p.colors)
    keys = b"".join(struct.pack("<H4h", *k) for k in p.keys)
    return (b"SGV1\xff\x05" + struct.pack("<5H", len(names), len(wear), len(p.colors), len(p.nodes), len(p.keys)) + b"".join(names) + b"".join(wear) + colors
            + b"".join(p.nodes) + keys), p


if __name__ == "__main__":
    small = "--deflate" in sys.argv[1:2] and bool(sys.argv.pop(1))
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    here = Path(__file__).resolve().parent.parent / "faces"
    data, p = pack(load(sys.argv[2:] or [here]))
    packed = zlib.compressobj(9, zlib.DEFLATED, -15)
    out = b"SGVZ" + struct.pack("<I", len(data)) + packed.compress(data) + packed.flush() if small else data
    Path(sys.argv[1]).write_bytes(out)
    print(f"{sys.argv[1]}: {len(out)} bytes, {len(data)} unpacked, {len(p.nodes)} nodes, {len(p.keys)} keys, deepest {max(i[2] for i in p.info)}, "
          f"most work {max(i[3] for i in p.info)}, most shapes {max(i[4] for i in p.info)}")
