#!/usr/bin/env python3
"""Plan an update over the USB cable that writes only the slot not in use and the boot choice (docs/CABLE_UPDATE.md).

For a display that will not take our signed network updates (its firmware was built with another update key). NVS (Wi-Fi,
keys, settings), the running firmware, the bootloader and the partition table stay as they are.

    esptool ... read-flash 0x10000 0x1000 table.bin
    esptool ... read-flash 0x18000 0x2000 otadata-before.bin
    tools/cable_slot.py table.bin otadata-before.bin dist/hapanel-vX.Y.Z.bin

It checks the table, says which slot runs, and writes otadata-new.bin: the one 4 KB sector that selects the other slot.
The new firmware starts "new", as after a network update: if it does not confirm itself, the bootloader goes back.
Only the standard library is needed.
"""
import struct, sys, zlib
from pathlib import Path

SLOTS = {"ota_0": 0x320000, "ota_1": 0x920000}
SLOT_SIZE, OTADATA, SECTOR = 0x600000, 0x18000, 0x1000
STATES = {0: "new", 1: "pending-verify", 2: "valid", 3: "invalid", 4: "aborted", 0xFFFFFFFF: "undefined"}


def crc(seq):
    return zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF   # esp_rom_crc32_le(UINT32_MAX, seq)


def table(data):
    parts = {}
    for i in range(0, len(data) - 31, 32):
        magic, _, _, offset, size, name = struct.unpack("<HBBII16s", data[i:i + 28])
        if magic != 0x50AA:
            break
        parts[name.rstrip(b"\0").decode()] = (offset, size)
    return parts


def entries(data):
    out = []
    for i in (0, 1):
        seq, _, state, c = struct.unpack("<I20sII", data[i * SECTOR:i * SECTOR + 32])
        good = seq not in (0, 0xFFFFFFFF) and c == crc(seq) and state not in (3, 4)
        out.append((seq, state, good))
    return out


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--first":   # for tools/build.sh: a whole flash that starts ota_0
        Path(sys.argv[2]).write_bytes(struct.pack("<I20sII", 1, b"\xff" * 20, 2, crc(1)).ljust(2 * SECTOR, b"\xff"))
        return
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    tab, ota, app = (Path(p).read_bytes() for p in sys.argv[1:])
    parts = table(tab)
    want = dict(SLOTS, otadata=OTADATA)
    if any(parts.get(n, (0, 0))[0] != at for n, at in want.items()) or any(parts[n][1] != SLOT_SIZE for n in SLOTS):
        raise SystemExit(f"STOP: not hapanel's flash layout: {parts}")
    if len(ota) != 2 * SECTOR:
        raise SystemExit("STOP: otadata must be 0x2000 bytes")
    if not app or app[0] != 0xE9 or len(app) > SLOT_SIZE or app[-7:] in (b"HAPSIG1", b"GSISIG1"):
        raise SystemExit("STOP: give the plain app image (hapanel-vX.Y.Z.bin), not the -signed or -flash file")
    e = entries(ota)
    if not any(good for *_, good in e):
        raise SystemExit("STOP: no slot is selected (it runs from the factory slot, or this is not its otadata)")
    active = max((i for i in (0, 1) if e[i][2]), key=lambda i: e[i][0])
    seq, state, _ = e[active]
    if state == 1:
        raise SystemExit("STOP: the running firmware has not confirmed itself yet: wait, then read otadata again")
    running = f"ota_{(seq - 1) % 2}"
    target = "ota_1" if running == "ota_0" else "ota_0"
    new, sector = seq + 1, 1 - active
    out = Path(sys.argv[2]).with_name("otadata-new.bin")
    out.write_bytes(struct.pack("<I20sII", new, b"\xff" * 20, 0, crc(new)).ljust(SECTOR, b"\xff"))
    print(f"runs {running} (sequence {seq}, {STATES.get(state, state)}): kept, it is the way back")
    print(f"write the app to {target}: {SLOTS[target]:#x}")
    print(f"then {out} to {OTADATA + sector * SECTOR:#x} (sequence {new}: selects {target})")


if __name__ == "__main__":
    main()
