"""Tests of the scripts that fetch what the packaging CI needs for stems:
ONNX Runtime for the packages and the separation model for the smoke test.
Run with python3 -m pytest tools/crate-stems/test_fetch.py; no network."""

import os
import sys
import zipfile

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import fetch_model  # noqa: E402
import fetch_onnxruntime  # noqa: E402


def test_model_comes_from_decks_manifest():
    url, sha256, size = fetch_model.manifest()

    assert url == (
        "https://github.com/thecrateapp/crate-decks/releases/download/"
        "models-htdemucs-onnx-1/htdemucs-onnx-1.onnx"
    )
    assert len(sha256) == 64
    assert size > 100_000_000


def test_every_platform_has_a_pinned_package():
    for platform, (package, libraries) in fetch_onnxruntime.PLATFORMS.items():
        assert package in fetch_onnxruntime.PACKAGES, platform
        assert all("onnxruntime" in library for library in libraries)
    # The DMGs of both architectures, the MSI, the AppImage and the .deb
    assert set(fetch_onnxruntime.PLATFORMS) == {
        "linux-x64",
        "osx-arm64",
        "osx-x64",
        "win-x64",
    }


def test_linux_has_the_provider_bridge_and_windows_directml():
    # ST4.PR4: Linux registers the downloaded CUDA provider through it
    _, libraries = fetch_onnxruntime.PLATFORMS["linux-x64"]
    assert "libonnxruntime_providers_shared.so" in libraries
    (package_id, _), _ = fetch_onnxruntime.PLATFORMS["win-x64"]
    assert package_id == "microsoft.ml.onnxruntime.directml"


def write_package(path, platform, libraries):
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr(
            "build/native/include/onnxruntime_c_api.h", "// C API"
        )
        archive.writestr(
            "build/native/include/onnxruntime_cxx_api.h", "// C++ API"
        )
        for library in libraries:
            archive.writestr(
                f"runtimes/{platform}/native/{library}", b"\x7fELF"
            )
        archive.writestr("runtimes/other/native/unrelated.so", b"other")
        archive.writestr("LICENSE", "MIT License")
        archive.writestr("ThirdPartyNotices.txt", "notices")


def test_lays_out_the_package_as_onnxruntime_root(tmp_path):
    package = tmp_path / "ort.nupkg"
    write_package(
        package,
        "linux-x64",
        ["libonnxruntime.so", "libonnxruntime_providers_shared.so"],
    )
    dest = tmp_path / "root"

    fetch_onnxruntime.extract(str(package), "linux-x64", str(dest))

    assert sorted(os.listdir(dest / "include")) == [
        "onnxruntime_c_api.h",
        "onnxruntime_cxx_api.h",
    ]
    assert sorted(os.listdir(dest / "lib")) == [
        "libonnxruntime.so",
        "libonnxruntime_providers_shared.so",
    ]
    assert (dest / "LICENSE").read_text() == "MIT License"
    assert (dest / "ThirdPartyNotices.txt").exists()


def test_fails_when_the_platform_is_missing(tmp_path):
    package = tmp_path / "ort.nupkg"
    write_package(package, "linux-x64", ["libonnxruntime.so"])

    with pytest.raises(SystemExit):
        fetch_onnxruntime.extract(
            str(package), "osx-x64", str(tmp_path / "root")
        )
