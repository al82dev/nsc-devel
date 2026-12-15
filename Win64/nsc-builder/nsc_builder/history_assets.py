"""Per-directory ZIP storage for completed Builder runs and on-demand evidence reads."""

from __future__ import annotations

import io
import os
import stat
import struct
import tempfile
import zipfile
import zlib
from pathlib import Path, PurePosixPath
from typing import BinaryIO

from .paths import HISTORY_ROOT, is_a_drive


_ARCHIVE_ERRORS = (
    OSError, ValueError, RuntimeError, EOFError, OverflowError,
    KeyError, struct.error, zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error,
)


def _inspect(path: Path) -> os.stat_result:
    """Reject symlinks, junctions and other reparse points before descending."""
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode) or (
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    ):
        raise ValueError(f"Enlace o punto de reanálisis en {path}")
    return info


def _check_root(root: Path) -> None:
    if not root.is_absolute() or root == root.parent or ".." in root.parts:
        raise ValueError(f"Directorio de ejecución no válido {root}")
    for path in (*reversed(root.parents), root):
        if not stat.S_ISDIR(_inspect(path).st_mode):
            raise NotADirectoryError(str(path))


def _inventory(folder: Path) -> dict[Path, os.stat_result]:
    """Keep parents before children, including empty directories."""
    entries = {}
    pending = [folder]
    while pending:
        path = pending.pop()
        info = _inspect(path)
        if stat.S_ISDIR(info.st_mode):
            pending.extend(sorted(path.iterdir(), reverse=True))
        elif path == folder or not stat.S_ISREG(info.st_mode):
            raise ValueError(f"Tipo de archivo no admitido en {path}")
        entries[path] = info
    return entries


def _unchanged(path: Path, original: os.stat_result) -> None:
    current = _inspect(path)
    if not os.path.samestat(original, current) or original.st_mode != current.st_mode:
        raise ValueError(f"Se sustituyó {path}")
    if stat.S_ISREG(original.st_mode) and (
        original.st_size != current.st_size or original.st_mtime_ns != current.st_mtime_ns
    ):
        raise ValueError(f"Cambió el archivo {path}")


def _publish(temporary: Path, destination: Path) -> None:
    """Publish atomically without replacing a ZIP another writer has created."""
    if os.name == "nt":
        temporary.rename(destination)
    else:
        os.link(temporary, destination)


def _check_path(folder: Path, path: Path, entries: dict[Path, os.stat_result]) -> None:
    current = folder
    _unchanged(current, entries[current])
    for part in path.relative_to(folder).parts:
        current /= part
        _unchanged(current, entries[current])


def _write_verified(stream: BinaryIO, folder: Path, entries: dict[Path, os.stat_result]) -> None:
    with zipfile.ZipFile(
        stream, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=1,
        strict_timestamps=False,
    ) as archive:
        for path in entries:
            if path == folder:
                continue
            _check_path(folder, path, entries)
            archive.write(path, path.relative_to(folder).as_posix())

    stream.flush()
    os.fsync(stream.fileno())
    with zipfile.ZipFile(stream) as archive:
        damaged = archive.testzip()
        if damaged is not None:
            raise zipfile.BadZipFile(f"CRC inválido en {damaged}")
        if len(archive.infolist()) != len(entries) - 1:
            raise zipfile.BadZipFile("Inventario incompleto")
        # A producer may rewrite a file in place and restore its timestamp.
        for path, info in entries.items():
            _check_path(folder, path, entries)
            if stat.S_ISDIR(info.st_mode):
                continue
            member = archive.getinfo(path.relative_to(folder).as_posix())
            checksum = 0
            with path.open("rb") as source:
                while block := source.read(1024 * 1024):
                    checksum = zlib.crc32(block, checksum)
            if checksum != member.CRC or info.st_size != member.file_size:
                raise ValueError(f"Cambió el contenido de {path}")


def _archive_folder(folder: Path) -> None:
    destination = folder.with_name(folder.name + ".zip")
    if os.path.lexists(destination):
        raise FileExistsError(f"Ya existe {destination}")
    entries = _inventory(folder)
    stream = tempfile.NamedTemporaryFile(
        dir=folder.parent, prefix=".assets-", suffix=".tmp", delete=False
    )
    temporary = Path(stream.name)
    try:
        with stream:
            _write_verified(stream, folder, entries)
        verified = _inspect(temporary)
        if _inventory(folder).keys() != entries.keys():
            raise ValueError(f"Cambió el inventario de {folder}")
        _publish(temporary, destination)
        # Never remove a tree recursively. New files must survive even if they
        # appeared between validation and cleanup. rmdir rejects nonempty folders.
        for path in reversed(entries):
            _unchanged(destination, verified)
            _check_path(folder, path, entries)
            if stat.S_ISDIR(entries[path].st_mode):
                path.rmdir()
            else:
                path.unlink()
    finally:
        temporary.unlink(missing_ok=True)


def archive_assets(root: Path) -> list[str]:
    """Archive direct subdirectories after the run's writers have closed."""
    errors: list[str] = []
    try:
        if os.name == "nt" and not is_a_drive(root):
            raise ValueError(f"Directorio fuera de A: {root}")
        _check_root(root)
        children = sorted(root.iterdir())
    except _ARCHIVE_ERRORS as error:
        return [f"{root} — {error}"]
    for child in children:
        if child.name == ".active":
            continue
        try:
            if stat.S_ISDIR(_inspect(child).st_mode):
                _archive_folder(child)
        except _ARCHIVE_ERRORS as error:
            errors.append(f"{child} — {error}")
    return errors


def _candidate(evidence: Path, run_root: Path | None) -> tuple[Path, Path, str] | None:
    if ".." in evidence.parts:
        return None
    if run_root is None:
        if not evidence.is_relative_to(HISTORY_ROOT):
            return None
        parts = evidence.relative_to(HISTORY_ROOT).parts
        if len(parts) < 2:
            return None
        run_root = HISTORY_ROOT / parts[0]
    path = run_root / evidence
    if not path.is_relative_to(run_root):
        return None
    relative = path.relative_to(run_root).parts
    if not relative:
        return None
    _check_root(run_root)
    folder = run_root / relative[0]
    # A live or partially archived directory takes precedence if evidence exists.
    current = run_root
    for part in relative:
        current /= part
        try:
            _inspect(current)
        except FileNotFoundError:
            break
    else:
        return None
    archive = folder.with_name(folder.name + ".zip")
    if not stat.S_ISREG(_inspect(archive).st_mode):
        return None
    return archive, folder, "/".join(relative[1:])


def _directory(archive: zipfile.ZipFile, name: str) -> bool | None:
    if not name:
        return True
    try:
        archive.getinfo(name)
    except KeyError:
        pass
    else:
        return False
    if any(item.filename.startswith(name + "/") for item in archive.infolist()):
        return True
    return None


def archived_location(evidence: Path, run_root: Path | None) -> tuple[Path, str] | None:
    """Resolve a missing file or directory to its archive and POSIX member."""
    try:
        candidate = _candidate(evidence, run_root)
        if candidate:
            path, _, name = candidate
            with zipfile.ZipFile(path) as archive:
                if _directory(archive, name) is not None:
                    return path, name
    except _ARCHIVE_ERRORS:
        pass
    return None


def archived_text(evidence: Path, run_root: Path | None) -> list[tuple[Path, str]]:
    """Return the recorded file first, then sibling logs, without extracting."""
    try:
        candidate = _candidate(evidence, run_root)
    except FileNotFoundError:
        return []
    except _ARCHIVE_ERRORS as error:
        return [(evidence, f"No se pudo leer el archivo: {error}\n")]
    if candidate is None:
        return []
    path, folder, name = candidate
    result: list[tuple[Path, str]] = []
    try:
        with zipfile.ZipFile(path) as archive:
            directory = _directory(archive, name)
            if directory is None:
                return []
            target = folder / name
            parent = target if directory else target.parent
            files = {} if directory else {target: name}
            logs = {}
            for item in archive.infolist():
                member = PurePosixPath(item.filename)
                if item.is_dir() or member.is_absolute() or ".." in member.parts:
                    continue
                if "\\" in item.filename or ":" in item.filename:
                    continue
                original = folder / member
                if original.parent == parent and original.match("*.log") and original != target:
                    logs[original] = item.filename
            for original in sorted(logs):
                files[original] = logs[original]
            for original, member_name in files.items():
                try:
                    with archive.open(member_name) as binary:
                        with io.TextIOWrapper(binary, encoding="utf-8", errors="replace") as text:
                            contents = text.read()
                except _ARCHIVE_ERRORS as error:
                    contents = f"No se pudo leer el archivo: {error}\n"
                result.append((original, contents))
    except _ARCHIVE_ERRORS as error:
        return [(folder / name, f"No se pudo leer el archivo: {error}\n")]
    return result


__all__ = ("archive_assets", "archived_location", "archived_text")
