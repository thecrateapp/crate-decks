#!/usr/bin/env python3
"""Markdown tables of the STEM-G2 report from its measurements.

Reads metrics.json (metrics.py), the runs' report.json, pairs-g2.json and
dry-run.json (CrateDecksG4Render.RefinerDryRun) and prints the tables of
docs/plans/2026-12-01-stem-g2-report.md. Better and worse are G4's: beyond
SM5's noise floors (listen_metrics.SAME_WITHIN), net on SM5's four, with a
two-sided sign test. Tracks are named by the first characters of their uid.

Standard library only:
    tables.py --g2 <stem-g2 directory> > tables.md
"""

from __future__ import annotations

import argparse
import json
import math
from collections import Counter
from pathlib import Path
from statistics import mean, median
from typing import Any

SAME_WITHIN = {
    "beatClashMs": 100.0,
    "phaseErrorMsMedian": 5.0,
    "lockedShare": 0.05,
    "mixIbiCv": 0.02,
    "voiceOnVoiceMs": 480.0,
    "bassOnBassMs": 480.0,
    "stemVocalOverlapMs": 480.0,
    "stemBassOverlapMs": 480.0,
    "levelStepLuAbs": 0.5,
    "bumpLu": 0.5,
    "dipLu": 0.5,
    "maxShortTermSlopeLuPerS": 0.5,
}
HIGHER_IS_BETTER = {"lockedShare"}
LABELS = {
    "beatClashMs": "Beat clash (ms)",
    "phaseErrorMsMedian": "Phase error, median (ms)",
    "lockedShare": "Beats within 25 ms",
    "mixIbiCv": "Mix beat interval CV",
    "voiceOnVoiceMs": "Voice on voice, YAMNet (ms)",
    "bassOnBassMs": "Bass on bass (ms)",
    "stemVocalOverlapMs": "Vocal stems overlap (ms)",
    "stemBassOverlapMs": "Bass stems overlap (ms)",
    "levelStepLuAbs": "Loudness step, abs (LU)",
    "bumpLu": "Loudness bump (LU)",
    "dipLu": "Loudness dip (LU)",
    "maxShortTermSlopeLuPerS": "Steepest change (LU/s)",
}
SM5_FOUR = ("beatClashMs", "voiceOnVoiceMs", "levelStepLuAbs", "dipLu")
COMPARISONS = (
    ("v3-stems", "v3", "1. Stems playback alone"),
    ("v3-local", "v3", "2. Local refinement without stem actions"),
    ("v3-local-stems", "v3", "3. Stems and local refinement (as shipped)"),
    (
        "v3-local-stems",
        "v3-local",
        "4. Stem actions (on top of the refinement)",
    ),
    ("v3-local-stems-kl", "v3-kl", "5. Keylock pass: stems and refinement"),
)
GROUPS = (
    ("all", lambda pair: True),
    ("G4 pairs", lambda pair: pair["id"].startswith("g")),
    ("beatmatch family", lambda pair: pair["id"].startswith("b")),
    ("refined", lambda pair: pair["id"].startswith("r")),
    ("control", lambda pair: pair["id"].startswith("c")),
)


def sign_test(better: int, worse: int) -> float:
    n = better + worse
    if n == 0:
        return 1.0
    k = min(better, worse)
    return min(1.0, 2 * sum(math.comb(n, i) for i in range(k + 1)) / 2**n)


def compare(current: dict, baseline: dict, metric: str) -> int | None:
    a, b = current.get(metric), baseline.get(metric)
    if a is None or b is None:
        return None
    delta = (a - b) * (1 if metric in HIGHER_IS_BETTER else -1)
    if delta > SAME_WITHIN[metric]:
        return 1
    return -1 if delta < -SAME_WITHIN[metric] else 0


def net(current: dict, baseline: dict) -> int:
    total = sum(compare(current, baseline, metric) or 0 for metric in SM5_FOUR)
    return 1 if total > 0 else (-1 if total < 0 else 0)


def fmt(value: Any, digits: int = 2) -> str:
    if value is None:
        return "n/a"
    if isinstance(value, float):
        return f"{value:,.0f}" if abs(value) >= 100 else f"{value:.{digits}f}"
    return str(value)


# Runs left out of the "clean" comparisons: the harness's reader fell behind
# (silence inside the playing range, dropouts.json) or the director started
# late (lateMs over 100). Filled by main().
FLAGGED: set[tuple[str, str]] = set()
CLEAN_ONLY = False


def usable(measures: dict, pair: dict, *variants: str) -> bool:
    runs = measures.get(pair["id"], {})
    if CLEAN_ONLY and any((pair["id"], v) in FLAGGED for v in variants):
        return False
    return all(
        variant in runs and "error" not in runs[variant]
        for variant in variants
    )


def summary(measures: dict, pairs: list) -> list[str]:
    lines = [
        "| Comparison | Pairs | Net on SM5's four: better / same / worse | p |"
        " Voice on voice b/s/w | Vocal stems b/s/w | Bass stems b/s/w | Dip b/s/w |",  # noqa: E501
        "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for current, baseline, title in COMPARISONS:
        for group, keep in GROUPS:
            chosen = [
                p
                for p in pairs
                if keep(p) and usable(measures, p, current, baseline)
            ]
            if not chosen:
                continue
            nets = Counter(
                net(measures[p["id"]][current], measures[p["id"]][baseline])
                for p in chosen
            )

            def counts(metric: str) -> str:
                c = Counter(
                    compare(
                        measures[p["id"]][current],
                        measures[p["id"]][baseline],
                        metric,
                    )
                    for p in chosen
                )
                return f"{c[1]} / {c[0]} / {c[-1]}"

            lines.append(
                f"| {title} ({current} vs {baseline}) | {group} ({len(chosen)}) |"  # noqa: E501
                f" {nets[1]} / {nets[0]} / {nets[-1]} | {sign_test(nets[1], nets[-1]):.2f} |"  # noqa: E501
                f" {counts('voiceOnVoiceMs')} | {counts('stemVocalOverlapMs')} |"  # noqa: E501
                f" {counts('stemBassOverlapMs')} | {counts('dipLu')} |"
            )
    return lines


def metric_table(
    measures: dict, pairs: list, current: str, baseline: str
) -> list[str]:
    chosen = [p for p in pairs if usable(measures, p, current, baseline)]
    lines = [
        f"| Metric | {current} mean | {baseline} mean | better / same / worse | p |",  # noqa: E501
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for metric, label in LABELS.items():
        a = [measures[p["id"]][current].get(metric) for p in chosen]
        b = [measures[p["id"]][baseline].get(metric) for p in chosen]
        c = Counter(
            compare(
                measures[p["id"]][current], measures[p["id"]][baseline], metric
            )
            for p in chosen
        )
        a = [x for x in a if x is not None]
        b = [x for x in b if x is not None]
        lines.append(
            f"| {label} | {fmt(mean(a)) if a else 'n/a'} | {fmt(mean(b)) if b else 'n/a'} |"  # noqa: E501
            f" {c[1]} / {c[0]} / {c[-1]} | {sign_test(c[1], c[-1]):.2f} |"
        )
    return lines


def per_pair(measures: dict, pairs: list, runs: Path) -> list[str]:
    lines = [
        "| Pair | Edge | Server plan | Refined (with stems) | Voice on voice v3 / local / local+stems (ms)"  # noqa: E501
        " | Vocal stems v3 / local+stems (ms) | Dip v3 / local+stems (LU) |",
        "| --- | --- | --- | --- | ---: | ---: | ---: |",
    ]
    for pair in pairs:
        runs_of = measures.get(pair["id"], {})
        report_path = runs / pair["id"] / "v3-local-stems" / "report.json"
        changes = "n/a"
        if report_path.is_file():
            refinement = (
                json.loads(report_path.read_text()).get("refinement") or {}
            )
            if refinement.get("scored"):
                changes = (
                    ", ".join(refinement["changes"])
                    if refinement["refined"]
                    else "kept"
                )
        plan = pair["plans"]["smart-mix-v3"]

        def value(variant: str, metric: str) -> str:
            run = runs_of.get(variant) or {}
            return fmt(run.get(metric)) if "error" not in run else "err"

        lines.append(
            f"| {pair['id']} | `{pair['outgoing'][:8]}` → `{pair['incoming'][:8]}` |"  # noqa: E501
            f" {plan['mode']} {plan['durationMs'] / 1000:.1f} s |"
            f" {changes} |"
            f" {value('v3', 'voiceOnVoiceMs')} / {value('v3-local', 'voiceOnVoiceMs')} /"  # noqa: E501
            f" {value('v3-local-stems', 'voiceOnVoiceMs')} |"
            f" {value('v3', 'stemVocalOverlapMs')} / {value('v3-local-stems', 'stemVocalOverlapMs')} |"  # noqa: E501
            f" {value('v3', 'dipLu')} / {value('v3-local-stems', 'dipLu')} |"
        )
    return lines


def transparency(measures: dict, pairs: list) -> list[str]:
    lines = [
        "| Pair | Aligned | Seconds compared | Difference peak / RMS (dBFS) |"
        " Deck RMS (dBFS) |",
        "| --- | --- | ---: | ---: | ---: |",
    ]
    for pair in pairs:
        t = measures.get(pair["id"], {}).get("transparency")
        if not t:
            continue
        if "seconds" not in t:
            lines.append(f"| {pair['id']} | no | n/a | n/a | n/a |")
            continue
        exact = t["peakDb"] is None
        lines.append(
            f"| {pair['id']} | {'yes' if t['comparable'] else 'no'} |"
            f" {t['seconds']} |"
            f" {'exact' if exact else fmt(t['peakDb']) + ' / ' + fmt(t['rmsDb'])} |"  # noqa: E501
            f" {fmt(t['signalRmsDb'])} |"
        )
    return lines


def keylock(measures: dict, pairs: list) -> list[str]:
    lines = [
        "| Variant | Pairs | Outgoing flux p95/median, mean | Incoming flux p95/median, mean |",  # noqa: E501
        "| --- | ---: | ---: | ---: |",
    ]
    for variant in ("v3", "v3-stems", "v3-kl", "v3-local-stems-kl"):
        values = [
            measures[p["id"]][variant]
            for p in pairs
            if usable(measures, p, variant)
        ]
        out = [
            v.get("outgoingFluxRatio")
            for v in values
            if v.get("outgoingFluxRatio")
        ]
        inc = [
            v.get("incomingFluxRatio")
            for v in values
            if v.get("incomingFluxRatio")
        ]
        lines.append(
            f"| {variant} | {len(values)} | {fmt(mean(out), 3) if out else 'n/a'} |"  # noqa: E501
            f" {fmt(mean(inc), 3) if inc else 'n/a'} |"
        )
    return lines


def dry_run(entries: list) -> list[str]:
    lines = []
    for name, title in (
        ("withoutStems", "without stem actions"),
        ("withStems", "with stem actions"),
    ):
        scored = [e for e in entries if (e.get(name) or {}).get("scored")]
        refined = [e for e in scored if e[name]["refined"]]
        changes = Counter(
            "option" if change.startswith("option") else change
            for e in refined
            for change in e[name]["changes"]
        )
        shifts = [e[name]["startShiftMs"] for e in refined]
        earlier = sum(1 for s in shifts if s < 0)
        gains = [e[name]["score"] - e[name]["serverScore"] for e in refined]
        modes = Counter(e["serverPlan"]["mode"] for e in refined)
        lines.append(
            f"| {title} | {len(entries)} | {len(scored)} | {len(refined)}"
            f" ({100 * len(refined) / max(1, len(scored)):.0f} %) |"
            f" {', '.join(f'{k} {v}' for k, v in changes.most_common())} |"
            f" {earlier} earlier / {len(shifts) - earlier} same or later"
            f" (median {fmt(float(median(shifts)) / 1000) if shifts else 'n/a'} s) |"  # noqa: E501
            f" {fmt(float(median(gains)), 3) if gains else 'n/a'} |"
            f" {', '.join(f'{k} {v}' for k, v in modes.items())} |"
        )
    return [
        "| Refinement | Edges | Scored | Refined | Changes | Start against the server's"  # noqa: E501
        " | Median score gain | Server mode of refined |",
        "| --- | ---: | ---: | ---: | --- | --- | ---: | --- |",
        *lines,
    ]


def runs_table(pairs: list, runs: Path) -> list[str]:
    lines = [
        "| Variant | Runs | Mixed by the director | decks_local | Stem actions played |"  # noqa: E501
        " Late start > 100 ms | Median abs. start offset (ms) |",
        "| --- | ---: | ---: | ---: | --- | ---: | ---: |",
    ]
    for variant in (
        "v3",
        "v3-stems",
        "v3-local",
        "v3-local-stems",
        "v3-kl",
        "v3-local-stems-kl",
    ):
        reports = []
        for pair in pairs:
            path = runs / pair["id"] / variant / "report.json"
            if path.is_file():
                reports.append(json.loads(path.read_text()))
        if not reports:
            continue
        played = [r.get("playedPlan") or {} for r in reports]
        actions = Counter(
            name
            for plan in played
            for name, on in (plan.get("stemActions") or {}).items()
            if on
        )
        offsets = [
            abs(r.get("startOffsetMs", 0.0)) for r in reports if r.get("mixed")
        ]
        lines.append(
            f"| {variant} | {len(reports)} | {sum(1 for r in reports if r.get('mixed'))} |"  # noqa: E501
            f" {sum(1 for p in played if p.get('transitionSource') == 'decks_local')} |"  # noqa: E501
            f" {', '.join(f'{k} {v}' for k, v in actions.items()) or 'none'} |"
            f" {sum(1 for r in reports if r.get('lateMs', 0) > 100)} |"
            f" {fmt(float(median(offsets)), 1) if offsets else 'n/a'} |"
        )
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--g2", type=Path, required=True)
    args = parser.parse_args(argv)
    pairs = json.loads((args.g2 / "pairs-g2.json").read_text())["pairs"]
    measures = json.loads((args.g2 / "metrics" / "metrics.json").read_text())
    entries = json.loads((args.g2 / "dry-run.json").read_text())["edges"]
    runs = args.g2 / "renders"
    dropouts_path = args.g2 / "dropouts.json"
    if dropouts_path.is_file():
        for key, value in json.loads(dropouts_path.read_text()).items():
            if value["decksSilentFrames"] or value["mixSilentFrames"]:
                FLAGGED.add(tuple(key.split("/")))
    for report in runs.glob("*/*/report.json"):
        if json.loads(report.read_text()).get("lateMs", 0.0) > 100.0:
            FLAGGED.add((report.parent.parent.name, report.parent.name))
    global CLEAN_ONLY
    sections = [
        ("Refinement dry run over the surveyed edges", dry_run(entries)),
        ("The runs", runs_table(pairs, runs)),
        ("Summary against the baselines", summary(measures, pairs)),
        (
            "v3-local-stems against v3, every metric",
            metric_table(measures, pairs, "v3-local-stems", "v3"),
        ),
        (
            "v3-local against v3, every metric",
            metric_table(measures, pairs, "v3-local", "v3"),
        ),
        (
            "v3-stems against v3, every metric",
            metric_table(measures, pairs, "v3-stems", "v3"),
        ),
        (
            "v3-local-stems against v3-local, every metric",
            metric_table(measures, pairs, "v3-local-stems", "v3-local"),
        ),
        (
            "Keylock pass, every metric",
            metric_table(measures, pairs, "v3-local-stems-kl", "v3-kl"),
        ),
        (
            "Transparency of stems playback (v3-stems against v3)",
            transparency(measures, pairs),
        ),
        ("Transient sharpness", keylock(measures, pairs)),
        ("Per pair", per_pair(measures, pairs, runs)),
    ]
    CLEAN_ONLY = True
    sections += [
        (
            "Summary against the baselines, clean runs only",
            summary(measures, pairs),
        ),
        (
            "v3-local-stems against v3, every metric, clean runs",
            metric_table(measures, pairs, "v3-local-stems", "v3"),
        ),
        (
            "v3-stems against v3, every metric, clean runs",
            metric_table(measures, pairs, "v3-stems", "v3"),
        ),
        (
            "v3-local-stems against v3-local, every metric, clean runs",
            metric_table(measures, pairs, "v3-local-stems", "v3-local"),
        ),
        (
            "Keylock pass, every metric, clean runs",
            metric_table(measures, pairs, "v3-local-stems-kl", "v3-kl"),
        ),
    ]
    flagged = sorted(f"{pair}/{variant}" for pair, variant in FLAGGED)
    sections.append(
        ("Runs left out of the clean comparisons", [", ".join(flagged)])
    )
    for title, lines in sections:
        print(f"### {title}\n")
        print("\n".join(lines))
        print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
