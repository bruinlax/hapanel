# Updating a display over the USB cable, keeping its settings

A display takes network updates only when they are signed with the key its firmware was built with. One that runs a build
made with another key refuses yours. This changes it over the cable once: your build goes into the slot that is not
running, and the boot choice points at it. Wi-Fi, keys and settings (NVS), the bootloader, the partition table and the
running firmware are not touched, and the running firmware stays as the way back. Afterwards your signed network updates
work.

`E` below is `esptool --chip esp32p4 --port PORT`, version 5.7.0: with 5.1.0, writing to a real board (chip revision 3.2)
stopped with "Write timeout". If several boards are connected, name the port by its serial
number and check the MAC before each write.

```
E read-mac
E read-flash 0x10000 0x1000 table.bin
E read-flash 0x18000 0x2000 otadata-before.bin        # keep it: it is the way back over the cable
tools/cable_slot.py table.bin otadata-before.bin dist/hapanel-vX.Y.Z.bin
```

`cable_slot.py` stops if the layout is not hapanel's, if the display runs from its factory slot, or if the running firmware
has not confirmed itself. Otherwise it prints two addresses, APP and CHOICE, and writes `otadata-new.bin`:

```
E write-flash APP dist/hapanel-vX.Y.Z.bin             # the plain image, not -signed or -flash
E verify-flash APP dist/hapanel-vX.Y.Z.bin
E --after no-reset write-flash CHOICE otadata-new.bin # only after the image verified
E verify-flash CHOICE otadata-new.bin                 # restarts into the new firmware
```

`--after no-reset` matters: without it the display starts the new firmware between the two commands, and the second one
restarts it before it has confirmed itself, which counts as a failed update. For the same reason, do not run esptool
again until it has confirmed.

The display restarts into the new firmware, which has to confirm itself as after a network update (one minute, or once
Home Assistant and its dashboard are there); if it does not, the bootloader goes back by itself. Do not restart it, or send
`GOBACK`, before `STATUS` says `"ota_state":"valid"`:
an image that is restarted before that counts as failed, and the bootloader never picks it again. When both slots have
failed that way, it starts the factory slot.

To go back: `GOBACK` on the console (`tools/update.py goback --serial PORT`). If the firmware does not answer:
`E write-flash 0x18000 otadata-before.bin`.

Proven by the emulator's `cable` scenario, which runs these commands against the emulated chip's download mode.
