#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Advance references only to an explicitly reviewed, clean upstream checkout."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

from check_upstream import ROOT, digest, load_baseline, safe_path


def pin(checkout, reviewed_revision, root=ROOT):
    if not re.fullmatch(r"[0-9a-f]{40}", reviewed_revision):
        raise ValueError("Supply the full reviewed 40-character commit SHA")
    checkout = checkout.resolve()

    def git(*args):
        return subprocess.check_output(
            ["git", "-C", str(checkout), *args], stderr=subprocess.PIPE)

    if git("rev-parse", "HEAD").decode().strip() != reviewed_revision:
        raise ValueError("Checkout HEAD does not match reviewed revision")
    if git("status", "--porcelain", "--untracked-files=all").strip():
        raise ValueError("Upstream checkout must be clean")
    lock, _ = load_baseline(root)
    tree, blobs = {}, {}
    for entry in git("ls-tree", "-r", "-z", "HEAD").split(b"\0"):
        if not entry:
            continue
        metadata, encoded_path = entry.split(b"\t", 1)
        mode, kind, blob = metadata.decode().split()
        if mode not in ("100644", "100755") or kind != "blob":
            raise ValueError("Upstream symlinks/submodules require manual review")
        path = encoded_path.decode()
        tree[path] = digest(safe_path(checkout, path).read_bytes())
        blobs[path] = blob
    references = {
        path: safe_path(checkout, path).read_bytes() for path in lock["references"]
    }
    if "LICENSE" not in references:
        raise ValueError("Upstream LICENSE reference must be preserved")
    if not set(references).issubset(tree):
        raise ValueError("Every reference must exist in the candidate Git tree")
    # Prepare every input before writing. Native code and adaptation decisions are never replaced.
    lock["revision"] = reviewed_revision
    lock["tree"] = tree
    lock["git_blobs"] = blobs
    lock["references"] = {path: digest(data) for path, data in references.items()}
    for path, data in references.items():
        safe_path(root / "upstream/reference", path).write_bytes(data)
    # Lock is written last so interrupted advancement fails integrity checks.
    (root / "upstream/wardrive-go.lock.json").write_text(json.dumps(lock, indent=2) + "\n")
    return reviewed_revision


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, required=True)
    parser.add_argument("--reviewed-revision", required=True,
                        help="Full SHA reviewed and tested before advancing the baseline")
    args = parser.parse_args()
    try:
        print(f"Pinned reviewed upstream revision: {pin(args.checkout, args.reviewed_revision)}")
        return 0
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"Cannot advance upstream baseline: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
