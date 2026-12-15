"""Independent Windows build and installation plans for NSLink and NSDbg."""

from __future__ import annotations

import re
import shutil
from dataclasses import replace
from pathlib import Path
from typing import Sequence

from . import build, deploy
from .configuration import BuilderConfig
from .paths import SOURCE_ROOT, require_directory_path, require_file_path


Command = tuple[str, list[str], Path]
_NAMES = {"nslink": "NSLink", "nsdbg": "NSDbg"}


def _validate(tool: str, mode: str) -> None:
    if tool not in _NAMES:
        raise ValueError(f"unsupported sibling tool: {tool}")
    if mode not in ("Debug", "Release"):
        raise ValueError(f"unsupported build mode: {mode}")


def sibling_source_root(tool: str) -> Path:
    """The fixed checkout used for both the plan and its history entry."""
    if tool == "nslink":
        return build.NSLINK_SOURCE_ROOT
    if tool == "nsdbg":
        return build.NSDBG_SOURCE_ROOT
    raise ValueError(f"unsupported sibling tool: {tool}")


def sibling_output(config: BuilderConfig, mode: str, tool: str) -> Path:
    """Use the same executable as the full compiler build for this configuration."""
    _validate(tool, mode)
    return build.compiler_sibling_output(config, mode, tool)


def sibling_install_path(tool: str) -> Path:
    """Deployment is explicit and always targets the shared installation."""
    if tool not in _NAMES:
        raise ValueError(f"unsupported sibling tool: {tool}")
    return deploy.DEPLOY_PREFIX / "bin" / f"{tool}.exe"


def _configured_tree(directory: Path, source: Path, mode: str) -> dict[str, str]:
    """Reject a stale or foreign single-configuration Ninja tree before using its targets."""
    cache = require_file_path(directory / "CMakeCache.txt", "CMake cache", require_a_drive=True)
    settings = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            key, value = line.split("=", 1)
            settings[key.partition(":")[0]] = value
    if (
        settings.get("CMAKE_BUILD_TYPE") != mode
        or settings.get("CMAKE_GENERATOR") != "Ninja"
        or Path(settings.get("CMAKE_HOME_DIRECTORY", "")) != source
        or Path(settings.get("CMAKE_CACHEFILE_DIR", "")) != directory
    ):
        raise ValueError(f"expected {mode} Ninja tree for {source}: {directory}")
    return settings


def _compression_setup(config: BuilderConfig, mode: str) -> list[Command]:
    """An existing compiler tree owns its flags. Bootstrap only a missing configuration."""
    directory = build.compiler_build_dir(config, mode)
    if (directory / "CMakeCache.txt").exists():
        _configured_tree(directory, SOURCE_ROOT, mode)
        require_file_path(directory / "build.ninja", "NSC Ninja build", require_a_drive=True)
        return []
    if (directory / "build.ninja").exists():
        raise ValueError(f"missing CMake cache in existing NSC build: {directory}")

    # NSC's CMakeLists checks for a linker even when only nsc_zlib and nsc_zstd are requested.
    candidates = (
        sibling_output(config, mode, "nslink"),
        Path(config.nslink_executable),
        sibling_install_path("nslink"),
    )
    linker = next((path for path in candidates if path.is_file()), None)
    if linker is None:
        raise ValueError(f"NSLink is required to configure NSDbg dependencies for {mode}")
    bootstrap = replace(config, nslink_executable=str(linker))
    _, command, cwd = build.compiler_configure_commands(bootstrap, (mode,), "Static", "O2")[0]
    return [(f"Configurar dependencias NSDbg {mode}", command, cwd)]


def sibling_build_commands(config: BuilderConfig, modes: Sequence[str], tool: str) -> list[Command]:
    """Only the requested product and its build prerequisites, with no implicit deployment."""
    if not modes or len(set(modes)) != len(modes):
        raise ValueError("select distinct build modes")
    for mode in modes:
        _validate(tool, mode)
    require_directory_path(Path(config.compiler_build_root), "compiler build root", require_a_drive=True)
    if not 1 <= config.jobs <= 256:
        raise ValueError("parallel jobs must be between 1 and 256")
    if tool == "nslink":
        return build.compiler_nslink_commands(config, modes)

    source = build._validated_sibling_source(sibling_source_root(tool), "NSDbg source root")
    tools = build.discover_compiler_build_tools(str(config.llvm_root_path()))
    commands: list[Command] = []
    for mode in modes:
        commands.extend(_compression_setup(config, mode))
        commands.extend(build._nsdbg_commands(config, mode, tools, source, full_build=False))
    return commands


def sibling_deploy_commands(config: BuilderConfig, mode: str, tool: str) -> list[Command]:
    """Install one product, including its own SDK or debugger support files, and verify it."""
    _validate(tool, mode)
    name = _NAMES[tool]
    source = build._validated_sibling_source(sibling_source_root(tool), f"{name} source root")
    directory = build._sibling_build_dir(source, mode)
    product = sibling_output(config, mode, tool)
    installed = sibling_install_path(tool)
    prefix = deploy.DEPLOY_PREFIX
    build._ensure_plain_path(installed, "installed executable")
    build._ensure_plain_path(directory, "sibling build")
    build._ensure_plain_path(product, "sibling product")
    if prefix == Path(prefix.anchor) or any(
        build._paths_overlap(prefix, path) for path in (directory, product.parent)
    ):
        raise ValueError(f"unsafe deploy prefix: {prefix}")
    require_file_path(product, f"{name} executable", require_a_drive=True)
    settings = _configured_tree(directory, source, mode)
    if Path(settings.get(f"{tool.upper()}_PRODUCT_OUTPUT_DIR", "")) != product.parent:
        raise ValueError(f"{name} output directory does not match the selected build: {product}")

    # A stale install script can still reference the previous output after a build-root change.
    script = require_file_path(directory / "cmake_install.cmake", "install script", require_a_drive=True)
    executables = re.findall(
        r'file\(INSTALL\s+DESTINATION\s+"\$\{CMAKE_INSTALL_PREFIX\}/bin"\s+'
        r'TYPE\s+EXECUTABLE\s+FILES\s+"([^"]+)"\s*\)',
        script.read_text(encoding="utf-8"),
    )
    if [Path(item) for item in executables] != [product]:
        raise ValueError(f"unexpected {name} executable in {script}; reconfigure this mode")
    cmake = shutil.which("cmake")
    if not cmake:
        raise ValueError("CMake is required for deployment")
    return [
        (
            f"Instalar {name} {mode}",
            [cmake, "--install", directory.as_posix(), "--config", mode, "--prefix", prefix.as_posix()],
            source,
        ),
        (
            f"Comparar {name} instalado",
            [cmake, "-E", "compare_files", str(product), str(installed)],
            source,
        ),
        (f"Validar {name} instalado", [str(installed), "--version"], source),
    ]
