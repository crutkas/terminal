"""Check console payload membership in an emitted MSIX (not runtime behavior)."""

import argparse
import collections
import pathlib
import sys
import xml.etree.ElementTree as ET
import zipfile


FILES = ("OpenConsole.exe", "TerminalConnection.dll", "OpenConsoleInproc.dll")
BLOCK_MAP_NS = "{http://schemas.microsoft.com/appx/2010/blockmap}"


def relevant(name):
    normalized = name.replace("\\", "/").casefold()
    return normalized if normalized.rsplit("/", 1)[-1] in {f.casefold() for f in FILES} else None


def check_package(path, mode):
    with zipfile.ZipFile(path) as package:
        entries = [item for item in package.infolist() if relevant(item.filename)]
        block_map = ET.fromstring(package.read("AppxBlockMap.xml"))
        if block_map.tag != BLOCK_MAP_NS + "BlockMap":
            raise ValueError("Unexpected block-map root or namespace")
        blocks = [item for item in block_map.findall(BLOCK_MAP_NS + "File")
                  if relevant(item.get("Name", ""))]
        archive_names = collections.Counter(relevant(item.filename) for item in entries)
        block_names = collections.Counter(relevant(item.get("Name", "")) for item in blocks)
        expected = collections.Counter(f.casefold() for f in FILES[:2])
        if mode == "preview":
            expected[FILES[2].casefold()] = 1
        if archive_names != expected or block_names != expected:
            raise ValueError(f"{mode}: expected {dict(expected)}, ZIP has {dict(archive_names)}, block map has {dict(block_names)}")
        sizes = {relevant(item.get("Name", "")): int(item.attrib["Size"]) for item in blocks}
        for item in entries:
            if item.file_size != sizes[relevant(item.filename)]:
                raise ValueError(f"ZIP and block-map sizes differ for {item.filename}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=pathlib.Path, help="Path to the emitted .msix")
    parser.add_argument("mode", choices=("normal", "preview"))
    args = parser.parse_args()
    try:
        check_package(args.package, args.mode)
    except (OSError, KeyError, ValueError, zipfile.BadZipFile, ET.ParseError) as error:
        print(f"Package check failed: {error}", file=sys.stderr)
        return 1
    print(f"{args.mode}: console ZIP and block-map membership match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
