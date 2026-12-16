"""Builder storage policy, reviewed cleanup plans and cross-process coordination."""
from __future__ import annotations

import json
import stat
from contextlib import contextmanager
from dataclasses import asdict, dataclass
from pathlib import Path

from . import history_cleanup
from .build import _ensure_plain_path
from .configuration import BuilderConfig
from .history_assets import _check_root, _inventory
from .paths import CONFIG_PATH, STORAGE_ROOT, HISTORY_ROOT, is_a_drive
from .storage_builds import BuildItem, scan_builds, delete_builds
from .storage_runs import apply_retention
from .utils import write_json_atomic, unique_json_object

CATEGORIES = {
    "compiler": "Objetos de NSC", "tests": "Intermedios de pruebas",
    "nslink": "Intermedios de NSLink", "nsasm": "Intermedios de NSAsm",
    "nsdbg": "Intermedios de NSDbg", "legacy": "Intermedios de árboles antiguos",
    "temp": "Temporales de compilación", "cache": "Cachés de compilación",
    "pdb": "PDB intermedios", "abandoned": "Corridas interrumpidas",
    "history": "Historial y evidencias",
}


@dataclass(frozen=True)
class Policy:
    cleanup_temp: bool = True
    cleanup_objects: bool = True
    preserve_failures: bool = True
    archive: bool = True
    compiler_objects: bool = False
    test_objects: bool = False
    caches: bool = False
    keep_runs: int = 0
    history_gb: int = 0
    cache_gb: int = 0

    def __post_init__(self):
        for key, value in vars(self).items():
            expected = int if key in {"keep_runs", "history_gb", "cache_gb"} else bool
            if type(value) is not expected or (expected is int and not 0 <= value <= 2_147_483_647):
                raise ValueError(f"Valor inválido para {key}")


def _storage_path(name: str) -> Path:
    root = CONFIG_PATH.parent if name == "storage.json" else STORAGE_ROOT
    path = root / name
    if not is_a_drive(path):
        raise ValueError(f"Ruta fuera de A: {path}")
    _ensure_plain_path(path, "Almacenamiento")
    return path


def load_policy() -> Policy:
    path = _storage_path("storage.json")
    if not path.exists():
        return Policy()
    return Policy(**json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_json_object))


def save_policy(policy: Policy) -> None:
    write_json_atomic(_storage_path("storage.json"), asdict(policy))


@contextmanager
def storage_gate(*, starting=False, current=None):
    """Publish a marker or acquire exclusive maintenance while no other run is live."""
    import msvcrt

    path = _storage_path("maintenance.lock")
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+b") as handle:
        handle.seek(0)
        try:
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as error:
            raise RuntimeError("Otra instancia está administrando el almacenamiento.") from error
        if not starting:
            for name in history_cleanup.history_runs():
                root = HISTORY_ROOT / name
                if root != current and any(p.name.casefold() == ".active" for p in root.iterdir()):
                    raise RuntimeError(f"Hay otra corrida activa: {name}")
        yield


@dataclass(frozen=True)
class RunItem:
    path: Path
    category: str
    size: int
    identity: tuple


Item = BuildItem | RunItem


def _run_item(root: Path) -> RunItem | None:
    from .history import history_record
    _check_root(root)
    if any(p.name.casefold() == ".active" for p in root.iterdir()):
        return None
    entries = _inventory(root)
    status = history_record(root)[2]
    category = "abandoned" if status == "INCOMPLETE" else "history"
    size = sum(info.st_size for info in entries.values() if stat.S_ISREG(info.st_mode))
    identity = tuple((p, s.st_dev, s.st_ino, s.st_mtime_ns, s.st_size) for p, s in entries.items())
    return RunItem(root, category, size, identity)


def scan(config: BuilderConfig) -> list[Item]:
    items: list[Item] = list(scan_builds(config))
    for name in history_cleanup.history_runs():
        run = _run_item(HISTORY_ROOT / name)
        if run is not None:
            items.append(run)
    return items


def clean(config: BuilderConfig, items: list[Item]) -> tuple[int, list[str]]:
    """Recheck the reviewed snapshot. Do not silently expand it to newer files."""
    with storage_gate():
        builds = [item for item in items if isinstance(item, BuildItem)]
        freed, errors = delete_builds(config, builds) if builds else (0, [])
        allowed = set(history_cleanup.history_runs())
        for item in items:
            if not isinstance(item, RunItem):
                continue
            root = item.path
            try:
                if root.parent != HISTORY_ROOT or root.name not in allowed or _run_item(root) != item:
                    raise ValueError(f"Volver a analizar la corrida modificada {root}")
                removed, problems = history_cleanup.delete_history_runs((root.name,))
                errors.extend(problems)
                if removed:
                    freed += item.size
            except (ValueError, OSError) as error:
                errors.append(str(error))
        return freed, errors


def finish_maintenance(root: Path, policy: Policy, config: BuilderConfig | None,
                       kind: str, passed: bool) -> list[str]:
    """Run once after final logs and ZIP files are closed, before releasing the marker."""
    categories = set()
    if policy.compiler_objects:
        if kind in {"compiler-build", "baseline-certification"}:
            categories.update(("compiler", "nslink", "nsasm", "nsdbg"))
        elif kind in {"nsdbg-build", "nslink-build"}:
            categories.add(kind.split("-")[0])
    if policy.test_objects and kind in {"tests-build", "phase-2-suite", "baseline-certification"}:
        categories.add("tests")
    if not passed and policy.preserve_failures:
        config = None
    if kind.endswith(("-deploy", "-configure")) or kind == "deploy":
        config = None
    maintain = config is not None and (categories or policy.caches or policy.cache_gb)
    if not maintain and not policy.keep_runs and not policy.history_gb:
        return []
    with storage_gate(current=root):
        warnings = apply_retention(root, policy.keep_runs, policy.history_gb)
        if maintain:
            candidates = scan_builds(config)
            selected = [item for item in candidates if item.category in categories]
            caches = [item for item in candidates if item.category == "cache"]
            if policy.caches:
                selected.extend(caches)
            elif policy.cache_gb:
                excess = sum(item.size for item in caches) - policy.cache_gb * 1024**3
                if excess > 0:
                    for item in sorted(caches, key=lambda i: i.path.stat().st_mtime_ns):
                        selected.append(item)
                        excess -= item.size
                        if excess <= 0:
                            break
            if selected:
                _, errors = delete_builds(config, selected)
                warnings.extend(errors)
        return warnings
