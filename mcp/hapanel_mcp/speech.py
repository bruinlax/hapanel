"""Speech on this computer: words to a WAV, a WAV to words, and the chime. Nothing here sends audio anywhere, unless
the owner's own command does."""
import io, math, os, shlex, shutil, struct, subprocess, sys, tempfile, wave
from pathlib import Path


def wav_bytes(pcm, rate=16000):
    b = io.BytesIO()
    with wave.open(b, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate); w.writeframes(pcm)
    return b.getvalue()


def chime(rate=16000):
    out = []
    for hz in (659, 880):
        n = rate // 5
        out += [int(9000 * min(1, t / 160) * math.exp(-4 * t / n) * math.sin(2 * math.pi * hz * t / rate)) for t in range(n)]
    return wav_bytes(struct.pack(f"<{len(out)}h", *out), rate)


def _run(command, wav, text=None, timeout=120):
    args = [a.replace("{wav}", str(wav)) for a in shlex.split(command)]
    p = subprocess.run(args, input=text if text is not None else "", capture_output=True, text=True, timeout=timeout)
    if p.returncode:
        raise RuntimeError(f"{args[0]} failed: {p.stderr.strip()[-200:]}")
    return p.stdout.strip()


def tts_command():
    """HAPANEL_TTS_COMMAND: reads the words on stdin and writes {wav} (16-bit PCM)."""
    return os.environ.get("HAPANEL_TTS_COMMAND", "")


def fallback_tts_command():
    if e := shutil.which("espeak-ng"):
        return f"{shlex.quote(e)} --stdin -w {{wav}}"
    if sys.platform == "darwin" and (e := shutil.which("say")):   # a Mac's own voice
        return f"{e} -f - -o {{wav}} --file-format=WAVE --data-format=LEI16@22050"
    return ""


def synthesize(command, text):
    with tempfile.TemporaryDirectory(prefix="hapanel-") as d:
        wav = Path(d) / "say.wav"
        _run(command, wav, text)
        return wav.read_bytes()


_model = None
# Samples, not a file: faster-whisper 1.2 cannot open files with the newest PyAV ("metadata_errors").
_WHISPER = ("import sys,wave,numpy as n;from faster_whisper import WhisperModel;"
            "a=n.frombuffer(wave.open(sys.argv[2]).readframes(10**9),n.int16).astype(n.float32)/32768;"
            "m=WhisperModel(sys.argv[1],device='cpu',compute_type='int8');"
            "print(' '.join(s.text.strip() for s in m.transcribe(a)[0]).strip())")


def _whisper_with_uv(pcm):
    """faster-whisper in a process of its own, which uv installs on first use (HAPANEL_WHISPER=auto): the MCP server
    itself starts at once. None when that was not asked for or there is no uv."""
    uv = shutil.which("uv")
    if os.environ.get("HAPANEL_WHISPER") != "auto" or not uv:
        return None
    with tempfile.TemporaryDirectory(prefix="hapanel-") as d:
        wav = Path(d) / "heard.wav"
        wav.write_bytes(wav_bytes(pcm))
        command = shlex.join([uv, "run", "--no-project", "--quiet", "--python", "3.12", "--with", "faster-whisper>=1.1", "python", "-c",
                              _WHISPER, os.environ.get("HAPANEL_WHISPER_MODEL", "base"), "{wav}"])
        return _run(command, wav, timeout=600)   # the first time it downloads the model


def transcribe(pcm):
    """The words, or None when this computer has no speech-to-text set up."""
    global _model
    command = os.environ.get("HAPANEL_STT_COMMAND", "")
    if command:
        with tempfile.TemporaryDirectory(prefix="hapanel-") as d:
            wav = Path(d) / "heard.wav"
            wav.write_bytes(wav_bytes(pcm))
            return _run(command, wav)
    try:
        from faster_whisper import WhisperModel
    except ImportError:
        return _whisper_with_uv(pcm)
    if _model is None:
        _model = WhisperModel(os.environ.get("HAPANEL_WHISPER_MODEL", "base"), device="cpu", compute_type="int8")
    import numpy
    segments, _ = _model.transcribe(numpy.frombuffer(pcm, numpy.int16).astype(numpy.float32) / 32768)
    return " ".join(s.text.strip() for s in segments).strip()
