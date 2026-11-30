"""Shared helpers of the Linux tests (Linux/tests/CMakeLists.txt registers them with CTest)."""

import os
import pathlib
import shutil
import subprocess

STDLIB_PACKAGES = (
    ("NativeSharp.Core", "NativeSharpCore"),
    ("NativeSharp.Core.Collections.Generic", "NativeSharpCoreCollectionsGeneric"),
    ("NativeSharp.Core.Threading", "NativeSharpCoreThreading"),
    ("NativeSharp.Core.IO", "NativeSharpCoreIO"),
    ("NativeSharp.Core.Diagnostics", "NativeSharpCoreDiagnostics"),
)


def run(command, cwd=None, timeout=None, environment=None, stdin=subprocess.DEVNULL):
    """Runs command and returns (exit code, combined output); a timeout gives exit code None."""
    try:
        result = subprocess.run(command, cwd=cwd, timeout=timeout, env=environment, stdin=stdin,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired:
        return None, ""
    return result.returncode, result.stdout.decode("utf-8", errors="replace")


def exit_code(code):
    """A negative code from subprocess (killed by a signal) as the shell reports it: 128 + signal."""
    if code is None:
        return None
    if code < 0:
        return 128 - code
    return code


def fresh_directory(path):
    path = pathlib.Path(path)
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)
    return path


def stdlib_project(libraries, package):
    """The Linux copy of a stdlib project when there is one, otherwise the shared project."""
    relative = pathlib.Path("stdlib") / package / (package + ".nsproj")
    linux = pathlib.Path(libraries) / "Linux" / relative
    if linux.is_file():
        return linux
    return pathlib.Path(libraries) / relative


def build_stdlib(nsc, libraries, output, level, cache, lto=False):
    """Builds the stdlib packages into output; returns the names that failed."""
    output = fresh_directory(output)
    failed = []
    for package, artifact in STDLIB_PACKAGES:
        command = [nsc, "--emit-project-oop-lib", str(stdlib_project(libraries, package)), "-" + level]
        if lto:
            command.append("-flto=thin")
        command += ["-o", str(output / (artifact + ".lib")), "--library-reference-root", str(output),
                    "--artifact-cache=" + str(cache), "--no-error-log"]
        code, text = run(command, timeout=1800)
        (output / (artifact + ".log")).write_text(text)
        if code != 0:
            failed.append(package)
            continue
        verify = [nsc, "--verify-library-artifacts", str(output / (artifact + ".nsmeta")),
                  str(output / (artifact + ".lib"))]
        code, text = run(verify, timeout=600)
        if code != 0:
            failed.append(package + " (verify)")
    return failed


def environment_with(**values):
    environment = dict(os.environ)
    environment.update(values)
    return environment
