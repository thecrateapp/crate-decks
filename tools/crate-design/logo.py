#!/usr/bin/env python3
"""Draws the Decks mark and the application icons made from it.

The mark is Crate's regular hexagon cut by the shape of the bass handoff, half
a cosine from one side to the other (src/crate/smartmix/curves.h): the upper
half solid, the lower half an outline at the width of Crate's own line. The
favicon cut has a heavier line and a wider cut, for 32 px and below.

    logo.py          writes res/crate-design/logo/, the scalable app icon and
                     the two logo templates of the skin (run generate.py
                     after it)
    logo.py --check  fails if a written file differs from what this draws
    logo.py --png    also renders the PNG app icons and, under
                     res/crate-design/logo/export/, the variants the Crate apps
                     ship besides them: tray, web, maskable and iOS (needs
                     rsvg-convert). packaging/wix/make_images.py then makes the
                     ICO; macOS' icns is made from the PNGs by the build.

Everything is plain filled paths in Crate's 1052 x 1120 box, so that any
renderer draws the same mark. Colours come from res/crate-design/tokens.json.
"""

import argparse
import json
import math
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
LOGO_DIR = ROOT / "res/crate-design/logo"
TEMPLATE_DIR = ROOT / "tools/crate-design/templates"
ICON_DIR = ROOT / "res/images/icons"
APP_ID = "app.cratemusic.decks"

WIDTH, HEIGHT = 1052, 1120
# Crate's mark is a regular hexagon centred on y = 588.3 whose rounded top
# touches y = 0; SCALE fits the whole rounded silhouette in the box.
SCALE = HEIGHT / 1176.6
# Crate's line, and the corner its outer arcs meet the sides at
CRATE_LINE = 102
CRATE_CORNER = 71 * SCALE


def fit(point):
    return (
        526 + (point[0] - 525.95) * SCALE,
        560 + (point[1] - 588.3) * SCALE,
    )


def cubic(a, b, c, d, steps=16):
    return [
        tuple(
            (1 - t) ** 3 * a[k]
            + 3 * (1 - t) ** 2 * t * b[k]
            + 3 * (1 - t) * t**2 * c[k]
            + t**3 * d[k]
            for k in (0, 1)
        )
        for t in (i / steps for i in range(steps + 1))
    ]


def flip(point):
    return (point[0], 1176.6 - point[1])


# The outer corners as Crate draws them (app/ui/public/assets/logo.svg),
# clockwise from the top; the lower ones mirror them.
_TOP = cubic((464.4, 16.5), (483.5, 5.5), (504.7, 0), (525.9, 0))[:-1] + cubic(
    (525.9, 0), (547.2, 0), (568.4, 5.5), (587.4, 16.5)
)
_RIGHT = cubic(
    (990.4, 249.2), (1028.4, 271.1), (1051.9, 311.7), (1051.9, 355.6)
)
_LEFT = cubic((0, 355.6), (0, 311.7), (23.4, 271.1), (61.4, 249.2))
HEXAGON = [
    fit(p)
    for p in _TOP
    + _RIGHT
    + [flip(p) for p in _RIGHT[::-1]]
    + [flip(p) for p in _TOP[::-1]]
    + [flip(p) for p in _LEFT[::-1]]
    + _LEFT
]
VERTICES = [
    fit(p)
    for p in [
        (525.95, -19.06),
        (1051.9, 284.6),
        (1051.9, 892),
        (525.95, 1195.66),
        (0, 892),
        (0, 284.6),
    ]
]


def rounded(points, radius, steps=10):
    """The convex polygon with every corner turned into a small arc."""
    out = []
    for index, corner in enumerate(points):

        def toward(other):
            distance = math.dist(corner, other)
            return tuple(
                corner[k] + (other[k] - corner[k]) * radius / distance
                for k in (0, 1)
            )

        start, end = toward(points[index - 1]), toward(
            points[(index + 1) % len(points)]
        )
        out += [
            tuple(
                (1 - t) ** 2 * start[k]
                + 2 * (1 - t) * t * corner[k]
                + t**2 * end[k]
                for k in (0, 1)
            )
            for t in (j / steps for j in range(steps + 1))
        ]
    return out


def inset(points, width):
    """The convex polygon (clockwise on screen), its edges moved inwards."""
    lines = []
    for index, a in enumerate(points):
        b = points[(index + 1) % len(points)]
        distance = math.dist(a, b)
        ux, uy = (b[0] - a[0]) / distance, (b[1] - a[1]) / distance
        lines.append(((a[0] - uy * width, a[1] + ux * width), (ux, uy)))
    out = []
    for index in range(len(points)):
        (p, u), (q, v) = lines[index - 1], lines[index]
        t = ((q[0] - p[0]) * v[1] - (q[1] - p[1]) * v[0]) / (
            u[0] * v[1] - u[1] * v[0]
        )
        out.append((p[0] + u[0] * t, p[1] + u[1] * t))
    return out


def handoff(x0, x1, y0, y1):
    """Half a cosine from (x0, y0) to (x1, y1), flat outside."""

    def height(x):
        t = min(1.0, max(0.0, (x - x0) / (x1 - x0)))
        return y0 + (y1 - y0) * (0.5 - 0.5 * math.cos(math.pi * t))

    coarse = [(2.0 * i, height(2.0 * i)) for i in range(-130, 660)]
    fine = [coarse[0]]
    for a, b in zip(coarse, coarse[1:]):
        steps = max(1, int(math.dist(a, b) // 2))
        for step in range(1, steps + 1):
            x = a[0] + (b[0] - a[0]) * step / steps
            fine.append((x, height(x)))
    return fine


def offset(curve, side, gap):
    """The parallel curve gap/2 above (side -1) or below (+1), without the
    loops a tight bend makes."""
    half = gap / 2
    reach = int(half // 80) + 1
    cells = {}
    for point in curve:
        cells.setdefault(
            (int(point[0] // 80), int(point[1] // 80)), []
        ).append(point)

    def near(q):
        cx, cy = int(q[0] // 80), int(q[1] // 80)
        return any(
            math.dist(q, p) < half - 0.6
            for dx in range(-reach, reach + 1)
            for dy in range(-reach, reach + 1)
            for p in cells.get((cx + dx, cy + dy), [])
        )

    out = []
    for index in range(1, len(curve) - 1):
        (ax, ay), (bx, by) = curve[index - 1], curve[index + 1]
        length = math.hypot(bx - ax, by - ay)
        q = (
            curve[index][0] - side * (by - ay) / length * half,
            curve[index][1] + side * (bx - ax) / length * half,
        )
        if not near(q):
            out.append(q)
    return out


def clip(subject, window):
    """Sutherland-Hodgman: the part of `subject` inside the convex `window`."""
    for index, a in enumerate(window):
        b = window[(index + 1) % len(window)]

        def inside(p):
            return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (
                p[0] - a[0]
            ) >= 0

        def cross(p, q):
            dx, dy, ex, ey = q[0] - p[0], q[1] - p[1], b[0] - a[0], b[1] - a[1]
            t = (ex * (a[1] - p[1]) - ey * (a[0] - p[0])) / (ex * dy - ey * dx)
            return (p[0] + t * dx, p[1] + t * dy)

        result = []
        for j, q in enumerate(subject):
            p = subject[j - 1]
            if inside(q):
                if not inside(p):
                    result.append(cross(p, q))
                result.append(q)
            elif inside(p):
                result.append(cross(p, q))
        subject = result
    return subject


def piece(curve, side, gap, window):
    """The part of the window above (side -1) or below (+1) the cut."""
    edge = offset(curve, side, gap)
    if side < 0:
        return clip([(-300, -400), (1350, -400)] + edge[::-1], window)
    return clip(edge + [(1350, 1500), (-300, 1500)], window)


def simplify(points, tolerance=0.35):
    """Ramer-Douglas-Peucker."""
    if len(points) < 3:
        return points
    a, b = points[0], points[-1]
    length = math.dist(a, b) or 1.0
    distances = [
        abs((b[0] - a[0]) * (a[1] - p[1]) - (a[0] - p[0]) * (b[1] - a[1]))
        / length
        for p in points[1:-1]
    ]
    farthest = max(range(len(distances)), key=distances.__getitem__) + 1
    if distances[farthest - 1] <= tolerance:
        return [a, b]
    return simplify(points[: farthest + 1], tolerance)[:-1] + simplify(
        points[farthest:], tolerance
    )


def turn(a, vertex, b):
    """How far the outline turns at `vertex`, in degrees."""
    angle = math.degrees(
        math.atan2(b[1] - vertex[1], b[0] - vertex[0])
        - math.atan2(vertex[1] - a[1], vertex[0] - a[0])
    )
    return abs((angle + 180) % 360 - 180)


def fillet(ring, radius, sharp=25, steps=8):
    """The ring with every sharp corner (the clip's and the offset's) turned
    into a quadratic arc reaching `radius` along the outline on each side."""
    points = [
        q
        for index, q in enumerate(ring)
        if math.dist(q, ring[index - 1]) > 2.5
    ]
    count = len(points)
    corners = [
        i
        for i in range(count)
        if turn(points[i - 1], points[i], points[(i + 1) % count]) > sharp
    ]
    if not corners:
        return points

    def walk(corner, step, other):
        """The point `radius` along the outline from a corner, no further than
        halfway to the next one, and the number of vertices passed."""
        total, index = 0.0, corner
        while True:
            total += math.dist(points[index], points[(index + step) % count])
            index = (index + step) % count
            if index == other:
                break
        left, index, passed, at = (
            min(radius, total / 2),
            corner,
            0,
            points[corner],
        )
        while True:
            following = points[(index + step) % count]
            distance = math.dist(at, following)
            if distance >= left:
                return (
                    tuple(
                        at[k] + (following[k] - at[k]) * left / distance
                        for k in (0, 1)
                    ),
                    passed,
                )
            left -= distance
            at, index, passed = following, (index + step) % count, passed + 1

    out = []
    for number, corner in enumerate(corners):
        previous, following = (
            corners[number - 1],
            corners[(number + 1) % len(corners)],
        )
        start, behind = walk(corner, -1, previous)
        end, _ = walk(corner, 1, following)
        _, ahead = walk(previous, 1, corner)
        between = (
            (corner - previous) % count - 1 if len(corners) > 1 else count - 1
        )
        out += [
            points[(previous + 1 + m) % count]
            for m in range(ahead, between - behind)
        ]
        vertex = points[corner]
        out += [
            tuple(
                (1 - t) ** 2 * start[k]
                + 2 * (1 - t) * t * vertex[k]
                + t**2 * end[k]
                for k in (0, 1)
            )
            for t in (m / steps for m in range(steps + 1))
        ]
    return out


def path(polygon, radius=36):
    half = len(polygon) // 2
    ring = (
        simplify(polygon[: half + 1])[:-1]
        + simplify(polygon[half:] + [polygon[0]])[:-1]
    )
    return (
        "M"
        + "L".join(f"{x:.1f},{y:.1f}" for x, y in fillet(ring, radius))
        + "Z"
    )


def mark_paths(line, gap, drop):
    """The solid upper half and the outlined lower half (its two rings)."""
    x0 = min(p[0] for p in HEXAGON)
    x1 = max(p[0] for p in HEXAGON)
    curve = handoff(x0, x1, 560 + drop / 2, 560 - drop / 2)
    # The inner corners share their centre with Crate's outer ones, at its line
    corner = CRATE_CORNER / math.tan(math.pi / 6)
    inner = rounded(
        inset(VERTICES, line),
        max(6.0, (corner - CRATE_LINE) * math.tan(math.pi / 6)),
    )
    solid = path(piece(curve, -1, gap, HEXAGON))
    ring = path(piece(curve, 1, gap, HEXAGON))
    hole = path(piece(curve, 1, gap + 2 * line, inner), 12)
    return solid, ring + hole


# line: the width of the outline; gap: the cut; drop: how far the curve falls
CUTS = {
    "decks-logo.svg": {"line": CRATE_LINE, "gap": 122, "drop": 300},
    "decks-favicon.svg": {"line": 150, "gap": 150, "drop": 270},
}


def tokens():
    values = json.loads((ROOT / "res/crate-design/tokens.json").read_text())[
        "tokens"
    ]["color"]
    return {name: values[name]["value"] for name in ("logoStart", "logoEnd")}


def gradient(name, colors=None):
    colors = colors or tokens()
    return (
        f'<linearGradient id="{name}" x1="227" y1="-47" x2="816" y2="1205"'
        ' gradientUnits="userSpaceOnUse">'
        f'<stop offset="0" stop-color="{colors["logoStart"]}"/>'
        f'<stop offset="1" stop-color="{colors["logoEnd"]}"/></linearGradient>'
    )


def shapes(cut, fill):
    solid, outlined = mark_paths(**CUTS[cut])
    return (
        f'<path fill="url(#{fill})" d="{solid}"/>\n'
        f'<path fill="url(#{fill})" fill-rule="evenodd" d="{outlined}"/>'
    )


def svg_document(size, body):
    """An SVG of `size` (width, height) around `body`."""
    width, height = size
    return (
        '<svg xmlns="http://www.w3.org/2000/svg"'
        f' viewBox="0 0 {width} {height}"'
        f' width="{width}" height="{height}" fill="none">\n{body}\n</svg>\n'
    )


def placed(x, y, scale, body):
    return (
        f'<g transform="translate({x:.2f} {y:.2f}) scale({scale:.5f})">\n'
        f"{body}\n</g>"
    )


def mark_svg(cut, colors=None):
    body = f"<defs>{gradient('g1', colors)}</defs>\n{shapes(cut, 'g1')}"
    return svg_document((WIDTH, HEIGHT), body)


def skin_template(cut):
    """The mark as a template of the skin: generate.py fills in the colours."""
    note = (
        "<!-- The Decks mark, written by tools/crate-design/logo.py: do not\n"
        "     edit. Template for tools/crate-design/generate.py. -->\n"
    )
    placeholders = {
        name: "{{" + name + "}}" for name in ("logoStart", "logoEnd")
    }
    return note + mark_svg(cut, placeholders)


# The tile of the desktop icon, in a 512 px square: the same one as the Crate
# apps', so that Decks sits at their size in a dock.
TILE = "\n".join(
    [
        "<defs>",
        '<linearGradient id="base" x1="0" y1="0" x2="0" y2="1">'
        '<stop offset="0" stop-color="#0d1f31"/>'
        '<stop offset="1" stop-color="#070c16"/></linearGradient>',
        '<radialGradient id="glow" cx="386" cy="96" r="330"'
        ' gradientUnits="userSpaceOnUse">'
        '<stop offset="0" stop-color="#1190b8"/>'
        '<stop offset="0.45" stop-color="#10688a" stop-opacity="0.65"/>'
        '<stop offset="1" stop-color="#10405a" stop-opacity="0"/>'
        "</radialGradient>",
        "{mark}",
        "</defs>",
        '<rect x="39" y="39" width="434" height="434" rx="100"'
        ' fill="url(#base)"/>',
        '<rect x="39" y="39" width="434" height="434" rx="100"'
        ' fill="url(#glow)"/>',
        '<rect x="63.5" y="63.5" width="385" height="385" rx="76"'
        ' stroke="#ffffff" stroke-opacity="0.08"/>',
    ]
)
# The mark's height on the tile; larger for the small icons, to keep it legible
TILE_MARK, SMALL_TILE_MARK = 278, 330


def tile_svg(cut, height):
    scale = height / HEIGHT
    x, y = 256 - WIDTH * scale / 2, 256 - height / 2
    mark = placed(x, y, scale, shapes(cut, "g1"))
    tile = TILE.format(mark=gradient("g1"))
    return svg_document((512, 512), f"{tile}\n{mark}")


def outputs():
    return {
        LOGO_DIR / "decks-logo.svg": mark_svg("decks-logo.svg"),
        LOGO_DIR / "decks-favicon.svg": mark_svg("decks-favicon.svg"),
        ICON_DIR
        / "scalable/apps"
        / f"{APP_ID}.svg": tile_svg("decks-logo.svg", TILE_MARK),
        TEMPLATE_DIR / "decks-logo.svg.in": skin_template("decks-logo.svg"),
        TEMPLATE_DIR
        / "decks-logo-small.svg.in": skin_template("decks-favicon.svg"),
    }


def stale():
    """The written files that differ from what this script draws."""
    return [
        str(target.relative_to(ROOT))
        for target, text in outputs().items()
        if not target.is_file() or target.read_text() != text
    ]


def square_svg(cut, size, share, background=None, flat=None):
    """The bare mark centred in a square, `share` of its height."""
    height = size * share
    scale = height / HEIGHT
    x, y = (size - WIDTH * scale) / 2, (size - height) / 2
    body = shapes(cut, "g1")
    if flat:
        body = body.replace('fill="url(#g1)"', f'fill="{flat}"')
    parts = [f"<defs>{gradient('g1')}</defs>"]
    if background:
        parts.append(
            f'<rect width="{size}" height="{size}" fill="{background}"/>'
        )
    parts.append(placed(x, y, scale, body))
    return svg_document((size, size), "\n".join(parts))


def exports():
    """The variants the desktop app has no place for: (name, size, SVG)."""
    values = json.loads((ROOT / "res/crate-design/tokens.json").read_text())[
        "tokens"
    ]["color"]
    night = values["bgApp"]["value"]
    full, small = "decks-logo.svg", "decks-favicon.svg"
    return [
        ("tray-color", 32, square_svg(small, 32, 23 / 32)),
        ("tray-template", 32, square_svg(small, 32, 23 / 32, flat="#ffffff")),
        ("favicon-32", 32, square_svg(small, 32, 1)),
        ("icon-192", 192, square_svg(full, 192, 0.75, night)),
        ("icon-512", 512, square_svg(full, 512, 0.75, night)),
        ("icon-maskable-192", 192, square_svg(full, 192, 0.6, night)),
        ("icon-maskable-512", 512, square_svg(full, 512, 0.6, night)),
        ("ios-appicon-1024", 1024, square_svg(full, 1024, 0.8, night)),
    ]


def render(svg, size, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["rsvg-convert", "-w", str(size), "-h", str(size), "-o", str(target)],
        input=svg.encode(),
        check=True,
    )


def render_pngs():
    small = tile_svg("decks-favicon.svg", SMALL_TILE_MARK)
    full = tile_svg("decks-logo.svg", TILE_MARK)
    for size in (16, 32, 64, 128, 256, 512, 1024):
        render(
            small if size <= 32 else full,
            size,
            ICON_DIR / f"{size}x{size}/apps/{APP_ID}.png",
        )
    for name, size, svg in exports():
        render(svg, size, LOGO_DIR / "export" / f"{name}.png")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--png", action="store_true")
    arguments = parser.parse_args(argv)
    if arguments.check:
        differing = stale()
        for name in differing:
            print(f"{name}: not what logo.py draws", file=sys.stderr)
        return 1 if differing else 0
    for target, text in outputs().items():
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text)
    if arguments.png:
        render_pngs()
    return 0


if __name__ == "__main__":
    sys.exit(main())
