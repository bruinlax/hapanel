"""Photos for the panel: the right way up, no larger than its screen, and nothing in the file but the picture (no GPS place,
camera or date). JPEG, PNG and what else Pillow reads; HEIC with pillow-heif."""
import io, re, unicodedata
from pathlib import Path

W, H = 1024, 600
KINDS = {".jpg", ".jpeg", ".png", ".heic", ".heif", ".webp"}
BUILTIN_BYTES, CARD_BYTES = 80_000, 200_000   # what one photo should take
CROP = 0.8   # fill the screen when at least this much of the picture stays; otherwise show all of it


def prepare(data, target=BUILTIN_BYTES):
    """The bytes of an image file -> the JPEG to send. ValueError: not a picture this can read."""
    from PIL import Image, ImageCms, ImageOps
    try:
        import pillow_heif
        pillow_heif.register_heif_opener()
    except ImportError:
        pass   # HEIC is then refused below
    try:
        im = Image.open(io.BytesIO(data))
        profile = im.info.get("icc_profile")
        im.draft("RGB", (W * 2, H * 2)) if im.format == "JPEG" else None
        im = ImageOps.exif_transpose(im)
        if im.mode in ("RGBA", "LA", "PA") or "transparency" in im.info:   # what is see-through becomes black, as the screen is
            im = im.convert("RGBA")
            im = Image.alpha_composite(Image.new("RGBA", im.size, "black"), im)
        im = im.convert("RGB")
        if profile:
            try:
                im = ImageCms.profileToProfile(im, ImageCms.ImageCmsProfile(io.BytesIO(profile)), ImageCms.createProfile("sRGB"), outputMode="RGB")
            except (ImageCms.PyCMSError, OSError, ValueError):
                pass   # an odd profile: the colours as they are
    except (OSError, ValueError, SyntaxError, Image.DecompressionBombError) as e:
        raise ValueError(f"not a picture this can read ({type(e).__name__})") from e
    w, h = im.size
    if min(w, h) < 16:
        raise ValueError("too small")
    fill, fit = max(W / w, H / h), min(W / w, H / h)
    if W * H / (w * h * fill * fill) >= CROP and fill <= 1:
        im = ImageOps.fit(im, (W, H), Image.Resampling.LANCZOS)
    elif fit < 1:
        im = im.resize((max(16, round(w * fit)), max(16, round(h * fit))), Image.Resampling.LANCZOS)
    clean = Image.new("RGB", im.size)   # a new picture: nothing the file said about itself comes along
    clean.paste(im)
    for quality in (88, 82, 75, 68, 60, 50, 40):
        out = io.BytesIO()
        clean.save(out, "JPEG", quality=quality, optimize=True, progressive=False, subsampling="4:2:0")
        if out.tell() <= target:
            break
    return out.getvalue()


def name_for(path, taken=()):
    """A name the panel takes, from a file's: letters, digits, - and _; numbered when it is taken."""
    stem = unicodedata.normalize("NFKD", Path(path).stem).encode("ascii", "ignore").decode()
    stem = re.sub(r"[^A-Za-z0-9_-]+", "-", stem).strip("-_")[:28] or "photo"
    taken, n, name = {t.lower() for t in taken}, 1, f"{stem}.jpg"
    while name.lower() in taken:
        n += 1
        name = f"{stem}-{n}.jpg"
    return name


def files(paths):
    """The picture files among these, and in these folders (their subfolders too), in order."""
    out = []
    for p in map(lambda p: Path(p).expanduser(), paths):
        if p.is_dir():
            out += sorted(f for f in p.rglob("*") if f.suffix.lower() in KINDS and f.is_file() and not any(x.startswith((".", "#", "@")) for x in f.relative_to(p).parts))
        elif p.is_file():
            out.append(p)
        else:
            raise ValueError(f"there is no {p}")
    return out
