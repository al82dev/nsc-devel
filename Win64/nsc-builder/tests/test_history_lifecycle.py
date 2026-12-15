"""Exercise finalization, evidence browsing and cleanup in isolated storage."""

import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from nsc_builder import history, history_cleanup, reporting
from nsc_builder.models import CaseOutcome


class HistoryLifecycleTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        history.STORAGE_ROOT.mkdir(parents=True, exist_ok=True)
        self.storage = Path(stack.enter_context(
            tempfile.TemporaryDirectory(prefix="lifecycle-", dir=history.STORAGE_ROOT)
        )).resolve()
        self.root = self.storage / "history"
        stack.enter_context(patch.object(history, "HISTORY_ROOT", self.root))
        stack.enter_context(patch.object(history_cleanup, "STORAGE_ROOT", self.storage))
        stack.enter_context(patch.object(history_cleanup, "HISTORY_ROOT", self.root))
        self.run_id = "20261215-123456-abcdef12"
        self.store = history.EvidenceStore(
            self.run_id, {"run_id": self.run_id, "kind": "build", "variant_count": 1}
        )
        stack.callback(self.store.close)
        self.log = self.store.root / "cases" / "example" / "host.log"
        self.log.parent.mkdir(parents=True)
        self.log.write_text("observación", encoding="utf-8")
        self.outcome = CaseOutcome(
            "example", "example", "contract", "Host", 1, "Debug", "O0",
            "PASS", evidence=str(self.log),
        )

    def test_finish_archives_only_after_the_last_write(self):
        other = self.store.root / "fixtures"
        other.mkdir()
        (other / "test.bin").write_bytes(b"test")
        self.assertTrue(self.log.is_file())
        self.assertFalse((self.store.root / "cases.zip").exists())
        before = reporting.case_evidence_output(self.outcome, self.store.root)
        self.store.finish([self.outcome], False)
        self.assertEqual(history.history_record(self.store.root)[2], "PASSED")
        self.assertFalse(self.log.exists())
        self.assertFalse(other.exists())
        with ZipFile(self.store.root / "fixtures.zip") as archive:
            self.assertEqual(archive.read("test.bin"), b"test")
        self.assertIn("observación", before)
        self.assertEqual(reporting.case_evidence_output(self.outcome, self.store.root), before)
        self.assertFalse(self.log.exists())

    def test_archive_failure_keeps_result_and_files(self):
        with patch.object(history, "archive_assets", side_effect=OSError("disk full")):
            self.store.finish([self.outcome], False)
        self.assertTrue(self.log.is_file())
        self.assertIn("disk full", self.store.log_path.read_text(encoding="utf-8"))
        self.assertEqual(history.history_record(self.store.root)[2], "PASSED")

    def test_cleanup_skips_active_and_unconfirmed_runs(self):
        selected = history_cleanup.history_runs()
        self.assertEqual(selected, (self.run_id,))
        removed, errors = history_cleanup.delete_history_runs(selected)
        self.assertFalse(removed)
        self.assertTrue(errors)
        self.assertTrue(self.log.is_file())
        self.store.finish([self.outcome], False)
        config = self.storage / "config.json"
        config.write_text("{}", encoding="utf-8")
        newer = self.root / "20261215-123458-abcdef34"
        newer.mkdir()
        unrelated = self.root / "other"
        unrelated.mkdir()
        removed, errors = history_cleanup.delete_history_runs(selected + ("..",))
        self.assertEqual(removed, [self.run_id])
        self.assertEqual(len(errors), 1)
        self.assertFalse(self.store.root.exists())
        self.assertTrue(config.is_file())
        self.assertTrue(newer.is_dir())
        self.assertTrue(unrelated.is_dir())

    def test_close_without_finish_retains_interrupted_evidence(self):
        self.store.close()
        self.assertTrue(self.log.is_file())
        self.assertFalse((self.store.root / ".active").exists())
        self.assertEqual(history.history_record(self.store.root)[2], "INCOMPLETE")
