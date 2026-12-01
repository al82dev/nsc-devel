"""Pruning of the precompiled headers of the C/C++ sessions (`<artifact cache>/cpp-pch`) on linux-x64.

Four NativeSharp projects use one C system header each, so each builds its own precompiled header in a shared
artifact cache: A, B, C and D, in that order. The precompiled header of D is measured and removed. Time is moved back
(the modification times of the cache files, except the preamble headers whose times are inputs of their precompiled
headers) past the grace period that protects entries in use, A is built again (which marks its entry as used) and time
is moved back again, so the order of last use is B, C, A. D is then built again with a limit (NSC_CPP_PCH_MAX_MB)
that holds A, C and D but not B: the build of D must remove B, the least recently used entry, and keep A, the most
recently used one, together with C and D.

Usage: cpp_pch_prune.py --nsc <nsc> --stdlib <stdlib O0 folder> --work <folder>
"""

import argparse
import os
import pathlib
import sys

import linux_test_support

HEADERS = (("A", "stdio.h", 'puts("a")'), ("B", "stdlib.h", "abs(-3)"), ("C", "string.h", 'strlen("abc")'),
           ("D", "ctype.h", "toupper(97)"))
DAY = 24 * 60 * 60


def link_stdlib(stdlib, folder):
    for entry in pathlib.Path(stdlib).iterdir():
        target = folder / entry.name
        if not target.exists():
            os.symlink(entry, target)


def write_project(work, name, header, call):
    folder = work / name
    folder.mkdir()
    (folder / "probe.h").write_text("#include <%s>\n" % header)
    (folder / "Probe.nsproj").write_text(
        "<Project>\n  <PropertyGroup>\n    <Name>Probe%s</Name>\n  </PropertyGroup>\n  <ItemGroup>\n"
        "    <Compile Include=\"Main.ns\" />\n"
        "    <LibraryReference Include=\"NativeSharpCore.lib\" Metadata=\"NativeSharpCore.nsmeta\" />\n"
        "    <CppLibraryReference Header=\"probe.h\" Language=\"C\" Standard=\"c17\" />\n"
        "  </ItemGroup>\n</Project>\n" % name)
    (folder / "Main.ns").write_text(
        "using NativeSharp.Core;\n\npublic static class Program\n{\n    public static int Main()\n    {\n"
        "        unsafe(\"call the C library\")\n        {\n            %s;\n        }\n        return 0;\n    }\n}\n"
        % call)
    return folder / "Probe.nsproj"


def build(nsc, work, project, cache, limit=None):
    environment = dict(os.environ)
    if limit is not None:
        environment["NSC_CPP_PCH_MAX_MB"] = "%.6f" % limit
    code, text = linux_test_support.run(
        [nsc, "--emit-project-oop-exe", str(project), "-O0", "-o", str(project.parent / "program"),
         "--library-reference-root", str(work), "--no-error-log", "--artifact-cache=" + str(cache)],
        cwd=work, timeout=900, environment=environment)
    if code != 0:
        print("FAIL build of %s:\n%s" % (project, text[-2000:]))
        return False
    return True


def keys(folder):
    if not folder.is_dir():
        return set()
    return {entry.name[:64] for entry in folder.iterdir() if len(entry.name) > 65 and entry.name[64] == "."}


def entry_size(folder, key):
    return sum(entry.stat().st_size for entry in folder.iterdir() if entry.name.startswith(key + "."))


def move_back(folder, seconds):
    """Moves the times of the cache files back, except those of the preamble headers (inputs of their headers)."""
    for entry in folder.iterdir():
        if entry.name.endswith(".h"):
            continue
        status = entry.stat()
        os.utime(entry, ns=(status.st_atime_ns - seconds * 10 ** 9, status.st_mtime_ns - seconds * 10 ** 9))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    link_stdlib(arguments.stdlib, work)
    cache = work / "artifact-cache"
    folder = cache / "cpp-pch"
    projects = {}
    entries = {}
    for name, header, call in HEADERS:
        projects[name] = write_project(work, name, header, call)
        before = keys(folder)
        if not build(arguments.nsc, work, projects[name], cache):
            return 1
        entries[name] = keys(folder) - before
        if not entries[name]:
            print("FAIL project %s left no precompiled header" % name)
            return 1
    sizes = {name: sum(entry_size(folder, key) for key in entries[name]) for name in entries}
    print("entries: " + ", ".join("%s %d bytes" % (name, sizes[name]) for name in sorted(sizes)))
    for key in entries["D"]:
        for entry in folder.iterdir():
            if entry.name.startswith(key + "."):
                entry.unlink()
    move_back(folder, DAY)
    # A changed program, so the build analyses the C session again instead of reusing the whole compilation.
    main = projects["A"].parent / "Main.ns"
    main.write_text(main.read_text() + "// built again\n")
    if not build(arguments.nsc, work, projects["A"], cache):
        return 1
    used = {name: max((folder / (key + ".inputs")).stat().st_mtime_ns for key in entries[name]) for name in "ABC"}
    if not used["A"] > used["C"] > used["B"]:
        print("FAIL the reuse of A did not mark its entry: %s" % used)
        return 1
    move_back(folder, DAY)
    margin = min(sizes.values()) // 4
    limit = (sizes["A"] + sizes["C"] + sizes["D"] + margin) / (1024.0 * 1024.0)
    if not build(arguments.nsc, work, projects["D"], cache, limit):
        return 1
    present = keys(folder)
    failures = []
    if entries["B"] & present:
        failures.append("B, the least recently used entry, was kept")
    for name in "ACD":
        if not entries[name] <= present:
            failures.append("%s was removed" % name)
    total = sum(entry.stat().st_size for entry in folder.iterdir())
    if total > limit * 1024 * 1024:
        failures.append("the folder holds %d bytes, over the limit of %d" % (total, limit * 1024 * 1024))
    for failure in failures:
        print("FAIL " + failure)
    if failures:
        return 1
    print("pruned the least recently used precompiled header and kept the recently used ones")
    return 0


if __name__ == "__main__":
    sys.exit(main())
