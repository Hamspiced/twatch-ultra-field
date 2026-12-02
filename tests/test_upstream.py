# SPDX-License-Identifier: GPL-3.0-only
import copy
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import sys
import re

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("check_upstream", ROOT / "tools/check_upstream.py")
upstream = importlib.util.module_from_spec(spec)
spec.loader.exec_module(upstream)
sys.path.insert(0, str(ROOT / "tools"))
import pin_upstream


class UpstreamTests(unittest.TestCase):
    def setUp(self):
        self.lock, self.baseline = upstream.load_baseline()

    def test_baseline_integrity(self):
        self.assertGreater(len(self.baseline), 5)
        self.assertIn("LICENSE", self.baseline)

    def test_upstream_signal_range_contract(self):
        path = next(p for p in self.baseline if p.endswith("Models.kt"))
        source = self.baseline[path].decode()
        for name, low, high in [("BLE", "-95.0", "-50.0"),
                                ("WIFI", "-90.0", "-35.0"),
                                ("CELL", "-120.0", "-60.0")]:
            pattern = rf"SignalType\.{name}\s*->\s*{re.escape(low)} to {re.escape(high)}"
            self.assertRegex(source, pattern, "Review signal_strength and its native tests")

    def test_unchanged(self):
        report = upstream.review(self.lock, self.baseline, self.lock["tree"],
                                 lambda _: self.fail("Unneeded content read"), "same")
        self.assertFalse(report["review_required"])

    def test_modified_adaptation(self):
        path = next(p for p in self.baseline if p.endswith("WigleCsv.kt"))
        changed = self.baseline[path] + b"\n// candidate regression fixture\n"
        hashes = dict(self.lock["tree"])
        hashes[path] = upstream.digest(changed)
        report = upstream.review(self.lock, self.baseline, hashes, lambda _: changed, "next")
        self.assertEqual(len(report["changes"]), 1)
        self.assertIn("csv", report["changes"][0]["adaptations"])
        self.assertIn("+// candidate regression fixture", report["changes"][0]["diff"])

    def test_new_and_deleted_paths(self):
        hashes = dict(self.lock["tree"])
        deleted = next(p for p in self.baseline if p.endswith("Models.kt"))
        del hashes[deleted]
        added = self.lock["watch_prefixes"][0] + "NewFeature.kt"
        hashes[added] = upstream.digest(b"new")
        report = upstream.review(self.lock, self.baseline, hashes, lambda _: b"", "next")
        self.assertEqual({x["change"] for x in report["changes"]}, {"added", "deleted"})

    def test_tampered_reference(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "upstream/reference").mkdir(parents=True)
            lock = copy.deepcopy(self.lock)
            lock["references"] = {"LICENSE": "wrong"}
            import json
            (root / "upstream/wardrive-go.lock.json").write_text(json.dumps(lock))
            (root / "upstream/reference/LICENSE").write_text("changed")
            with self.assertRaises(ValueError):
                upstream.load_baseline(root)

    def test_missing_candidate_content_fails_integrity(self):
        path = next(p for p in self.baseline if p.endswith("WigleCsv.kt"))
        hashes = dict(self.lock["tree"])
        hashes[path] = upstream.digest(b"expected")
        with self.assertRaises(ValueError):
            upstream.review(self.lock, self.baseline, hashes, lambda _: b"raced", "next")

    def test_path_traversal_rejected(self):
        for path in ["../secret", "/absolute", "a\\b"]:
            with self.assertRaises(ValueError):
                upstream.safe_path(ROOT, path)


    def test_pin_rejects_short_or_wrong_revision(self):
        with self.assertRaises(ValueError):
            pin_upstream.pin(ROOT, "main")
        with mock.patch.object(pin_upstream.subprocess, "check_output",
                               return_value=b"a" * 40 + b"\n"):
            with self.assertRaises(ValueError):
                pin_upstream.pin(ROOT, "b" * 40)

    def test_pin_rejects_dirty_checkout(self):
        revision = "a" * 40
        with mock.patch.object(pin_upstream.subprocess, "check_output",
                               side_effect=[(revision + "\n").encode(), b" M source.kt\n"]):
            with self.assertRaises(ValueError):
                pin_upstream.pin(ROOT, revision)

    def test_pin_preserves_native_sources(self):
        revision = "a" * 40
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "app"
            checkout = Path(directory) / "upstream"
            checkout.mkdir()
            (checkout / "LICENSE").write_text("license\n")
            (root / "upstream/reference").mkdir(parents=True)
            (root / "native.cpp").write_text("unchanged native\n")
            (root / "upstream/reference/LICENSE").write_text("license\n")
            import json
            lock = {"references": {"LICENSE": upstream.digest(b"license\n")}}
            (root / "upstream/wardrive-go.lock.json").write_text(json.dumps(lock))
            outputs = [(revision + "\n").encode(), b"",
                       b"100644 blob 1111111111111111111111111111111111111111\tLICENSE\0"]
            with mock.patch.object(pin_upstream.subprocess, "check_output", side_effect=outputs):
                self.assertEqual(pin_upstream.pin(checkout, revision, root), revision)
            self.assertEqual((root / "native.cpp").read_text(), "unchanged native\n")
            updated = json.loads((root / "upstream/wardrive-go.lock.json").read_text())
            self.assertEqual(updated["revision"], revision)
            self.assertEqual(updated["references"]["LICENSE"], upstream.digest(b"license\n"))


if __name__ == "__main__":
    unittest.main()
