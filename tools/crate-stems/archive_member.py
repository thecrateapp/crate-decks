#!/usr/bin/env python3
"""Prints the ModelStore manifest values of one file inside a remote ZIP.

Decks downloads some GPU provider libraries on first use straight from
Microsoft's NuGet packages, which are ZIP archives: only the compressed
bytes of the one file it needs, with an HTTP Range request, then inflates
and checks them (ModelManifestEntry::archiveMember in
src/crate/inference/modelstore.h). This script reads the archive's central
directory and the member's local header with Range requests, downloads the
member, and prints what the manifest pins: where its compressed data
starts, how long it is, the size of the file and its SHA-256.

Standard library only:

    python3 tools/crate-stems/archive_member.py "$NUPKG_URL" \\
        bin/x64-win/DirectML.dll

with NUPKG_URL the package's address on api.nuget.org, e.g. the
flatcontainer URL of microsoft.ai.directml 1.15.4.
"""

import argparse
import hashlib
import struct
import sys
import urllib.request
import zlib

CHUNK = 4 << 20


def fetch(url, start, end):
    """The bytes [start, end] of `url`."""
    request = urllib.request.Request(
        url, headers={"Range": f"bytes={start}-{end}"}
    )
    with urllib.request.urlopen(request) as response:
        if response.status != 206:
            raise SystemExit(f"FAIL: {url} does not answer Range requests")
        return response.read()


def size_of(url):
    request = urllib.request.Request(url, method="HEAD")
    with urllib.request.urlopen(request) as response:
        return int(response.headers["Content-Length"]), response.url


def central_directory(url, size):
    """The members of the ZIP at `url`: name -> (method, compressed size,
    size, local header offset)."""
    tail = fetch(url, max(0, size - 65557), size - 1)
    end = tail.rfind(b"PK\x05\x06")
    if end < 0:
        raise SystemExit("FAIL: no ZIP end of central directory")
    count, length, offset = struct.unpack("<HII", tail[end + 10 : end + 20])
    data = fetch(url, offset, offset + length - 1)
    members = {}
    position = 0
    for _ in range(count):
        fields = struct.unpack(
            "<IHHHHHHIIIHHHHHII", data[position : position + 46]
        )
        method, compressed, uncompressed = fields[4], fields[8], fields[9]
        name_length, extra_length, comment_length = fields[10:13]
        local_offset = fields[16]
        name = data[position + 46 : position + 46 + name_length].decode()
        members[name] = (method, compressed, uncompressed, local_offset)
        position += 46 + name_length + extra_length + comment_length
    return members


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("url", help="HTTPS address of the ZIP (a .nupkg)")
    parser.add_argument("member", help="path of the file inside it")
    args = parser.parse_args(argv)
    size, url = size_of(args.url)
    members = central_directory(url, size)
    if args.member not in members:
        raise SystemExit(f"FAIL: {args.member} is not in {args.url}")
    method, compressed, uncompressed, local_offset = members[args.member]
    if method != 8:
        raise SystemExit(f"FAIL: {args.member} is not deflated ({method})")
    header = fetch(url, local_offset, local_offset + 29)
    name_length, extra_length = struct.unpack("<HH", header[26:30])
    data_offset = local_offset + 30 + name_length + extra_length
    inflater = zlib.decompressobj(-15)
    digest = hashlib.sha256()
    inflated = 0
    position = data_offset
    while position < data_offset + compressed:
        end = min(position + CHUNK, data_offset + compressed) - 1
        block = inflater.decompress(fetch(url, position, end))
        digest.update(block)
        inflated += len(block)
        position = end + 1
    block = inflater.flush()
    digest.update(block)
    inflated += len(block)
    if inflated != uncompressed:
        raise SystemExit(
            f"FAIL: {inflated} bytes inflated, {uncompressed} expected"
        )
    print(f"url:            {args.url}")
    print(f"dataOffset:     {data_offset}")
    print(f"compressedSize: {compressed}")
    print(f"size:           {uncompressed}")
    print(f"sha256:         {digest.hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
