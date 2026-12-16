"""Use disposable CMake fixtures only, never the developer's build trees."""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from unittest.mock import patch

MODULAR_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULAR_ROOT))

from nsc_builder import build, storage_builds as storage
from nsc_builder.configuration import BuilderConfig


class BuildStorageTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(dir=MODULAR_ROOT)
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.source = self.base / "Win64"
        self.suite = self.source / "tests" / "compiler-suite"
        self.root = self.source / "build-clang"
        self.config = BuilderConfig(compiler_build_root=str(self.root),
                                    build_root=str(self.source / "build-suite"),
                                    install_prefix=str(self.base / "install"))
        for module, name, value in (
            (storage, "SANDBOX_ROOT", self.base / "sandbox"),
            (build, "BUILD_ROOT", self.base / "sandbox"),
            (storage, "SOURCE_ROOT", self.source),
            (storage, "STORAGE_ROOT", self.source / "_nscbuilder"),
            (storage, "SUITE_ROOT", self.suite),
            (build, "NSLINK_SOURCE_ROOT", self.base / "nslink"),
            (build, "NSASM_SOURCE_ROOT", self.base / "nsasm"),
            (build, "NSDBG_SOURCE_ROOT", self.base / "nsdbg"),
        ):
            change = patch.object(module, name, value)
            change.start()
            self.addCleanup(change.stop)

    @staticmethod
    def write(path: Path, text: str = "abcd") -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def tree(self, root: Path, source: Path, project: str, mode: str = "Release") -> Path:
        self.write(source / "CMakeLists.txt", f"project({project})")
        self.write(root / "CMakeCache.txt", (
            f"CMAKE_HOME_DIRECTORY:INTERNAL={source.as_posix()}\n"
            f"CMAKE_CACHEFILE_DIR:INTERNAL={root.as_posix()}\n"
            f"CMAKE_PROJECT_NAME:STATIC={project}\n"
            f"CMAKE_BUILD_TYPE:STRING={mode}\n"
            "CMAKE_GENERATOR:INTERNAL=Ninja\n"
        ))
        target = "src/CMakeFiles/core.dir"
        self.write(root / "build.ninja", (
            f"build {target}/code.cpp.obj: CXX_COMPILER__core_unscanned_{mode} code.cpp\n"
            f"  TARGET_COMPILE_PDB = {target}/core.pdb\n"
            f"  TARGET_COMPILE_PDB = {target}/shared.pdb\n"
            f"  TARGET_PDB = {target}/shared.pdb\n"
            "  TARGET_PDB = bin/core.pdb\n"
        ))
        return self.write(root / target / "code.cpp.obj")

    def test_previous_checkout_only_removes_manifest_objects(self):
        old = self.base / "build-clang"
        self.tree(old, self.base, "NativeSharp")
        (self.base / "CMakeLists.txt").unlink()
        self.write(self.source / "CMakeLists.txt")
        path = "CMakeFiles/nsc_zstd.dir/third_party/zstd/lib/common/debug.c.obj"
        self.write(old / "build.ninja", f"build {path}: C_COMPILER__zstd_Release debug.c\n")
        self.write(old / path)
        patch_file = self.write(old / "work.patch")
        self.assertEqual([x.path for x in storage.scan_builds(self.config)], [old / path])
        self.assertTrue(patch_file.exists())

    def test_cmake_include_probe_is_not_a_product(self):
        self.tree(self.root, self.source, "NativeSharp")
        probe = self.root / "CMakeFiles/ShowIncludes"
        self.write(probe / "main.c", '#include "foo.h"\nint main(){}')
        self.write(probe / "foo.h", "")
        obj = self.write(probe / "main.obj")
        self.assertIn(obj, [i.path for i in storage.scan_builds(self.config) if i.category == "temp"])
        self.write(probe / "main.c", "int main(){return 1;}")
        self.assertNotIn(obj, [i.path for i in storage.scan_builds(self.config)])

    def test_exact_checkout_modes_suite_and_legacy_only(self) -> None:
        expected = {
            self.tree(self.root, self.source, "NativeSharp"): "compiler",
            self.tree(Path(self.config.build_root) / "debug", self.suite,
                      "NativeSharpCompilerSuiteInfrastructure", "Debug"): "tests",
        }
        for source, project, category in (
            (build.NSLINK_SOURCE_ROOT, "nslink", "nslink"),
            (build.NSASM_SOURCE_ROOT, "nsasm", "nsasm"),
            (build.NSDBG_SOURCE_ROOT, "NativeSharpDebugger", "nsdbg"),
        ):
            expected[self.tree(self.base / "sandbox" / category / "release", source, project)] = category
            expected[self.tree(source / "build-nscbuilder3-debug", source, project, "Debug")] = "legacy"
            self.tree(source / "build-release", source, project)
            self.tree(source / "build-nscbuilder-debug", source, project, "Release")
        self.assertEqual({item.path: item.category for item in storage.scan_builds(self.config)}, expected)

    def test_external_cache_is_scoped_and_rechecked(self):
        cache = self.base / "sandbox" / "cache"
        folder = cache / ("a" * 64) / "artifact-cache" / "frontend"
        artifact = self.write(folder / "cached.tpl")
        source = self.write(folder / "original.ns")
        other = self.write(cache / "unknown" / "artifact-cache" / "other.obj")
        items = storage.scan_builds(self.config)
        self.assertEqual([(i.path, i.category) for i in items], [(artifact, "cache")])
        artifact.write_text("changed after review")
        self.assertTrue(storage.delete_builds(self.config, items)[1])
        self.assertFalse(storage.delete_builds(self.config, storage.scan_builds(self.config))[1])
        self.assertFalse(artifact.exists())
        self.assertTrue(source.exists() and other.exists())

    def test_selected_files_only_preserve_outputs_and_manifests(self) -> None:
        obj = self.tree(self.root, self.source, "NativeSharp")
        pdb = self.write(obj.parent / "core.pdb")
        tmp = self.write(obj.parent / "code.tmp")
        cache = self.root / "obj/nativesharp/artifact-cache"
        key = "ab" * 32
        artifact = self.write(cache / "objects/ab" / f"{key}.obj")
        llvm = self.write(cache / "thinlto-backends/v1" / ("llvmcache-" + "e" * 40))
        partial = self.write(llvm.with_name(llvm.name + ".partial-7-1"))
        keep = [
            self.write(self.root / name) for name in (
                "bin/core.pdb", "bin/nsc.exe", "bin/temp/copy.tmp", "tests-bin/test.pdb",
                "lib/core.lib", "generated/extra.obj", "CMakeFiles/tool.pdb", "owner.tmp",
                "cache/llvmcache-abc", "thinlto-cache/llvmcache-info", "src/main.cpp",
            )
        ]
        keep.extend([self.write(obj.parent / "shared.pdb"), self.write(obj.parent / "other.obj"),
                     self.write(cache / "objects/ff" / f"{key}.obj"), self.root / "CMakeCache.txt",
                     self.root / "build.ninja"])
        items = storage.scan_builds(self.config)
        self.assertEqual({i.path: i.category for i in items}, {
            obj: "compiler", pdb: "pdb", tmp: "temp", artifact: "cache", llvm: "cache", partial: "temp",
        })
        selected = [item for item in items if item.category in ("cache", "pdb")]
        self.assertEqual(storage.delete_builds(self.config, selected * 2), (12, []))
        self.assertTrue(all(p.is_file() for p in [obj, tmp, partial, *keep]))
        self.assertTrue(all(not i.path.exists() for i in selected))

    def test_refuse_untrusted_identity_or_configured_location(self) -> None:
        self.tree(self.root, self.source, "NativeSharp")
        cache = self.root / "CMakeCache.txt"
        original = cache.read_text(encoding="utf-8")
        for before, after in (("Ninja", "Other"), ("NativeSharp", "Foreign"), ("Release", "Debug"),
                              (self.root.as_posix(), self.base.as_posix()),
                              ("CMAKE_HOME_DIRECTORY:INTERNAL=", "OTHER:INTERNAL=")):
            self.write(cache, original.replace(before, after))
            self.assertEqual(storage.scan_builds(self.config), [])
        self.write(cache, original)
        for path in (self.root / "bin", self.root):
            self.assertEqual(storage.scan_builds(replace(self.config, install_prefix=str(path))), [])
        other = self.base / "foreign"
        self.tree(other, self.source, "NativeSharp")
        self.assertEqual(storage.scan_builds(replace(self.config, compiler_build_root=str(other))), [])

    def test_reject_changed_file_forgery_and_changed_source_after_preview(self) -> None:
        obj = self.tree(self.root, self.source, "NativeSharp")
        victim = self.write(self.base / "other.obj")
        item, = storage.scan_builds(self.config)
        self.write(obj, "new object")
        removed, errors = storage.delete_builds(self.config, [
            item, replace(item, path=victim), replace(item, category="pdb"),
        ])
        self.assertEqual((removed, len(errors)), (0, 3))
        self.assertTrue(victim.is_file())
        items = storage.scan_builds(self.config)
        self.write(self.root / "CMakeCache.txt", f"CMAKE_HOME_DIRECTORY:INTERNAL={self.base}\n")
        removed, errors = storage.delete_builds(self.config, items)
        self.assertEqual((removed, len(errors)), (0, 1))
        self.assertTrue(obj.is_file())

    def test_hard_link_added_after_preview(self) -> None:
        obj = self.tree(self.root, self.source, "NativeSharp")
        items = storage.scan_builds(self.config)
        os.link(obj, self.base / "other.obj")
        self.assertEqual(storage.scan_builds(self.config), [])
        removed, errors = storage.delete_builds(self.config, items)
        self.assertEqual((removed, len(errors)), (0, 1))
        self.assertTrue(obj.is_file())

    def test_directory_link_leaves_external_files_untouched(self) -> None:
        obj = self.tree(self.root, self.source, "NativeSharp")
        external = self.write(self.base / "outside/foreign.tmp")
        try:
            (self.root / "tmp").symlink_to(external.parent, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"Directory links unavailable: {error}")
        self.assertEqual([i.path for i in storage.scan_builds(self.config)], [obj])
        self.assertTrue(external.is_file())


if __name__ == "__main__":
    unittest.main()
