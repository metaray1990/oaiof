"""Rebuild the static PDF font. Run with Python 3.12 and fonttools==4.60.1."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
from sys import argv
from urllib.request import urlopen

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

ROOT = Path(__file__).resolve().parent
REVISION = "a85815a42757630ce188fdad368c2dfc444d4773"
BASE = f"https://raw.githubusercontent.com/google/fonts/{REVISION}/ofl/notosanssc/"
SOURCE_SHA = "a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da"
LICENSE_SHA = "1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9"


def variation_sequences(font):
    return {(base, selector) for table in font["cmap"].tables if table.format == 14
            for selector, mappings in table.uvsDict.items() for base, _ in mappings}


def build(data):
    if sha256(data).hexdigest() != SOURCE_SHA:
        raise ValueError("Unexpected Noto Sans SC input")
    license_text = (ROOT / "OFL.txt").read_text(encoding="utf-8")
    if sha256(license_text.encode()).hexdigest() != LICENSE_SHA:
        raise ValueError("OFL.txt differs from the upstream license")

    font = TTFont(BytesIO(data), recalcTimestamp=False)
    chars = set(font.getBestCmap())
    sequences = variation_sequences(font)
    # The PDF writer uses horizontal glyph IDs and advances directly.
    for tag in ("BASE", "GDEF", "GPOS", "GSUB", "vhea", "vmtx", "gasp"):
        if tag in font:
            del font[tag]
    instantiateVariableFont(font, {"wght": 400}, inplace=True)
    if "STAT" in font:
        del font["STAT"]

    options = subset.Options()
    options.hinting = False
    options.notdef_outline = True
    options.name_IDs = [0, 7, 9, 10, 13, 14]
    subsetter = subset.Subsetter(options=options)
    subsetter.populate(unicodes=chars | {selector for _, selector in sequences})
    subsetter.subset(font)

    # Remove the original family, style and PostScript names in every locale.
    names = font["name"]
    names.names = [n for n in names.names if n.nameID in (0, 7, 9, 10)]
    for key, value in {
        1: "Oaiof Sans", 2: "Regular", 3: "2.004;OAIO;OaiofSans",
        4: "Oaiof Sans Regular", 5: "Version 2.004; Oaiof static 1",
        6: "OaiofSans", 13: license_text, 14: "https://openfontlicense.org/",
        16: "Oaiof Sans", 17: "Regular",
    }.items():
        names.setName(value, key, 3, 1, 0x409)
    font["OS/2"].usWeightClass = 400
    font["OS/2"].achVendID = "OAIO"
    font["post"].formatType = 3.0
    buffer = BytesIO()
    font.save(buffer)
    result = buffer.getvalue()
    check = TTFont(BytesIO(result), checkChecksums=2)
    if chars != set(check.getBestCmap()) or sequences != variation_sequences(check):
        raise ValueError("Unicode coverage changed")
    if "glyf" not in check or any(t in check for t in ("fvar", "gvar", "GSUB", "GPOS", "prep")):
        raise ValueError("Unexpected font tables")
    (ROOT / "OaiofSans.ttf").write_bytes(result)
    print(f"{len(chars)} code points, {len(sequences)} variation sequences, {len(result)} bytes")
    print(sha256(result).hexdigest())


if __name__ == "__main__":
    if len(argv) == 2:
        build(Path(argv[1]).read_bytes())
    else:
        with urlopen(BASE + "NotoSansSC%5Bwght%5D.ttf", timeout=120) as stream:
            build(stream.read())
