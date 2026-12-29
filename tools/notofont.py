#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["fonttools==4.68.0", "cffsubr==0.4.0"]
# ///
"""Make the fonts in ui/fonts from the upstream files ui/fonts/sources.toml names, checked by
their sha256 and kept in build/fonts. Each font is cut down to the characters of its sets
without hinting, which the renderer does not use. A variable font is first pinned to one
instance, or its axes are limited to a range. A font given a family is renamed to it: an instance
is named after its family alone rather than the default instance of its axes.

  tools/notofont.py [NotoSansThai-Regular.ttf...]
"""

import hashlib, io, os, sys, tomllib, urllib.request, zipfile
import cffsubr
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

ROOT = os.path.join(os.path.dirname(__file__), "..")
FONTS = os.path.join(ROOT, "ui/fonts")
CACHE = os.path.join(ROOT, "build/fonts")


def span(first, last):
    return set(range(first, last + 1))


def codec(encoding, first_row, last_row):
    """The characters of rows first_row to last_row of a double-byte EUC character set."""
    chars = set()
    for row in range(first_row, last_row + 1):
        for cell in range(0xA1, 0xFF):
            try:
                text = bytes([row, cell]).decode(encoding)
            except UnicodeDecodeError:
                continue
            chars.update(map(ord, text))
    return chars


# Tab, line feed and carriage return, which upstream maps to empty glyphs.
CONTROLS = {0x09, 0x0A, 0x0D}
# Unicode blocks, by name as the Unicode standard has them.
LATIN = CONTROLS | span(0x20, 0x7E) | span(0xA0, 0x24F) | span(0x2B0, 0x2FF)
COMBINING = span(0x300, 0x36F)
GREEK = span(0x370, 0x3FF)
CYRILLIC = span(0x400, 0x52F)
LATIN_ADDITIONAL = span(0x1E00, 0x1EFF)
PUNCTUATION = span(0x2000, 0x206F) | span(0x2070, 0x209F) | span(0x20A0, 0x20CF)
LETTERLIKE = span(0x2100, 0x214F) | span(0x2150, 0x218F)
ARROWS = span(0x2190, 0x21FF) | span(0x27F0, 0x27FF) | span(0x2900, 0x297F)
MATH = span(0x2200, 0x22FF)
TECHNICAL = span(0x2300, 0x23FF)
ENCLOSED = span(0x2460, 0x24FF)
BOXES = span(0x2500, 0x257F) | span(0x2580, 0x259F)
GEOMETRIC = span(0x25A0, 0x25FF)
MISC_SYMBOLS = span(0x2600, 0x26FF) | span(0x2700, 0x27BF) | span(0x2B00, 0x2BFF)
LIGATURES = span(0xFB00, 0xFB06)
SPECIALS = span(0xFFF0, 0xFFFF)
CJK_PUNCTUATION = span(0x3000, 0x303F) | span(0xFF00, 0xFFEF)
KANA = span(0x3040, 0x309F) | span(0x30A0, 0x30FF) | span(0x31F0, 0x31FF)
HANGUL_JAMO = span(0x3130, 0x318F)
# What shaping a complex script asks of its font beyond the script's own block.
JOINERS = {0x200C, 0x200D, 0x25CC}

# Text in the languages written in Latin, Greek or Cyrillic today, Vietnamese included.
TEXT = LATIN | COMBINING | GREEK | CYRILLIC | LATIN_ADDITIONAL | PUNCTUATION
TEXT |= LETTERLIKE | ARROWS | MATH | GEOMETRIC | LIGATURES | SPECIALS
ARABIC = span(0x600, 0x6FF) | span(0x750, 0x77F) | span(0xFB50, 0xFDFF) | span(0xFE70, 0xFEFF)
SYMBOLS = ARROWS | MATH | TECHNICAL | ENCLOSED | BOXES | GEOMETRIC | MISC_SYMBOLS | LETTERLIKE

SETS = {
    "text": TEXT,
    # The day, the month, and AM or PM on the digital watchface.
    "date": set(map(ord, "0123456789 JanFebMrApyulgSeOctNovDAMP")),
    # The time, its units and AM or PM.
    "time": CONTROLS | set(map(ord, "0123456789: hmsAMP")),
    # The hanzi of GB 2312 level 1 and the kanji of JIS X 0208 level 1, with the kana.
    "cjk": codec("gb2312", 0xB0, 0xD7) | codec("euc_jp", 0xB0, 0xCF) | KANA | CJK_PUNCTUATION,
    # The 2350 syllables of KS X 1001.
    "hangul": codec("euc_kr", 0xB0, 0xC8) | HANGUL_JAMO | CJK_PUNCTUATION,
    "arabic": ARABIC | JOINERS,
    "hebrew": span(0x590, 0x5FF) | span(0xFB1D, 0xFB4F) | JOINERS,
    "thai": span(0xE00, 0xE7F) | JOINERS,
    "devanagari": span(0x900, 0x97F) | span(0xA8E0, 0xA8FF) | JOINERS,
    "math": MATH,
    "symbols": SYMBOLS,
}


# The copyright, the family, style, full and PostScript names, the license and its address, and the
# family and style again for a family of more than four fonts.
NAMES = [0, 1, 2, 4, 6, 13, 14, 16, 17]
# What only vertical text, formulas and font menus use.
UNUSED_TABLES = ["vhea", "vmtx", "VORG", "BASE", "MATH", "STAT", "gasp"]
UNUSED_FEATURES = {"vert", "vrt2", "vkrn", "vpal", "vhal", "valt", "vkna"}


def fetch(source, member):
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, source["sha256"])
    if os.path.exists(path):
        with open(path, "rb") as f:
            data = f.read()
    else:
        print(f"fetching {source['url']}")
        with urllib.request.urlopen(source["url"]) as response:
            data = response.read()
    if hashlib.sha256(data).hexdigest() != source["sha256"]:
        sys.exit(f"{source['url']}: sha256 differs from sources.toml")
    if not os.path.exists(path):
        with open(path, "wb") as f:
            f.write(data)
    if member:
        with zipfile.ZipFile(path) as archive:
            return TTFont(io.BytesIO(archive.read(member)), recalcTimestamp=False)
    return TTFont(path, recalcTimestamp=False)


def rename(font, family):
    names = font["name"]
    ps = family.replace(" ", "") + "-Regular"
    for nid in (16, 17):
        names.removeNames(nameID=nid)
    for rec in names.names:
        if rec.nameID in (1, 4):
            rec.string = family
        elif rec.nameID == 2:
            rec.string = "Regular"
        elif rec.nameID == 6:
            rec.string = ps


def ligature_chars(font):
    """The characters of the font's sequences, such as those of emoji."""
    glyphs = set()
    for lookup in font["GSUB"].table.LookupList.Lookup:
        for table in lookup.SubTable:
            table = getattr(table, "ExtSubTable", table)
            for first, ligatures in getattr(table, "ligatures", {}).items():
                glyphs.add(first)
                glyphs.update(*(ligature.Component for ligature in ligatures))
    return {char for char, glyph in font.getBestCmap().items() if glyph in glyphs}


def make(entry, sources, earlier):
    font = fetch(sources[entry["source"]], entry.get("member"))
    if "fvar" in font:
        axes = {
            tag: tuple(limit) if isinstance(limit, list) else limit
            for tag, limit in entry["axes"].items()
        }
        font = instancer.instantiateVariableFont(font, axes)
    if "fvar" in font:
        font["fvar"].instances = []
        # The subsetter needs an entry for glyphs that do not vary, which only a saved font has.
        saved = io.BytesIO()
        font.save(saved)
        font = TTFont(saved, recalcTimestamp=False)
    opts = subset.Options()
    opts.name_IDs = NAMES
    opts.name_languages = ["*"]
    opts.hinting = False
    opts.drop_tables += UNUSED_TABLES
    opts.layout_features = [tag for tag in opts.layout_features if tag not in UNUSED_FEATURES]
    opts.notdef_outline = True
    sub = subset.Subsetter(opts)
    wanted = set()
    for name in entry["chars"]:
        wanted |= set(font.getBestCmap()) if name == "all" else SETS[name]
    for file in earlier:
        wanted -= (
            set(TTFont(os.path.join(FONTS, file)).getBestCmap()) - JOINERS - ligature_chars(font)
        )
    sub.populate(unicodes=wanted)
    sub.subset(font)
    if "family" in entry:
        rename(font, entry["family"])
    if "CFF " in font:
        cffsubr.subroutinize(font)
    out = os.path.join(FONTS, entry["file"])
    font.save(out)
    names = font["name"]
    print(
        f"{entry['file']}: {names.getDebugName(1)} {font['OS/2'].usWeightClass}, "
        f"{len(font.getBestCmap())} characters, {os.path.getsize(out)} bytes"
    )


with open(os.path.join(FONTS, "sources.toml"), "rb") as f:
    manifest = tomllib.load(f)
only = set(sys.argv[1:])
earlier = ["NotoSans[wdth,wght].ttf"]
for entry in manifest["font"]:
    fallback = entry.get("fallback", False)
    if not only or entry["file"] in only:
        make(entry, manifest["source"], earlier if fallback else [])
    if fallback:
        earlier.append(entry["file"])
