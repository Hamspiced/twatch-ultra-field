#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Fetch pinned source checkouts into deps without installing global packages."""
import argparse
import json
from pathlib import Path
import re
import subprocess
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--destination", type=Path, default=ROOT / "deps")
    args = parser.parse_args()
    lock = json.loads((ROOT / "dependencies.lock.json").read_text())
    destination = args.destination.resolve()
    destination.mkdir(parents=True, exist_ok=True)
    for repository in lock["repositories"]:
        name, url, revision = (repository[key] for key in ("directory", "url", "revision"))
        parsed = urlparse(url)
        if not re.fullmatch(r"[A-Za-z0-9_-]+", name) or not re.fullmatch(r"[0-9a-f]{40}", revision):
            raise SystemExit("Invalid dependency lock entry")
        if parsed.scheme != "https" or parsed.netloc != "github.com" or parsed.username:
            raise SystemExit("Only pinned HTTPS GitHub source repositories are accepted")
        target = destination / name
        if target.exists():
            if target.is_symlink() or not (target / ".git").is_dir():
                raise SystemExit(f"Refusing to replace existing directory: {target}")
            actual = subprocess.check_output(
                ["git", "-C", str(target), "rev-parse", "HEAD"], text=True).strip()
            changes = subprocess.check_output(
                ["git", "-C", str(target), "status", "--porcelain"], text=True)
            if actual != revision or changes:
                raise SystemExit(f"Existing dependency differs from clean pinned revision: {target}")
            print(f"Already pinned: {name} {revision}")
            continue
        subprocess.run(["git", "clone", "--filter=blob:none", "--no-checkout", url, str(target)],
                       check=True)
        subprocess.run(["git", "-C", str(target), "fetch", "--depth=1", "origin", revision], check=True)
        subprocess.run(["git", "-C", str(target), "checkout", "--detach", revision], check=True)
        print(f"Pinned: {name} {revision}")
    print("Sources ready; no packages installed and no firmware uploaded.")


if __name__ == "__main__":
    main()
