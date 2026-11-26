#!/usr/bin/env python3
"""Check that steam_api.exp matches the C ABI defined by the guest sources."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_DIR = ROOT / "darling" / "src"
EXPORT_LIST = ROOT / "darling" / "steam_api.exp"

FUNCTION = re.compile(
    r"(?m)^[A-Za-z_][A-Za-z0-9_:<>,\s\*]*\b"
    r"(Steam(?:API|Internal)?_[A-Za-z0-9_]+|CreateInterface)\s*\("
)
ACCESSOR = re.compile(r"DEFINE_(?:GAMESERVER_)?ACCESSOR\((SteamAPI_[A-Za-z0-9_]+)\s*,")


def defined_names():
    names = set()
    for path in (SOURCE_DIR / "steam_api.cpp", SOURCE_DIR / "steam_api_flat.cpp"):
        text = path.read_text()
        names.update(match.group(1) for match in FUNCTION.finditer(text))
        names.update(match.group(1) for match in ACCESSOR.finditer(text))
    return names


def exported_names():
    names = set()
    for line in EXPORT_LIST.read_text().splitlines():
        if line and not line.startswith("_"):
            print(f"bad export line: {line!r}", file=sys.stderr)
            return None
        if line:
            names.add(line[1:])
    return names


def main():
    exported = exported_names()
    if exported is None:
        return 1
    defined = defined_names()
    ok = True
    for name in sorted(defined - exported):
        print(f"missing from steam_api.exp: {name}", file=sys.stderr)
        ok = False
    for name in sorted(exported - defined):
        print(f"steam_api.exp has no definition: {name}", file=sys.stderr)
        ok = False
    if not ok:
        return 1
    print(f"steam_exports: PASS ({len(defined)} symbols)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
