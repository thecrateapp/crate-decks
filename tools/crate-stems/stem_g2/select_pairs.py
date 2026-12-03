#!/usr/bin/env python3
"""Picks the STEM-G2 pairs (measurement plan §2).

The plan is docs/plans/2026-11-30-stem-g2-measurement-plan.md.

From the survey of the dev stack (the monorepo's decks_g4/survey.py), the G4
pairs (decks_g4/select_pairs.py) and the refiner's dry run
(CrateDecksG4Render.RefinerDryRun):

- g01-g10: the 10 G4 pairs, the same edges;
- b01-b10: beatmatch family, edges the server beatmatches with voice on at
  least one side (the profiles' YAMNet bytes): 6 of "G3 · Electronic (Q3 Q5
  grids)" and 4 of "G3 · Auto DJ (industrial EBM)", filled from other
  beatmatch edges when a playlist has fewer;
- r01-r06: the edges the refiner changes most (score gain, with stem actions);
- c01-c06: as many edges it keeps, as a control: those with the most voice on
  voice measured on their stems first.

No edge twice. Each pair starts 25 s before the earliest of Auto DJ's
handover, the Outro, the server's plan and the refined plans, as G4.

Standard library only:
    select_pairs.py --survey survey.json --g4-pairs pairs.json \\
        --dry-run dry-run.json --output pairs-g2.json
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any

V3 = "smart-mix-v3"
LEAD_IN_MS = 25_000.0
ELECTRONIC = "G3 · Electronic (Q3 Q5 grids)"
INDUSTRIAL = "G3 · Auto DJ (industrial EBM)"


def key(edge: dict[str, Any]) -> tuple[str, str]:
    return edge["outgoing"], edge["incoming"]


def render_start(edge: dict[str, Any], dry: dict[str, Any] | None) -> float:
    starts = [
        edge["autoDj"]["handoverS"] * 1000.0,
        edge["outgoingOutroStartMs"] or edge["autoDj"]["handoverS"] * 1000.0,
        edge["plans"][V3]["directorStartMs"],
    ]
    if dry:
        for name in ("withoutStems", "withStems"):
            refinement = dry.get(name) or {}
            if refinement.get("scored"):
                starts.append(float(refinement["plan"]["outgoingCueMs"]))
    return max(0.0, min(starts) - LEAD_IN_MS)


def voiced(edge: dict[str, Any]) -> bool:
    return (edge.get("outgoingVoicedEnd") or 0) > 0 or (
        edge.get("incomingVoicedStart") or 0
    ) > 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--survey", type=Path, required=True)
    parser.add_argument("--g4-pairs", type=Path, required=True)
    parser.add_argument("--dry-run", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    survey = json.loads(args.survey.read_text())
    edges = {key(edge): edge for edge in survey["edges"]}
    dry = {
        (entry["outgoing"], entry["incoming"]): entry
        for entry in json.loads(args.dry_run.read_text())["edges"]
    }
    chosen: list[dict[str, Any]] = []
    taken: set[tuple[str, str]] = set()

    def take(prefix: str, category: str, edge: dict[str, Any]) -> None:
        count = sum(1 for pair in chosen if pair["id"].startswith(prefix))
        entry = dry.get(key(edge))
        chosen.append(
            {
                "id": f"{prefix}{count + 1:02d}",
                "category": category,
                "renderStartMs": render_start(edge, entry),
                **edge,
            }
        )
        taken.add(key(edge))

    for old in json.loads(args.g4_pairs.read_text())["pairs"]:
        edge = edges.get(key(old))
        if edge is None:
            raise SystemExit(
                f"G4 pair {old['id']} is not in the survey any more"
            )
        take("g", f"g4-{old['category']}", edge)

    beatmatch = sorted(
        (
            edge
            for edge in survey["edges"]
            if edge["plans"][V3]["mode"] == "beatmatch" and voiced(edge)
        ),
        key=lambda edge: (edge["outgoing"], edge["incoming"]),
    )
    for playlist, count in ((ELECTRONIC, 6), (INDUSTRIAL, 4)):
        for edge in beatmatch:
            if count == 0:
                break
            if playlist in edge["playlists"] and key(edge) not in taken:
                take("b", f"beatmatch {playlist[5:]}", edge)
                count -= 1
    for edge in beatmatch:
        if sum(1 for pair in chosen if pair["id"].startswith("b")) >= 10:
            break
        if key(edge) not in taken:
            take("b", "beatmatch other", edge)

    def gain(entry: dict[str, Any]) -> float:
        refinement = entry.get("withStems") or {}
        return refinement.get("score", 0.0) - refinement.get(
            "serverScore", 0.0
        )

    scored = [
        entry
        for entry in dry.values()
        if (entry.get("withStems") or {}).get("scored") and key(entry) in edges
    ]
    refined = sorted(
        (entry for entry in scored if entry["withStems"]["refined"]),
        key=lambda entry: (-gain(entry), key(entry)),
    )
    picked = 0
    for entry in refined:
        if picked == 6:
            break
        if key(entry) not in taken:
            take("r", "refined", edges[key(entry)])
            picked += 1
    kept = sorted(
        (entry for entry in scored if not entry["withStems"]["refined"]),
        key=lambda entry: (
            -entry["withStems"]["measure"]["vocalOverlapMs"],
            key(entry),
        ),
    )
    controls = 0
    for entry in kept:
        if controls == picked:
            break
        if key(entry) not in taken:
            take("c", "control", edges[key(entry)])
            controls += 1

    args.output.write_text(
        json.dumps({"context": survey["context"], "pairs": chosen}, indent=1)
    )
    for pair in chosen:
        plan = pair["plans"][V3]
        print(
            pair["id"],
            pair["category"],
            plan["mode"],
            plan["fallbackReason"],
            round(pair["renderStartMs"] / 1000, 1),
            pair["outgoingTitle"][:30],
            "->",
            pair["incomingTitle"][:30],
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
