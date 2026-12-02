"""Exercise packages containing static and dynamic libraries in both manifest orders."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess


# EN: A dynamic NativeSharp library is a DLL with its import library on Windows and a versioned ELF shared
# library elsewhere: lib<name>.so is the link input and the soname file lib<name>.so.1 the runtime artifact.
if os.name == "nt":
    DYNAMIC_ACTION = "--emit-project-oop-dll"
    DYNAMIC_OUTPUT = "Dynamic.dll"
    DYNAMIC_ENTRY = {"library": "Dynamic.lib", "metadata": "Dynamic.nsmeta", "runtime": "Dynamic.dll"}
    DYNAMIC_FILES = ("Dynamic.lib", "Dynamic.nsmeta", "Dynamic.nsproducts", "Dynamic.dll")
    CONSUMER = "Consumer.exe"
else:
    DYNAMIC_ACTION = "--emit-project-oop-so"
    DYNAMIC_OUTPUT = "libDynamic.so"
    DYNAMIC_ENTRY = {"library": "libDynamic.so", "metadata": "libDynamic.nsmeta", "runtime": "libDynamic.so.1"}
    DYNAMIC_FILES = ("libDynamic.so", "libDynamic.nsmeta", "libDynamic.nsproducts", "libDynamic.so.1")
    CONSUMER = "Consumer"


def run(command, cwd, environment, expected=0):
    result = subprocess.run(command, cwd=cwd, env=environment, capture_output=True, text=True)
    if result.returncode != expected:
        raise RuntimeError(f"{command!r}: exit {result.returncode}\n{result.stdout}\n{result.stderr}")
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--linker", type=Path, required=True)
    parser.add_argument("--librarian", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, required=True)
    options = parser.parse_args()
    compiler = str(options.compiler.resolve())
    root = options.work_dir.resolve()
    root.mkdir(parents=True, exist_ok=False)
    environment = os.environ.copy()
    environment.update({
        "TEMP": str(root),
        "TMP": str(root),
        "NSC_LINKER": str(options.linker.resolve()),
        "NSC_LLVM_LIB": str(options.librarian.resolve()),
        "NSC_WINDOWS_RUNTIME_LIBRARY": str(options.runtime.resolve()),
    })
    for name, output_type, action, output in (
        ("Static", "Library", "--emit-project-oop-lib", "Static.lib"),
        ("Dynamic", "SharedLibrary", DYNAMIC_ACTION, DYNAMIC_OUTPUT),
    ):
        directory = root / name
        directory.mkdir()
        (directory / "Main.ns").write_text(
            f"namespace Demo{name} {{ public class Api {{ public static int Get() {{ return 42; }} }} }}\n",
            encoding="utf-8",
        )
        (directory / "Library.nsproj").write_text(
            f"<Project><PropertyGroup><Name>Demo{name}</Name><OutputType>{output_type}</OutputType>"
            "</PropertyGroup><ItemGroup><Compile Include=\"Main.ns\" /></ItemGroup></Project>",
            encoding="utf-8",
        )
        run([compiler, action, str(directory / "Library.nsproj"), "-O0", "-g0", "--no-artifact-cache",
             "-o", str(directory / output)], root, environment)

    entries = [
        {"library": "Static.lib", "metadata": "Static.nsmeta"},
        DYNAMIC_ENTRY,
    ]
    for reverse in (False, True):
        label = "dynamic-first" if reverse else "static-first"
        package = root / ("package-" + label)
        package.mkdir()
        for name, files in (("Static", ("Static.lib", "Static.nsmeta", "Static.nsproducts")),
                            ("Dynamic", DYNAMIC_FILES)):
            for file in files:
                source = root / name / file
                if source.is_file():
                    shutil.copyfile(source, package / file)
        ordered = list(reversed(entries)) if reverse else entries
        (package / "package.json").write_text(json.dumps({
            "packageId": "Mixed", "version": "1.0", "libraries": ordered,
        }), encoding="utf-8")
        consumer = root / ("consumer-" + label)
        run([compiler, "new", "console", "-n", "Consumer", "-o", str(consumer)], root, environment)
        (consumer / "Main.ns").write_text(
            "using DemoStatic; using DemoDynamic; class Program { public static int Main() { "
            "return DemoStatic.Api.Get() + DemoDynamic.Api.Get() - 42; } }\n", encoding="utf-8")
        project = consumer / "Consumer.nsproj"
        run([compiler, "add", "package", "Mixed", "--version", "1.0", "--source", str(package),
             str(project)], root, environment)
        for optimization in ("O0", "O2"):
            run([compiler, "build", str(project), "-" + optimization], root, environment)
            run([str(consumer / "bin" / "Debug" / CONSUMER)], root, environment, expected=42)
            print(f"PASS: {label} {optimization}", flush=True)


if __name__ == "__main__":
    main()
