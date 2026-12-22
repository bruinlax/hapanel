# Live video

A tap on a camera card opens its live view: a sheet, or the whole screen (the **Full screen** button, or a tap on the
picture). The line at the top says what is shown: **Live**, **Live, 2 a second**, **A picture every 3 s**,
**Reconnecting** or **Not available**. A picture that is not live is dimmed.

Full screen shows only the picture. A tap, and nothing else, brings up three small buttons in the bottom right corner
(brightness, smaller, close); they go 1.5 seconds after the last touch, or at once with another tap on the picture. When no
picture has come for 5 seconds, a small word in that corner says so. Nothing is ever put at the top or the left, where cameras
print their name and the time.

While a live view is open the screen does not dim, sleep or show the clock. After 30 minutes without a touch it asks
"Still watching?", and a minute later it closes (Settings > Home Assistant > Keep the screen on during live video).

## What the panel can play

MJPEG only: the ESP32-P4 has a JPEG decoder in hardware, and no H.264 decoder. Home Assistant does not turn a camera's
H.264 into MJPEG by itself: for most cameras `/api/camera_proxy_stream` repeats a still picture, at most twice a second,
and for a camera with only an RTSP address it can give nothing. For real motion, add a copy of the camera for the panel.

## A copy of a camera for the panel (15 pictures a second)

In Home Assistant's `configuration.yaml`, for `camera.drive`:

```yaml
camera:
  - platform: ffmpeg
    name: Drive panel            # must become camera.drive_panel
    input: -rtsp_transport tcp -i rtsp://192.168.1.60:554/stream
    extra_arguments: -vf scale=1024:576:force_original_aspect_ratio=decrease,fps=15 -q:v 7
```

Restart Home Assistant. The panel sees the new entity by its name and uses it; nothing changes on the dashboard. ffmpeg
runs only while somebody watches. It takes about 2 to 4 Mbit/s.

For a slow link, a second copy named `camera.drive_panel_small` (for example `scale=640:360`, `fps=8`, `-q:v 9`) is used
when the link cannot carry the first. Without it the panel stays on the stream, passes pictures over and opens it again
now and then for the newest; under one picture a second it asks for still pictures, one after the other: fewer
pictures, but never old ones.

**When the video goes away.** A stream that ended is opened again at once, then every 5 seconds for two minutes, which is longer
than Home Assistant takes to start again. Otherwise (a slow link, an address that does not answer) the video is tried again after
10, 20 and 40 seconds, then once a minute. Between tries there are still pictures, about one a second when the link allows it, and
the words say **Still pictures**. The last picture stays until the next one is there.

## Other sources

On the panel's setup page, under Live video sources, one a line:

```
camera.drive=camera.drive_hd
camera.yard=http://192.168.1.50:1984/api/stream.mjpeg?src=yard
*=http://192.168.1.50:1984/api/stream.mjpeg?src={camera}
```

The address must give MJPEG with a `Content-Length` for each picture, as go2rtc does (its source must be MJPEG, for
example `ffmpeg:yard#video=mjpeg`). The panel sends no password or token there. A source that gives nothing falls back
to Home Assistant.

## Testing

`test/ha/camera.sh STATE.json` starts a Home Assistant with a moving camera, and
`HAPANEL_HA_CONTAINER=hapanel-cam-ha test/emulator/emulate.sh camera OUT STATE.json` runs the panel against it. `LIVE` on
the console gives the state, the source and the rate.
