#!/usr/bin/env python3
"""Makes the Windows images of Decks from its app icon and design tokens.

Writes:
- res/images/icons/app.cratemusic.decks.ico: the icon of crate-decks.exe
  (src/crate/decks.rc), its shortcuts and its entry in Installed apps;
- packaging/wix/images/decks-banner.bmp (493x58) and decks-dialog.bmp
  (493x312): the banner and the welcome image of the installer
  (CPACK_WIX_UI_BANNER, CPACK_WIX_UI_DIALOG).

WiX writes black text over the right of the welcome image and the left of
the banner, so those parts stay white. The rest takes its colours from
res/crate-design/tokens.json and its font from res/fonts.

The images are committed; run this again only when the icon or the tokens
change: python3 packaging/wix/make_images.py (needs Pillow).
"""

import json
import pathlib

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
APP_ID = "app.cratemusic.decks"
ICON = ROOT / "res/images/icons/512x512/apps" / f"{APP_ID}.png"
ICO = ROOT / "res/images/icons" / f"{APP_ID}.ico"
IMAGES = ROOT / "packaging/wix/images"
TOKENS = ROOT / "res/crate-design/tokens.json"
FONT = ROOT / "res/fonts/BricolageGrotesque-Variable.ttf"
NAME = "Decks"
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
# WiX's sizes: the banner and the welcome image, whose left panel is 164
# pixels wide.
BANNER = (493, 58)
DIALOG = (493, 312)
DIALOG_PANEL = 164
# The background WiX writes on
TEXT_BACKGROUND = (255, 255, 255)


def color(tokens, name):
    value = tokens["tokens"]["color"][name]["value"].lstrip("#")
    return tuple(int(value[i : i + 2], 16) for i in (0, 2, 4))


def icon(size):
    return Image.open(ICON).convert("RGBA").resize((size, size), Image.Resampling.LANCZOS)


def ico_image(size):
    # The smallest sizes come from the icons drawn for them, with the heavier
    # cut of the mark (tools/crate-design/logo.py)
    if size > 32:
        return icon(size)
    source = ROOT / "res/images/icons" / ("16x16" if size == 16 else "32x32") / "apps" / f"{APP_ID}.png"
    return Image.open(source).convert("RGBA").resize((size, size), Image.Resampling.LANCZOS)


def make_ico():
    images = [ico_image(size) for size in ICO_SIZES]
    images[-1].save(ICO, format="ICO", sizes=[image.size for image in images], append_images=images[:-1])


def make_banner():
    image = Image.new("RGB", BANNER, TEXT_BACKGROUND)
    size = 44
    margin = (BANNER[1] - size) // 2
    mark = icon(size)
    image.paste(mark, (BANNER[0] - size - margin, margin), mark)
    image.save(IMAGES / "decks-banner.bmp")


def make_dialog(tokens):
    image = Image.new("RGB", DIALOG, TEXT_BACKGROUND)
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, DIALOG_PANEL - 1, DIALOG[1] - 1), fill=color(tokens, "bgApp"))
    size = 96
    top = 88
    mark = icon(size)
    image.paste(mark, ((DIALOG_PANEL - size) // 2, top), mark)
    font = ImageFont.truetype(str(FONT), 26)
    try:
        font.set_variation_by_name("Bold")
    except (OSError, ValueError):
        pass  # the default instance of the variable font
    text_top = top + size + 14
    width = draw.textlength(NAME, font=font)
    draw.text(
        ((DIALOG_PANEL - width) / 2, text_top),
        NAME,
        font=font,
        fill=color(tokens, "textPrimary"),
    )
    image.save(IMAGES / "decks-dialog.bmp")


def main():
    tokens = json.loads(TOKENS.read_text(encoding="utf-8"))
    make_ico()
    make_banner()
    make_dialog(tokens)


if __name__ == "__main__":
    main()
