#!/usr/bin/env python3
"""Generate or check cmake/sourcelist.cmake from src/."""
from __future__ import annotations

import argparse
from pathlib import Path
import sys

SOURCE_TYPES = (".c", ".cpp", ".cxx", ".h", ".hpp", ".hxx", ".hlsli", ".hlsl")


def collect_sources(project_root: Path, directories: list[str]) -> str:
    entries: list[str] = []
    for directory in directories:
        base = project_root / directory
        for path in base.rglob("*"):
            if not path.is_file():
                continue
            rel = path.relative_to(project_root).as_posix()
            if "/BU/" in rel or "/.vscode/" in rel:
                continue
            if path.suffix.lower() in SOURCE_TYPES:
                entries.append(rel)
    entries.sort(key=lambda s: (s.lower(), s))
    lines = ["set(SOURCES\n"] + [f"\t{entry}\n" for entry in entries] + [")\n"]
    return "".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Verify cmake/sourcelist.cmake is up to date")
    args = parser.parse_args()

    project_root = Path(__file__).resolve().parents[1]
    target = project_root / "cmake" / "sourcelist.cmake"
    expected = collect_sources(project_root, ["src"])

    if args.check:
        actual = target.read_text(encoding="utf-8") if target.exists() else ""
        if actual != expected:
            print("cmake/sourcelist.cmake is out of date. Run: python scripts/cmake_generate.py", file=sys.stderr)
            return 1
        return 0

    target.write_text(expected, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
