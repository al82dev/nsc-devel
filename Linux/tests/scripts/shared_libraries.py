"""Shared libraries on linux-x64, one scenario per run, at O0, O1, O2 and O3 (shared/).

- c-library: a NativeSharp program linked against a C shared library (values, a record both ways, a callback).
- from-c: a C program linked against a NativeSharp shared library; the library exports its `export extern C`
  functions and its public NativeSharp surface, never the runtime (L15).
- nativesharp: a NativeSharp program linked against a NativeSharp shared library through its C interface.
- dlopen: a C program loads a NativeSharp shared library with dlopen, and a NativeSharp program binds one symbol
  defined by two C shared libraries at run time (dlopen and dlsym in the runtime).
- foreign-exception: a C++ program calls a NativeSharp shared library whose callback throws a C++ exception; the
  NativeSharp finally blocks run, its catch clauses do not take the exception and the C++ caller catches it.

Every program runs from the folder of its libraries, which it finds through its run path ($ORIGIN).

Usage: shared_libraries.py --nsc <nsc> --cc <clang> --nm <llvm-nm> --stdlib <stdlib O0 folder> --work <folder>
                           --scenario <c-library|from-c|nativesharp|dlopen|foreign-exception>
                           [--cxx <clang++>] [--levels O0 O1 O2 O3]
"""

import argparse
import pathlib
import sys

import linux_test_support

HERE = pathlib.Path(__file__).resolve().parent.parent / "shared"
NATIVESHARP_EXPORTS = ["ns_fold", "ns_length2", "ns_mul", "ns_text_length"]


class Context:
    def __init__(self, arguments, level, folder):
        self.arguments = arguments
        self.level = level
        self.folder = folder
        self.failures = []

    def cache(self):
        return "--artifact-cache=" + str(self.folder / "artifact-cache")

    def run_step(self, label, command, timeout=1800):
        code, text = linux_test_support.run(command, cwd=self.folder, timeout=timeout)
        (self.folder / (label + ".log")).write_text(text)
        if code != 0:
            self.failures.append("%s %s failed:\n%s" % (self.level, label, text[-1500:]))
            return False
        return True

    def c_library(self, name, source):
        return self.run_step("cc-" + name, [self.arguments.cc, "-O2", "-fPIC", "-shared", "-Wl,-soname,lib%s.so" % name,
                                            "-o", str(self.folder / ("lib%s.so" % name)), str(HERE / "cside" / source)])

    def c_program(self, name, source, extra):
        return self.run_step("cc-" + name, [self.arguments.cc, "-O2", "-o", str(self.folder / name),
                                            str(HERE / "cside" / source)] + extra)

    def cxx_program(self, name, source, extra):
        return self.run_step("cxx-" + name, [self.arguments.cxx, "-O2", "-o", str(self.folder / name),
                                             str(HERE / "cside" / source)] + extra)

    def nativesharp_library(self, project=None, output="libnsdemo.so"):
        if project is None:
            project = HERE / "nslib" / "NsDemo.nsproj"
        return self.run_step("nsc-" + output, [self.arguments.nsc, "--emit-project-oop-so", str(project),
                                               "-" + self.level, "-o", str(self.folder / output),
                                               "--library-reference-root", self.arguments.stdlib, "--no-error-log",
                                               self.cache()])

    def nativesharp_program(self, name, project, libraries):
        command = [self.arguments.nsc, "--emit-project-oop-exe", str(project), "-" + self.level, "-o",
                   str(self.folder / name), "--library-reference-root", self.arguments.stdlib, "--no-error-log",
                   self.cache()]
        for library in libraries:
            command += ["--link-lib", str(self.folder / library)]
        return self.run_step("nsc-" + name, command)

    def run_program(self, name, arguments=None):
        code, output = linux_test_support.run([str(self.folder / name)] + (arguments or []), cwd=self.folder,
                                              timeout=60)
        (self.folder / ("run-" + name + ".log")).write_text(output)
        code = linux_test_support.exit_code(code)
        print("%s %s exit=%s %s" % (self.level, name, code, output.strip().splitlines()[-1] if output.strip() else ""))
        if code != 0:
            self.failures.append("%s %s exit %s:\n%s" % (self.level, name, code, output[-1500:]))

    def check_exports(self):
        code, text = linux_test_support.run([self.arguments.nm, "-D", "--defined-only",
                                             str(self.folder / "libnsdemo.so")])
        names = sorted(line.split()[-1] for line in text.splitlines() if line.strip())
        if code != 0:
            self.failures.append("%s nm failed: %s" % (self.level, text))
            return
        # L15: the C interface and the public NativeSharp surface of the library; never the runtime.
        for name in NATIVESHARP_EXPORTS:
            if name not in names:
                self.failures.append("%s %s is not exported" % (self.level, name))
        for name in names:
            if name.startswith("__nsrt_") or name.startswith("__nativesharp_"):
                self.failures.append("%s the library exports the runtime symbol %s" % (self.level, name))


def scenario_c_library(context):
    if not context.c_library("cmath", "cmath.c"):
        return
    if context.nativesharp_program("UsesC", HERE / "nsprogram" / "UsesC.nsproj", ["libcmath.so"]):
        context.run_program("UsesC")


def scenario_from_c(context):
    if not context.nativesharp_library():
        return
    context.check_exports()
    if context.c_program("usens", "usens.c", ["-L" + str(context.folder), "-lnsdemo", "-Wl,-rpath,$ORIGIN"]):
        context.run_program("usens")


def scenario_nativesharp(context):
    if not context.nativesharp_library():
        return
    if context.nativesharp_program("UsesNs", HERE / "nsprogram" / "UsesNs.nsproj", ["libnsdemo.so"]):
        context.run_program("UsesNs")


def scenario_dlopen(context):
    if context.nativesharp_library():
        if context.c_program("loadns", "loadns.c", []):
            context.run_program("loadns", [str(context.folder / "libnsdemo.so")])
    if not context.c_library("alpha", "alpha.c"):
        return
    if not context.c_library("beta", "beta.c"):
        return
    if context.nativesharp_program("Bound", HERE / "dlopen" / "Bound.nsproj", []):
        context.run_program("Bound")


def scenario_foreign_exception(context):
    if not context.nativesharp_library(HERE / "foreign" / "NsForeign.nsproj", "libnsforeign.so"):
        return
    if context.cxx_program("foreign", "foreign.cpp", ["-L" + str(context.folder), "-lnsforeign",
                                                      "-Wl,-rpath,$ORIGIN"]):
        context.run_program("foreign")


SCENARIOS = {
    "c-library": scenario_c_library,
    "from-c": scenario_from_c,
    "nativesharp": scenario_nativesharp,
    "dlopen": scenario_dlopen,
    "foreign-exception": scenario_foreign_exception,
}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--nm", required=True)
    parser.add_argument("--cxx", default=None)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--scenario", required=True, choices=sorted(SCENARIOS))
    parser.add_argument("--levels", nargs="+", default=["O0", "O1", "O2", "O3"])
    arguments = parser.parse_args()
    if arguments.cxx is None:
        arguments.cxx = arguments.cc + "++"
    work = linux_test_support.fresh_directory(arguments.work)
    failures = []
    for level in arguments.levels:
        folder = work / level
        folder.mkdir()
        context = Context(arguments, level, folder)
        SCENARIOS[arguments.scenario](context)
        failures.extend(context.failures)
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
