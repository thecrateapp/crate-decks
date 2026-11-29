"""Tests for tools/crate-brand/inventory.py (pytest)."""

import json
import os
import re
import shutil
import subprocess
import xml.etree.ElementTree as ET

import pytest

import inventory

SOURCE = r"""
#include "mixxxmainwindow.h" // a file name, not a string to brand
// tr("Commented out Mixxx")
/* QObject::tr("Also commented out, Mixxx") */
void f() {
    tr("Exit Mixxx?");
    QObject::tr("Two literals that "
                "name Mixxx");
    QCoreApplication::translate("MixxxMainWindow", "Quits Mixxx");
    QT_TRANSLATE_NOOP("Ctx", "Mixxx Hotcue Colors");
    QT_TR_NOOP("Mixxx mode");
    tr("Plural Mixxx %n", "a disambiguation that names Mixxx");
    const char c = '"';
    qWarning() << "Running Mixxx";
    setName(QStringLiteral("Mixxx"));
    load("mixxxdb.sqlite", "MixxxControl", "org.mixxx.Mixxx", "mixxx::audio::SampleRate");
    tr("A \"quoted\" Mixxx\n• bullet");
    int n = 1'000;
    show(R"(Raw Mixxx)");
}
"""  # noqa: E501

UI = """<?xml version="1.0" encoding="UTF-8"?>
<ui version="4.0">
 <widget class="QLabel">
  <property name="text"><string>Mixxx mode</string></property>
  <property name="toolTip"><string notr="true">Mixxx not translated</string></property>
  <property name="whatsThis"><string>No name here</string></property>
 </widget>
</ui>
"""  # noqa: E501


def make_repo(tmp_path, source=SOURCE):
    (tmp_path / "src" / "test").mkdir(parents=True)
    (tmp_path / "src" / "main.cpp").write_text(source, encoding="utf-8")
    (tmp_path / "src" / "dlg.ui").write_text(UI, encoding="utf-8")
    (tmp_path / "src" / "test" / "skipped.cpp").write_text(
        'tr("Test Mixxx");', encoding="utf-8"
    )
    (tmp_path / "res" / "qml").mkdir(parents=True)
    (tmp_path / "res" / "qml" / "Main.qml").write_text(
        'Text { text: qsTr("QML Mixxx") }', encoding="utf-8"
    )
    return tmp_path


def test_names_mixxx_skips_file_names_urls_and_longer_words():
    for text in (
        "Exit Mixxx?",
        "Mixxx's settings",
        "MIXXX",
        "mixxx 2.4",
        "Mixxx-yhteisö",
        "(Mixxx)",
    ):
        assert inventory.NAMES_MIXXX.search(text), text
    for text in (
        "mixxxdb.sqlite",
        "~/.mixxx",
        "https://mixxx.org",
        "www.Mixxx.org",
        "org.mixxx.Mixxx",
        "MixxxControl",
        "Yaeltex MiniMixxx",
        "mixxx::audio::SampleRate",
        "mixxx-devel@lists",
        "skins:Mixxx",
    ):
        assert not inventory.NAMES_MIXXX.search(text), text


def test_scan_finds_translatable_strings(tmp_path):
    strings, _ = inventory.scan(make_repo(tmp_path))
    assert set(strings) == {
        "Exit Mixxx?",
        "Two literals that name Mixxx",
        "Quits Mixxx",
        "Mixxx Hotcue Colors",
        "Mixxx mode",
        "Plural Mixxx %n",
        'A "quoted" Mixxx\n• bullet',
        "QML Mixxx",
    }
    assert strings["Mixxx mode"] == {"src/dlg.ui", "src/main.cpp"}


def test_scan_lists_other_literals_that_name_mixxx(tmp_path):
    _, literals = inventory.scan(make_repo(tmp_path))
    assert literals == [
        ("src/main.cpp", "Mixxx"),
        ("src/main.cpp", "Raw Mixxx"),
        ("src/main.cpp", "Running Mixxx"),
        ("src/main.cpp", "a disambiguation that names Mixxx"),
    ]


def test_update_keeps_decisions_and_adds_new_strings(tmp_path):
    repo = make_repo(tmp_path)
    strings, literals = inventory.scan(repo)
    old = {
        "strings": [
            {
                "source": "Mixxx mode",
                "files": ["x"],
                "treatment": "text",
                "text": "Default mode",
            },
            {"source": "Gone Mixxx", "files": ["y"], "treatment": "rule"},
        ],
        "literals": [
            {"file": "src/main.cpp", "text": "Running Mixxx", "why": "log"}
        ],
    }
    fresh = inventory.updated(old, strings, literals)
    by_source = {e["source"]: e for e in fresh["strings"]}
    assert by_source["Mixxx mode"]["text"] == "Default mode"
    assert by_source["Mixxx mode"]["files"] == ["src/dlg.ui", "src/main.cpp"]
    assert by_source["Exit Mixxx?"]["treatment"] == "rule"
    assert "Gone Mixxx" not in by_source
    whys = {(e["file"], e["text"]): e["why"] for e in fresh["literals"]}
    assert whys[("src/main.cpp", "Running Mixxx")] == "log"
    assert whys[("src/main.cpp", "Mixxx")] == ""
    assert any(
        "literal without a reason" in p for p in inventory.problems(fresh)
    )


def test_check_fails_when_upstream_adds_a_string(tmp_path, capsys):
    repo = make_repo(tmp_path)
    assert inventory.main(["--repo", str(repo)]) == 0
    path = repo / inventory.INVENTORY
    data = json.loads(path.read_text(encoding="utf-8"))
    for literal in data["literals"]:
        literal["why"] = "test"
    path.write_text(inventory.dump(data), encoding="utf-8")
    assert inventory.main(["--repo", str(repo), "--check"]) == 0

    (repo / "src" / "new.cpp").write_text(
        'tr("New in Mixxx 2.8");', encoding="utf-8"
    )
    assert inventory.main(["--repo", str(repo), "--check"]) == 1
    assert (
        "new string naming Mixxx: 'New in Mixxx 2.8'"
        in capsys.readouterr().out
    )


OWN_SOURCE = """#include "mixxxmainwindow.h"
namespace crate {
// Upstream's library, read by MixxxMainWindow and mixxx::Logger
// Mixxx's library
/// never in mixxx.cfg
const QString kUrl = QStringLiteral("https://github.com/mixxxdj/mixxx/issues/1");
} // namespace crate
"""  # noqa: E501


def make_own_repo(tmp_path):
    repo = make_repo(tmp_path)
    (repo / "src" / "crate" / "brand").mkdir(parents=True)
    (repo / "src" / "crate" / "x.cpp").write_text(OWN_SOURCE, encoding="utf-8")
    (repo / "src" / "crate" / "brand" / "rule.cpp").write_text(
        "// Mixxx -> Decks", encoding="utf-8"
    )
    (repo / "src" / "crate" / "logo.png").write_bytes(b"\x89PNG Mixxx")
    return repo


def test_own_code_names_no_mixxx(tmp_path):
    # Plan BR2: our own code names Mixxx only where the inventory says why;
    # identifiers, include names and upstream URLs do not count, and the
    # brand layer names it on purpose
    repo = make_own_repo(tmp_path)
    assert inventory.scan_own(repo) == [
        ("src/crate/x.cpp", "// Mixxx's library"),
        ("src/crate/x.cpp", "/// never in mixxx.cfg"),
    ]


def test_check_fails_on_our_code_naming_mixxx(tmp_path, capsys):
    repo = make_own_repo(tmp_path)
    assert inventory.main(["--repo", str(repo)]) == 0
    path = repo / inventory.INVENTORY
    data = json.loads(path.read_text(encoding="utf-8"))
    for entry in data["literals"]:
        entry["why"] = "test"
    path.write_text(inventory.dump(data), encoding="utf-8")
    assert inventory.main(["--repo", str(repo), "--check"]) == 1
    out = capsys.readouterr().out
    assert (
        'our code names Mixxx, src/crate/x.cpp: "// Mixxx\'s library"' in out
    )
    assert "reword it, or give the reason it must stay" in out

    for entry in data["own"]:
        entry["why"] = "test"
    path.write_text(inventory.dump(data), encoding="utf-8")
    assert inventory.main(["--repo", str(repo), "--check"]) == 0


CRATE_PAGE = (
    "void CratePrefsSection::setup() {\n"
    "    setParagraph(pIntro,\n"
    '            tr("Sessions are kept in the system keychain; "\n'
    '               "nothing is stored in mixxx.cfg."));\n'
    "}\n"
)


def test_check_fails_on_our_visible_text_naming_mixxx(tmp_path, capsys):
    # Our own tr() strings are the text Decks shows: they name Decks and its
    # files themselves. The brand rule is for Mixxx's text; the screenshots
    # and anything without the BrandTranslator never apply it. No reason
    # excuses one, and a file of OWN_PENDING is no exception: the Crate page
    # said "nothing is stored in mixxx.cfg" (2026-11-29)
    repo = make_own_repo(tmp_path)
    assert "src/crate/ui/crateprefsections.cpp" in inventory.OWN_PENDING
    page = repo / "src" / "crate" / "ui" / "crateprefsections.cpp"
    page.parent.mkdir(parents=True)
    page.write_text(CRATE_PAGE, encoding="utf-8")
    assert inventory.main(["--repo", str(repo)]) == 0
    path = repo / inventory.INVENTORY
    data = json.loads(path.read_text(encoding="utf-8"))
    for entry in data["literals"] + data["own"]:
        entry["why"] = "test"
    for entry in data["strings"]:
        entry["why"] = "test"
    path.write_text(inventory.dump(data), encoding="utf-8")
    capsys.readouterr()

    assert inventory.main(["--repo", str(repo), "--check"]) == 1
    assert (
        "our own visible text names Mixxx, "
        "src/crate/ui/crateprefsections.cpp: 'Sessions are kept in the "
        "system keychain; nothing is stored in mixxx.cfg.'"
        in capsys.readouterr().out
    )

    page.write_text(
        CRATE_PAGE.replace("mixxx.cfg", "crate-decks.cfg"), encoding="utf-8"
    )
    assert inventory.main(["--repo", str(repo)]) == 0
    assert inventory.main(["--repo", str(repo), "--check"]) == 0


def make_old_name_repo(tmp_path):
    repo = make_own_repo(tmp_path)
    (repo / "src" / "dlgold.cpp").write_text(
        "void f() {\n"
        '    tr("Restart Crate Decks");\n'
        "    // A comment about Crate Decks is not shown\n"
        '    load(QStringLiteral("~/.cache/Crate/Crate Decks"));\n'
        "}\n",
        encoding="utf-8",
    )
    (repo / "src" / "crate" / "own.cpp").write_text(
        "// Decks shows its name\n"
        "// Crate Decks' old comment\n"
        'inline constexpr char kDataFolderName[] = "Crate Decks";\n'
        "/// ~/.cache/Crate/Crate Decks on Linux\n",
        encoding="utf-8",
    )
    (repo / "res" / "translations").mkdir(parents=True)
    (repo / "res" / "translations" / "mixxx_es.ts").write_text(
        "<TS><context><message><source>About Decks</source>"
        "<translation>Acerca de Crate Decks</translation>"
        "</message></context></TS>",
        encoding="utf-8",
    )
    return repo


def test_old_name_is_found_where_the_user_reads_it(tmp_path):
    # Diego, 2026-11-15: the application is called Decks; "Crate Decks"
    # stays only as the name of the folders it created
    repo = make_old_name_repo(tmp_path)
    inventory_data = {
        "strings": [{"source": "Exit Mixxx?", "text": "Exit Crate Decks?"}],
        "literals": [],
    }
    assert inventory.scan_old_name(repo, inventory_data) == [
        (inventory.INVENTORY, "Exit Crate Decks?"),
        ("res/translations/mixxx_es.ts", "Acerca de Crate Decks"),
        ("src/crate/own.cpp", "// Crate Decks' old comment"),
        ("src/dlgold.cpp", "Restart Crate Decks"),
    ]


def test_check_fails_on_the_old_name(tmp_path, capsys):
    repo = make_old_name_repo(tmp_path)
    assert inventory.main(["--repo", str(repo)]) == 0
    path = repo / inventory.INVENTORY
    data = json.loads(path.read_text(encoding="utf-8"))
    for key in ("literals", "own"):
        for entry in data[key]:
            entry["why"] = "test"
    path.write_text(inventory.dump(data), encoding="utf-8")
    capsys.readouterr()
    assert inventory.main(["--repo", str(repo), "--check"]) == 1
    out = capsys.readouterr().out
    assert (
        "says Crate Decks, not Decks, src/dlgold.cpp: 'Restart Crate Decks'"
        in out
    )

    (repo / "src" / "dlgold.cpp").write_text(
        'void f() { tr("Restart Decks"); }', encoding="utf-8"
    )
    (repo / "src" / "crate" / "own.cpp").write_text(
        "// Decks' comment\n", encoding="utf-8"
    )
    (repo / "res" / "translations" / "mixxx_es.ts").write_text(
        "<TS><context><message><source>About Decks</source>"
        "<translation>Acerca de Decks</translation>"
        "</message></context></TS>",
        encoding="utf-8",
    )
    assert inventory.main(["--repo", str(repo)]) == 0
    assert inventory.main(["--repo", str(repo), "--check"]) == 0


def test_inventory_of_this_repository_is_current():
    assert inventory.main(["--check"]) == 0


@pytest.mark.skipif(
    not (
        shutil.which("lupdate") or os.path.exists("/usr/lib/qt6/bin/lupdate")
    ),
    reason="needs Qt's lupdate",
)
def test_scan_agrees_with_lupdate(tmp_path):
    lupdate = shutil.which("lupdate") or "/usr/lib/qt6/bin/lupdate"
    ts = tmp_path / "all.ts"
    subprocess.run(
        [
            lupdate,
            "-silent",
            "-recursive",
            "src",
            "res/qml",
            "-extensions",
            "cpp,h,ui,qml,js",
            "-locations",
            "none",
            "-no-obsolete",
            "-ts",
            str(ts),
        ],
        cwd=inventory.REPO,
        check=True,
        capture_output=True,
    )
    expected = set()
    for message in ET.parse(ts).getroot().iter("message"):
        source = message.findtext("source") or ""
        if inventory.MENTIONS_MIXXX.search(source):
            expected.add(source)
    # lupdate also reads src/test; the inventory leaves tests out
    strings, _ = inventory.scan(inventory.REPO)
    tests_only = {s for s in expected - set(strings) if re.search(r"Test", s)}
    assert set(strings) == expected - tests_only
