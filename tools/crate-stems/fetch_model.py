#!/usr/bin/env python3
"""Downloads the separation model that Decks downloads on first use.

The packaging CI separates a short file with each installed package
(--smoke-test-stems). The model is not in the packages: Decks asks before
downloading it (Diego, 2026-11-12). This script takes its URL, SHA-256 and
size from Decks' own manifest, ModelStore::builtInManifest() in
src/crate/inference/modelstore.cpp, so that the CI tests the model that
users get, and checks the download against them.

Standard library only:

    python3 tools/crate-stems/fetch_model.py /tmp/htdemucs-onnx-1.onnx
"""

import argparse
import hashlib
import os
import re
import shutil
import sys
import urllib.request

MANIFEST = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..",
    "..",
    "src",
    "crate",
    "inference",
    "modelstore.cpp",
)


def manifest(path=MANIFEST):
    """The URL, SHA-256 and size of the htdemucs model in `path`."""
    with open(path, encoding="utf-8") as file:
        source = file.read()
    body = source[source.index("ModelStore::builtInManifest()") :]
    url = "".join(
        re.findall(
            r'"([^"]*)"',
            re.search(
                r"\.url = QUrl\(QStringLiteral\((.*?)\)\);", body, re.S
            ).group(1),
        )
    )
    sha256 = re.search(
        r'\.sha256 = QByteArrayLiteral\(\s*"([0-9a-f]{64})"\)', body
    ).group(1)
    size = int(re.search(r"\.size = (\d+);", body).group(1))
    return url, sha256, size


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("dest", help="the model file to write")
    args = parser.parse_args(argv)
    url, sha256, size = manifest()
    if os.path.isfile(args.dest) and sha256_of(args.dest) == sha256:
        print(f"{args.dest} is already the model")
        return 0
    os.makedirs(os.path.dirname(os.path.abspath(args.dest)), exist_ok=True)
    print(f"Downloading {url}")
    partial = args.dest + ".part"
    with urllib.request.urlopen(url) as response, open(partial, "wb") as file:
        shutil.copyfileobj(response, file)
    actual_size = os.path.getsize(partial)
    actual = sha256_of(partial)
    if actual_size != size or actual != sha256:
        os.remove(partial)
        print(
            f"FAIL: {url} has {actual_size} bytes and SHA-256 {actual}, "
            f"expected {size} and {sha256}"
        )
        return 1
    os.replace(partial, args.dest)
    print(f"Model in {args.dest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
