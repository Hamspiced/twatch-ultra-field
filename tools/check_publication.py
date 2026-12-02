#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Audit the Git index without printing matched secret values."""
import argparse
import json
from pathlib import Path, PurePosixPath
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PUBLIC_ROOTS = {
    ".github", "adapters", "apps", "config", "core", "examples", "firmware",
    "sd-assets", "tests", "tools", "ui", "upstream",
}
PUBLIC_FILES = {
    ".gitignore", "CMakeLists.txt", "LICENSE", "NOTICE", "README.md",
    "SECURITY.md", "THIRD_PARTY_NOTICES", "dependencies.lock.json", "project.json",
}
FIXTURES = {
    "tests/fixtures/journal-v1.bin", "tests/fixtures/journal-v2.bin",
    "tests/fixtures/vault-v1.bin",
}
PATTERNS = {
    "private_key": re.compile(rb"-----BEGIN (?:RSA |EC |OPENSSH |DSA )?PRIVATE KEY-----"),
    "github_credential": re.compile(rb"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{30,})\b"),
    "aws_access_key": re.compile(rb"\b(?:AKIA|ASIA)[A-Z0-9]{16}\b"),
    "local_home": re.compile(rb"/(?:Users|home)/[A-Za-z0-9_.-]+/"),
    "local_staging": re.compile(rb"/tmp/(?:twatch-ultra-agents|twatch-ultra-field)/"),
    "device_serial_port": re.compile(rb"/dev/cu[.]usbmodem[0-9]+"),
}

def git(*args):
    return subprocess.check_output(["git", "--no-pager", "-C", str(ROOT), *args])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    findings = []
    files = git("ls-files", "--stage", "-z").split(b"\0")
    count = total = 0
    for entry in filter(None, files):
        header, raw_path = entry.split(b"\t", 1)
        mode, _, stage = header.split()
        path = raw_path.decode()
        parts = PurePosixPath(path).parts
        count += 1
        if mode not in (b"100644", b"100755") or stage != b"0":
            findings.append({"path": path, "reason": "nonregular_or_unmerged_file"})
            continue
        if path not in PUBLIC_FILES and parts[0] not in PUBLIC_ROOTS:
            findings.append({"path": path, "reason": "outside_public_allowlist"})
        if any(part in ("__pycache__", ".DS_Store", "backups", "captures", "secrets", "credentials") for part in parts):
            findings.append({"path": path, "reason": "private_or_generated_path"})
        suffix = PurePosixPath(path).suffix.lower()
        if suffix in (".elf", ".map", ".o", ".a", ".pem", ".key", ".p12", ".pfx", ".pcap", ".pcapng", ".log"):
            findings.append({"path": path, "reason": "forbidden_artifact_type"})
        if suffix == ".bin" and path not in FIXTURES:
            findings.append({"path": path, "reason": "unexpected_binary"})
        data = git("show", ":" + path)
        total += len(data)
        if len(data) > 20 * 1024 * 1024:
            findings.append({"path": path, "reason": "oversized_file"})
        if suffix == ".fdb" and path not in {
            "sd-assets/identification/oui.fdb", "sd-assets/identification/company.fdb",
            "sd-assets/identification/service.fdb",
        }:
            findings.append({"path": path, "reason": "unexpected_database"})
        # Binary exceptions are deterministic fixtures/public data, never serial
        # recordings. Their provenance and reproducibility are checked separately.
        if path in FIXTURES or suffix == ".fdb":
            continue
        for name, pattern in PATTERNS.items():
            for match in pattern.finditer(data):
                findings.append({"path": path, "line": data[:match.start()].count(b"\n") + 1, "reason": name})
    print(json.dumps({"indexed_files": count, "indexed_bytes": total, "findings": findings}, indent=2))
    if findings:
        raise SystemExit(1)

if __name__ == "__main__":
    main()
