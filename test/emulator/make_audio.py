"""Make the microphone input for the emulator's voice scenario: a 16 kHz stereo WAV with the spoken lines in the left
slot (the board's microphone), each turn followed by silence, repeated.

    python make_audio.py OUT.wav jarvis.wav question.wav [--gap 30] [--minutes 15]
Inputs are 16 kHz mono 16-bit WAVs (test/ha/client.py speak), streamed WAVs with an unknown length included.
"""
import argparse, struct, wave


def pcm(path):
    data = open(path, "rb").read()
    assert data[:4] == b"RIFF" and data[8:12] == b"WAVE"
    i = 12
    while i + 8 <= len(data):
        cid, size = data[i:i + 4], struct.unpack("<I", data[i + 4:i + 8])[0]
        if cid == b"fmt ":
            fmt, ch, rate, _, _, bits = struct.unpack("<HHIIHH", data[i + 8:i + 24])
            assert (ch, rate, bits) == (1, 16000, 16), (ch, rate, bits)
        if cid == b"data":
            body = data[i + 8:] if size in (0, 0xFFFFFFFF) or i + 8 + size > len(data) else data[i + 8:i + 8 + size]
            return body[: len(body) // 2 * 2]
        i += 8 + size + (size & 1)
    raise SystemExit(f"{path}: no data")


def main():
    a = argparse.ArgumentParser()
    a.add_argument("out"); a.add_argument("wake"); a.add_argument("question")
    a.add_argument("--lead", type=float, default=5.0); a.add_argument("--gap", type=float, default=30.0)
    a.add_argument("--minutes", type=float, default=15.0)
    args = a.parse_args()
    silence = lambda s: b"\0\0" * int(16000 * s)
    turn = pcm(args.wake) + silence(0.5) + pcm(args.question) + silence(args.gap)
    mono = silence(args.lead)
    while len(mono) < args.minutes * 60 * 32000:
        mono += turn
    stereo = bytearray(len(mono) * 2)
    stereo[0::4], stereo[1::4] = mono[0::2], mono[1::2]
    with wave.open(args.out, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(16000); w.writeframes(bytes(stereo))


if __name__ == "__main__":
    main()
