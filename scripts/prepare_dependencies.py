#!/usr/bin/env python3
"""Prepare or verify pinned CommonLibF4-AIO and latest Dear ImGui (docking) checkouts."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys

PROJECT = Path(__file__).resolve().parents[1]
LOCK_FILE = PROJECT / "cmake" / "Dependencies.lock.json"


def git(cwd: Path, *args: str) -> str:
    return subprocess.run(
        ["git", "-C", str(cwd), *args],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    ).stdout.strip()


def verify_aio(aio_root: Path, spec: dict) -> dict:
    if not aio_root.exists():
        raise RuntimeError(f"CommonLibF4-AIO missing at {aio_root}; run python scripts/prepare_dependencies.py")
    verified: dict[str, str] = {}
    for relative, expected in {".": spec["commit"], **spec["submodules"]}.items():
        directory = aio_root / relative
        actual = git(directory, "rev-parse", "HEAD")
        if actual != expected:
            raise RuntimeError(f"{directory}: expected {expected}, found {actual}")
        if git(directory, "status", "--porcelain", "--untracked-files=all"):
            raise RuntimeError(f"{directory}: local modifications found in read-only upstream checkout")
        verified[relative] = actual
    return verified


def prepare_aio(aio_root: Path, spec: dict) -> dict:
    if not aio_root.exists():
        aio_root.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["git", "clone", "--no-checkout", spec["repository"], str(aio_root)], check=True)
        git(aio_root, "checkout", "--detach", spec["commit"])
        git(aio_root, "submodule", "update", "--init", "--recursive")
    return verify_aio(aio_root, spec)


def verify_imgui(imgui_root: Path, spec: dict) -> str:
    if not imgui_root.exists():
        raise RuntimeError(f"ImGui missing at {imgui_root}; run python scripts/prepare_dependencies.py")
    actual = git(imgui_root, "rev-parse", "HEAD")
    if actual != spec["commit"]:
        raise RuntimeError(f"{imgui_root}: expected {spec['commit']}, found {actual}")
    if git(imgui_root, "status", "--porcelain", "--untracked-files=all"):
        raise RuntimeError(f"{imgui_root}: local modifications found in read-only upstream checkout")
    return actual


def prepare_imgui(imgui_root: Path, spec: dict) -> str:
    if not imgui_root.exists():
        imgui_root.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            [
                "git",
                "clone",
                "--filter=blob:none",
                "--no-checkout",
                "--branch",
                spec["branch"],
                spec["repository"],
                str(imgui_root),
            ],
            check=True,
        )
        git(imgui_root, "checkout", "--detach", spec["commit"])
    return verify_imgui(imgui_root, spec)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--external-dir", type=Path, default=PROJECT / "external")
    parser.add_argument("--verify", action="store_true", help="Verify existing checkouts offline without fetching")
    args = parser.parse_args()

    lock = json.loads(LOCK_FILE.read_text(encoding="utf-8"))
    ext_dir = args.external_dir.resolve()
    aio_root = ext_dir / "commonlibf4-aio"
    imgui_root = ext_dir / "imgui"

    if args.verify:
        result = {
            "commonlibf4_aio": verify_aio(aio_root, lock["commonlibf4_aio"]),
            "imgui": verify_imgui(imgui_root, lock["imgui"]),
        }
    else:
        result = {
            "commonlibf4_aio": prepare_aio(aio_root, lock["commonlibf4_aio"]),
            "imgui": prepare_imgui(imgui_root, lock["imgui"]),
        }

    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, subprocess.CalledProcessError) as exc:
        print(f"Dependency error: {exc}", file=sys.stderr)
        if isinstance(exc, subprocess.CalledProcessError) and exc.stderr:
            print(exc.stderr, file=sys.stderr)
        sys.exit(1)
