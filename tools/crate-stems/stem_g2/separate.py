#!/usr/bin/env python3
"""Separates the STEM-G2 tracks on the GPU, as Decks does (STEM-D7).

Step 2 of the STEM-G2 stems (docs/plans/2026-11-30-stem-g2-measurement-plan.md
§2):
the harness decodes each track as Decks' StemSeparator does
(CrateDecksStemG2Prep.DecodesTheTracks, `decoded/<uid>.f32`), this script runs
Decks' model on it, and the harness writes the sidecars from the stems
(CrateDecksStemG2Prep.WritesTheSidecars).

The model is htdemucs-onnx-1, the one Decks downloads (same SHA-256 as
ModelStore's manifest), run with ONNX Runtime 1.31.1 and its CUDA provider
(CUDA 13 and cuDNN 9 from the nvidia-* wheels of requirements.txt). The DSP
around the graph is stems_dsp.separate(), the reference the C++ separator is
checked against (stemseparator_test.cpp: SDR of at least 60 dB per stem on
the golden fixture).

Input `decoded/<uid>.f32`: planar float32, left then right, 44.1 kHz.
Output `separated/<uid>.f32`: planar float32 (drums, bass, other, vocals;
left and right each).

usage (the tools/crate-stems venv):
    separate.py --stems-dir DIR --model htdemucs-onnx-1.onnx [--sha256 HEX]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import stems_dsp  # noqa: E402

MODEL_SHA256 = (
    "808790c0f71069e6fa42572bc5b97752add35a49b4c40559098d92bc342d6a08"
)


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--stems-dir", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    args = parser.parse_args(argv)
    if sha256_of(args.model) != MODEL_SHA256:
        raise SystemExit(f"{args.model} is not Decks' htdemucs-onnx-1")

    import onnxruntime as ort

    ort.preload_dlls(cuda=True, cudnn=True)
    ort.set_default_logger_severity(3)
    session = ort.InferenceSession(
        str(args.model),
        ort.SessionOptions(),
        providers=["CUDAExecutionProvider", "CPUExecutionProvider"],
    )
    if session.get_providers()[0] != "CUDAExecutionProvider":
        raise SystemExit(f"no CUDA: {session.get_providers()}")

    def graph(
        mix: np.ndarray, spec: np.ndarray
    ) -> tuple[np.ndarray, np.ndarray]:
        spec_out, wave_out = session.run(
            None, {"mix": mix, "spec": spec.astype(np.float32)}
        )
        return spec_out, wave_out

    decoded = args.stems_dir / "decoded"
    separated = args.stems_dir / "separated"
    separated.mkdir(exist_ok=True)
    log = []
    infos = sorted(decoded.glob("*.json"))
    for done, info_path in enumerate(infos, 1):
        uid = info_path.stem
        out = separated / f"{uid}.f32"
        if out.exists():
            continue
        info = json.loads(info_path.read_text())
        frames = int(info["frames"])
        wav = np.fromfile(decoded / f"{uid}.f32", dtype="<f4").reshape(
            2, frames
        )
        start = time.perf_counter()
        stems = stems_dsp.separate(wav, graph)  # (4, 2, frames)
        seconds = time.perf_counter() - start
        part = out.with_suffix(".part")
        stems.astype("<f4").tofile(part)
        os.replace(part, out)
        log.append(
            {"uid": uid, "audioS": frames / 44100, "separationS": seconds}
        )
        print(
            f"{done}/{len(infos)} {uid}: {frames / 44100:.0f} s of audio "
            f"in {seconds:.1f} s",
            flush=True,
        )
    with (args.stems_dir / "separation-times.jsonl").open("a") as handle:
        for entry in log:
            handle.write(json.dumps(entry) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
