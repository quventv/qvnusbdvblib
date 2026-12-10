#!/usr/bin/env python3
"""Draws the banner of a release: one SVG for each version, in the language of the header drawing.

The banner is a strip of 1280 by 220 units made like ``docs/assets/header.svg``: the grey field of a television test card
with its grid, the black and white strips at the edges, and the bars of the project. The version is large in Bricolage
Grotesque ExtraBold on a black plate; the name of the project and the date are small in Bahnschrift on another. Every glyph
is outlined to a path while the file is made, so the SVG holds no font and shows the same everywhere.

The two fonts are read from the machine and never committed: Bahnschrift is not redistributable. A font is found, in this
order, by the environment variable ``QVN_FONT_BRICOLAGE`` or ``QVN_FONT_BAHNSCHRIFT`` (a path to the file), then by its file
name in the folders of the system fonts. A variable font is cut at the weight the banner asks for; a static one is used as
it is.

The output is deterministic: the same project, version and date give the same bytes.

Usage::

    python tools/release-banner.py --project qvntunerlib --version 0.5.4 --date 2026-12-09
    python tools/release-banner.py --project qvntunerlib --tags

``--tags`` makes the banner of every tag ``v<version>`` of the repository the script is run in, dated by the commit the tag
names, into ``docs/assets/releases/v<version>.svg``. Requires ``fontTools`` (``pip install fonttools brotli``).
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

WIDTH = 1280
HEIGHT = 220
STRIP = 18
SQUARE = 40
GRID_STEP = 45
GRID_FIRST = 9
FIELD = "#5f5f5f"
GRID = "#e6e6e6"
PLATE_TOP = 46
PLATE_HEIGHT = HEIGHT - 2 * PLATE_TOP
PLATE_LEFT = 46
PLATE_PADDING = 30
VERSION_SIZE = 112
BARS_LEFT = 700
BARS_RIGHT = 1234
BARS_HEIGHT = 62
LABEL_SIZE = 30
LABEL_PADDING = 22
DIGITS = 1


@dataclass(frozen=True)
class Project:
    """What differs between the banners of two projects."""

    name: str
    bars: tuple[str, ...]


PROJECTS = {
    "qvntunerlib": Project("qvntunerlib", ("#c0c000", "#00c0c0", "#00c000", "#c000c0", "#c00000", "#0000c0")),
    "qvnusbdvblib": Project("qvnusbdvblib", ("#adadad", "#919191", "#757575", "#595959", "#3d3d3d", "#212121")),
}

FONT_DIRECTORIES = (
    Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts",
    Path.home() / "AppData/Local/Microsoft/Windows/Fonts",
    Path.home() / ".fonts",
    Path.home() / ".local/share/fonts",
    Path("/usr/share/fonts"),
    Path("/Library/Fonts"),
    Path.home() / "Library/Fonts",
)


def find_font(variable: str, names: tuple[str, ...]) -> Path:
    """Finds a font file by the environment variable, then by file name in the folders of the system fonts."""
    given = os.environ.get(variable)
    if given:
        path = Path(given)
        if not path.is_file():
            raise SystemExit(f"{variable} names a file that does not exist: {path}")
        return path
    for directory in FONT_DIRECTORIES:
        for name in names:
            found = next(directory.rglob(name), None) if directory.is_dir() else None
            if found:
                return found
    raise SystemExit(f"No font found: set {variable} to the file, or install one of {', '.join(names)}.")


def load_font(path: Path, weight: int | None) -> TTFont:
    """Opens a font, cutting a variable one at the weight asked for."""
    font = TTFont(path)
    if "fvar" in font and weight is not None:
        font = instancer.instantiateVariableFont(font, {"wght": weight})
    return font


def number(value: float) -> str:
    """Writes a coordinate with one decimal at most, without a trailing zero, so that the output is stable."""
    text = f"{value:.{DIGITS}f}"
    return text.rstrip("0").rstrip(".") if "." in text else text


class Outline:
    """Turns a line of text into the path of its glyphs, at a size, from a font."""

    def __init__(self, font: TTFont, size: float) -> None:
        self.glyphs = font.getGlyphSet()
        self.cmap = font.getBestCmap()
        self.scale = size / font["head"].unitsPerEm

    def run(self, text: str, left: float, baseline: float) -> str:
        """Gives the path data of the text with its first glyph at `left` and its baseline at `baseline`."""
        pieces: list[str] = []
        cursor = left
        for character in text:
            glyph = self.glyphs[self._name(character)]
            pen = SVGPathPen(self.glyphs, ntos=number)
            glyph.draw(TransformPen(pen, (self.scale, 0, 0, -self.scale, cursor, baseline)))
            if pen.getCommands():
                pieces.append(pen.getCommands())
            cursor += glyph.width * self.scale
        return "".join(pieces)

    def width(self, text: str) -> float:
        """Gives the advance of the text."""
        return sum(self.glyphs[self._name(character)].width for character in text) * self.scale

    def ink(self, text: str) -> tuple[float, float, float, float]:
        """Gives the box of the ink of the text laid out from zero, with y growing downward from the baseline."""
        box = BoundsPen(self.glyphs)
        cursor = 0.0
        for character in text:
            glyph = self.glyphs[self._name(character)]
            glyph.draw(TransformPen(box, (self.scale, 0, 0, -self.scale, cursor, 0)))
            cursor += glyph.width * self.scale
        return box.bounds

    def _name(self, character: str) -> str:
        name = self.cmap.get(ord(character))
        if name is None:
            raise SystemExit(f"The font has no glyph for {character!r}.")
        return name


def rect(x: float, y: float, width: float, height: float, fill: str) -> str:
    """Writes one rectangle."""
    return f'<rect x="{number(x)}" y="{number(y)}" width="{number(width)}" height="{number(height)}" fill="{fill}"/>'


def field() -> list[str]:
    """Draws the grey field, its grid and the strips at the top and the bottom."""
    parts = [rect(0, 0, WIDTH, HEIGHT, FIELD)]
    parts += [rect(x, 0, 2, HEIGHT, GRID) for x in range(GRID_FIRST, WIDTH, GRID_STEP)]
    parts += [rect(0, y, WIDTH, 2, GRID) for y in range(-1, HEIGHT, GRID_STEP)]
    for index, x in enumerate(range(0, WIDTH + SQUARE, SQUARE)):
        fill = "#fff" if index % 2 == 0 else "#000"
        parts.append(rect(x, 0, SQUARE, STRIP, fill))
        parts.append(rect(x, HEIGHT - STRIP, SQUARE, STRIP, fill))
    return parts


def plate(x: float, y: float, width: float, height: float, path: str) -> list[str]:
    """Draws a black plate with white text outlined on it."""
    return [rect(x, y, width, height, "#000"), f'<path fill="#fff" d="{path}"/>']


def banner(project: Project, version: str, date: str, display: TTFont, label: TTFont) -> str:
    """Makes the SVG of one banner."""
    big = Outline(display, VERSION_SIZE)
    small = Outline(label, LABEL_SIZE)
    ink_left, ink_top, ink_right, ink_bottom = big.ink(version)
    plate_width = (ink_right - ink_left) + 2 * PLATE_PADDING
    baseline = PLATE_TOP + (PLATE_HEIGHT - (ink_bottom - ink_top)) / 2 - ink_top
    version_path = big.run(version, PLATE_LEFT + PLATE_PADDING - ink_left, baseline)

    bar_width = (BARS_RIGHT - BARS_LEFT) / len(project.bars)
    label_top = PLATE_TOP + BARS_HEIGHT
    label_height = PLATE_HEIGHT - BARS_HEIGHT
    _, name_top, _, name_bottom = small.ink(project.name)
    label_baseline = label_top + (label_height - (name_bottom - name_top)) / 2 - name_top
    name_path = small.run(project.name, BARS_LEFT + LABEL_PADDING, label_baseline)
    date_path = small.run(date, BARS_RIGHT - LABEL_PADDING - small.width(date), label_baseline)

    parts = field()
    parts += plate(PLATE_LEFT, PLATE_TOP, plate_width, PLATE_HEIGHT, version_path)
    parts += [rect(BARS_LEFT + index * bar_width, PLATE_TOP, bar_width, BARS_HEIGHT, colour) for index, colour in enumerate(project.bars)]
    parts += plate(BARS_LEFT, label_top, BARS_RIGHT - BARS_LEFT, label_height, name_path + date_path)
    label = f"Television test card of {project.name} {version}, {date}"
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{HEIGHT}" viewBox="0 0 {WIDTH} {HEIGHT}" role="img" aria-label="{label}">'
        f'<clipPath id="card"><rect width="{WIDTH}" height="{HEIGHT}" rx="6"/></clipPath><g clip-path="url(#card)">{"".join(parts)}</g></svg>\n'
    )


def tags() -> list[tuple[str, str]]:
    """Lists the version and the date of every tag `v<version>` of the repository, oldest first."""
    listed = subprocess.run(["git", "tag", "--list", "v*", "--sort=creatordate"], capture_output=True, text=True, check=True).stdout.split()
    found = []
    for tag in listed:
        if not re.fullmatch(r"v\d+\.\d+\.\d+", tag):
            continue
        date = subprocess.run(["git", "log", "-1", "--format=%cs", tag], capture_output=True, text=True, check=True).stdout.strip()
        found.append((tag[1:], date))
    return found


def main(arguments: list[str]) -> int:
    """Reads the command line and writes the banners."""
    parser = argparse.ArgumentParser(description="Draws the banner of a release.")
    parser.add_argument("--project", required=True, choices=sorted(PROJECTS))
    parser.add_argument("--version", help="the version, such as 0.5.4")
    parser.add_argument("--date", help="the date of the release, such as 2026-12-09")
    parser.add_argument("--tags", action="store_true", help="make the banner of every tag v<version> of the repository")
    parser.add_argument("--output", type=Path, help="the file to write for one version; the default is docs/assets/releases/v<version>.svg")
    given = parser.parse_args(arguments)
    if given.tags == bool(given.version):
        parser.error("name either --version and --date, or --tags")
    if given.version and not (given.date and re.fullmatch(r"\d+\.\d+\.\d+", given.version) and re.fullmatch(r"\d{4}-\d{2}-\d{2}", given.date)):
        parser.error("--version is like 0.5.4 and --date like 2026-12-09")
    display = load_font(find_font("QVN_FONT_BRICOLAGE", ("BricolageGrotesque-ExtraBold.ttf", "BricolageGrotesque[opsz,wdth,wght].ttf")), 800)
    label = load_font(find_font("QVN_FONT_BAHNSCHRIFT", ("bahnschrift.ttf",)), None)
    project = PROJECTS[given.project]
    versions = tags() if given.tags else [(given.version, given.date)]
    for version, date in versions:
        target = given.output if given.output and not given.tags else Path("docs/assets/releases") / f"v{version}.svg"
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(banner(project, version, date, display, label), encoding="utf-8", newline="\n")
        print(f"{target} ({project.name} {version}, {date})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))