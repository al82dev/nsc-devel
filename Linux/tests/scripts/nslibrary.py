"""NativeSharp libraries on linux-x64 at O0, O1, O2 and O3 (nslibrary/, L15).

Two NativeSharp libraries (labels uses shapes) and a NativeSharp program that uses their types, static state,
generics and exceptions; a C program that uses the C interface of shapes, linked and loaded with dlopen.

- shared: the libraries as shared libraries (lib<name>.so -> lib<name>.so.M -> lib<name>.so.M.m.p); the program is
  a PIE. Every image needs the one runtime library of the process (libnativesharp.so.1), labels finds shapes
  through its run path, and the loader maps the runtime once.
- static: the libraries as static archives; the program is linked as a PIE (with the runtime library) and
  statically (with the runtime inside), and the C program links the archive of shapes, the archives it needs
  and the runtime library.

Usage: nslibrary.py --nsc <nsc> --cc <clang> --readelf <llvm-readelf> --stdlib <stdlib O0 folder> --work <folder>
                    --mode <shared|static> [--levels O0 O1 O2 O3]
"""

import argparse
import os
import pathlib
import sys

import linux_test_support

HERE = pathlib.Path(__file__).resolve().parent.parent / "nslibrary"
RUNTIME = "libnativesharp.so.1"


class Context:
    def __init__(self, arguments, level, folder):
        self.arguments = arguments
        self.level = level
        self.folder = folder
        self.failures = []

    def common(self):
        return ["-" + self.level, "--library-reference-root", str(self.folder), "--no-error-log",
                "--artifact-cache=" + str(self.folder / "artifact-cache")]

    def step(self, label, command):
        code, text = linux_test_support.run(command, cwd=self.folder, timeout=1800)
        (self.folder / (label + ".log")).write_text(text)
        if code != 0:
            self.failures.append("%s %s failed:\n%s" % (self.level, label, text[-1500:]))
            return False
        return True

    def library(self, name, kind):
        project = HERE / name / ("%s%s.nsproj" % (name.capitalize(), kind))
        if kind == "Shared":
            return self.step("nsc-" + name, [self.arguments.nsc, "--emit-project-oop-so", str(project), "-o",
                                             str(self.folder / ("lib%s.so" % name))] + self.common())
        return self.step("nsc-" + name, [self.arguments.nsc, "--emit-project-oop-lib", str(project), "-o",
                                         str(self.folder / ("lib%s.a" % name))] + self.common())

    def program(self, name, kind, flags):
        project = HERE / "program" / ("Program%s.nsproj" % kind)
        return self.step("nsc-" + name, [self.arguments.nsc, "--emit-project-oop-exe", str(project), "-o",
                                         str(self.folder / name)] + self.common() + flags)

    def c_program(self, name, source, extra):
        return self.step("cc-" + name, [self.arguments.cc, "-O2", "-o", str(self.folder / name),
                                        str(HERE / "cside" / source)] + extra)

    def run(self, name, arguments=None, environment=None):
        command = [str(self.folder / name)] + (arguments or [])
        code, output = linux_test_support.run(command, cwd=self.folder, timeout=60, environment=environment)
        (self.folder / ("run-" + name + ".log")).write_text(output)
        code = linux_test_support.exit_code(code)
        lines = output.strip().splitlines()
        print("%s %s exit=%s %s" % (self.level, name, code, lines[-1] if lines else ""))
        if code != 0:
            self.failures.append("%s %s exit %s:\n%s" % (self.level, name, code, output[-1500:]))
        return output

    def dynamic_section(self, name):
        code, text = linux_test_support.run([self.arguments.readelf, "--dynamic", str(self.folder / name)])
        if code != 0:
            self.failures.append("%s readelf %s failed: %s" % (self.level, name, text))
            return ""
        return text

    def expect(self, condition, message):
        if not condition:
            self.failures.append("%s %s" % (self.level, message))


def link_stdlib(arguments, folder):
    for entry in pathlib.Path(arguments.stdlib).iterdir():
        target = folder / entry.name
        if not target.exists():
            os.symlink(entry, target)


def scenario_shared(context):
    if not context.library("shapes", "Shared"):
        return
    if not context.library("labels", "Shared"):
        return
    shapes = context.dynamic_section("libshapes.so")
    context.expect("[libshapes.so.2]" in shapes, "libshapes soname is not libshapes.so.2")
    context.expect("[" + RUNTIME + "]" in shapes, "libshapes does not need the runtime library")
    context.expect((context.folder / "libshapes.so.2.1.0").is_file(), "libshapes.so.2.1.0 is missing")
    labels = context.dynamic_section("liblabels.so")
    context.expect("[libshapes.so.2]" in labels, "liblabels does not need libshapes.so.2")
    context.expect("[$ORIGIN]" in labels, "liblabels has no $ORIGIN run path")
    if context.program("program", "Shared", []):
        program = context.dynamic_section("program")
        context.expect("[" + RUNTIME + "]" in program, "the program does not need the runtime library")
        context.run("program")
        environment = dict(os.environ)
        environment["LD_TRACE_LOADED_OBJECTS"] = "1"
        trace = context.run("program", environment=environment)
        loaded = [line for line in trace.splitlines() if RUNTIME in line]
        context.expect(len(loaded) == 1, "the runtime library is mapped %d times" % len(loaded))
    if context.c_program("useshapes", "useshapes.c", ["-L" + str(context.folder), "-lshapes", "-Wl,-rpath,$ORIGIN"]):
        context.run("useshapes")
    if context.c_program("loadshapes", "loadshapes.c", []):
        context.run("loadshapes", [str(context.folder / "libshapes.so")])


def scenario_static(context):
    if not context.library("shapes", "Static"):
        return
    if not context.library("labels", "Static"):
        return
    if context.program("program", "Static", []):
        context.run("program")
    # The C program links the archive of shapes and the runtime library the PIE published.
    if context.c_program("useshapes", "useshapes.c", [str(context.folder / "libshapes.a"),
                                                       str(context.folder / "NativeSharpCore.lib"),
                                                       str(context.folder / RUNTIME), "-Wl,-rpath,$ORIGIN"]):
        context.run("useshapes")
    if context.program("program-static", "Static", ["-static"]):
        dynamic = context.dynamic_section("program-static")
        context.expect("NEEDED" not in dynamic, "the static program needs shared libraries")
        context.run("program-static")


SCENARIOS = {"shared": scenario_shared, "static": scenario_static}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--readelf", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--mode", required=True, choices=sorted(SCENARIOS))
    parser.add_argument("--levels", nargs="+", default=["O0", "O1", "O2", "O3"])
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    failures = []
    for level in arguments.levels:
        folder = work / level
        folder.mkdir()
        link_stdlib(arguments, folder)
        context = Context(arguments, level, folder)
        SCENARIOS[arguments.mode](context)
        failures.extend(context.failures)
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
