"""Separate NSDbg and NSLink build and installation pages for NSC Builder."""

from __future__ import annotations

import subprocess
from dataclasses import dataclass
from pathlib import Path

from PySide6.QtWidgets import (
    QComboBox,
    QFormLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPlainTextEdit,
    QProgressBar,
    QPushButton,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from .constants import TERMINAL_FAILURES, WINDOWS_HIDDEN_PROCESS_FLAGS
from .runtime_support import make_run_id
from .sibling_tools import (
    sibling_build_commands,
    sibling_deploy_commands,
    sibling_install_path,
    sibling_output,
    sibling_source_root,
)

_NAMES = {"nsdbg": "NSDbg", "nslink": "NSLink"}


@dataclass
class _ToolPage:
    mode: QComboBox
    source: QLineEdit
    product: QLineEdit
    destination: QLineEdit
    preview_build: QPushButton
    build: QPushButton
    preview_deploy: QPushButton
    deploy: QPushButton
    cancel: QPushButton
    stage: QLabel
    progress: QProgressBar
    views: QTabWidget
    preview: QPlainTextEdit
    log: QPlainTextEdit
    step: int = 0


def _revision(source: Path) -> str:
    """Record the selected tool's revision independently of the NSC checkout."""
    try:
        result = subprocess.run(
            ["git", "rev-parse", "HEAD"],
            cwd=source,
            creationflags=WINDOWS_HIDDEN_PROCESS_FLAGS,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=5,
            check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        return "UNKNOWN"
    return result.stdout.strip() if result.returncode == 0 else "UNKNOWN"


class SiblingToolsPageMixin:
    """Use the main window's single command worker, cancellation and history."""

    def _build_sibling_tool_tab(self, tool: str) -> QWidget:
        if not hasattr(self, "_sibling_pages"):
            self._sibling_pages: dict[str, _ToolPage] = {}
            self._active_sibling = ""

        name = _NAMES[tool]
        page = QWidget()
        layout = QVBoxLayout(page)
        notice = QLabel(
            f"Compila {name} por separado. Para instalar, selecciona un solo modo "
            "y confirma el destino del ejecutable ya compilado."
        )
        notice.setWordWrap(True)
        layout.addWidget(notice)
        form = QFormLayout()
        mode = QComboBox()
        mode.addItems(["Release", "Debug", "Ambos"])
        form.addRow("Modo", mode)
        source, product, destination = QLineEdit(), QLineEdit(), QLineEdit()
        for title, field in (
            ("Fuentes", source),
            ("Ejecutable", product),
            ("Destino de instalación", destination),
        ):
            field.setReadOnly(True)
            form.addRow(title, field)
        layout.addLayout(form)

        buttons = QHBoxLayout()
        preview_build = QPushButton("Ver compilación")
        build = QPushButton(f"Compilar {name}")
        preview_deploy = QPushButton("Ver instalación")
        deploy = QPushButton(f"Instalar {name}")
        cancel = QPushButton("Cancelar")
        cancel.setEnabled(False)
        for button in (preview_build, build, preview_deploy, deploy, cancel):
            buttons.addWidget(button)
        buttons.addStretch(1)
        layout.addLayout(buttons)
        stage = QLabel("Sin operación activa")
        stage.setWordWrap(True)
        layout.addWidget(stage)
        progress = QProgressBar()
        progress.setRange(0, 1)
        progress.setValue(0)
        layout.addWidget(progress)
        views = QTabWidget()
        preview, log = QPlainTextEdit(), QPlainTextEdit()
        for title, field in (("Vista previa", preview), ("Salida", log)):
            field.setReadOnly(True)
            views.addTab(field, title)
        layout.addWidget(views, 1)
        self._sibling_pages[tool] = _ToolPage(
            mode, source, product, destination, preview_build, build,
            preview_deploy, deploy, cancel, stage, progress, views, preview, log,
        )
        mode.currentTextChanged.connect(lambda _mode: self._show_sibling_paths(tool))
        preview_build.clicked.connect(lambda _checked=False: self._preview_sibling(tool))
        preview_deploy.clicked.connect(lambda _checked=False: self._preview_sibling(tool, True))
        build.clicked.connect(lambda _checked=False: self._start_sibling(tool, False))
        deploy.clicked.connect(lambda _checked=False: self._start_sibling(tool, True))
        cancel.clicked.connect(self._cancel_active)
        return page

    def _refresh_sibling_previews(self) -> None:
        if self.worker is None:
            for tool in self._sibling_pages:
                self._show_sibling_paths(tool)

    def _set_sibling_busy(self, busy: bool) -> None:
        for tool, page in self._sibling_pages.items():
            page.mode.setEnabled(not busy)
            page.preview_build.setEnabled(not busy)
            page.build.setEnabled(not busy)
            installable = not busy and page.mode.currentText() != "Ambos"
            page.preview_deploy.setEnabled(installable)
            page.deploy.setEnabled(installable)
            page.cancel.setEnabled(busy and self._active_sibling == tool)

    def _sibling_cancel_requested(self) -> None:
        if self._active_sibling:
            page = self._sibling_pages[self._active_sibling]
            page.cancel.setEnabled(False)
            page.stage.setText("Cancelación solicitada")

    def _sibling_paths(self, tool: str):
        """Resolve paths without probing compilers or running commands on tab creation."""
        page = self._sibling_pages[tool]
        mode = page.mode.currentText()
        modes = ("Debug", "Release") if mode == "Ambos" else (mode,)
        page.views.setCurrentWidget(page.preview)
        page.source.clear()
        page.product.clear()
        page.destination.clear()
        source = sibling_source_root(tool)
        page.source.setText(str(source))
        destination = sibling_install_path(tool)
        page.destination.setText(str(destination))
        config = self._config_from_ui().with_discovery().validated(require_tools=False)
        outputs = [str(sibling_output(config, item, tool)) for item in modes]
        page.product.setText(" | ".join(outputs))
        return config, source, destination, outputs, modes

    def _show_sibling_paths(self, tool: str) -> None:
        if self.worker is not None:
            return
        self._set_sibling_busy(False)
        page = self._sibling_pages[tool]
        try:
            self._sibling_paths(tool)
            page.preview.setPlainText(
                "Usa Ver compilación o Ver instalación para comprobar los requisitos "
                "y revisar los comandos antes de ejecutar."
            )
        except Exception as error:
            page.preview.setPlainText(f"Rutas no disponibles\n{error}")

    def _sibling_plan(self, tool: str, deploy: bool):
        """Always recreate the displayed plan from current settings before running."""
        page = self._sibling_pages[tool]
        mode = page.mode.currentText()
        config, source, destination, outputs, modes = self._sibling_paths(tool)
        if deploy and len(modes) != 1:
            raise ValueError("Selecciona Debug o Release antes de instalar.")
        commands = (
            sibling_deploy_commands(config, mode, tool)
            if deploy else sibling_build_commands(config, modes, tool)
        )
        if not commands:
            raise ValueError("El plan de ejecución está vacío.")
        lines = []
        for number, (label, command, cwd) in enumerate(commands, 1):
            lines.extend([f"{number}. {label}", str(cwd), subprocess.list2cmdline(command), ""])
        page.preview.setPlainText("\n".join(lines))
        return source, destination, outputs, commands, config

    def _preview_sibling(self, tool: str, deploy: bool = False) -> None:
        if self.worker is not None:
            return
        try:
            self._sibling_plan(tool, deploy)
        except Exception as error:
            self._sibling_pages[tool].preview.setPlainText(f"Plan no disponible\n{error}")

    def _start_sibling(self, tool: str, deploy: bool) -> None:
        if self.worker is not None:
            return
        page = self._sibling_pages[tool]
        name = _NAMES[tool]
        mode = page.mode.currentText()
        operation = "Instalación" if deploy else "Compilación"
        try:
            source, destination, outputs, commands, config = self._sibling_plan(tool, deploy)
            if deploy:
                support = ("el SDK de NSLink" if tool == "nslink"
                           else "el esquema, la documentación y el manifiesto de NSDbg")
                answer = QMessageBox.question(
                    self,
                    f"Instalar {name} · {mode}",
                    f"Se instalará {outputs[0]}\n\nen {destination}.\n\n"
                    f"Se actualizará {support}. Se reemplazará el ejecutable si existe. ¿Continuar?",
                    QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
                    QMessageBox.StandardButton.No,
                )
                if answer != QMessageBox.StandardButton.Yes or self.worker is not None:
                    return
            run_id = make_run_id()
            metadata = {
                "schema": 1,
                "kind": f"{tool}-{'deploy' if deploy else 'build'}",
                "operation": f"{operation} de {name} · {mode}",
                "run_id": run_id,
                "revision": _revision(source),
                "source": str(source),
                "build_mode": mode,
                "outputs": outputs,
                "variant_count": len(commands),
                "commands": [
                    {"label": label, "command": command, "cwd": str(cwd)}
                    for label, command, cwd in commands
                ],
            }
            if deploy:
                metadata["destination"] = str(destination)
            worker = self._command_worker_type(run_id, commands, metadata, config)
            worker.output_ready.connect(self._append_sibling_output)
            worker.stage_ready.connect(self._set_sibling_stage)
            worker.progress_ready.connect(self._sibling_progress)
            worker.completed.connect(self._sibling_completed)
            worker.finished.connect(self._release_sibling_worker)
            self.worker = worker
            self._active_sibling = tool
            page.log.clear()
            page.views.setCurrentWidget(page.log)
            page.step = 0
            page.progress.setRange(0, len(commands))
            page.progress.setValue(0)
            page.progress.setFormat("Preparando %m etapas")
            page.stage.setText(metadata["operation"])
            self._set_busy(True)
            worker.start()
        except Exception as error:
            if self._active_sibling == tool:
                self._active_sibling = ""
                self.worker = None
                self._set_busy(False)
            page.preview.setPlainText(str(error))
            page.views.setCurrentWidget(page.preview)
            self._show_error(f"No se pudo iniciar {operation.lower()} de {name}", error)

    def _append_sibling_output(self, text: str) -> None:
        page = self._sibling_pages[self._active_sibling]
        cursor = page.log.textCursor()
        cursor.movePosition(cursor.MoveOperation.End)
        cursor.insertText(text)
        page.log.setTextCursor(cursor)
        page.log.ensureCursorVisible()

    def _set_sibling_stage(self, stage: str) -> None:
        page = self._sibling_pages[self._active_sibling]
        page.step += 1
        page.stage.setText(stage)
        page.progress.setRange(0, len(self.worker.commands))
        page.progress.setValue(page.step - 1)
        page.progress.setFormat(f"Etapa {page.step} de {len(self.worker.commands)}")

    def _sibling_progress(self, done: int, total: int, detail: str) -> None:
        page = self._sibling_pages[self._active_sibling]
        if total > 0:
            page.progress.setRange(0, total)
            page.progress.setValue(min(done, total))
            page.progress.setFormat(f"Etapa {page.step} · Ninja %v de %m")
        if detail:
            page.stage.setText(detail)

    def _sibling_completed(self, outcomes: object, cancelled: bool, evidence: str) -> None:
        page = self._sibling_pages[self._active_sibling]
        results = outcomes if isinstance(outcomes, list) else []
        failed = evidence.startswith("ERROR:") or not results or any(
            item.status in TERMINAL_FAILURES for item in results
        )
        status = "Cancelada" if cancelled else "Fallida" if failed else "Completada"
        page.stage.setText(f"{status} · {evidence}")
        page.progress.setRange(0, len(self.worker.commands))
        page.progress.setValue(sum(item.status == "PASS" for item in results))
        page.progress.setFormat(f"{status} · %v de %m etapas correctas")
        page.cancel.setEnabled(False)

    def _release_sibling_worker(self) -> None:
        # Keep the thread alive until Qt has finished delivering its terminal signals.
        self.worker = None
        self._active_sibling = ""
        self._set_busy(False)
        self._refresh_history()


__all__ = ("SiblingToolsPageMixin",)
