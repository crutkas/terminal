"""Moves WinUI's two theme XBFs out of a self-contained WT3 portable's resources.pri into loose files (#11).

The self-contained portable's resources.pri embeds Microsoft.UI.Xaml/Themes/themeresources.xbf and generic.xbf.
For each embedded XBF it loads, WinUI keeps MRT Core's buffer and its own copy of it; a loose file isn't copied.
In the bench VM, a .142 lab build converted this way used 1.7 MiB less private commit and 3.4 MiB less private
working set at one tab, with identical frames. Framework-dependent layouts don't carry these two resources (the
Windows App Runtime package does), so this only applies to the self-contained layout.

Usage: python sc_theme_xbf_to_files.py LAYOUT [--makepri PATH] [--skip-mrt-check]

LAYOUT is the unzipped self-contained portable folder; zipping is left to the release flow. Nothing in it changes
unless every check passes:
- each theme XBF is the only, unqualified, EmbeddedData candidate of its URI and starts with "XBF\\0";
- the rebuilt PRI has the same header and qualifier table (incl. which values are the defaults), and every other
  resource keeps its decisions, candidates, qualifiers and values;
- MRT Core, through the layout's own MRM.dll, returns the same bytes for both URIs from the original PRI
  (embedded), from the rebuilt one (a path to the loose file), from the rebuilt one in a moved folder, and from
  the installed layout. That needs a Python of the layout's architecture. Elsewhere, --skip-mrt-check skips it;
  such a result is not release-qualified until the MRT readback has run on that architecture.
If the conversion fails after it started changing the layout, it undoes its changes. If undoing fails too, it says
so and the layout must be discarded and recreated, not retried or packaged.
Prints a JSON summary.
"""

import argparse
import base64
import ctypes as C
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import sysconfig
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path


THEMES = ("generic.xbf", "themeresources.xbf")
THEME_DIR = Path("Microsoft.UI.Xaml", "Themes")
# Used only for qualifiers that no candidate uses (their defaults can't change any lookup). Every other default
# is taken from the original PRI.
FALLBACK_DEFAULTS = {
    "Language": "en-US", "Contrast": "standard", "Scale": "200", "HomeRegion": "001", "TargetSize": "256",
    "LayoutDirection": "LTR", "DXFeatureLevel": "DX9", "Configuration": "", "AlternateForm": "", "Platform": "UAP",
}
PE_MACHINES = {0x8664: "win-amd64", 0xAA64: "win-arm64", 0x014C: "win32"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def find_makepri():
    found = glob.glob(r"C:\Program Files (x86)\Windows Kits\10\bin\10.*\x64\makepri.exe")
    require(found, "MakePri.exe not found; pass --makepri")
    return Path(max(found, key=lambda p: tuple(int(x) for x in Path(p).parts[-3].split("."))))


def makepri(tool, *args):
    run = subprocess.run([str(tool), *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if run.returncode:
        raise RuntimeError(f"MakePri {args[0]}: {run.stdout.decode('utf-16-le', 'replace')}")


def qualifier_set(elem):
    return tuple(tuple(sorted((k, v) for k, v in q.attrib.items() if k != "index")) for q in elem)


def resource_map(doc):
    maps = doc.findall("ResourceMap")
    require(len(maps) == 1, f"expected one resource map, found {len(maps)}")
    return maps[0]


def inventory(doc):
    rows = {}
    for r in resource_map(doc).iter("NamedResource"):
        uri = r.attrib["uri"]
        require(uri not in rows, f"duplicate URI {uri}")
        decisions = tuple(map(qualifier_set, r.findall("Decision/QualifierSet")))
        candidates = []
        for c in r.findall("Candidate"):
            kind = c.attrib["type"]
            require(kind in ("Path", "String", "EmbeddedData"), f"{uri}: candidate type {kind}")
            data = (sha(base64.b64decode(c.findtext("Base64Value"), validate=True))
                    if kind == "EmbeddedData" else c.findtext("Value"))
            candidates.append((kind, qualifier_set(c.find("QualifierSet")), data))
        rows[uri] = (decisions, tuple(candidates))
    return rows


def header_and_qualifiers(doc):
    # Everything in the header and the qualifier table except per-file indexes, order-independent.
    def flatten(elem):
        return sorted((e.tag, tuple(sorted((k, v) for k, v in e.attrib.items() if k != "index")), (e.text or "").strip())
                      for e in elem.iter())

    header, qualifiers = doc.find("PriHeader"), doc.find("QualifierInfo")
    require(header is not None and qualifiers is not None, "dump has no PriHeader or QualifierInfo")
    return flatten(header), flatten(qualifiers)


def config_for(doc):
    defaults = dict(FALLBACK_DEFAULTS)
    found = {}
    for q in doc.iterfind("QualifierInfo/Qualifiers/Qualifier"):
        if float(q.get("scoreAsDefault", "0")) == 1.0:
            found.setdefault(q.get("name"), set()).add(q.get("value"))
    for name, values in found.items():
        require(len(values) == 1, f"qualifier {name} has several default values: {sorted(values)}")
        defaults[name] = values.pop()
    entries = "".join(f'<qualifier name="{k}" value="{v}"/>' for k, v in defaults.items())
    return ('<resources targetOsVersion="10.0.0" majorVersion="1"><index root="\\" startIndexAt="dump.resfiles">'
            f"<default>{entries}</default>"
            '<indexer-config type="PRIINFO"/><indexer-config type="RESFILES" qualifierDelimiter="."/>'
            "</index></resources>")


def rewrite(before_xml, after_xml, uris, loose_root):
    raw = before_xml.read_bytes()
    # Rewrite the text, so every other character (incl. string-resource whitespace) stays as dumped.
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    text = raw.decode(encoding)
    payloads = {}
    for name, uri in uris.items():
        pattern = rf'(<NamedResource\b[^>]*\buri="{re.escape(uri)}"[^>]*>)(.*?)(</NamedResource>)'

        def sub(m):
            body = m[2]
            candidates = ET.fromstring("<r>" + body + "</r>").findall("Candidate")
            require(len(candidates) == 1 and candidates[0].get("type") == "EmbeddedData"
                    and not list(candidates[0].find("QualifierSet")),
                    f"{name}: not a single unqualified embedded candidate (already converted?)")
            blob = base64.b64decode(candidates[0].findtext("Base64Value"), validate=True)
            require(blob[:4] == b"XBF\0", f"{name}: not an XBF payload")
            payloads[name] = blob
            path = THEME_DIR / name
            (loose_root / path.parent).mkdir(parents=True, exist_ok=True)
            (loose_root / path).write_bytes(blob)
            body = body.replace('type="EmbeddedData"', 'type="Path"')
            body, n = re.subn(r"<Base64Value>[^<]+</Base64Value>", lambda _: f"<Value>{path}</Value>", body)
            require(n == 1, f"{name}: payload count {n}")
            return m[1] + body + m[3]

        text, count = re.subn(pattern, sub, text, flags=re.DOTALL)
        require(count == 1, f"{uri}: resource count {count}")
    after_xml.write_bytes(text.encode(encoding))
    return payloads


class ResourceData(C.Structure):
    _fields_ = [("size", C.c_uint32), ("data", C.c_void_p)]


def mrt_read(mrm_dll, pri, uris, pins, expect_files):
    """Child-process check: MRT Core returns the pinned bytes for every URI, embedded or as a file next to pri."""
    dll = C.WinDLL(str(mrm_dll))
    ptr, wide = C.c_void_p, C.c_wchar_p
    dll.MrmCreateResourceManager.argtypes = [wide, C.POINTER(ptr)]
    dll.MrmDestroyResourceManager.argtypes = [ptr]
    dll.MrmDestroyResourceManager.restype = None
    dll.MrmLoadStringOrEmbeddedFromResourceUri.argtypes = [
        ptr, ptr, wide, C.POINTER(C.c_int), C.POINTER(ptr), C.POINTER(ResourceData)]
    dll.MrmFreeResource.argtypes = [ptr]
    dll.MrmFreeResource.restype = None

    def check(hr):
        if hr < 0:
            raise OSError(f"MRT Core HRESULT 0x{hr & 0xffffffff:08x}")

    manager = ptr()
    check(dll.MrmCreateResourceManager(str(pri), C.byref(manager)))
    try:
        for name, uri in uris.items():
            kind, string, blob = C.c_int(), ptr(), ResourceData()
            try:
                check(dll.MrmLoadStringOrEmbeddedFromResourceUri(manager, None, uri, C.byref(kind), C.byref(string),
                                                                 C.byref(blob)))
                if expect_files:
                    require(kind.value == 2 and string.value and not blob.data, f"{name}: expected a file path")
                    actual = Path(C.wstring_at(string)).resolve(strict=True)
                    require(actual == (pri.parent / THEME_DIR / name).resolve(strict=True), f"{name}: wrong file")
                    data = actual.read_bytes()
                else:
                    require(kind.value == 3 and not string.value and blob.data, f"{name}: expected embedded data")
                    data = C.string_at(blob.data, blob.size)
                require(sha(data) == pins[name], f"{name}: MRT returned different bytes")
            finally:
                dll.MrmFreeResource(string)
                dll.MrmFreeResource(blob.data)
    finally:
        dll.MrmDestroyResourceManager(manager)


def run_mrt_child(mrm_dll, pri, uris, pins, expect_files):
    # In a child, so MRM.dll is unloaded (and folders can be moved or deleted) afterwards.
    args = json.dumps({"mrm": str(mrm_dll), "pri": str(pri), "uris": uris, "pins": pins, "files": expect_files})
    subprocess.run([sys.executable, "-B", str(Path(__file__).resolve()), "--mrt-read", args], check=True)


def pe_platform(path):
    data = path.read_bytes()[:4096]
    offset = struct.unpack_from("<I", data, 0x3C)[0]
    require(data[offset:offset + 4] == b"PE\0\0", f"{path.name}: not a PE file")
    return PE_MACHINES.get(struct.unpack_from("<H", data, offset + 4)[0], "unknown")


def convert(layout, tool, mrt_check):
    layout = layout.resolve(strict=True)
    pri, mrm = layout / "resources.pri", layout / "MRM.dll"
    require(pri.is_file() and mrm.is_file(), "not a self-contained layout (no resources.pri or MRM.dll)")
    for name in THEMES:
        require(not (layout / THEME_DIR / name).exists(), f"{THEME_DIR / name} already exists in the layout")
    require(not (layout / (pri.name + ".themexbf-new")).exists(), "a staged resources.pri from an earlier run exists")
    arch = pe_platform(mrm)
    if mrt_check:
        require(arch == sysconfig.get_platform(),
                f"MRM.dll is {arch} but this Python is {sysconfig.get_platform()}; run it there or pass --skip-mrt-check")

    # MakePri can't write its output under %SystemRoot%\TEMP (PRI180), so work next to the layout.
    with tempfile.TemporaryDirectory(dir=layout.parent, prefix=layout.name + ".themexbf-") as temp:
        tmp = Path(temp)
        original_xml, modified_xml, rebuilt_xml = (tmp / f"{n}.pri.xml" for n in ("original", "modified", "rebuilt"))
        loose = tmp / "loose"
        loose.mkdir()
        makepri(tool, "dump", "/if", pri, "/of", original_xml, "/dt", "detailed")
        original_doc = ET.parse(original_xml).getroot()
        map_name = resource_map(original_doc).get("name")
        uris = {n: f"ms-resource://{map_name}/Files/{THEME_DIR.as_posix()}/{n}" for n in THEMES}

        payloads = rewrite(original_xml, modified_xml, uris, loose)
        pins = {n: sha(b) for n, b in payloads.items()}
        (tmp / "dump.resfiles").write_text(str(modified_xml) + "\n", encoding="utf-8")
        config = tmp / "config.xml"
        config.write_text(config_for(original_doc), encoding="utf-8")
        rebuilt = loose / "resources.pri"
        makepri(tool, "new", "/pr", tmp, "/cf", config, "/in", map_name, "/of", rebuilt)
        makepri(tool, "dump", "/if", rebuilt, "/of", rebuilt_xml, "/dt", "detailed")
        rebuilt_doc = ET.parse(rebuilt_xml).getroot()

        for section, before, after in zip(("header", "qualifier table"), header_and_qualifiers(original_doc),
                                          header_and_qualifiers(rebuilt_doc)):
            if before != after:
                gone = [e for e in before if e not in after][:3]
                added = [e for e in after if e not in before][:3]
                raise ValueError(f"the rebuilt PRI's {section} differs: missing {gone}, added {added}")
        rows, after = inventory(original_doc), inventory(rebuilt_doc)
        for name, uri in uris.items():
            decisions, _ = rows[uri]
            rows[uri] = decisions, (("Path", (), str(THEME_DIR / name)),)
        mismatches = sorted(k for k in rows.keys() | after.keys() if rows.get(k) != after.get(k))
        require(not mismatches, f"{len(mismatches)} resources changed in the rebuilt PRI, first {mismatches[:1]}")

        if mrt_check:
            # The rebuilt PRI needs MRM.dll's dependencies beside it, as in the layout.
            run_mrt_child(mrm, pri, uris, pins, False)
            run_mrt_child(mrm, rebuilt, uris, pins, True)
            moved = tmp / "moved folder"
            loose.rename(moved)
            run_mrt_child(mrm, moved / "resources.pri", uris, pins, True)
            moved.rename(loose)

        # The work folder is beside the layout (same volume), so os.replace from it and into the layout is atomic.
        backup = tmp / "resources.pri.embedded"
        shutil.copy2(pri, backup)
        original = {"sha256": sha(backup.read_bytes()), "bytes": backup.stat().st_size}
        staged = layout / (pri.name + ".themexbf-new")
        new_dirs = [d for d in (layout / THEME_DIR.parent, layout / THEME_DIR) if not d.exists()]
        # Every path is recorded before it's written, so a copy that fails part way is removed too.
        installed = []
        replaced = False
        try:
            for name in THEMES:
                target = layout / THEME_DIR / name
                installed.append(target)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(loose / THEME_DIR / name, target)
            # resources.pri is only ever swapped whole: a failed copy leaves the original untouched.
            installed.append(staged)
            shutil.copy2(rebuilt, staged)
            os.replace(staged, pri)
            replaced = True
            if mrt_check:
                run_mrt_child(mrm, pri, uris, pins, True)
        except BaseException as error:
            # Every step is tried even if an earlier one fails. If any fails, the layout is in an unknown state.
            failures = []
            steps = [lambda: os.replace(backup, pri)] if replaced else []
            steps += [lambda t=t: t.unlink(missing_ok=True) for t in installed]
            steps += [lambda d=d: d.exists() and not any(d.iterdir()) and d.rmdir() for d in reversed(new_dirs)]
            for step in steps:
                try:
                    step()
                except OSError as e:
                    failures.append(str(e))
            if failures:
                raise RuntimeError(f"{layout}: rollback failed ({'; '.join(failures)}). The layout is unusable: discard and "
                                   "recreate it; don't retry on it or package it.") from error
            raise

        return {
            "layout": str(layout), "platform": arch, "makepri": str(tool), "resource_map": map_name,
            "resources": len(rows), "candidates": sum(len(c) for _, c in rows.values()), "changed_candidates": 2,
            "original_pri": original,
            "rebuilt_pri": {"sha256": sha(pri.read_bytes()), "bytes": pri.stat().st_size},
            "loose_files": {str(THEME_DIR / n): {"sha256": pins[n], "bytes": len(payloads[n])} for n in THEMES},
            "mrt_checked": mrt_check,
            # Only a run with the MRT readback on the layout's own architecture qualifies a layout for release.
            "release_qualified": mrt_check,
        }


def main(argv):
    if argv[:1] == ["--mrt-read"]:
        a = json.loads(argv[1])
        mrt_read(Path(a["mrm"]), Path(a["pri"]), a["uris"], a["pins"], a["files"])
        return
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("layout", type=Path, help="unzipped self-contained portable folder")
    parser.add_argument("--makepri", type=Path, help="MakePri.exe (default: the newest Windows 10 SDK x64 one)")
    parser.add_argument("--skip-mrt-check", action="store_true",
                        help="for a layout of another architecture; the result is not release-qualified")
    args = parser.parse_args(argv)
    if args.skip_mrt_check:
        print("warning: --skip-mrt-check: not release-qualified until MRT reads it back on the layout's architecture",
              file=sys.stderr)
    print(json.dumps(convert(args.layout, args.makepri or find_makepri(), not args.skip_mrt_check), indent=2))


if __name__ == "__main__":
    main(sys.argv[1:])
