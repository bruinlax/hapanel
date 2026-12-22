# syntax=docker/dockerfile:1.7
# Whole-board emulation for hapanel: Espressif's esp-emu runs the ESP32-P4 (ROM, bootloader, app, MIPI-DSI, I2C, I2S,
# SDIO) next to an emulated ESP32-C6 running esp_hosted's own slave firmware, built from the esp_hosted component the
# app locks. Build context `hosted` = <build>/managed_components/espressif__esp_hosted/slave (see run.py).
# Downloads are pinned by SHA-256.

FROM espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c AS c6
SHELL ["/bin/bash", "-c"]
COPY --from=hosted . /slave
RUN . "$IDF_PATH/export.sh" >/dev/null && cd /slave && { idf.py set-target esp32c6 && idf.py build; } >/tmp/build.log 2>&1 \
 || { tail -40 /tmp/build.log; exit 1; }; cd /slave/build && python -m esptool --chip esp32c6 merge-bin -o merged_flash.bin @flash_args

FROM python:3.12.8
# esp-emu v1.3.0 (https://github.com/espressif/esp-emulator/releases/tag/v1.3.0)
ADD --checksum=sha256:b4b7a4b5b02aae918514518d9163852ec54b4b4fcf40ded7e9d51e04801feac2 \
    https://github.com/espressif/esp-emulator/releases/download/v1.3.0/esp-emu-1.3.0-x86_64-unknown-linux-gnu.tar.gz /tmp/esp-emu.tgz
# its source at ffc7cb8f, for the co-simulation tool that captures the display (tools/cosim-tcp.py dsi-view)
ADD --checksum=sha256:da653afa9f430ecc2a2a679c9854917165fd1fe04f7c1a07c38402c5b2951410 \
    https://codeload.github.com/espressif/esp-emulator/tar.gz/ffc7cb8f4dfc354a423102861589b8679e5774fc /tmp/esp-emu-src.tgz
RUN mkdir -p /opt/esp-emu /opt/esp-emu-src \
 && tar -xzf /tmp/esp-emu.tgz -C /opt/esp-emu --strip-components=1 \
 && tar -xzf /tmp/esp-emu-src.tgz -C /opt/esp-emu-src --strip-components=1 \
 && ln -s /opt/esp-emu/esp-emu /usr/local/bin/esp-emu && rm /tmp/esp-emu.tgz /tmp/esp-emu-src.tgz \
 && pip install --no-cache-dir esptool==5.1.0 pillow==11.1.0 cryptography==44.0.0
COPY --from=c6 /slave/build/merged_flash.bin /slave/build/network_adapter.elf /opt/c6/
