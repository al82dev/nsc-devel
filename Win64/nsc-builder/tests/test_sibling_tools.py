"""Plan-only coverage. Never invoke CMake, a product or an installer."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch

MODULAR_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULAR_ROOT))

from nsc_builder import build, configuration, deploy, sibling_tools as sibling
from nsc_builder.configuration import BuilderConfig


class BuilderPathTests(unittest.TestCase):
    def test_import_previous_settings_without_reusing_generated_roots(self) -> None:
        with tempfile.TemporaryDirectory(dir=MODULAR_ROOT) as temporary:
            source = Path(temporary)
            storage = source / "_nscbuilder"
            config = storage / "config.json"
            old = source / "_nscbuilder3" / "config.json"
            old.parent.mkdir()
            settings = {
                "jobs": 7,
                "install_prefix": "A:/native-sharp-3.0-baseline",
                "build_root": str(source / "build-compiler-suite-v3"),
                "comparison_nsc": "A:/native-sharp-3.0-baseline/bin/nsc.exe",
            }
            old.write_text(json.dumps(settings), encoding="utf-8")
            with patch.multiple(configuration, SOURCE_ROOT=source, STORAGE_ROOT=storage,
                                CONFIG_PATH=config, SUITE_BUILD_ROOT=source / "build-compiler-suite"), \
                    patch.object(BuilderConfig, "with_discovery", lambda self: self):
                imported = BuilderConfig.load()
                self.assertEqual(imported.jobs, 7)
                self.assertEqual(Path(imported.install_prefix), Path("A:/native-sharp-baseline"))
                self.assertEqual(Path(imported.build_root), source / "build-compiler-suite")
                self.assertEqual(imported.comparison_nsc, "")
                self.assertFalse(config.exists())
                storage.mkdir()
                config.write_text('{"install_prefix":"A:/custom"}', encoding="utf-8")
                self.assertEqual(BuilderConfig.load().install_prefix, "A:/custom")
                self.assertEqual(json.loads(old.read_text(encoding="utf-8")), settings)


class SiblingToolsTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(dir=MODULAR_ROOT)
        self.addCleanup(temporary.cleanup)
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(temporary.name).resolve()
        self.config = BuilderConfig(
            compiler_build_root=str(self.root / "compiler output"),
            nslink_executable=str(self.root / "selected" / "nslink.exe"),
            install_prefix=str(self.root / "baseline"),
            compiler_llvm_root=str(self.root / "llvm"),
            jobs=3,
        )
        stack.enter_context(patch.object(build, "BUILD_ROOT", self.root / "sandbox"))
        for name in ("nslink", "nsdbg"):
            source = self.root / name
            source.mkdir()
            (source / "CMakeLists.txt").touch()
            stack.enter_context(patch.object(build, f"{name.upper()}_SOURCE_ROOT", source))
        self.prefix = self.root / "installation"
        stack.enter_context(patch.object(deploy, "DEPLOY_PREFIX", self.prefix))
        stack.enter_context(patch.object(sibling.shutil, "which", return_value="cmake"))
        llvm = self.root / "llvm"
        (llvm / "bin").mkdir(parents=True)
        (llvm / "bin/llvm-config.exe").touch()
        self.tools = {
            "cmake": "cmake",
            "ninja": "ninja",
            "llvm_root": str(llvm),
            "llvm_dir": str(llvm / "lib/cmake/llvm"),
            "clang_cl": "clang-cl",
            "lld_link": "lld-link",
            "llvm_rc": "llvm-rc",
            "llvm_mt": "llvm-mt",
        }
        stack.enter_context(patch.object(build, "discover_compiler_build_tools", return_value=self.tools))

    def configure(self, tree: Path, source: Path, mode: str, output: Path | None = None) -> None:
        tree.mkdir(parents=True, exist_ok=True)
        lines = [
            f"CMAKE_BUILD_TYPE:STRING={mode}",
            "CMAKE_GENERATOR:INTERNAL=Ninja",
            f"CMAKE_HOME_DIRECTORY:INTERNAL={source.as_posix()}",
            f"CMAKE_CACHEFILE_DIR:INTERNAL={tree.as_posix()}",
        ]
        if output:
            lines.append(f"{source.name.upper()}_PRODUCT_OUTPUT_DIR:PATH={output.parent.as_posix()}")
            output.parent.mkdir(parents=True, exist_ok=True)
            output.write_bytes(b"product")
            (tree / "cmake_install.cmake").write_text(
                'file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/bin" TYPE EXECUTABLE FILES '
                f'"{output.as_posix()}")\n', encoding="utf-8"
            )
        (tree / "CMakeCache.txt").write_text("\n".join(lines), encoding="utf-8")
        (tree / "build.ninja").touch()

    def test_linker_uses_the_existing_plan_for_both_modes(self) -> None:
        modes = ("Debug", "Release")
        commands = sibling.sibling_build_commands(self.config, modes, "nslink")
        self.assertEqual(commands, build.compiler_nslink_commands(self.config, modes))
        self.assertEqual(len(commands), 4)
        self.assertNotEqual(commands[0][1], commands[2][1])
        self.assertTrue(all(cwd == self.root / "nslink" for _, _, cwd in commands))

    def test_configured_debugger_only_builds_compression_and_nsdbg(self) -> None:
        for mode in ("Debug", "Release"):
            tree = build.compiler_build_dir(self.config, mode)
            self.configure(tree, build.SOURCE_ROOT, mode)
            commands = sibling.sibling_build_commands(self.config, (mode,), "nsdbg")
            self.assertEqual(len(commands), 3)
            self.assertEqual(commands[0][1][2:], [
                tree.as_posix(), "--target", "nsc_zlib", "nsc_zstd", "--parallel", "3"
            ])
            self.assertIn("-DNSDBG_BUILD_TESTS=OFF", commands[1][1])
            self.assertIn(f"-DNSDBG_PRODUCT_OUTPUT_DIR={(tree / 'bin').as_posix()}", commands[1][1])
            self.assertEqual(commands[2][1][-3:], ["nsdbg", "--parallel", "3"])
            for _, command, _ in commands:
                self.assertNotIn("nsasm", " ".join(command).lower())
                self.assertNotIn("--install", command)

    def test_new_debugger_tree_uses_a_linker_but_builds_no_other_products(self) -> None:
        with self.assertRaisesRegex(ValueError, "NSLink"):
            sibling.sibling_build_commands(self.config, ("Debug",), "nsdbg")
        linker = sibling.sibling_install_path("nslink")
        linker.parent.mkdir(parents=True)
        linker.touch()
        commands = sibling.sibling_build_commands(self.config, ("Debug",), "nsdbg")
        self.assertEqual(len(commands), 4)
        self.assertIn(f"-DNSC_NSLINK_EXECUTABLE={linker.as_posix()}", commands[0][1])
        targets = [args[args.index("--target") + 1] for _, args, _ in commands if "--target" in args]
        self.assertEqual(targets, ["nsc_zlib", "nsdbg"])
        self.assertFalse(build.compiler_build_dir(self.config, "Debug").exists())

    def test_debugger_rejects_a_foreign_compiler_tree(self) -> None:
        self.configure(build.compiler_build_dir(self.config, "Release"), self.root / "other", "Release")
        with self.assertRaisesRegex(ValueError, "Ninja tree"):
            sibling.sibling_build_commands(self.config, ("Release",), "nsdbg")

    def test_install_is_product_and_mode_specific_and_verifies_the_exact_bytes(self) -> None:
        for name in ("nslink", "nsdbg"):
            for mode in ("Debug", "Release"):
                source = sibling.sibling_source_root(name)
                tree = self.root / "sandbox" / name / mode.lower()
                product = sibling.sibling_output(self.config, mode, name)
                self.configure(tree, source, mode, product)
                installed = self.prefix / "bin" / f"{name}.exe"
                plans = sibling.sibling_deploy_commands(self.config, mode, name)
                self.assertEqual([args for _, args, _ in plans], [
                    ["cmake", "--install", tree.as_posix(), "--config", mode, "--prefix", self.prefix.as_posix()],
                    ["cmake", "-E", "compare_files", str(product), str(installed)],
                    [str(installed), "--version"],
                ])
                self.assertTrue(all(cwd == source for _, _, cwd in plans))
                self.assertFalse(self.prefix.exists())

    def test_reject_missing_product_wrong_mode_and_stale_script(self) -> None:
        source = sibling.sibling_source_root("nsdbg")
        tree = self.root / "sandbox" / "nsdbg" / "release"
        product = sibling.sibling_output(self.config, "Release", "nsdbg")
        with self.assertRaises(ValueError):
            sibling.sibling_deploy_commands(self.config, "Release", "nsdbg")
        self.configure(tree, source, "Debug", product)
        with self.assertRaisesRegex(ValueError, "Ninja tree"):
            sibling.sibling_deploy_commands(self.config, "Release", "nsdbg")
        self.configure(tree, source, "Release", product)
        script = tree / "cmake_install.cmake"
        script.write_text(script.read_text(encoding="utf-8").replace("nsdbg.exe", "nsc.exe"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "unexpected NSDbg"):
            sibling.sibling_deploy_commands(self.config, "Release", "nsdbg")

    def test_no_implicit_tool_or_mode(self) -> None:
        for modes, name in (((), "nsdbg"), (("Debug", "Debug"), "nslink"),
                            (("Other",), "nsdbg"), (("Release",), "nsasm")):
            with self.assertRaises(ValueError):
                sibling.sibling_build_commands(self.config, modes, name)
