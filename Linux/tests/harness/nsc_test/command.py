"""Construct NSC process requests from validated manifests."""

from __future__ import annotations

import sys

from dataclasses import dataclass
from pathlib import Path

from .model import CaseKind, TestCase
from .process import ProcessRequest
from .workspace import CaseWorkspace


LINK_KINDS = {CaseKind.LINK_RUN, CaseKind.EMIT_LIBRARY}
OPTIMIZATIONS = {"O0", "O1", "O2", "O3"}


@dataclass(frozen=True)
class NscCommandBuilder:
    nsc: Path
    nslink: Path | None = None
    library_root: Path | None = None
    runtime_library: Path | None = None
    optimization: str = "O0"

    def __post_init__(self) -> None:
        if self.optimization not in OPTIMIZATIONS:
            raise ValueError(f"unsupported optimization: {self.optimization}")
        resolved_nsc = self.nsc.resolve()
        if not resolved_nsc.is_file():
            raise ValueError(f"NSC does not exist: {resolved_nsc}")
        object.__setattr__(self, "nsc", resolved_nsc)
        if self.nslink is not None:
            resolved_nslink = self.nslink.resolve()
            if not resolved_nslink.is_file():
                raise ValueError(f"NSLink does not exist: {resolved_nslink}")
            object.__setattr__(self, "nslink", resolved_nslink)
        if self.library_root is not None:
            resolved_library_root = self.library_root.resolve()
            if not resolved_library_root.is_dir():
                raise ValueError(f"library root does not exist: {resolved_library_root}")
            object.__setattr__(self, "library_root", resolved_library_root)
        if self.runtime_library is not None:
            resolved_runtime = self.runtime_library.resolve()
            if not resolved_runtime.is_file():
                raise ValueError(f"runtime library does not exist: {resolved_runtime}")
            object.__setattr__(self, "runtime_library", resolved_runtime)

    def build(self, case: TestCase, workspace: CaseWorkspace) -> ProcessRequest:
        # Linux: nsc links its products with the linker inside it; an external NSLink is optional.
        if case.kind in LINK_KINDS and self.nslink is None and sys.platform != "linux":
            raise ValueError(f"case requires an explicit NSLink path: {case.identifier}")
        command = [str(self.nsc)]
        used_sources: set[int] = set()
        used_project = False
        optimization_added = False
        for argument in case.arguments:
            if argument in {f"-{value}" for value in OPTIMIZATIONS}:
                if not optimization_added:
                    command.append(f"-{self.optimization}")
                    optimization_added = True
                continue
            replacement, source_index, project_used = self._replace_argument(
                argument, case, workspace
            )
            command.append(replacement)
            if source_index is not None:
                used_sources.add(source_index)
            used_project = used_project or project_used

        if case.kind is not CaseKind.SPECIALIZED:
            if not optimization_added:
                command.append(f"-{self.optimization}")
            if case.project is not None and not used_project:
                command.append(str(workspace.mapped(case.project)))
            for index, source in enumerate(case.sources):
                if index not in used_sources:
                    command.append(str(workspace.mapped(source)))

        environment: dict[str, str] = {}
        environment["TEMP"] = str(workspace.root)
        environment["TMP"] = str(workspace.root)
        if self.nslink is not None:
            environment["NSC_LINKER"] = str(self.nslink)
        if self.library_root is not None:
            environment["NS_LIB_ROOT"] = str(self.library_root)
        if self.runtime_library is not None:
            environment["NSC_WINDOWS_RUNTIME_LIBRARY"] = str(self.runtime_library)
        return ProcessRequest(
            command=tuple(command),
            working_directory=workspace.root,
            stdin=case.stdin,
            environment=environment,
        )

    @staticmethod
    def _replace_argument(
        argument: str,
        case: TestCase,
        workspace: CaseWorkspace,
    ) -> tuple[str, int | None, bool]:
        if argument == "{workspace}":
            return str(workspace.root), None, False
        workspace_prefix = "{workspace}/"
        if argument.startswith(workspace_prefix):
            relative = Path(argument[len(workspace_prefix) :])
            candidate = (workspace.root / relative).resolve()
            if not candidate.is_relative_to(workspace.root.resolve()):
                raise ValueError(f"workspace output escapes case sandbox: {argument}")
            return str(candidate), None, False
        if argument == "{project}":
            if case.project is None:
                raise ValueError(f"case has no project placeholder target: {case.identifier}")
            return str(workspace.mapped(case.project)), None, True
        if argument.startswith("{source:") and argument.endswith("}"):
            index_text = argument[len("{source:") : -1]
            if not index_text.isdigit():
                raise ValueError(f"invalid source placeholder: {argument}")
            index = int(index_text)
            if index >= len(case.sources):
                raise ValueError(f"source placeholder is out of range: {argument}")
            return str(workspace.mapped(case.sources[index])), index, False
        if "{" in argument or "}" in argument:
            raise ValueError(f"unknown command placeholder: {argument}")
        return argument, None, False
