#!/usr/bin/env python3
"""Packs mcp/hapanel_mcp into one zip that Python can import from, for the panel to hand out (main/web.c, /hapanel_mcp.zip).
The same sources always give the same bytes: the panel puts their SHA-256 in the configuration it shows."""
import sys, zipfile
from pathlib import Path

src, out = Path(sys.argv[1]), Path(sys.argv[2])
out.parent.mkdir(parents=True, exist_ok=True)
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for f in sorted(src.glob("*.py")):
        i = zipfile.ZipInfo(f"{src.name}/{f.name}", (2020, 1, 1, 0, 0, 0))
        i.compress_type, i.external_attr = zipfile.ZIP_DEFLATED, 0o644 << 16
        z.writestr(i, f.read_bytes(), compresslevel=9)
