#!/usr/bin/env python3
"""Archive FakeThroughScope DLL, PDB, shaders, localization, and legacy-compat assets for distribution."""
from __future__ import annotations

import argparse
from pathlib import Path
import zipfile

LEGACY_COMPAT_ASSETS = (
    "Materials/Weapons/FTS/FTS.BGSM.BGEM",
    "Scripts/FakeThroughScope.pex",
    "Scripts/Source/User/FakeThroughScope.psc",
    "Textures/FTS/Empty.dds",
    "Textures/FTS/ReplaceDummy.dds",
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", type=str, required=True)
    parser.add_argument("--dll", type=Path, required=True)
    parser.add_argument("--pdb", type=Path, required=True)
    parser.add_argument("--shaders", type=Path, required=False)
    parser.add_argument("--languages", type=Path, required=False)
    parser.add_argument(
        "--compat-zip",
        type=Path,
        required=False,
        help="Optional legacy release zip to copy whitelisted v1 compatibility assets from.",
    )
    args = parser.parse_args()

    out_dir = Path("artifacts")
    out_dir.mkdir(parents=True, exist_ok=True)

    with zipfile.ZipFile(out_dir / f"{args.name}.zip", "w", zipfile.ZIP_DEFLATED) as rel_zip:
        rel_zip.write(args.dll, f"F4SE/Plugins/{args.dll.name}")
        if args.shaders and args.shaders.is_dir():
            for cso in sorted(args.shaders.glob("*.cso")):
                rel_zip.write(cso, f"Shaders/XiFeiLi/{cso.name}")
        if args.languages and args.languages.is_dir():
            for lang in sorted(args.languages.glob("*.json")):
                rel_zip.write(lang, f"F4SE/Plugins/FTS/Languages/{lang.name}")
        if args.compat_zip:
            with zipfile.ZipFile(args.compat_zip, "r") as legacy_zip:
                for member in LEGACY_COMPAT_ASSETS:
                    rel_zip.writestr(member, legacy_zip.read(member))

    with zipfile.ZipFile(out_dir / f"{args.name}_pdb.zip", "w", zipfile.ZIP_DEFLATED) as dbg_zip:
        dbg_zip.write(args.pdb, args.pdb.name)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
