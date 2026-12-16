"""Prune disposable Builder intermediates and bound the successful run history."""

from __future__ import annotations

import json
import stat
from datetime import datetime
from pathlib import Path

from . import history_cleanup
from .history_assets import _check_path, _check_root, _inspect, _inventory


_GIB = 1024 ** 3
_ERRORS = (OSError, ValueError, TypeError, RecursionError, OverflowError)


def _runs(current: Path) -> tuple[str, ...]:
    directory = history_cleanup._history_directory()
    if current.parent != directory:
        raise ValueError(f"Corrida fuera del historial {current}")
    _check_root(current)
    names = history_cleanup.history_runs()
    if current.name not in names:
        raise ValueError(f"Identificador de corrida no válido {current.name}")
    return names


def _evidence_paths(root: Path) -> set[Path]:
    """Keep explicitly recorded evidence even when it has an intermediate suffix."""
    report = root / "results.json"
    try:
        _inspect(report)
    except FileNotFoundError:
        return set()
    payload = json.loads(report.read_text(encoding="utf-8"))
    if not isinstance(payload, dict) or not isinstance(payload.get("results"), list):
        raise ValueError(f"Resultados no válidos en {report}")
    paths = set()
    rows = list(payload["results"])
    if "preparation" in payload:
        rows.append(payload["preparation"])
    for row in rows:
        if not isinstance(row, dict):
            raise ValueError(f"Resultado no válido en {report}")
        if row.get("evidence"):
            paths.add(root / row["evidence"])
    return paths


def prune_run(root: Path, cleanup_temp: bool, cleanup_objects: bool) -> list[str]:
    """The finishing writer owns the lease and decides whether failures qualify."""
    if not cleanup_temp and not cleanup_objects:
        return []
    warnings = []
    try:
        _runs(root)
        protected = _evidence_paths(root)
        children = list(root.iterdir())
    except _ERRORS as error:
        return [str(error)]

    # Only remove recognized intermediates. A process temp directory can itself
    # contain logs, dumps, test inputs and final binaries, so never wipe a tree.
    extensions = set()
    if cleanup_temp:
        extensions.update({".tmp", ".temp"})
    if cleanup_objects:
        extensions.update({".obj", ".o"})
    for child in children:
        if child.name == ".active":
            continue
        try:
            if not stat.S_ISDIR(_inspect(child).st_mode):
                continue
            entries = _inventory(child)
            for path, info in entries.items():
                if not stat.S_ISREG(info.st_mode) or path.suffix.casefold() not in extensions:
                    continue
                parts = path.relative_to(root).parts
                if path in protected or any(part.casefold() == "evidence" for part in parts):
                    continue
                _check_path(child, path, entries)
                path.unlink()
        except _ERRORS as error:
            warnings.append(f"{child}: {error}")
    return warnings


def _successful_run(root: Path, current: Path, measure: bool) -> tuple[datetime, int] | None:
    # Imported here because EvidenceStore calls this module during finalization.
    from .history import history_record

    _check_root(root)
    children = list(root.iterdir())
    if root != current and any(child.name.casefold() == ".active" for child in children):
        return None
    size = 0
    for child in children:
        if child.name == ".active":
            continue
        info = _inspect(child)
        if stat.S_ISDIR(info.st_mode):
            # Preflight even with a count-only limit. Never pass linked trees
            # to the shared history remover.
            for item in _inventory(child).values():
                if measure and stat.S_ISREG(item.st_mode):
                    size += item.st_size
        elif not stat.S_ISREG(info.st_mode):
            raise ValueError(f"Archivo no admitido {child}")
        elif measure:
            size += info.st_size
    _, _, status, finished, _ = history_record(root)
    if status != "PASSED":
        return None
    timestamp = datetime.fromisoformat(finished)
    if timestamp.tzinfo is None:
        raise ValueError(f"Fecha de cierre sin zona horaria en {root}")
    return timestamp, size


def apply_retention(current: Path, keep_runs: int, history_gb: int) -> list[str]:
    """Bound successful runs only. The caller serializes maintenance across instances."""
    if any(type(limit) is not int or limit < 0 for limit in (keep_runs, history_gb)):
        return ["Los límites de retención deben ser enteros no negativos"]
    if not keep_runs and not history_gb:
        return []
    try:
        names = _runs(current)
    except _ERRORS as error:
        return [str(error)]

    warnings = []
    eligible = []
    total = 0
    for name in names:
        try:
            run = _successful_run(current.parent / name, current, bool(history_gb))
            if run is not None:
                finished, size = run
                eligible.append((finished, name, size))
                total += size
        except _ERRORS as error:
            warnings.append(f"{name}: {error}")

    limit = history_gb * _GIB
    remove = []
    for _, name, size in sorted(eligible):
        if name == current.name:
            continue
        if (not keep_runs or len(eligible) - len(remove) <= keep_runs) and (
            not limit or total <= limit
        ):
            break
        remove.append(name)
        total -= size
    if remove:
        try:
            _, errors = history_cleanup.delete_history_runs(tuple(remove))
            warnings.extend(errors)
        except _ERRORS as error:
            warnings.append(str(error))
    if limit and total > limit:
        warnings.append("La corrida actual supera el límite de tamaño del historial")
    return warnings


__all__ = ("prune_run", "apply_retention")
