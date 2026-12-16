"""Exercise run cleanup with synthetic reports in a private storage root."""

import json
import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from nsc_builder import history_cleanup, storage_runs


class StorageRunsTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        base = history_cleanup.STORAGE_ROOT
        base.mkdir(parents=True, exist_ok=True)
        self.storage = Path(stack.enter_context(
            tempfile.TemporaryDirectory(prefix="retention-test-", dir=base)
        )).resolve()
        self.history = self.storage / "history"
        stack.enter_context(patch.object(history_cleanup, "STORAGE_ROOT", self.storage))
        stack.enter_context(patch.object(history_cleanup, "HISTORY_ROOT", self.history))

    def run_folder(self, number, status="PASS", second=None):
        name = f"20261215-123456-{number:08x}"
        root = self.history / name
        root.mkdir(parents=True)
        overall = {"PASS": "PASSED", "FAIL": "FAILED", "CANCELLED": "CANCELLED"}[status]
        finished = second if second is not None else number
        counts = {status: 1}
        report = {
            "run_id": name,
            "status": overall,
            "finished_at": f"2026-12-15T12:34:{finished:02d}+00:00",
            "counts": counts,
            "results": [{"key": "test", "status": status, "evidence": "cases/keep.obj"}],
        }
        event = {"kind": "RUN_FINISHED", "payload": {"status": overall, "counts": counts}}
        metadata = {"run_id": name, "kind": "build", "variant_count": 1}
        for filename, value in (
            ("results.json", report), ("metadata.json", metadata), ("events.jsonl", event)
        ):
            (root / filename).write_text(json.dumps(value) + "\n", encoding="utf-8")
        (root / "summary.md").write_text(overall, encoding="utf-8")
        return root

    def test_pruning_is_selective_and_keeps_diagnostics(self):
        root = self.run_folder(1)
        (root / ".active").touch()
        temp = root / "cases" / "sample" / "process" / "temp"
        temp.mkdir(parents=True)
        evidence = temp.parent / "evidence"
        evidence.mkdir()
        protected = [root / "cases" / "keep.obj", evidence / "diagnostic.tmp"]
        protected += [temp / ("file." + suffix) for suffix in (
            "log", "json", "dmp", "pdb", "exe", "dll", "lib", "nsmeta", "txt", "bin",
        )]
        objects = [temp / "first.OBJ", temp / "second.o"]
        temporary = [temp / "work.tmp", temp / "other.TEMP"]
        for path in protected + objects + temporary:
            path.write_bytes(b"data")
        self.assertEqual(storage_runs.prune_run(root, False, False), [])
        self.assertTrue(all(path.exists() for path in objects + temporary))
        self.assertEqual(storage_runs.prune_run(root, True, False), [])
        self.assertFalse(any(path.exists() for path in temporary))
        self.assertTrue(all(path.exists() for path in objects))
        self.assertEqual(storage_runs.prune_run(root, False, True), [])
        self.assertFalse(any(path.exists() for path in objects))
        self.assertTrue((root / ".active").exists())
        for path in protected:
            self.assertEqual(path.read_bytes(), b"data")

    def test_retention_only_counts_successes_and_uses_completion_time(self):
        current = self.run_folder(1)
        (current / ".active").touch()
        latest = self.run_folder(2, second=50)
        older = self.run_folder(3)
        failed = self.run_folder(4, "FAIL")
        cancelled = self.run_folder(5, "CANCELLED")
        active = self.run_folder(6)
        (active / ".active").touch()
        incomplete = self.run_folder(7)
        (incomplete / "results.json").unlink()
        malformed = self.run_folder(8)
        (malformed / "events.jsonl").write_text("{}", encoding="utf-8")
        self.assertEqual(storage_runs.apply_retention(current, 2, 0), [])
        self.assertFalse(older.exists())
        for path in (latest, current, active, failed, cancelled, incomplete, malformed):
            self.assertTrue(path.is_dir())

    def test_size_includes_nested_files_and_protects_oversized_current(self):
        older = self.run_folder(1)
        latest = self.run_folder(2)
        current = self.run_folder(3)
        (older / "cases").mkdir()
        (older / "cases" / "output.bin").write_bytes(bytes(4096))
        with patch.object(storage_runs, "_GIB", 4096):
            self.assertEqual(storage_runs.apply_retention(current, 0, 0), [])
            self.assertTrue(older.exists())
            self.assertEqual(storage_runs.apply_retention(current, 0, 1), [])
            self.assertFalse(older.exists())
            self.assertTrue(latest.exists())
            (current / "cases.zip").write_bytes(bytes(4096))
            self.assertTrue(storage_runs.apply_retention(current, 0, 1))
            self.assertFalse(latest.exists())
            self.assertTrue(current.is_dir())

    def test_reject_foreign_paths_and_invalid_limits(self):
        first = self.run_folder(1)
        current = self.run_folder(2)
        for foreign in (self.storage / first.name, self.history / "other"):
            path = foreign / "cases" / "sample.obj"
            path.parent.mkdir(parents=True)
            path.touch()
            self.assertTrue(storage_runs.prune_run(foreign, True, True))
            self.assertTrue(path.exists())
            self.assertTrue(storage_runs.apply_retention(foreign, 1, 0))
        self.assertTrue(storage_runs.apply_retention(current, -1, 0))
        self.assertTrue(first.is_dir())

    def test_preflight_rejects_linked_subtree_for_both_operations(self):
        first = self.run_folder(1)
        current = self.run_folder(2)
        obj = first / "cases" / "sample.obj"
        obj.parent.mkdir()
        obj.touch()
        with patch.object(storage_runs, "_inventory", side_effect=ValueError("junction")):
            self.assertTrue(storage_runs.prune_run(first, True, True))
            self.assertTrue(storage_runs.apply_retention(current, 1, 0))
        self.assertTrue(obj.is_file())


if __name__ == "__main__":
    unittest.main()
