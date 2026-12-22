"""Markdown as the panel draws it: headings, bullets, **bold** and plain lines, in the characters its fonts have
(ASCII, the degree sign and the bullet). Everything else is turned into the nearest of those."""
import re, unicodedata

SAME = {"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"', "\u2013": "-", "\u2014": "-", "\u2212": "-",
        "\u2026": "...", "\u00a0": " ", "\u2192": "->", "\u2190": "<-", "\u00d7": "x", "\u2713": "[ok]", "\u2705": "[ok]",
        "\u274c": "[x]", "\u26a0": "[!]", "\u20ac": "EUR ", "\u00a3": "GBP ", "\u00df": "ss", "\u00e6": "ae", "\u00f8": "o"}
KEEP = "\u2022\u00b0"
TEXT_MAX, TITLE_MAX = 4000, 80


def plain(s):
    out = []
    for c in s:
        c = SAME.get(c, c)
        for d in (c if c in KEEP else unicodedata.normalize("NFKD", c)):
            if d == "\n" or " " <= d <= "~" or d in KEEP:
                out.append(d)
            elif d == "\t":
                out.append("    ")
    return "".join(out)


def _line(line):
    line = re.sub(r"!\[([^\]]*)\]\([^)]*\)", r"\1", line)
    line = re.sub(r"\[([^\]]+)\]\(([^)\s]+)[^)]*\)", lambda m: m[1] if m[1] == m[2] else f"{m[1]} ({m[2]})", line)
    line = re.sub(r"<([^<>]*)>", r"(\1)", line)   # the panel drops what looks like an HTML tag
    line = re.sub(r"(?<![*\w])\*([^*\s][^*]*)\*(?![*\w])", r"\1", line)
    return line.replace("`", "")


def markdown(md):
    out, code = [], False
    for line in plain(md).split("\n"):
        if line.lstrip().startswith("```"):
            code = not code
            continue
        if not code and re.fullmatch(r"\s*\|?[\s:|-]*-[\s:|-]*\|[\s:|-]*", line):
            continue   # the rule under a table's header
        if not code and line.strip().startswith("|"):
            line = "  \u2022  ".join(c.strip() for c in line.strip().strip("|").split("|"))
        out.append(_line(line) if not code else re.sub(r"<([^<>]*)>", r"(\1)", line))
    return cut("\n".join(out).strip(), TEXT_MAX)


def cut(s, limit):
    b = s.encode()
    return s if len(b) <= limit else b[:limit - 4].decode(errors="ignore") + " ..."


def one_line(s, limit=TITLE_MAX):
    return cut(" ".join(plain(s).split()), limit)
