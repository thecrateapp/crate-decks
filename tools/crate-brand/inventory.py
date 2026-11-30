#!/usr/bin/env python3
"""Inventory of the source strings that name Mixxx, for Decks' brand.

Decks shows nothing of Mixxx (design D2). The brand layer
(src/crate/brand/) rewrites at run time every translatable string that names
Mixxx, so Mixxx's sources stay as they are. res/crate-brand/mixxx-strings.json
lists those strings and how each one is branded:

- "rule": the generic rule of crate::brandText() (Mixxx -> Decks);
- "text": a curated English text ("es": its Spanish), where the rule would
  say something false, such as "Decks versions before 1.11";
- "keep": left as it is, with the reason ("why"): the credits in About (D2).

It also lists the hard-coded literals that name Mixxx and are allowed to stay
("why": an identifier, a log line that the log handler brands...). Anything
visible must be translatable or patched instead; a literal that Decks
shows through crate::brandText() can carry the text to show instead
("shown", and its Spanish "es").

Our own code says nothing of Mixxx either (plan BR2): "own" lists each line of
Decks' own files (OWN_PATHS) that still names Mixxx or one of its
files, with the reason it must ("why"), such as an object name that the
inherited code selects. The brand layer and its tests name Mixxx on purpose
and are left out (OWN_EXEMPT).

The application was called "Crate Decks" until Diego named it Decks
(2026-11-15). Nothing the user reads says the old name any more: --check also
fails on a string of the sources, a .ts translation, a curated text or a line
of our own files that says it. It only stays as the name of the folders the
application created ("~/.cache/Crate/Crate Decks", crate::kDataFolderName).

This tool rescans the sources and rewrites the inventory, keeping the
decisions already made. With --check it changes nothing and fails when the
inventory is out of date, as after a merge from Mixxx that adds a string:
review the new entries, then run it without --check.

Standard library only.
"""

import argparse
import json
import os
import re
import sys
import xml.etree.ElementTree as ET

REPO = os.path.dirname(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
)
INVENTORY = os.path.join("res", "crate-brand", "mixxx-strings.json")

# "Mixxx" as a word the user reads: not in a file name, a path, a URL, an
# e-mail or a longer word (mixxxdb.sqlite, ~/.mixxx, mixxx.org, MixxxControl,
# MiniMixxx, mixxx-devel@). A capital "Mixxx-" starts a compound word, as in
# Finnish "Mixxx-yhteisö". For the literals of the sources, which are English,
# it is stricter than kNamesMixxx in brandtext.cpp, which also brands the name
# glued to other scripts in translations ("启动Mixxx时").
NAMES_MIXXX = re.compile(
    r"(?<![\w./\\@:])(?:Mixxx|MIXXX|mixxx(?!-))(?![\w@]|[./\\:]+\w)"
)
# Any form of the name, for translatable strings: "MixxxControl" in an error
# dialog is a Mixxx term the user reads, even if the rule leaves it alone.
MENTIONS_MIXXX = re.compile(r"mixxx", re.IGNORECASE)

TR_CALL = re.compile(r"(?<![\w])(?:tr|qsTr|QT_TR_NOOP|QT_TR_N_NOOP)\(\s*$")
TRANSLATE_CALL = re.compile(
    r"(?<![\w])(?:translate|QT_TRANSLATE_NOOP|QT_TRANSLATE_NOOP3"
    r"|QT_TRANSLATE_N_NOOP)\(\s*$"
)
# Decks' own code, resources and tools (AGENTS.md 5.2)
OWN_PATHS = (
    "src/crate",
    "src/library/crateserver",
    "src/test/crate",
    "res/skins/CrateDecks",
    "res/crate-design",
    "res/crate.qrc",
    "res/linux/app.cratemusic.decks.desktop",
    "res/linux/app.cratemusic.decks.metainfo.xml",
    "packaging/deb",
    "tools/crate-design",
    "tools/crate-stems",
)
# Files of our own that name Mixxx on purpose: the brand layer finds and
# rewrites the inherited text that names Mixxx, and its tests feed it that
# text.
OWN_EXEMPT = (
    "src/crate/brand/",
    "src/test/crate/brandtest.cpp",
    "src/test/crate/brandingtest.cpp",
    "src/test/crate/brandvisibletest.cpp",
    "src/test/crate/helplinkstest.cpp",
    "src/test/crate/visiblestringstest.cpp",
)
# Files that the open stems pull requests (ST5.PR2, #28 and #29) edit: their
# wording waits for those to merge, so that neither side conflicts with the
# other (plan BR2, BR2.PR5 removes this list).
OWN_PENDING = (
    "src/crate/stems/",
    "src/test/crate/stem",
    "src/test/crate/data/stems/",
    "tools/crate-stems/",
    "src/crate/cache/audiocache.cpp",
    "src/crate/cache/audiocache.h",
    "src/crate/cache/audiocacheindex.h",
    "src/crate/client/cratecapabilities.cpp",
    "src/crate/client/cratecapabilities.h",
    "src/crate/cratepreferences.cpp",
    "src/crate/cratepreferences.h",
    "src/crate/crateservers.cpp",
    "src/crate/db/crateserverschema.cpp",
    "src/crate/ui/crateprefsections.cpp",
    "src/crate/ui/crateprefsections.h",
    "src/library/crateserver/crateserverfeature.cpp",
    "src/library/crateserver/crateserverfeature.h",
    "src/test/crate/audiocache_test.cpp",
    "src/test/crate/cratecapabilities_test.cpp",
    "src/test/crate/crateserverfeature_test.cpp",
    "src/test/crate/crateserverschema_test.cpp",
    "src/test/crate/dlgprefcrate_test.cpp",
    "src/test/crate/wavwriter.h",
)
# Binary files, which hold no text to read
OWN_BINARY_SUFFIXES = (
    ".png",
    ".jpg",
    ".ico",
    ".ttf",
    ".otf",
    ".woff2",
    ".mp3",
    ".mp4",
    ".flac",
    ".wav",
    ".ogg",
    ".m4a",
    ".opus",
    ".sqlite",
    ".onnx",
    ".qm",
)
# Mixxx's names for the files and the folder of its settings
MIXXX_FILES = re.compile(
    r"(?<![\w.-])(?:mixxxd[bp]\.sqlite|mixxx\.cfg|mixxx\.log"
    r"|~/\.mixxx(?![\w.-]))",
    re.IGNORECASE,
)

# The application's name before it was called Decks, but as a folder of a
# path ("~/.cache/Crate/Crate Decks"); a line that names kDataFolderName
# defines or explains that folder.
OLD_NAME = re.compile(r"(?<![/\w])Crate Decks")
OLD_NAME_KEPT = re.compile(r"kDataFolderName")
TRANSLATIONS = os.path.join("res", "translations")

SOURCE_SUFFIXES = (".cpp", ".h", ".mm")
QML_SUFFIXES = (".qml", ".js")

ESCAPES = {
    "n": "\n",
    "t": "\t",
    "r": "\r",
    '"': '"',
    "'": "'",
    "\\": "\\",
    "?": "?",
    "a": "\a",
    "b": "\b",
    "f": "\f",
    "v": "\v",
}


def unescape(body):
    """The text of a C++ string literal's body."""
    out = []
    i = 0
    while i < len(body):
        c = body[i]
        if c != "\\" or i + 1 >= len(body):
            out.append(c)
            i += 1
            continue
        n = body[i + 1]
        if n in ESCAPES:
            out.append(ESCAPES[n])
            i += 2
        elif n == "u" or n == "U":
            width = 4 if n == "u" else 8
            out.append(chr(int(body[i + 2 : i + 2 + width], 16)))
            i += 2 + width
        elif n == "x":
            m = re.match(r"[0-9a-fA-F]+", body[i + 2 :])
            out.append(chr(int(m.group(0), 16)))
            i += 2 + len(m.group(0))
        elif n in "01234567":
            m = re.match(r"[0-7]{1,3}", body[i + 1 :])
            out.append(chr(int(m.group(0), 8)))
            i += 1 + len(m.group(0))
        else:
            out.append(n)
            i += 2
    return "".join(out)


def tokens(source):
    """Splits C++ (or QML/JS) into ("code", text) and ("string", text) tokens.

    Comments become a space; character literals stay code."""
    result = []
    code = []
    i = 0
    length = len(source)

    def flush():
        if code:
            result.append(("code", "".join(code)))
            code.clear()

    while i < length:
        c = source[i]
        if source.startswith("//", i):
            end = source.find("\n", i)
            i = length if end < 0 else end
            code.append(" ")
        elif source.startswith("/*", i):
            end = source.find("*/", i + 2)
            i = length if end < 0 else end + 2
            code.append(" ")
        elif (
            c == "R"
            and source.startswith('R"', i)
            and (i == 0 or not source[i - 1].isalnum())
        ):
            open_paren = source.find("(", i + 2)
            delimiter = source[i + 2 : open_paren]
            close = source.find(")" + delimiter + '"', open_paren)
            flush()
            result.append(("string", source[open_paren + 1 : close]))
            i = close + len(delimiter) + 2
        elif c == '"':
            j = i + 1
            while j < length and source[j] != '"':
                j += 2 if source[j] == "\\" else 1
            flush()
            result.append(("string", unescape(source[i + 1 : j])))
            i = j + 1
        elif c == "'" and not (i > 0 and source[i - 1].isdigit()):
            j = i + 1
            while j < length and source[j] != "'" and source[j] != "\n":
                j += 2 if source[j] == "\\" else 1
            code.append(source[i : j + 1])
            i = j + 1
        else:
            code.append(c)
            i += 1
    flush()
    return result


def literal_groups(source):
    """Adjacent string literals joined, each with the code before it."""
    groups = []
    current = None
    before = ""
    for kind, text in tokens(source):
        if kind == "string":
            if current is not None and not before.strip():
                current["text"] += text
            else:
                current = {"text": text, "before": before}
                groups.append(current)
            before = ""
        else:
            if current is not None and text.strip():
                current = None
            before = text if current is None else before + text
    return groups


def scan_code(source):
    """The translatable sources and the other literals of one C++/QML file."""
    translatable = []
    others = []
    groups = literal_groups(source)
    for index, group in enumerate(groups):
        before = group["before"]
        if TR_CALL.search(before):
            translatable.append(group["text"])
            continue
        if TRANSLATE_CALL.search(before):
            continue  # the context
        if (
            index > 0
            and re.fullmatch(r"\s*,\s*", before)
            and TRANSLATE_CALL.search(groups[index - 1]["before"])
        ):
            translatable.append(group["text"])
            continue
        others.append(group["text"])
    return translatable, others


def scan_ui(path):
    """The translatable strings of a Qt Designer form."""
    strings = []
    try:
        root = ET.parse(path).getroot()
    except ET.ParseError:
        return strings
    for element in root.iter("string"):
        if element.get("notr") != "true" and element.text:
            strings.append(element.text)
    return strings


def walk(repo, top, suffixes, skip=()):
    for root, dirs, files in os.walk(os.path.join(repo, top)):
        rel_root = os.path.relpath(root, repo).replace(os.sep, "/")
        dirs[:] = sorted(d for d in dirs if f"{rel_root}/{d}" not in skip)
        for name in sorted(files):
            if name.endswith(suffixes):
                yield os.path.join(root, name), f"{rel_root}/{name}"


def scan(repo):
    """What names Mixxx in `repo`: {source: files} and [(file, literal)]."""
    strings = {}
    literals = set()

    def add(text, rel):
        strings.setdefault(text, set()).add(rel)

    # The tests and the brand layer itself name Mixxx on purpose
    skip = ("src/test", "src/crate/brand")
    for path, rel in walk(repo, "src", SOURCE_SUFFIXES + (".ui",), skip=skip):
        if rel.endswith(".ui"):
            for text in scan_ui(path):
                if MENTIONS_MIXXX.search(text):
                    add(text, rel)
            continue
        with open(path, encoding="utf-8", errors="replace") as handle:
            translatable, others = scan_code(handle.read())
        for text in translatable:
            if MENTIONS_MIXXX.search(text):
                add(text, rel)
        for text in others:
            if NAMES_MIXXX.search(text):
                literals.add((rel, text))
    for path, rel in walk(repo, os.path.join("res", "qml"), QML_SUFFIXES):
        with open(path, encoding="utf-8", errors="replace") as handle:
            translatable, _ = scan_code(handle.read())
        for text in translatable:
            if MENTIONS_MIXXX.search(text):
                add(text, rel)
    return strings, sorted(literals)


def is_own(rel):
    """Whether `rel` is a file of Decks' own code, but the brand layer's."""
    if rel.startswith(OWN_EXEMPT):
        return False
    return any(rel == top or rel.startswith(f"{top}/") for top in OWN_PATHS)


def own_files(repo):
    """(path, relative path) of every text file of our own to scan."""
    for top in OWN_PATHS:
        full = os.path.join(repo, top)
        if os.path.isfile(full):
            yield full, top
            continue
        for root, dirs, files in os.walk(full):
            rel_root = os.path.relpath(root, repo).replace(os.sep, "/")
            dirs.sort()
            for name in sorted(files):
                rel = f"{rel_root}/{name}"
                if rel.endswith(OWN_BINARY_SUFFIXES) or rel.startswith(
                    OWN_EXEMPT + OWN_PENDING
                ):
                    continue
                yield os.path.join(root, name), rel


def scan_own(repo):
    """[(file, line)] of our own code that names Mixxx or its files."""
    found = set()
    for path, rel in own_files(repo):
        try:
            with open(path, encoding="utf-8") as handle:
                text = handle.read()
        except UnicodeDecodeError:
            continue
        for line in text.splitlines():
            if NAMES_MIXXX.search(line) or MIXXX_FILES.search(line):
                found.add((rel, line.strip()))
    return sorted(found)


def scan_old_name(repo, inventory):
    """[(where, text)] that still name the application "Crate Decks"."""
    found = set()
    # The strings of the inherited sources; our own files go line by line
    # below, comments included
    own = tuple(f"{top}/" for top in OWN_PATHS) + ("src/test/",)
    for path, rel in walk(repo, "src", SOURCE_SUFFIXES + (".ui",)):
        if rel.startswith(own):
            continue
        if rel.endswith(".ui"):
            texts = scan_ui(path)
        else:
            with open(path, encoding="utf-8", errors="replace") as handle:
                translatable, others = scan_code(handle.read())
            texts = translatable + others
        for text in texts:
            if OLD_NAME.search(text):
                found.add((rel, text))
    for path, rel in walk(repo, os.path.join("res", "qml"), QML_SUFFIXES):
        with open(path, encoding="utf-8", errors="replace") as handle:
            translatable, _ = scan_code(handle.read())
        for text in translatable:
            if OLD_NAME.search(text):
                found.add((rel, text))
    # The translations of the renamed strings
    for path, rel in walk(repo, TRANSLATIONS, (".ts",)):
        try:
            root = ET.parse(path).getroot()
        except ET.ParseError:
            continue
        for element in root.iter("translation"):
            if element.text and OLD_NAME.search(element.text):
                found.add((rel, element.text))
    # Our own files, but the tests of the brand, which may quote it
    for top in OWN_PATHS:
        full = os.path.join(repo, top)
        files = (
            [(full, top)] if os.path.isfile(full) else walk(repo, top, ("",))
        )
        for path, rel in files:
            if rel.endswith(OWN_BINARY_SUFFIXES) or rel.startswith(OWN_EXEMPT):
                continue
            try:
                with open(path, encoding="utf-8") as handle:
                    lines = handle.read().splitlines()
            except (UnicodeDecodeError, FileNotFoundError):
                continue
            for line in lines:
                if OLD_NAME.search(line) and not OLD_NAME_KEPT.search(line):
                    found.add((rel, line.strip()))
    # The inventory's curated texts
    for entry in inventory.get("strings", []) + inventory.get("literals", []):
        for key in ("text", "shown", "es"):
            if entry.get(key) and OLD_NAME.search(entry[key]):
                found.add((INVENTORY, entry[key]))
    return sorted(found)


def load(path):
    if not os.path.exists(path):
        return {"strings": [], "literals": []}
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def updated(inventory, strings, literals, own=()):
    """The inventory for the scanned sources, keeping the decisions made."""
    known = {entry["source"]: entry for entry in inventory.get("strings", [])}
    new_strings = []
    for source in sorted(strings, key=lambda s: (sorted(strings[s])[0], s)):
        entry = dict(known.get(source, {"treatment": "rule"}))
        entry["source"] = source
        entry["files"] = sorted(strings[source])
        new_strings.append(
            {
                k: entry[k]
                for k in ("source", "files", "treatment", "text", "es", "why")
                if k in entry
            }
        )
    known_literals = {
        (e["file"], e["text"]): e for e in inventory.get("literals", [])
    }
    new_literals = []
    for rel, text in literals:
        entry = known_literals.get((rel, text), {"why": ""})
        literal = {"file": rel, "text": text, "why": entry.get("why", "")}
        for key in ("shown", "es"):
            if key in entry:
                literal[key] = entry[key]
        new_literals.append(literal)
    known_own = {(e["file"], e["text"]): e for e in inventory.get("own", [])}
    new_own = [
        {
            "file": rel,
            "text": text,
            "why": known_own.get((rel, text), {}).get("why", ""),
        }
        for rel, text in own
    ]
    result = {
        k: v
        for k, v in inventory.items()
        if k not in ("strings", "literals", "own")
    }
    result["strings"] = new_strings
    result["literals"] = new_literals
    result["own"] = new_own
    return result


def problems(inventory):
    """Entries that need a decision before the inventory is complete."""
    found = []
    for entry in inventory["strings"]:
        # Our own translatable strings are the text Decks shows: they name
        # Decks and its files themselves, never through the brand rule (which
        # the screenshots and anything without the BrandTranslator do not
        # apply), and no reason excuses them, OWN_PENDING or not
        for rel in entry["files"]:
            if is_own(rel):
                found.append(
                    f"our own visible text names Mixxx, {rel}: "
                    f"{entry['source']!r} (name Decks and its files)"
                )
        treatment = entry.get("treatment")
        if treatment not in ("rule", "text", "keep"):
            found.append(
                f"unknown treatment {treatment!r}: {entry['source']!r}"
            )
        if treatment == "text" and "text" not in entry:
            found.append(f"'text' without a text: {entry['source']!r}")
        if treatment == "keep" and not entry.get("why"):
            found.append(f"'keep' without a reason: {entry['source']!r}")
    for entry in inventory["literals"]:
        if not entry.get("why"):
            found.append(
                f"literal without a reason, {entry['file']}: {entry['text']!r}"
            )
    for entry in inventory.get("own", []):
        if not entry.get("why"):
            found.append(
                f"our code names Mixxx, {entry['file']}: {entry['text']!r}"
                " (reword it, or give the reason it must stay)"
            )
    return found


def dump(inventory):
    return json.dumps(inventory, indent=2, ensure_ascii=False) + "\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--repo", default=REPO)
    parser.add_argument(
        "--check", action="store_true", help="fail if out of date"
    )
    args = parser.parse_args(argv)

    path = os.path.join(args.repo, INVENTORY)
    current = load(path)
    strings, literals = scan(args.repo)
    fresh = updated(current, strings, literals, scan_own(args.repo))
    old_name = [
        f"says Crate Decks, not Decks, {rel}: {text!r}"
        for rel, text in scan_old_name(args.repo, fresh)
    ]
    if args.check:
        stale = dump(fresh) != dump(current)
        issues = problems(fresh) + old_name
        if stale:
            old = {e["source"] for e in current.get("strings", [])}
            new = {e["source"] for e in fresh["strings"]}
            old_literals = {
                (e["file"], e["text"]) for e in current.get("literals", [])
            }
            new_literals = {(e["file"], e["text"]) for e in fresh["literals"]}
            for source in sorted(new - old):
                print(f"new string naming Mixxx: {source!r}")
            for source in sorted(old - new):
                print(f"string no longer in the sources: {source!r}")
            for rel, text in sorted(new_literals - old_literals):
                print(f"new literal naming Mixxx, {rel}: {text!r}")
            for rel, text in sorted(old_literals - new_literals):
                print(f"literal no longer in the sources, {rel}: {text!r}")
            old_own = {(e["file"], e["text"]) for e in current.get("own", [])}
            new_own = {(e["file"], e["text"]) for e in fresh["own"]}
            for rel, text in sorted(new_own - old_own):
                print(f"our code names Mixxx, {rel}: {text!r}")
            for rel, text in sorted(old_own - new_own):
                print(f"no longer in our code, {rel}: {text!r}")
            print(
                f"{INVENTORY} is out of date: run "
                "tools/crate-brand/inventory.py and review it"
            )
        for issue in issues:
            print(issue)
        return 1 if stale or issues else 0
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(dump(fresh))
    for issue in problems(fresh) + old_name:
        print(issue)
    print(
        f"{len(fresh['strings'])} strings, {len(fresh['literals'])} literals,"
        f" {len(fresh['own'])} lines of our own code"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
