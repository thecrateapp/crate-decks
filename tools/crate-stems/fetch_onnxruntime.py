#!/usr/bin/env python3
"""Downloads the ONNX Runtime that the Decks packages bundle.

The packages (AppImage, .deb, DMGs and MSI) ship ONNX Runtime, MIT
licensed, so that local stem separation works right after installing them.
It comes from Microsoft's NuGet packages, pinned by version and SHA-256, and
is laid out as CMake's ONNXRUNTIME_ROOT expects:

    <dest>/include/       the C and C++ headers
    <dest>/lib/           the shared libraries of the platform
    <dest>/LICENSE        ONNX Runtime's licence (MIT)
    <dest>/ThirdPartyNotices.txt

- Linux: the CPU build (Microsoft.ML.OnnxRuntime) with its provider bridge,
  libonnxruntime_providers_shared.so, through which Decks registers the CUDA
  provider library it downloads when the system has CUDA (plan ST4.PR4).
- macOS: the CPU build, with CoreML and Metal (system frameworks). ONNX
  Runtime has no macOS x86_64 build after 1.23, so Intel Macs get 1.23.2.
- Windows: the DirectML build (Microsoft.ML.OnnxRuntime.DirectML, 1.24.4,
  the last one), which loads DirectML.dll only when asked to: Decks
  downloads that library after a question (plan ST4.PR4).

No proprietary GPU runtime is part of any of them.

Standard library only:

    python3 tools/crate-stems/fetch_onnxruntime.py linux-x64 /tmp/onnxruntime
"""

import argparse
import hashlib
import os
import shutil
import sys
import urllib.request
import zipfile

NUGET_URL = (
    "https://api.nuget.org/v3-flatcontainer/"
    "{id}/{version}/{id}.{version}.nupkg"
)

# SHA-256 of each pinned NuGet package: (lowercase id, version)
PACKAGES = {
    ("microsoft.ml.onnxruntime", "1.31.1"): "6871ccbc97f3d5bdb4095a1dcec33aa7"
    "8d56f6ed8de5980ef5fa1d9f2e7c679a",
    ("microsoft.ml.onnxruntime", "1.23.2"): "25fe172f7fcdf34f2b5b02c8b997f6b8"
    "8abc282956849d4af4335af23d0c4e4a",
    (
        "microsoft.ml.onnxruntime.directml",
        "1.24.4",
    ): "57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681",
}

# NuGet runtime identifier: the package and the shared libraries
PLATFORMS = {
    "linux-x64": (
        ("microsoft.ml.onnxruntime", "1.31.1"),
        ("libonnxruntime.so", "libonnxruntime_providers_shared.so"),
    ),
    "osx-arm64": (
        ("microsoft.ml.onnxruntime", "1.31.1"),
        ("libonnxruntime.dylib",),
    ),
    "osx-x64": (
        ("microsoft.ml.onnxruntime", "1.23.2"),
        ("libonnxruntime.dylib",),
    ),
    "win-x64": (
        ("microsoft.ml.onnxruntime.directml", "1.24.4"),
        ("onnxruntime.dll",),
    ),
}

NOTICES = ("LICENSE", "ThirdPartyNotices.txt")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def download(package, cache_dir):
    """The verified NuGet package `package` (id, version), downloaded once
    into `cache_dir`."""
    package_id, version = package
    os.makedirs(cache_dir, exist_ok=True)
    path = os.path.join(cache_dir, f"{package_id}.{version}.nupkg")
    if os.path.isfile(path) and sha256(path) == PACKAGES[package]:
        return path
    url = NUGET_URL.format(id=package_id, version=version)
    print(f"Downloading {url}")
    partial = path + ".part"
    with urllib.request.urlopen(url) as response, open(partial, "wb") as file:
        shutil.copyfileobj(response, file)
    actual = sha256(partial)
    if actual != PACKAGES[package]:
        os.remove(partial)
        raise SystemExit(
            f"FAIL: {url} has SHA-256 {actual}, expected {PACKAGES[package]}"
        )
    os.replace(partial, path)
    return path


def extract(package, platform, dest):
    """Lays out the headers, the libraries of `platform` and the notices of
    `package` in `dest`."""
    _, libraries = PLATFORMS[platform]
    include_dir = os.path.join(dest, "include")
    lib_dir = os.path.join(dest, "lib")
    os.makedirs(include_dir, exist_ok=True)
    os.makedirs(lib_dir, exist_ok=True)
    wanted = {
        f"runtimes/{platform}/native/{library}": os.path.join(lib_dir, library)
        for library in libraries
    }
    for name in NOTICES:
        wanted[name] = os.path.join(dest, name)
    with zipfile.ZipFile(package) as archive:
        for member in archive.namelist():
            if member.startswith("build/native/include/") and member.endswith(
                ".h"
            ):
                wanted[member] = os.path.join(
                    include_dir, os.path.basename(member)
                )
        missing = [
            member for member in wanted if member not in archive.namelist()
        ]
        if missing:
            raise SystemExit(f"FAIL: {package} has no {', '.join(missing)}")
        for member, target in wanted.items():
            with archive.open(member) as source, open(target, "wb") as file:
                shutil.copyfileobj(source, file)
    for library in libraries:
        if not library.endswith(".dll"):
            os.chmod(os.path.join(lib_dir, library), 0o755)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "platform", choices=sorted(PLATFORMS), help="NuGet runtime identifier"
    )
    parser.add_argument("dest", help="the ONNXRUNTIME_ROOT to create")
    parser.add_argument(
        "--cache",
        default=None,
        help="where to keep the downloaded package "
        "(default: <dest>/.download)",
    )
    args = parser.parse_args(argv)
    package_version, _ = PLATFORMS[args.platform]
    cache_dir = args.cache or os.path.join(args.dest, ".download")
    package = download(package_version, cache_dir)
    extract(package, args.platform, args.dest)
    package_id, version = package_version
    print(f"{package_id} {version} for {args.platform} in {args.dest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
