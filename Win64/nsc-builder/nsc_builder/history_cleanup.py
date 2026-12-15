"""Limit history cleanup to the saved Builder runs shown at confirmation."""

from __future__ import annotations

import re
import shutil
from pathlib import Path

from .build import _ensure_plain_path
from .paths import HISTORY_ROOT, STORAGE_ROOT


def _history_directory() -> Path:
    expected = STORAGE_ROOT / "history"
    if HISTORY_ROOT != expected or not expected.is_absolute():
        raise ValueError(f"Directorio de historial inesperado: {HISTORY_ROOT}")
    _ensure_plain_path(expected, "Historial")
    return expected


def history_runs() -> tuple[str, ...]:
    """Capture only canonical Builder run IDs, including interrupted runs."""
    root = _history_directory()
    if not root.exists():
        return ()
    return tuple(
        path.name for path in root.iterdir()
        if re.fullmatch(r"[0-9]{8}-[0-9]{6}-[0-9a-f]{8}", path.name)
        and path.is_dir()
    )


def delete_history_runs(confirmed: tuple[str, ...]) -> tuple[list[str], list[str]]:
    """Never remove the history root, settings, build trees or newer runs."""
    root = _history_directory()
    allowed = set(history_runs())
    removed: list[str] = []
    errors: list[str] = []
    for name in confirmed:
        if name not in allowed:
            errors.append(f"{name}: corrida no disponible")
            continue
        path = root / name
        try:
            _ensure_plain_path(path, "Corrida")
            if path.resolve(strict=True).parent != root.resolve(strict=True):
                raise ValueError("La ruta está fuera del historial")
            if any(item.name == ".active" for item in path.iterdir()):
                raise ValueError("Corrida en curso")
            shutil.rmtree(path)
            removed.append(name)
        except (OSError, ValueError) as error:
            errors.append(f"{name}: {error}")
    return removed, errors
