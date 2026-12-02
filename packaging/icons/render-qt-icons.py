#!/usr/bin/env python3
"""Rasterise the page icons into the Qt resource.

The GTK frontend loads the SVGs from the icon theme and GTK recolours the
`-symbolic` names itself. Qt has no such recolouring, and SVG support in Qt
needs the qsvg plugin (absent from the Windows Qt base install), so the Qt
frontend gets white-on-transparent PNG masks instead: the runtime tints them
with the palette colour. Re-run this script after changing an SVG.

Needs PyGObject with Rsvg (Debian: python3-gi, gir1.2-rsvg-2.0).
"""

import pathlib

import gi

gi.require_version("Rsvg", "2.0")
gi.require_version("cairo", "1.0")

from gi.repository import Rsvg  # noqa: E402
import cairo  # noqa: E402

HERE = pathlib.Path(__file__).resolve().parent
OUT = HERE.parent.parent / "src" / "qt" / "icons"
SIZES = (16, 22, 32, 48)


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    for svg in sorted(HERE.glob("spark-*-symbolic.svg")):
        # White fill so the PNG is a pure alpha mask; the frontend tints it.
        data = svg.read_text(encoding="utf-8").replace(
            'fill="#2e3436"', 'fill="#ffffff"')
        raw = data.encode("utf-8")
        handle = Rsvg.Handle.new_from_data(raw)
        for size in SIZES:
            surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
            ctx = cairo.Context(surf)
            ctx.scale(size / 24.0, size / 24.0)
            handle.render_cairo(ctx)
            surf.write_to_png(str(OUT / f"{svg.stem}-{size}.png"))


if __name__ == "__main__":
    main()
