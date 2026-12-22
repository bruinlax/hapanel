# Third-party code and data

hapanel's own source is under the MIT licence in `LICENSE`. These parts come from others and keep their own licences.

## In this repository

### main/panel_init.h: JD9165 panel start-up table

The display controller's initialisation sequence for the JC1070P470C's 7" panel was taken from Tessera
(MIT licence):

```
MIT License

Copyright (c) 2026 catorendal-a11y

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### main/ov02c10_regs.h, and the colour matrix in main/camera_ae.c: OV02C10 camera sensor

The sensor's start-up registers for 1288 x 728 and its colour correction matrix, from the OV02C10 driver proposed to
espressif/esp-video-components in pull request 46 (fork csvke/esp-video-components, commit
ed9f3ddc8bff764b02a0b7c22dd7179b99bdb6a3, not merged). Copyright 2024 Espressif Systems (Shanghai) CO LTD, Apache License 2.0
(https://www.apache.org/licenses/LICENSE-2.0). Changed: the layout of the table, and the matrix is adapted to the white
balance. The rest of the driver is not used.

### main/minimp3.h: MP3 decoder

`minimp3.h` from https://github.com/lieff/minimp3 at commit 8e80fbdd10970cdb93afc9d0f7ce6631537ee787, unchanged
(SHA-256 4cad6217a2aacbe0a0b3daef92832dc8b3c9157fead653b22d8e725708fb49a1). Dedicated to the public domain under
CC0 1.0 Universal (https://creativecommons.org/publicdomain/zero/1.0/). `main/mp3_stream.c` compiles it with
`MINIMP3_ONLY_MP3`.

### main/fonts/mdi_28.c, mdi_36.c, mdi_96.c, main/mdi_names.h: Material Design Icons

Glyphs from the `@mdi/font` 7.4.47 webfont by Pictogrammers, converted with `lv_font_conv` by
`tools/make_fonts.sh` (mdi_28: the dashboard icons listed in `tools/dash_icons.txt`). The fonts are distributed under the Apache License 2.0
(https://www.apache.org/licenses/LICENSE-2.0); see https://pictogrammers.com/docs/general/license/.

### main/fonts/clock_font.h, main/fonts/date_font.h: Inter

The clock's digits (Inter SemiBold, 200 px) and date (Inter Display Light, 28 px), by Rasmus Andersson, converted to
LVGL bitmap fonts. Inter is distributed under the SIL Open Font License 1.1 (https://openfontlicense.org).

## Downloaded at build time (ESP-IDF component manager, versions in `dependencies.lock`)

| Component | Licence |
|---|---|
| ESP-IDF 6.1 | Apache 2.0 |
| lvgl/lvgl | MIT |
| espressif/esp_lvgl_port, esp_lcd_jd9165, esp_lcd_touch, esp_lcd_touch_gt911, ip101 | Apache 2.0 |
| espressif/esp_hosted, esp_wifi_remote, eppp_link, wifi_remote_over_eppp, esp_serial_slave_link | Apache 2.0 |
| espressif/esp_codec_dev, esp_websocket_client, cmake_utilities, mqtt, mdns | Apache 2.0 |
| espressif/cjson | MIT |
| espressif/esp-sr (WakeNet and its "Jarvis" model), esp-dl, dl_fft | Espressif MIT licence (esp-dl: MIT) |
| MicroLink 2.3.0 with three patches, in `components/microlink` (Tailscale; linked in, idle until turned on; `patches/README.md` there says what is changed) | MIT; its bundled WireGuard engine (wireguard-lwip) BSD-3-Clause |

The Espressif MIT licence allows use only on Espressif chips, which is what this firmware runs on. The WakeNet model
is linked into the firmware image, so a published binary carries it under that licence.
