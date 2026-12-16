"""Storage inspection and explicitly confirmed cleanup for NSC Builder."""

from __future__ import annotations

import shutil
from collections import Counter
from dataclasses import replace
from pathlib import Path

from PySide6.QtCore import QThread
from PySide6.QtWidgets import (
    QCheckBox,
    QFormLayout,
    QGridLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QMessageBox,
    QPlainTextEdit,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QSpinBox,
    QVBoxLayout,
    QWidget,
)

from .configuration import BuilderConfig
from .paths import SOURCE_ROOT
from .storage import CATEGORIES, Item, Policy, clean, load_policy, save_policy, scan


def _gib(size: int) -> str:
    if 0 < size < 0.01 * 1024**3:
        return "< 0,01 GiB"
    return f"{size / 1024**3:.2f} GiB".replace(".", ",")


class StorageWorker(QThread):
    """Keep traversal, deletion and post-clean measurement on a single worker."""

    def __init__(
        self,
        config: BuilderConfig,
        items: list[Item],
        selected: frozenset[str],
        open_runs: tuple[str, ...],
    ) -> None:
        super().__init__()
        self.config = config
        self.items = items
        self.selected = selected
        self.open_runs = open_runs
        self.missing_runs: list[str] = []
        self.sizes: Counter[str] = Counter()
        self.counts: Counter[str] = Counter()
        self.samples: dict[str, list[str]] = {}
        self.free: int | None = None
        self.removed = 0
        self.errors: list[str] = []
        self.scanned = False

    def run(self) -> None:
        try:
            if self.selected:
                targets = [item for item in self.items if item.category in self.selected]
                self.removed, self.errors = clean(self.config, targets)
            self.items = scan(self.config)
            for item in self.items:
                self.sizes[item.category] += item.size
                self.counts[item.category] += 1
                examples = self.samples.setdefault(item.category, [])
                if len(examples) < 4:
                    examples.append(str(item.path))
            self.scanned = True
        except Exception as error:
            self.errors.append(f"{type(error).__name__}: {error}")
        try:
            self.free = shutil.disk_usage(SOURCE_ROOT).free
            if self.selected.intersection({"history", "abandoned"}):
                self.missing_runs = [key for key in self.open_runs if not Path(key).exists()]
        except OSError as error:
            self.errors.append(str(error))


class StoragePageMixin:
    """Present one measured inventory, with a separate saved policy for future runs."""

    def _build_storage_tab(self) -> QWidget:
        self._storage_scan: StorageWorker | None = None
        self._storage_busy = False
        page = QScrollArea()
        page.setWidgetResizable(True)
        body = QWidget()
        page.setWidget(body)
        outer = QVBoxLayout(body)
        outer.setSpacing(6)
        self.storage_space = QLabel("Analiza el almacenamiento para consultar el espacio libre.")
        outer.addWidget(self.storage_space)
        columns = QHBoxLayout()
        columns.addWidget(self._storage_inventory_panel(), 1)
        columns.addWidget(self._storage_policy_panel(), 1)
        outer.addLayout(columns)
        actions = QHBoxLayout()
        self.storage_scan_button = QPushButton("Analizar almacenamiento")
        self.storage_clean_button = QPushButton("Limpiar seleccionados")
        self.storage_deep_button = QPushButton("Limpieza profunda")
        self.storage_scan_button.clicked.connect(self._start_storage_scan)
        self.storage_clean_button.clicked.connect(lambda: self._confirm_storage_clean(False))
        self.storage_deep_button.clicked.connect(lambda: self._confirm_storage_clean(True))
        for button in (self.storage_scan_button, self.storage_clean_button, self.storage_deep_button):
            actions.addWidget(button)
        self.storage_selection = QLabel()
        actions.addWidget(self.storage_selection, 1)
        outer.addLayout(actions)
        self.storage_progress = QProgressBar()
        self.storage_progress.hide()
        outer.addWidget(self.storage_progress)
        self.storage_status = QLabel("Analiza primero y selecciona las categorías que deseas limpiar.")
        self.storage_status.setWordWrap(True)
        outer.addWidget(self.storage_status)
        self.storage_log = QPlainTextEdit()
        self.storage_log.setReadOnly(True)
        self.storage_log.setMinimumHeight(68)
        self.storage_log.setPlaceholderText("Aquí se mostrarán ejemplos de rutas y avisos.")
        outer.addWidget(self.storage_log, 1)
        self._set_storage_busy(False)
        return page

    def _storage_inventory_panel(self) -> QGroupBox:
        group = QGroupBox("Archivos generados")
        layout = QGridLayout(group)
        layout.setVerticalSpacing(4)
        self.storage_checks: dict[str, QCheckBox] = {}
        self._storage_rows: dict[str, tuple[QLabel, QLabel]] = {}
        for column, title in enumerate(("Categoría", "Elementos", "Tamaño")):
            layout.addWidget(QLabel(title), 0, column)
        for row, (key, title) in enumerate(CATEGORIES.items(), 1):
            check = QCheckBox(title)
            check.toggled.connect(self._storage_update_selection)
            count, size = QLabel("—"), QLabel("—")
            self.storage_checks[key] = check
            self._storage_rows[key] = (count, size)
            layout.addWidget(check, row, 0)
            layout.addWidget(count, row, 1)
            layout.addWidget(size, row, 2)
        layout.setColumnStretch(0, 1)
        note = QLabel(
            "La limpieza profunda conserva el historial y las corridas interrumpidas, "
            "salvo que marques sus respectivas casillas."
        )
        note.setWordWrap(True)
        layout.addWidget(note, len(CATEGORIES) + 1, 0, 1, 3)
        return group

    def _storage_policy_panel(self) -> QGroupBox:
        self._storage_settings = QGroupBox("Política automática")
        layout = QFormLayout(self._storage_settings)
        layout.setVerticalSpacing(4)
        try:
            self._storage_policy = load_policy()
            message = "El valor cero desactiva cada límite."
        except Exception as error:
            self._storage_policy = Policy()
            message = f"No se pudo leer la política. Se muestran los valores predeterminados.\n{error}"
        self._storage_flags: dict[str, QCheckBox] = {}
        for key, label in (
            ("cleanup_temp", "Eliminar temporales de cada corrida"),
            ("cleanup_objects", "Eliminar objetos temporales de cada corrida"),
            ("preserve_failures", "Conservar evidencias de fallos"),
            ("archive", "Archivar corridas"),
            ("compiler_objects", "Limpiar objetos de NSC, NSLink, NSDbg y NSAsm"),
            ("test_objects", "Limpiar objetos del árbol CMake de pruebas"),
            ("caches", "Eliminar todas las cachés al finalizar"),
        ):
            check = QCheckBox(label)
            check.setChecked(getattr(self._storage_policy, key))
            self._storage_flags[key] = check
            layout.addRow(check)
        self._storage_limits: dict[str, QSpinBox] = {}
        for key, label in (
            ("keep_runs", "Corridas exitosas que conservar"),
            ("history_gb", "Historial de corridas exitosas (GiB)"),
            ("cache_gb", "Límite de caché (GiB)"),
        ):
            spin = QSpinBox()
            spin.setRange(0, 2_147_483_647)
            spin.setValue(getattr(self._storage_policy, key))
            self._storage_limits[key] = spin
            layout.addRow(label, spin)
        cache_limit = self._storage_limits["cache_gb"]
        delete_all = self._storage_flags["caches"]
        cache_limit.setDisabled(delete_all.isChecked())
        delete_all.toggled.connect(cache_limit.setDisabled)
        note = QLabel(
            "Los límites del historial solo afectan a corridas exitosas. "
            "El límite de caché se usa si conservas las cachés al finalizar."
        )
        note.setWordWrap(True)
        layout.addRow(note)
        self.storage_save_button = QPushButton("Guardar política")
        self.storage_save_button.clicked.connect(self._save_storage_policy)
        layout.addRow(self.storage_save_button)
        self._storage_policy_message = QLabel(message)
        self._storage_policy_message.setWordWrap(True)
        layout.addRow(self._storage_policy_message)
        return self._storage_settings

    def _save_storage_policy(self) -> None:
        if self.worker is not None:
            return
        flags = {key: widget.isChecked() for key, widget in self._storage_flags.items()}
        limits = {key: widget.value() for key, widget in self._storage_limits.items()}
        try:
            policy = replace(self._storage_policy, **flags, **limits)
            save_policy(policy)
        except Exception as error:
            self._show_error("No se pudo guardar la política", error)
            return
        self._storage_policy = policy
        self._storage_policy_message.setText("Política guardada. Los límites en cero están desactivados.")

    def _storage_categories(self, deep: bool) -> frozenset[str]:
        scan_result = self._storage_scan
        if scan_result is None:
            return frozenset()
        return frozenset(
            key for key, check in self.storage_checks.items()
            if scan_result.counts[key]
            and (check.isChecked() or (deep and key not in {"history", "abandoned"}))
        )

    def _storage_update_selection(self) -> None:
        selected = self._storage_categories(False)
        result = self._storage_scan
        size = sum(result.sizes[key] for key in selected) if result else 0
        self.storage_selection.setText(f"Selección estimada · {_gib(size)}")
        self.storage_clean_button.setEnabled(not self._storage_busy and bool(selected))
        self.storage_deep_button.setEnabled(not self._storage_busy and bool(self._storage_categories(True)))

    def _set_storage_busy(self, busy: bool) -> None:
        # Any other operation can replace the outputs listed in the previous scan.
        if busy and not isinstance(self.worker, StorageWorker) and self._storage_scan is not None:
            self._storage_scan = None
            self.storage_space.setText("Vuelve a analizar el espacio tras la operación activa.")
            self.storage_status.setText("El inventario anterior ya no está vigente.")
            self.storage_log.clear()
            for key, check in self.storage_checks.items():
                check.setChecked(False)
                count, size = self._storage_rows[key]
                count.setText("—")
                size.setText("—")
        self._storage_busy = busy
        self._storage_settings.setEnabled(not busy)
        self.storage_scan_button.setEnabled(not busy)
        for key, check in self.storage_checks.items():
            check.setEnabled(not busy and bool(self._storage_scan and self._storage_scan.counts[key]))
        self._storage_update_selection()

    def _start_storage_scan(self) -> None:
        if self.worker is None:
            self._start_storage_worker(frozenset())

    def _confirm_storage_clean(self, deep: bool) -> None:
        result = self._storage_scan
        selected = self._storage_categories(deep)
        if self.worker is not None or not result or not selected:
            return
        title = "Limpieza profunda" if deep else "Limpiar seleccionados"
        lines = [
            f"{label} · {result.counts[key]} elementos · {_gib(result.sizes[key])}"
            for key, label in CATEGORIES.items() if key in selected
        ]
        total = sum(result.sizes[key] for key in selected)
        warning = (
            "Se eliminarán resultados y registros del historial."
            if "history" in selected else "Se conservará el historial."
        )
        warning += (
            " Se eliminarán las corridas interrumpidas seleccionadas."
            if "abandoned" in selected else " Se conservarán las corridas interrumpidas."
        )
        if selected - {"history", "abandoned"}:
            warning += " La próxima compilación puede tardar más al regenerar intermedios."
        answer = QMessageBox.question(
            self, title,
            "Se eliminarán permanentemente los elementos analizados de estas categorías.\n\n"
            + "\n".join(lines)
            + f"\n\nTotal estimado · {_gib(total)}\n{warning}\n\n¿Continuar?",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        )
        if (
            answer == QMessageBox.StandardButton.Yes
            and self.worker is None
            and result is self._storage_scan
        ):
            self._start_storage_worker(selected)

    def _start_storage_worker(self, selected: frozenset[str]) -> None:
        try:
            config = self._config_from_ui()
            previous = self._storage_scan
            if selected and (previous is None or previous.config != config):
                self.storage_status.setText("La configuración cambió. Vuelve a analizar antes de limpiar.")
                return
            items = previous.items if selected and previous else []
            worker = StorageWorker(config, items, selected, tuple(self.history_run_pages))
            worker.finished.connect(self._storage_finished)
            self.worker = worker
            self._set_busy(True)
            self.storage_progress.setRange(0, 0)
            self.storage_progress.show()
            self.storage_status.setText("Limpiando y midiendo de nuevo…" if selected else "Analizando…")
            worker.start()
        except Exception as error:
            self.worker = None
            self.storage_progress.hide()
            self._set_busy(False)
            self._show_error("No se pudo iniciar la operación de almacenamiento", error)

    def _storage_finished(self) -> None:
        result = self.worker
        if not isinstance(result, StorageWorker):
            return
        self.worker = None
        self._storage_scan = result if result.scanned else None
        self.storage_progress.hide()
        free = _gib(result.free) if result.free is not None else "sin datos"
        self.storage_space.setText(f"Espacio libre en {SOURCE_ROOT.drive} · {free}")
        details = list(result.errors[:100])
        if len(result.errors) > len(details):
            details.append(f"Se muestran los primeros {len(details)} avisos.")
        for key, check in self.storage_checks.items():
            check.setChecked(False)
            count, size = self._storage_rows[key]
            count.setText(str(result.counts[key]) if result.scanned else "—")
            size.setText(_gib(result.sizes[key]) if result.scanned else "—")
            if result.scanned and result.counts[key]:
                details.extend(["", CATEGORIES[key], *result.samples[key]])
        self.storage_log.setPlainText("\n".join(details))
        summary = f"Espacio liberado · {_gib(result.removed)}" if result.selected else "Análisis terminado"
        if not result.scanned:
            released = f"Espacio liberado · {_gib(result.removed)}. " if result.removed else ""
            summary = released + "El análisis no se completó. Vuelve a analizar antes de limpiar."
        if result.errors:
            summary += f" · {len(result.errors)} avisos"
        self.storage_status.setText(summary)
        self._set_busy(False)
        if result.selected.intersection({"history", "abandoned"}):
            for key in result.missing_runs:
                page = self.history_run_pages.get(key)
                if page is not None:
                    self._close_history_run_tab(key, page)
                    page.deleteLater()
            self._refresh_history()


__all__ = ("StoragePageMixin", "StorageWorker")
