"""Selective cleanup of Builder-owned CMake/Ninja intermediates on Windows."""

from __future__ import annotations

import os
import re
import stat
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterator

from . import build
from .configuration import BuilderConfig
from .paths import SANDBOX_ROOT, COMPILER_BUILD_ROOT, SUITE_BUILD_ROOT, SOURCE_ROOT, STORAGE_ROOT, SUITE_ROOT, is_a_drive


@dataclass(frozen=True)
class BuildItem:
    category: str
    path: Path
    size: int
    _identity: tuple = field(default=(), repr=False)


@dataclass(frozen=True)
class _Tree:
    root: Path
    source: Path
    project: str
    mode: str
    category: str


def _plain(path: Path, directory: bool = False) -> os.stat_result:
    info = path.lstat()
    if (getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or not (stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode))
            or (not directory and info.st_nlink != 1)):
        raise ValueError(f"Unsafe build entry: {path}")
    return info


def _check_directory(path: Path) -> None:
    # Never resolve a junction before checking the original spelling of each ancestor.
    if not is_a_drive(path) or any(
        part in (".", "..") or ":" in part or part.endswith((" ", ".")) for part in path.parts[1:]
    ):
        raise ValueError(f"Invalid build path: {path}")
    for parent in reversed(path.parents):
        _plain(parent, True)
    _plain(path, True)


def _stamp(path: Path) -> tuple:
    info = _plain(path)
    return info.st_dev, info.st_ino, info.st_ctime_ns, info.st_mtime_ns, info.st_size


def _trees(config: BuilderConfig) -> Iterator[_Tree]:
    compiler = Path(config.compiler_build_root)
    suite = Path(config.build_root)
    projects = (
        (build.NSLINK_SOURCE_ROOT, "nslink", "nslink"),
        (build.NSASM_SOURCE_ROOT, "nsasm", "nsasm"),
        (build.NSDBG_SOURCE_ROOT, "NativeSharpDebugger", "nsdbg"),
    )
    for mode in ("Debug", "Release"):
        # Preserve raw paths for the reparse-point checks (build helpers resolve them).
        root = compiler if mode == "Release" else compiler.parent / f"{compiler.name}-debug"
        if compiler == COMPILER_BUILD_ROOT:
            root = compiler.parent / mode.lower()
        if (compiler.parent == COMPILER_BUILD_ROOT.parent or
                (compiler.name and compiler != SOURCE_ROOT and root.is_relative_to(SOURCE_ROOT))):
            yield _Tree(root, SOURCE_ROOT, "NativeSharp", mode, "compiler")
        if (suite == SUITE_BUILD_ROOT or suite.parent == SUITE_BUILD_ROOT or
                (suite != SOURCE_ROOT and suite.is_relative_to(SOURCE_ROOT))):
            yield _Tree(suite / mode.lower(), SUITE_ROOT, "NativeSharpCompilerSuiteInfrastructure",
                        mode, "tests")
        for source, project, category in projects:
            yield _Tree(build._sibling_build_dir(source, mode), source, project, mode, category)
        for source, project, _ in (*projects, (SOURCE_ROOT, "NativeSharp", "compiler")):
            yield _Tree(source / f"build-nscbuilder-{mode.lower()}", source, project, mode, "legacy")
            yield _Tree(source / f"build-nscbuilder3-{mode.lower()}", source, project, mode, "legacy")
        # Before the move to Win64 the same checkout generated this Ninja tree.
        # Its top level can also contain hand-written patches and source backups.
        previous = SOURCE_ROOT.parent
        if SOURCE_ROOT.name == "Win64" and not (previous / "CMakeLists.txt").exists():
            name = "build-clang" if mode == "Release" else "build-clang-debug"
            yield _Tree(previous / name, previous, "NativeSharp", mode, "legacy")
        yield _Tree(SOURCE_ROOT / "build-compiler-suite-v3" / mode.lower(), SUITE_ROOT,
                    "NativeSharpCompilerSuiteInfrastructure", mode, "legacy")


def _markers(tree: _Tree) -> tuple:
    source = SOURCE_ROOT if tree.category == "legacy" and tree.source == SOURCE_ROOT.parent else tree.source
    return (_stamp(source / "CMakeLists.txt"), _stamp(tree.root / "CMakeCache.txt"),
            _stamp(tree.root / "build.ninja"))


def _owner(tree: _Tree, config: BuilderConfig) -> tuple:
    for protected in (STORAGE_ROOT, SUITE_ROOT, Path(config.install_prefix)):
        if tree.root.is_relative_to(protected) or protected.is_relative_to(tree.root):
            raise ValueError("Overlapping build and protected roots")
    _check_directory(tree.source)
    _check_directory(tree.root)
    markers = _markers(tree)
    expected = {
        "CMAKE_HOME_DIRECTORY:INTERNAL": tree.source,
        "CMAKE_CACHEFILE_DIR:INTERNAL": tree.root,
        "CMAKE_GENERATOR:INTERNAL": "Ninja",
        "CMAKE_PROJECT_NAME:STATIC": tree.project,
        "CMAKE_BUILD_TYPE:STRING": tree.mode,
    }
    seen = set()
    with (tree.root / "CMakeCache.txt").open(encoding="utf-8-sig") as cache:
        for line in cache:
            key, _, value = line.rstrip().partition("=")
            if key in expected:
                wanted = expected[key]
                actual = Path(value) if isinstance(wanted, Path) else value
                if key in seen or actual != wanted:
                    raise ValueError(f"Unexpected build identity: {key}")
                seen.add(key)
    if seen != expected.keys():
        raise ValueError("Incomplete CMake identity")
    return markers


def _ninja_files(tree: _Tree) -> dict[Path, str]:
    # A TARGET_PDB is a link product, even if it happens to live in a target directory.
    result = {}
    products = set()
    with (tree.root / "build.ninja").open(encoding="utf-8-sig") as manifest:
        for line in manifest:
            if line.startswith("build "):
                name, _, rule = line[6:].partition(": ")
                if not re.match(r"(?:C|CXX|ASM(?:_MASM)?)_COMPILER__", rule):
                    continue
                category = tree.category
            elif line.startswith(("  TARGET_COMPILE_PDB = ", "  TARGET_PDB = ")):
                name = line.partition(" = ")[2].strip()
                category = "pdb"
            else:
                continue
            path = tree.root / name.replace("$ ", " ").replace("$:", ":").replace("$$", "$")
            if not path.is_relative_to(tree.root):
                continue
            parts = path.relative_to(tree.root).parts
            if any(":" in part or part.endswith((" ", ".")) for part in parts) or not any(
                part.casefold() == "cmakefiles" and parts[i + 1].endswith(".dir")
                for i, part in enumerate(parts[:-2])
            ):
                continue
            if line.startswith("  TARGET_PDB = "):
                products.add(path)
            elif category == "pdb" and path.suffix.lower() == ".pdb":
                result[path] = category
            elif category != "pdb" and path.suffix.lower() in (".obj", ".o", ".pch"):
                result[path] = category
    for path in products:
        result.pop(path, None)
    return result


_CACHE_DIRS = {"artifact-cache", "llvm-cache", "thinlto-cache", "thinlto-backends"}
_TEMP_DIRS = {"tmp", "temp", "cmakescratch"}


def _extra_category(relative: Path) -> str | None:
    *folders, name = relative.as_posix().lower().split("/")
    if _CACHE_DIRS.intersection(folders):
        if re.fullmatch(r"llvmcache-[0-9a-f]{40,64}", name):
            return "cache"
        if re.fullmatch(r"llvmcache-[0-9a-f]{40,64}\.partial-\d+-\d+", name):
            return "temp"
        if len(folders) >= 3 and folders[-3] == "artifact-cache" and folders[-1] == name[:2]:
            if ((folders[-2] == "objects" and re.fullmatch(r"[0-9a-f]{64}\.(obj|meta)", name))
                    or (folders[-2] == "partitions" and re.fullmatch(r"[0-9a-f]{64}\.(plan|meta)", name))):
                return "cache"
    if folders and re.fullmatch(r"nativesharp-codegen-\d+-\d+", folders[-1]):
        if name.endswith((".tmp", ".obj", ".bc")):
            return "temp"
    if _TEMP_DIRS.intersection(folders) or any(part.endswith(".dir") for part in folders):
        if name.endswith((".tmp", ".obj.d", ".o.d", ".obj.rsp", ".o.rsp")):
            return "temp"
    return None


def _files(tree: _Tree) -> Iterator[tuple[Path, str]]:
    targets = _ninja_files(tree)
    # CMake creates this compiler probe during configuration, outside Ninja.
    probe = tree.root / "CMakeFiles" / "ShowIncludes"
    try:
        _check_directory(probe)
        _plain(probe / "foo.h")
        if _plain(probe / "main.c").st_size < 256 and (
            (probe / "main.c").read_bytes().split() == [b"#include", b'"foo.h"', b"int", b"main(){}"]
        ):
            targets[probe / "main.obj"] = "legacy" if tree.category == "legacy" else "temp"
    except (OSError, ValueError):
        pass  # Missing or partial probe. Other manifest outputs remain eligible.
    # Follow only manifest output directories and known scratch/cache layouts.
    directories = set()
    for target in targets:
        for parent in target.parents:
            if parent == tree.root or parent in directories:
                break
            directories.add(parent)
    pending = [tree.root]
    while pending:
        folder = pending.pop()
        try:
            _plain(folder, True)
            with os.scandir(folder) as entries:
                for entry in entries:
                    path = folder / entry.name
                    relative = path.relative_to(tree.root)
                    if entry.is_dir(follow_symlinks=False):
                        name = entry.name.lower()
                        if name == ".git" or (folder == tree.root and name in {
                            "bin", "lib", "tests-bin", "install", "generated"
                        }):
                            continue
                        if (path in directories or name in _CACHE_DIRS or name in _TEMP_DIRS
                                or name in {"obj", "nativesharp", "cmakefiles", "objects", "partitions"}
                                or folder.name.lower() in {"objects", "partitions", "thinlto-backends"}
                                or re.fullmatch(r"nativesharp-codegen-\d+-\d+", name)):
                            pending.append(path)
                    elif entry.is_file(follow_symlinks=False):
                        category = targets.get(path)
                        if tree.category != "legacy":
                            category = category or _extra_category(relative)
                        if category:
                            yield path, category
        except (OSError, ValueError):
            continue


def _project_caches(config: BuilderConfig) -> Iterator[BuildItem]:
    """Only accept Builder's hashed project directories, never follow junctions."""
    cache = SANDBOX_ROOT / "cache"
    for protected in (SOURCE_ROOT, SUITE_ROOT, Path(config.install_prefix)):
        if cache.is_relative_to(protected) or protected.is_relative_to(cache):
            return
    try:
        _check_directory(cache)
        projects = list(cache.iterdir())
    except (OSError, ValueError):
        return
    for project in projects:
        if not re.fullmatch(r"[a-f0-9]{64}", project.name):
            continue
        root = project / "artifact-cache"
        try:
            _check_directory(root)
            pending = [root]
            while pending:
                folder = pending.pop()
                _plain(folder, True)
                for path in folder.iterdir():
                    if path.is_dir() and path.name != ".git":
                        pending.append(path)
                    elif path.suffix.lower() in {
                        ".obj", ".meta", ".tpl", ".digest", ".manifest", ".plan",
                        ".nsmeta-model", ".exe", ".dll", ".lib", ".nsproducts", ".pdb",
                        ".nsmeta", ".bc", ".tmp",
                    }:
                        stamp = _stamp(path)
                        yield BuildItem("cache", path, stamp[-1], (None, root, stamp))
        except (OSError, ValueError):
            continue


def scan_builds(config: BuilderConfig) -> list[BuildItem]:
    """Return only independently removable files. Incomplete or foreign trees are ignored."""
    items = {item.path: item for item in _project_caches(config)}
    for tree in _trees(config):
        try:
            markers = _owner(tree, config)
            for path, category in _files(tree):
                try:
                    stamp = _stamp(path)
                except (OSError, ValueError):
                    continue
                items[path] = BuildItem(category, path, stamp[-1], (tree, markers, stamp))
        except (OSError, ValueError):
            continue
    return sorted(items.values(), key=lambda item: (item.category, item.path))


def delete_builds(config: BuilderConfig, items: list[BuildItem]) -> tuple[int, list[str]]:
    """Rebuild the allowlist under the caller's lock. Do not trust paths supplied by the UI."""
    if not items:
        return 0, []
    current = {item.path: item for item in scan_builds(config)}
    removed = 0
    errors = []
    for item in dict.fromkeys(items):
        try:
            checked = current.get(item.path)
            if checked is None or checked != item:
                raise ValueError("File changed or no longer belongs to this build")
            tree, markers, stamp = checked._identity
            _check_directory(checked.path.parent)
            if tree is not None:
                _check_directory(tree.source)
                if _markers(tree) != markers:
                    raise ValueError("Build changed during cleanup")
            if _stamp(checked.path) != stamp:
                raise ValueError("Build or file changed during cleanup")
            checked.path.unlink()
            removed += checked.size
            if tree is None:
                for parent in checked.path.parents:
                    if parent == SANDBOX_ROOT / "cache":
                        break
                    try:
                        parent.rmdir()
                    except OSError:
                        break
        except (OSError, ValueError) as error:
            errors.append(f"{item.path}: {error}")
    return removed, errors
