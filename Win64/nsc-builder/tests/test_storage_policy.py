"""Exercise maintenance only inside isolated Builder storage."""
from contextlib import ExitStack
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nsc_builder import storage, history, history_cleanup
from nsc_builder.models import CaseOutcome
from nsc_builder.storage import Policy, BuilderConfig, BuildItem


class StoragePolicyTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory(dir=Path(__file__).parents[1])))
        for module in (storage, history, history_cleanup):
            stack.enter_context(patch.multiple(module, STORAGE_ROOT=self.root, HISTORY_ROOT=self.root / "history"))
        stack.enter_context(patch.object(storage, "CONFIG_PATH", self.root / "settings" / "config.json"))
        self.config = BuilderConfig()
        self.new_run = "20261215-172121-12345678"

    def start(self):
        store = history.EvidenceStore(self.new_run, {"run_id": self.new_run, "kind": "compiler-build"})
        self.addCleanup(store.close)
        folder = store.root / "cases"
        folder.mkdir()
        for name in ("test.obj", "log.txt", "test.tmp", "test.nsmeta"):
            (folder / name).write_text(name)
        return store

    def finish(self, store, status="PASS"):
        store.finish([CaseOutcome("id", "id", "contract", "Host", 1, "Debug", "O0", status)], False)
        self.assertFalse(store.archive_warnings, store.archive_warnings)

    def test_default_removes_objects_before_compression(self):
        store = self.start()
        self.finish(store)
        with ZipFile(store.root / "cases.zip") as archive:
            self.assertEqual(sorted(archive.namelist()), ["log.txt", "test.nsmeta"])

    def test_failure_retains_objects_and_settings_survive_reload(self):
        policy = Policy(archive=False, keep_runs=1)
        storage.save_policy(policy)
        self.assertEqual(storage.load_policy(), policy)
        store = self.start()
        self.finish(store, "FAIL")
        self.assertTrue((store.root / "cases/test.obj").is_file())
        self.assertFalse((store.root / "cases.zip").exists())

    def test_active_and_changed_runs_survive_manual_cleanup(self):
        store = self.start()
        with self.assertRaises(RuntimeError):
            storage.clean(self.config, [])
        self.finish(store)
        with patch.object(storage, "scan_builds", return_value=[]):
            items = storage.scan(self.config)
            self.assertEqual(len(items), 1)
            (store.root / "extra").touch()
            self.assertTrue(storage.clean(self.config, items)[1])
            self.assertTrue(store.root.exists())
            freed, errors = storage.clean(self.config, storage.scan(self.config))
            self.assertGreater(freed, 0)
            self.assertFalse(errors)
            self.assertFalse(store.root.exists())

    def test_maintenance_is_exclusive(self):
        with storage.storage_gate():
            with self.assertRaises(RuntimeError):
                self.start()
        self.assertFalse((self.root / "history" / self.new_run).exists())

    def test_automatic_scope_excludes_unrelated_outputs(self):
        items = [BuildItem(key, self.root / key, 3) for key in ("compiler", "tests", "legacy", "nsdbg", "pdb")]
        with patch.object(storage, "scan_builds", return_value=items), \
             patch.object(storage, "delete_builds", return_value=(3, [])) as delete:
            for kind in ("compiler-configure", "nsdbg-deploy", "tests-build"):
                storage.finish_maintenance(self.root, Policy(compiler_objects=True), self.config, kind, True)
            delete.assert_not_called()
            storage.finish_maintenance(self.root, Policy(compiler_objects=True), self.config, "nsdbg-build", True)
            delete.assert_called_once_with(self.config, [items[3]])

    def test_invalid_policy_rejected(self):
        with self.assertRaises(ValueError):
            Policy(keep_runs=-1)
        with self.assertRaises(ValueError):
            Policy(compiler_objects="false")
