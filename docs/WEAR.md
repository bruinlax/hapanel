# What the mascot wears

A Santa hat from 1 to 26 December, a party hat on 31 December and 1 January. One picture each, put on every face and
every movement: no animation is drawn again.

**Settings > Dashboard > The mascot wears**: Automatic (the default), Off, or one of them on any day. Automatic goes by the
panel's own date and time zone, and is nothing while the date is not known. For an assistant: `AGENT WEAR auto|off|<name>`, and
`"wear"` in `AGENT STATE` (`set`, what he has on `now`, and the `names`); the MCP tool is `mascot_wear`.

## Another one

Add it to `"wear"` in `faces/60-wear.json`. Nothing else: Settings, Automatic, the commands and the tool take it from there.

```json
"witch_hat": {"days": ["10-24", "10-31"], "draw": {"face_x": -9, "draw": [ ...shapes... ]}}
```

`tools/pack_faces.py` describes the shapes, the measures and the limits (at the end of its description). `"face_x": -9` lets it
turn a little less than his face when he walks. If two have the same day, the first is worn. Then look at it on every face, and walking:

    test/preview/wear.sh /tmp/all.png witch_hat
    BODY=walk FACING=1 SIZE="230 260 0.9" test/preview/wear.sh /tmp/right.png witch_hat hello amber
    test/preview/run.sh /tmp/day.mp4 "0:connect,100:day=1031,9000:message,14000:end"

A picture framed in red reaches the top of the smallest picture he is drawn in: make it lower.

## How it stays on

He is a ball, so the top of his head is known at every moment: the body's scene moves the ball, and the hat with it. The
face adds how far the head is tilted. `pack_faces.py` marks that place in each face by itself, just before the eyes: the hat
is over the ball, whatever its colour, and under the eyes and brows, so it can never cover them; what passes in front
of his face passes in front of the hat. Between two faces the tilt goes from one to the other.

By hand, where that is not right: `{"head": true}` in a face marks the place. A part named `head.FACE`, in any file of the pack, is
used instead of what is in that face: `"head.my_face": {"head": "bare"}` for one that brings a hat of its own (while he
wears one, it plays only when asked for by name), or
`{"roll": track, "draw": {"head": true}}` for another tilt.
