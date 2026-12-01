"""Checks of NativeSharp library artifacts on linux-x64 (libraryartifacts/, L15).

The shapes library of nslibrary/ is built as a shared library and as a static archive at O0, and:
- `nsc --verify-library-artifacts` accepts both (product kind, required symbols);
- a copy of the shared library whose ELF header names another machine is rejected by the verifier and as a
  library reference;
- a copy that is an ELF file but not a shared object (type EXEC) is rejected by the verifier;
- a static archive with a member that is not an x86-64 ELF relocatable object is rejected;
- a program that references the valid shared library builds and runs.

Usage: library_artifacts.py --nsc <nsc> --stdlib <stdlib O0 folder> --work <folder>
"""

import argparse
import os
import pathlib
import shutil
import struct
import sys

import linux_test_support

TESTS = pathlib.Path(__file__).resolve().parent.parent
SHAPES = TESTS / "nslibrary" / "shapes"
CONSUMER = TESTS / "libraryartifacts" / "Consumer.nsproj"
AARCH64_MACHINE = 183
EXECUTABLE_TYPE = 2


class Context:
    def __init__(self, nsc, folder):
        self.nsc = nsc
        self.folder = folder
        self.failures = []

    def common(self, root):
        return ["-O0", "--library-reference-root", str(root), "--no-error-log",
                "--artifact-cache=" + str(self.folder / "artifact-cache")]

    def nsc_run(self, label, arguments, cwd=None):
        code, text = linux_test_support.run([self.nsc] + arguments, cwd=cwd or self.folder, timeout=1800)
        (self.folder / (label + ".log")).write_text(text)
        return code, text

    def expect_success(self, label, arguments, needle=None, cwd=None):
        code, text = self.nsc_run(label, arguments, cwd)
        if code != 0:
            self.failures.append("%s failed:\n%s" % (label, text[-1500:]))
            return False
        if needle is not None and needle not in text:
            self.failures.append("%s: '%s' not in output:\n%s" % (label, needle, text[-1500:]))
            return False
        print("%s: ok" % label)
        return True

    def expect_failure(self, label, arguments, needle, cwd=None):
        code, text = self.nsc_run(label, arguments, cwd)
        if code == 0:
            self.failures.append("%s succeeded; it should fail with '%s'" % (label, needle))
            return
        if needle not in text:
            self.failures.append("%s: '%s' not in output:\n%s" % (label, needle, text[-1500:]))
            return
        print("%s: rejected as expected" % label)


def link_stdlib(stdlib, folder):
    for entry in pathlib.Path(stdlib).iterdir():
        target = folder / entry.name
        if not target.exists():
            os.symlink(entry, target)


def patch_header(source, destination, offset, value):
    data = bytearray(source.read_bytes())
    struct.pack_into("<H", data, offset, value)
    destination.write_bytes(bytes(data))


def bad_archive(destination):
    """A GNU archive with one member that is a text file instead of an ELF object."""
    member = b"not an object\n"
    header = b"%-16s%-12s%-6s%-6s%-8s%-10d`\n" % (b"note.o/", b"0", b"0", b"0", b"644", len(member))
    destination.write_bytes(b"!<arch>\n" + header + member)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    link_stdlib(arguments.stdlib, work)
    context = Context(arguments.nsc, work)
    shared = work / "libshapes.so"
    archive = work / "static" / "libshapes.a"
    (work / "static").mkdir()
    link_stdlib(arguments.stdlib, work / "static")
    built = context.expect_success(
        "build-shared", ["--emit-project-oop-so", str(SHAPES / "ShapesShared.nsproj"), "-o", str(shared)]
        + context.common(work))
    built = context.expect_success(
        "build-static", ["--emit-project-oop-lib", str(SHAPES / "ShapesStatic.nsproj"), "-o", str(archive)]
        + context.common(work / "static")) and built
    if not built:
        for failure in context.failures:
            print(failure)
        return 1
    metadata = work / "libshapes.nsmeta"
    context.expect_success("verify-shared", ["--verify-library-artifacts", str(metadata), str(shared)],
                           "product-kind: shared library")
    context.expect_success("verify-static", ["--verify-library-artifacts", str(work / "static" / "libshapes.nsmeta"),
                                             str(archive)], "product-kind: static archive")

    # The shared library with another machine in its ELF header (e_machine at offset 18).
    other = work / "other"
    other.mkdir()
    link_stdlib(arguments.stdlib, other)
    patch_header(shared.resolve(), other / "libshapes.so", 18, AARCH64_MACHINE)
    shutil.copyfile(metadata, other / "libshapes.nsmeta")
    context.expect_failure("verify-other-machine", ["--verify-library-artifacts", str(other / "libshapes.nsmeta"),
                                                    str(other / "libshapes.so")], "is not an x86-64 ELF file")
    context.expect_failure("reference-other-machine", ["--emit-project-oop-exe", str(CONSUMER), "-o",
                                                       str(other / "consumer")] + context.common(other),
                           "is not an x86-64 ELF file")

    # An ELF file that is not a shared object (e_type at offset 16).
    executable = work / "libexec.so"
    patch_header(shared.resolve(), executable, 16, EXECUTABLE_TYPE)
    context.expect_failure("verify-not-shared", ["--verify-library-artifacts", str(metadata), str(executable)],
                           "is not a valid static archive")

    # An archive whose member is not an x86-64 ELF relocatable object.
    broken = work / "libbroken.a"
    bad_archive(broken)
    context.expect_failure("verify-bad-member", ["--verify-library-artifacts", str(metadata), str(broken)],
                           "is not an x86-64 ELF relocatable object")

    # The valid shared library as a library reference.
    if context.expect_success("reference-shared", ["--emit-project-oop-exe", str(CONSUMER), "-o",
                                                   str(work / "consumer")] + context.common(work)):
        code, output = linux_test_support.run([str(work / "consumer")], cwd=work, timeout=60)
        if linux_test_support.exit_code(code) != 0 or "ok" not in output:
            context.failures.append("consumer exit %s:\n%s" % (code, output[-1500:]))
        else:
            print("consumer: ok")
    for failure in context.failures:
        print(failure)
    return 1 if context.failures else 0


if __name__ == "__main__":
    sys.exit(main())
