"""Make the microphone input for the emulator's voice scenario: a stereo WAV with the spoken lines in the left slot
(the board's microphone), each turn followed by silence, repeated. At the rate the firmware runs its codec: 48 kHz
since the speaker plays music (the default; the speech is upsampled with a windowed-sinc filter), or --rate 16000 for
older firmware.

    python make_audio.py OUT.wav jarvis.wav question.wav [--gap 30] [--minutes 15] [--rate 48000]
Inputs are 16 kHz mono 16-bit WAVs (test/ha/client.py speak), streamed WAVs with an unknown length included.
"""
import argparse, array, math, struct, wave


def upsample3(pcm16):
    """16 -> 48 kHz: a 72-tap Kaiser-windowed low-pass at 8 kHz (the firmware's decimator, run the other way)."""
    taps, cutoff, beta = 72, 8000 / 48000, 6.2
    i0 = lambda x: sum(((x / 2) ** k / math.factorial(k)) ** 2 for k in range(30))
    mid = (taps - 1) / 2
    h = []
    for i in range(taps):
        t = i - mid
        sinc = 2 * cutoff * (1 if t == 0 else math.sin(2 * math.pi * cutoff * t) / (2 * math.pi * cutoff * t))
        h.append(sinc * i0(beta * math.sqrt(max(0.0, 1 - (t / mid) ** 2))) / i0(beta))
    g = 3 / sum(h)
    h = [x * g for x in h]
    x = array.array("h", pcm16)
    out = array.array("h", bytes(2 * 3 * len(x)))
    for n in range(len(out)):            # y[n] = sum_k h[k] * up[n - k], up nonzero only every third sample
        acc, k = 0.0, n % 3
        while k < taps and (n - k) // 3 >= 0:
            j = (n - k) // 3
            if j < len(x):
                acc += h[k] * x[j]
            k += 3
        out[n] = max(-32768, min(32767, int(round(acc))))
    return out.tobytes()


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
    a.add_argument("--rate", type=int, choices=(16000, 48000), default=48000)
    args = a.parse_args()
    silence = lambda s: b"\0\0" * int(args.rate * s)
    speech = (lambda b: upsample3(b)) if args.rate == 48000 else (lambda b: b)
    turn = speech(pcm(args.wake)) + silence(0.5) + speech(pcm(args.question)) + silence(args.gap)
    mono = silence(args.lead)
    while len(mono) < args.minutes * 60 * args.rate * 2:
        mono += turn
    stereo = bytearray(len(mono) * 2)
    stereo[0::4], stereo[1::4] = mono[0::2], mono[1::2]
    with wave.open(args.out, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(args.rate); w.writeframes(bytes(stereo))


if __name__ == "__main__":
    main()
