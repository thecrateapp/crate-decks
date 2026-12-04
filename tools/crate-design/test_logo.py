"""Tests for tools/crate-design/logo.py (pytest)."""

import math
import re

import pytest

import logo

ROOT = logo.ROOT


def outlines(svg):
    """The point lists of every subpath, path by path."""
    paths = re.findall(r'<path[^>]* d="([^"]+)"', svg)
    return [
        [
            [tuple(map(float, point.split(","))) for point in ring.split("L")]
            for ring in re.findall(r"M([^MZ]+)Z", d)
        ]
        for d in paths
    ]


def turns(ring):
    for index, vertex in enumerate(ring):
        yield logo.turn(ring[index - 1], vertex, ring[(index + 1) % len(ring)])


def test_the_committed_marks_are_what_the_script_draws():
    assert logo.stale() == []


@pytest.mark.parametrize("name", ["decks-logo.svg", "decks-favicon.svg"])
def test_a_mark_is_a_solid_half_over_an_outlined_half(name):
    svg = (ROOT / "res/crate-design/logo" / name).read_text()
    assert 'viewBox="0 0 1052 1120"' in svg
    assert (
        "<mask" not in svg and "<clipPath" not in svg and "stroke" not in svg
    )
    solid, outlined = outlines(svg)
    assert len(solid) == 1
    assert len(outlined) == 2 and 'fill-rule="evenodd"' in svg


def test_the_mark_fills_its_box_and_has_no_tips():
    solid, outlined = outlines(
        (ROOT / "res/crate-design/logo/decks-logo.svg").read_text()
    )
    points = solid[0] + outlined[0]
    assert min(y for _, y in points) < 1 and max(y for _, y in points) > 1119
    # The cut leaves by the straight sides: no sharp end on either half
    for ring in (solid[0], outlined[0]):
        assert max(turns(ring)) < 45


def test_the_favicon_has_a_heavier_line_and_a_wider_cut():
    def hole_height(name):
        _, outlined = outlines(
            (ROOT / "res/crate-design/logo" / name).read_text()
        )
        ys = [y for _, y in outlined[1]]
        return max(ys) - min(ys)

    assert (
        hole_height("decks-favicon.svg") < hole_height("decks-logo.svg") - 80
    )


def test_the_colours_are_the_logo_tokens():
    tokens = logo.tokens()
    svg = (ROOT / "res/crate-design/logo/decks-logo.svg").read_text()
    assert sorted(re.findall(r"#[0-9a-f]{6}", svg)) == sorted(
        [tokens["logoStart"], tokens["logoEnd"]]
    )


@pytest.mark.parametrize("size", [16, 32, 64, 128, 256, 512, 1024])
def test_the_app_icons_are_there_at_their_size(size):
    data = (
        ROOT / f"res/images/icons/{size}x{size}/apps/app.cratemusic.decks.png"
    ).read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    assert (
        int.from_bytes(data[16:20], "big")
        == size
        == int.from_bytes(data[20:24], "big")
    )


# The same variants as the Crate apps ship (listen-desktop, listen and web)
@pytest.mark.parametrize(
    "name, size",
    [
        ("tray-color", 32),
        ("tray-template", 32),
        ("favicon-32", 32),
        ("icon-192", 192),
        ("icon-512", 512),
        ("icon-maskable-192", 192),
        ("icon-maskable-512", 512),
        ("ios-appicon-1024", 1024),
    ],
)
def test_the_exported_variants_are_there_at_their_size(name, size):
    data = (ROOT / f"res/crate-design/logo/export/{name}.png").read_bytes()
    assert (
        int.from_bytes(data[16:20], "big")
        == size
        == int.from_bytes(data[20:24], "big")
    )


def test_the_scalable_icon_draws_the_mark_on_the_tile():
    tile = (
        ROOT / "res/images/icons/scalable/apps/app.cratemusic.decks.svg"
    ).read_text()
    solid = outlines(
        (ROOT / "res/crate-design/logo/decks-logo.svg").read_text()
    )[0]
    assert "<rect" in tile
    assert f"{solid[0][0][0]:.1f},{solid[0][0][1]:.1f}" in tile
    assert math.isclose(float(re.search(r'viewBox="0 0 (\d+) ', tile)[1]), 512)


def test_the_ico_takes_its_smallest_image_from_the_16_px_icon():
    image = pytest.importorskip("PIL.Image")
    ico = image.open(ROOT / "res/images/icons/app.cratemusic.decks.ico")
    sizes = ico.info["sizes"]
    assert (16, 16) in sizes and (256, 256) in sizes
    ico.size = (16, 16)
    own = image.open(
        ROOT / "res/images/icons/16x16/apps/app.cratemusic.decks.png"
    ).convert("RGBA")
    assert ico.convert("RGBA").tobytes() == own.tobytes()


def test_the_appimage_takes_the_only_icon_file_of_its_name():
    # CPack takes the first installed file named CPACK_PACKAGE_ICON: among the
    # PNGs of every size that would be any of them, the 16 px one included
    assert (
        len(
            list((ROOT / "res/images/icons").rglob("app.cratemusic.decks.svg"))
        )
        == 1
    )
    config = (ROOT / "packaging/CPackConfig.cmake").read_text()
    assert 'set(CPACK_PACKAGE_ICON "${CPACK_CRATE_APP_ID}.svg")' in config


GENERATED = ROOT / "res/skins/CrateDecks/generated"


@pytest.mark.parametrize(
    "template, mark",
    [("decks-logo", "decks-logo"), ("decks-logo-small", "decks-favicon")],
)
def test_the_skin_logos_are_the_same_marks(template, mark):
    # the templates take their colours from the tokens;
    # the paths are the marks'
    source = (
        ROOT / f"tools/crate-design/templates/{template}.svg.in"
    ).read_text()
    assert "{{logoStart}}" in source and "{{logoEnd}}" in source
    drawn = outlines((ROOT / f"res/crate-design/logo/{mark}.svg").read_text())
    assert outlines(source) == drawn
    assert outlines((GENERATED / f"{template}.svg").read_text()) == drawn


def test_the_application_wears_decks_mark_in_its_skin():
    def rule(sheet, selector):
        text = (GENERATED / sheet).read_text()
        return text[text.index(selector + " {") :].split("}", 1)[0]

    # the toolbar is 30 px tall: the heavier cut, as the icons at 32 px
    assert "generated/decks-logo-small.svg)" in rule(
        "style.qss", "#CrateToolbarLogo"
    )
    assert "generated/decks-logo.svg)" in rule(
        "launch.qss", "#CrateSplashLogo"
    )
