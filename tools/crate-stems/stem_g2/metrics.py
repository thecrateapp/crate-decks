#!/usr/bin/env python3
"""The STEM-G2 metrics (docs/plans/2026-11-30-stem-g2-measurement-plan.md §3).

On the renders of decksg4render_test.cpp for the STEM-G2 variants:

- SM5's metrics through the monorepo's decks_g4/metrics.py measure_decks(),
  unchanged (beat clash and phase with Beat This!, voice on voice with YAMNet,
  bass on bass, EBU R128 loudness step, bump, dip and slope);
- stem overlap: the time with both decks at full level (measure_decks' mask)
  and the vocals (or the bass) of both audible and present, from the trace:
  each deck's stem gain as the engine played it (`stemVocals1`...) and its
  track's own stem evidence where the deck was (`vocals1`...); bass also takes
  the EQ cut and must stay at OVERLAP_FLOOR_DB or more;
- transient sharpness of each deck alone over the transition: the 95th
  percentile of its positive spectral flux over its median (keylock pass);
- transparency of stems playback: the outgoing deck alone on its sidecar
  (`v3-stems`) against the same deck on the file (`v3`), aligned, sample for
  sample, before the transition.

Runs in the monorepo's analysis worker image, with the monorepo (tools and
app) at /repo:
    docker run --rm -v <monorepo>:/repo:ro -v <g2>:/g2 \\
        -v <this dir>:/stem_g2:ro \\
        crate-analysis-worker:latest python /stem_g2/metrics.py \\
        --pairs /g2/pairs-g2.json --runs /g2/renders \\
        --output /g2/metrics --jobs 6
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from typing import Any

import numpy as np

sys.path.insert(0, "/repo/tools/smart-mix-eval/decks_g4")
sys.path.insert(0, "/repo/tools/smart-mix-eval")

import metrics as g4  # noqa: E402

lm = g4.lm
VARIANTS = (
    "v3",
    "v3-stems",
    "v3-local",
    "v3-local-stems",
    "v3-kl",
    "v3-local-stems-kl",
)
RATE = g4.RATE


def full_level(run: Path) -> dict[str, Any]:
    """measure_decks' steps, mask and gains, for the stem terms."""
    report = json.loads((run / "report.json").read_text())
    trace = g4.read_trace(run / "trace.csv")
    plan = g4.plan_from_dict(report.get("playedPlan") or report["askedPlan"])
    start, end = g4.transition_times(report, trace)
    window = g4.render_window(plan)
    first_ms = start - window.pre_ms
    total_ms = int(round(end + window.post_ms - first_ms))
    steps = total_ms // lm.STEP_MS
    centres = np.arange(steps) * lm.STEP_MS + lm.STEP_MS / 2 + first_ms

    def at(column: str) -> np.ndarray:
        return np.interp(centres, trace["tMs"], trace[column])

    rate1 = float(np.interp(start, trace["tMs"], trace["rate1"])) or 1.0
    duration = (
        report["durationMs"] if report.get("mixed") else max(1.0, end - start)
    )
    progress = (centres - start) * rate1 / max(duration, 1.0)
    within = (centres >= start) & (centres < end)
    incoming_db = float(
        report.get("incomingStagingDb", min(0.0, plan.incoming_gain_db))
    )
    gains = {}
    for index, role in ((1, 0), (2, 1)):
        applied = at(f"xfGain{index}") * at(f"pregain{index}")
        if report.get("mixed"):
            staging = np.asarray(
                [
                    g4.staging_gains(
                        float(p), min(0.0, plan.outgoing_gain_db), incoming_db
                    )[role]
                    for p in progress
                ]
            )
            applied = applied / np.maximum(staging, 1e-6)
        gains[index] = applied
    mask = (
        within
        & (gains[1] >= g4.OVERLAP_FLOOR_GAIN)
        & (gains[2] >= g4.OVERLAP_FLOOR_GAIN)
    )
    return {
        "report": report,
        "at": at,
        "gains": gains,
        "mask": mask,
        "within": within,
        "start": start,
        "end": end,
        "first_ms": first_ms,
    }


def stem_overlap(run: Path) -> dict[str, Any]:
    level = full_level(run)
    at, gains, mask = level["at"], level["gains"], level["mask"]
    vocals = (
        mask
        & (at("stemVocals1") >= 0.5)
        & (at("stemVocals2") >= 0.5)
        & (at("vocals1") >= 0.5)
        & (at("vocals2") >= 0.5)
    )
    with np.errstate(divide="ignore"):
        out_db = 20 * np.log10(np.maximum(gains[1] * at("stemBass1"), 0)) + at(
            "lowCut1Db"
        )
        in_db = 20 * np.log10(np.maximum(gains[2] * at("stemBass2"), 0)) + at(
            "lowCut2Db"
        )
    bass = (
        level["within"]
        & (out_db >= g4.OVERLAP_FLOOR_DB)
        & (in_db >= g4.OVERLAP_FLOOR_DB)
        & (at("bass1") >= 0.5)
        & (at("bass2") >= 0.5)
    )
    return {
        "stemVocalOverlapMs": int(vocals.sum()) * lm.STEP_MS,
        "stemBassOverlapMs": int(bass.sum()) * lm.STEP_MS,
    }


def transient_sharpness(run: Path) -> dict[str, Any]:
    import soundfile

    level = full_level(run)
    # The renders start at keptFromMs, where the trace's tMs starts too
    kept = 0.0
    result = {}
    for name in ("outgoing", "incoming"):
        data, rate = soundfile.read(
            str(run / f"{name}.wav"), dtype="float32", always_2d=True
        )
        mono = data.mean(axis=1)
        lo = int(max(0.0, level["start"] - kept) * rate / 1000)
        hi = int(max(0.0, level["end"] - kept) * rate / 1000)
        clip = mono[lo:hi]
        frame, hop = 2048, 512
        if clip.size < frame * 4:
            result[f"{name}FluxRatio"] = None
            continue
        window = np.hanning(frame)
        count = 1 + (clip.size - frame) // hop
        spectra = np.abs(
            np.fft.rfft(
                np.stack(
                    [
                        clip[i * hop : i * hop + frame] * window
                        for i in range(count)
                    ]
                ),
                axis=1,
            )
        )
        flux = np.maximum(np.diff(np.log1p(spectra * 100), axis=0), 0).sum(
            axis=1
        )
        median = float(np.median(flux))
        result[f"{name}FluxRatio"] = (
            round(float(np.percentile(flux, 95)) / median, 4)
            if median > 0
            else None
        )
    result["transitionMs"] = round(level["end"] - level["start"], 1)
    return result


def transparency(stems_run: Path, plain_run: Path) -> dict[str, Any]:
    """The outgoing deck alone on its sidecar against the same deck on the
    file, before the director prepares the transition (unity gain, rate 1):
    the two renders aligned by cross-correlation, then subtracted sample for
    sample. A None peak is an exact match."""
    import soundfile

    def preparing_ms(run: Path) -> float | None:
        report = json.loads((run / "report.json").read_text())
        for event in report["events"]:
            if event["state"] == "Preparing":
                return float(event["tMs"])
        return None

    ends = [preparing_ms(run) for run in (stems_run, plain_run)]
    if None in ends:
        return {"comparable": False}
    a, _ = soundfile.read(
        str(plain_run / "outgoing.wav"), dtype="float64", always_2d=True
    )
    b, _ = soundfile.read(
        str(stems_run / "outgoing.wav"), dtype="float64", always_2d=True
    )
    frames = int(min(ends) * RATE / 1000) - RATE // 10
    search = int(1.5 * RATE)
    if frames < 3 * RATE or len(b) < frames + search:
        return {"comparable": False}
    size = 1 << int(np.ceil(np.log2(frames + 2 * search)))
    correlation = np.fft.irfft(
        np.fft.rfft(b[: frames + search, 0], size)
        * np.conj(np.fft.rfft(a[:frames, 0], size)),
        size,
    )
    lag = int(np.argmax(correlation[: search + 1]))
    diff = b[lag : lag + frames] - a[:frames]
    peak = float(np.max(np.abs(diff)))
    rms = float(np.sqrt(np.mean(diff**2)))
    return {
        "comparable": lag == 0,
        "lagFrames": lag,
        "seconds": round(frames / RATE, 1),
        "peakDb": round(20 * np.log10(peak), 1) if peak > 0 else None,
        "rmsDb": round(20 * np.log10(rms), 1) if rms > 0 else None,
        "signalRmsDb": round(
            20 * np.log10(np.sqrt(np.mean(a[:frames] ** 2))), 1
        ),
    }


def _init_worker() -> None:
    g4._init_worker()


def _job(job: tuple[str, str, str]) -> tuple[str, dict]:
    key, run, ffmpeg = job
    path = Path(run)
    try:
        measured = g4.measure_decks(
            path, g4._MODELS["beat"], g4._MODELS["voice"], ffmpeg
        )
        measured.update(stem_overlap(path))
        measured.update(transient_sharpness(path))
        return key, measured
    except Exception as error:  # noqa: BLE001 - a run that fails is reported
        return key, {"error": f"{type(error).__name__}: {error}"}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--pairs", type=Path, required=True)
    parser.add_argument("--runs", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args(argv)
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        raise SystemExit("ffmpeg is not installed")
    pairs = json.loads(args.pairs.read_text())["pairs"]
    cache = args.output / "cache"
    cache.mkdir(parents=True, exist_ok=True)
    jobs = {}
    layout: dict[str, dict[str, str]] = {}
    for pair in pairs:
        layout[pair["id"]] = {}
        for variant in VARIANTS:
            run = args.runs / pair["id"] / variant
            if (
                not (run / "report.json").is_file()
                or not (run / "report-stems.json").is_file()
            ):
                continue
            key = g4.job_key(
                "stem-g2", str(run), (run / "report.json").stat().st_mtime
            )
            jobs[key] = (key, str(run), ffmpeg)
            layout[pair["id"]][variant] = key
    todo = [
        job
        for key, job in jobs.items()
        if not (cache / f"{key}.json").is_file()
    ]
    print(f"{len(todo)} of {len(jobs)} runs to measure", file=sys.stderr)
    if todo:
        with ProcessPoolExecutor(
            max_workers=args.jobs, initializer=_init_worker
        ) as pool:
            for done, (key, result) in enumerate(pool.map(_job, todo), 1):
                (cache / f"{key}.json").write_text(json.dumps(result))
                print(
                    f"  {done}/{len(todo)} {'error' if 'error' in result else 'ok'}",  # noqa: E501
                    file=sys.stderr,
                )
    measures: dict[str, Any] = {}
    for pair_id, names in layout.items():
        measures[pair_id] = {
            name: json.loads((cache / f"{key}.json").read_text())
            for name, key in names.items()
        }
        # With no stem touched, a deck on its sidecar must sound like the file
        if "v3-stems" in names and "v3" in names:
            measures[pair_id]["transparency"] = transparency(
                args.runs / pair_id / "v3-stems", args.runs / pair_id / "v3"
            )
    (args.output / "metrics.json").write_text(json.dumps(measures, indent=1))
    print(f"-> {args.output / 'metrics.json'}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
