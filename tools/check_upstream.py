#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Review upstream changes without modifying the pinned baseline or native app."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import sys
import urllib.parse
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
API = "https://api.github.com/repos/RocketGod-git/wardrive-go"
RAW = "https://raw.githubusercontent.com/RocketGod-git/wardrive-go"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def safe_path(root, relative):
    path = PurePosixPath(relative)
    if path.is_absolute() or ".." in path.parts or "\\" in relative:
        raise ValueError("Unsafe upstream path")
    resolved = (root / str(path)).resolve()
    if not resolved.is_relative_to(root.resolve()):
        raise ValueError("Upstream path escapes checkout")
    return resolved


def load_baseline(root=ROOT):
    lock = json.loads((root / "upstream/wardrive-go.lock.json").read_text())
    baseline = {}
    for path, expected in lock["references"].items():
        data = safe_path(root / "upstream/reference", path).read_bytes()
        if digest(data) != expected:
            raise ValueError(f"Pinned reference modified: {path}")
        baseline[path] = data
    return lock, baseline


def watched(path, lock):
    return path == "LICENSE" or any(path.startswith(p) for p in lock["watch_prefixes"])


def review(lock, baseline, candidate_hashes, read_candidate, revision):
    changes = []
    paths = set(lock["tree"]) | set(candidate_hashes)
    for path in sorted(paths):
        if not watched(path, lock):
            continue
        before = lock["tree"].get(path)
        after = candidate_hashes.get(path)
        if before == after:
            continue
        change = {
            "path": path,
            "change": "added" if before is None else "deleted" if after is None else "modified",
            "adaptations": [
                item["module"] for item in lock["adaptations"] if path in item["upstream"]
            ],
        }
        if path in baseline:
            new_data = read_candidate(path) if after is not None else b""
            if after is not None and digest(new_data) != after:
                raise ValueError(f"Candidate changed during review: {path}")
            change["diff"] = "".join(difflib.unified_diff(
                baseline[path].decode("utf-8").splitlines(keepends=True),
                new_data.decode("utf-8").splitlines(keepends=True),
                fromfile=f"baseline/{path}", tofile=f"candidate/{path}"))
        changes.append(change)
    return {
        "baseline": lock["revision"],
        "candidate": revision,
        "review_required": bool(changes),
        "changes": changes,
        "notice": "Review and port changes manually; this tool never advances the baseline.",
    }


def local_candidate(root, lock):
    files = {}
    for path in root.rglob("*"):
        if ".git" in path.parts or path.is_symlink() or not path.is_file():
            continue
        relative = path.relative_to(root).as_posix()
        if watched(relative, lock):
            files[relative] = digest(path.read_bytes())
    return files, lambda path: safe_path(root, path).read_bytes()


def fetch(url):
    request = urllib.request.Request(url, headers={"User-Agent": "twatch-upstream-review"})
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read()


def remote_candidate(ref, lock):
    commit = json.loads(fetch(f"{API}/commits/{urllib.parse.quote(ref, safe='')}"))["sha"]
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Invalid resolved revision")
    tree = json.loads(fetch(f"{API}/git/trees/{commit}?recursive=1"))
    if tree.get("truncated"):
        raise ValueError("Incomplete upstream tree; use a local checkout")
    files = {}
    content = {}
    for entry in tree["tree"]:
        path = entry["path"]
        if entry["type"] != "blob" or not watched(path, lock):
            continue
        # Use Git's blob ID to avoid downloading unchanged reference and Android files.
        if lock["git_blobs"].get(path) == entry["sha"]:
            files[path] = lock["tree"][path]
        else:
            data = fetch(f"{RAW}/{commit}/{urllib.parse.quote(path, safe='/')}")
            content[path] = data
            files[path] = digest(data)
    return files, lambda path: content[path], commit


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--candidate-root", type=Path, help="Offline upstream checkout")
    group.add_argument("--ref", default=None, help="Upstream branch, tag or commit; default main")
    args = parser.parse_args(argv)
    try:
        lock, baseline = load_baseline()
        if args.candidate_root:
            root = args.candidate_root.resolve()
            if not root.is_dir():
                raise ValueError("Candidate checkout does not exist")
            hashes, read = local_candidate(root, lock)
            revision = f"local:{root}"
        else:
            hashes, read, revision = remote_candidate(args.ref or "main", lock)
        report = review(lock, baseline, hashes, read, revision)
        print(json.dumps(report, indent=2))
        return 1 if report["review_required"] else 0
    except (OSError, ValueError, KeyError) as error:
        print(f"Upstream review failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
