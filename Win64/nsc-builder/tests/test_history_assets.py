from __future__ import annotations

import os
import stat
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


MODULAR_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULAR_ROOT))

from nsc_builder import history_assets as assets
from nsc_builder.paths import STORAGE_ROOT


class HistoryAssetsTest(unittest.TestCase):
    def setUp(self) -> None:
        STORAGE_ROOT.mkdir(parents=True, exist_ok=True)
        temp = tempfile.TemporaryDirectory(prefix="archive-test-", dir=STORAGE_ROOT)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "run"
        history = patch.object(assets, "HISTORY_ROOT", self.root.parent)
        history.start()
        self.addCleanup(history.stop)
        self.folder = self.root / "cases.v2"
        self.case = self.folder / "á"
        self.case.mkdir(parents=True)
        self.record = self.case / "output.log"
        self.record.write_bytes(b"evidence\r\n")
        self.archive = self.root / "cases.v2.zip"

    def test_round_trip_and_lazy_reads(self) -> None:
        for name in ("summary.md", "full.log", "results.json"):
            (self.root / name).write_bytes(b"report")
        (self.root / "resources").mkdir()
        (self.root / "resources" / "blob").write_bytes(bytes(range(256)))
        (self.case / "empty").mkdir()
        (self.case / "b.log").write_bytes(b"two")
        (self.case / "a.log").write_bytes(b"one\xff")
        (self.case / "ignore.txt").write_bytes(b"other")
        (self.folder / "parent.log").write_bytes(b"parent")
        self.assertEqual(assets.archive_assets(self.root), [])
        self.assertEqual(assets.archive_assets(self.root), [])
        self.assertEqual({p.name for p in self.root.iterdir()}, {
            "summary.md", "full.log", "results.json", "cases.v2.zip", "resources.zip",
        })
        for name in ("summary.md", "full.log", "results.json"):
            self.assertEqual((self.root / name).read_bytes(), b"report")
        with zipfile.ZipFile(self.archive) as archive:
            self.assertIsNone(archive.testzip())
            self.assertIn("á/empty/", archive.namelist())
            self.assertEqual(archive.read("á/output.log"), b"evidence\r\n")
        with zipfile.ZipFile(self.root / "resources.zip") as archive:
            self.assertEqual(archive.read("blob"), bytes(range(256)))
        relative = self.record.relative_to(self.root)
        with patch.object(zipfile.ZipFile, "open", side_effect=AssertionError):
            self.assertEqual(assets.archived_location(relative, self.root), (self.archive, "á/output.log"))
            self.assertEqual(assets.archived_location(self.folder, None), (self.archive, ""))
            self.assertEqual(assets.archived_location(self.case, None), (self.archive, "á"))
            self.assertIsNone(assets.archived_location(self.case / "missing", None))
            self.assertIsNone(assets.archived_location(self.root / "summary.md", None))
            self.assertIsNone(assets.archived_location(self.record, self.root / "other"))
            self.assertIsNone(assets.archived_location(Path("../cases.v2/á/output.log"), self.root))
        documents = [
            (self.record, "evidence\n"),
            (self.case / "a.log", "one\ufffd"),
            (self.case / "b.log", "two"),
        ]
        self.assertEqual(assets.archived_text(self.record, None), documents)
        self.assertEqual(assets.archived_text(relative, self.root), documents)
        self.assertEqual(assets.archived_text(self.case, None), documents[1:] + documents[:1])
        self.assertEqual(assets.archived_text(self.folder, None), [(self.folder / "parent.log", "parent")])
        self.assertFalse(self.folder.exists())

    def test_existing_destination_preserved_and_live_file_preferred(self) -> None:
        self.archive.write_bytes(b"existing")
        self.assertTrue(assets.archive_assets(self.root))
        self.assertEqual(self.archive.read_bytes(), b"existing")
        self.assertIsNone(assets.archived_location(self.record, None))
        self.assertEqual(assets.archived_text(self.record, None), [])
        self.assertEqual(self.record.read_bytes(), b"evidence\r\n")

    def test_invalid_zip_is_reported_when_reading(self) -> None:
        self.assertEqual(assets.archive_assets(self.root), [])
        self.archive.write_bytes(b"invalid")
        self.assertIsNone(assets.archived_location(self.record, None))
        documents = assets.archived_text(self.record, None)
        self.assertEqual(documents[0][0], self.record)
        self.assertIn("No se pudo leer el archivo", documents[0][1])

    def test_failed_verification_or_publication_preserves_sources(self) -> None:
        for failure in (
            patch.object(zipfile.ZipFile, "testzip", return_value="á/output.log"),
            patch.object(assets, "_publish", side_effect=FileExistsError),
        ):
            with failure:
                self.assertTrue(assets.archive_assets(self.root))
            self.assertEqual(self.record.read_bytes(), b"evidence\r\n")
            self.assertEqual(list(self.root.iterdir()), [self.folder])

    def test_rewrite_same_size_and_timestamp_aborts_publication(self) -> None:
        def rewrite() -> None:
            before = self.record.stat()
            self.record.write_bytes(b"replaced\r\n")
            os.utime(self.record, ns=(before.st_atime_ns, before.st_mtime_ns))

        with patch.object(zipfile.ZipFile, "testzip", side_effect=rewrite):
            self.assertTrue(assets.archive_assets(self.root))
        self.assertFalse(self.archive.exists())
        self.assertEqual(self.record.read_bytes(), b"replaced\r\n")

    def test_file_arriving_after_publication_is_never_removed(self) -> None:
        publish = assets._publish
        extra = self.case / "late.log"

        def publish_and_add(temporary: Path, destination: Path) -> None:
            publish(temporary, destination)
            extra.write_bytes(b"late")

        with patch.object(assets, "_publish", side_effect=publish_and_add):
            self.assertTrue(assets.archive_assets(self.root))
        self.assertEqual(extra.read_bytes(), b"late")
        with zipfile.ZipFile(self.archive) as archive:
            self.assertEqual(archive.read("á/output.log"), b"evidence\r\n")

    def test_reparse_point_aborts_folder_without_descending(self) -> None:
        lstat = Path.lstat

        def inspect(path: Path):
            if path == self.case:
                return SimpleNamespace(
                    st_mode=stat.S_IFDIR,
                    st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT,
                )
            if path == self.record:
                self.fail("Traversed a reparse point")
            return lstat(path)

        with patch.object(Path, "lstat", inspect):
            self.assertTrue(assets.archive_assets(self.root))
        self.assertEqual(self.record.read_bytes(), b"evidence\r\n")
        self.assertFalse(self.archive.exists())


if __name__ == "__main__":
    unittest.main()
