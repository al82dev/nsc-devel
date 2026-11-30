"""Debug information on linux-x64: a program built with -g at O0-O3 carries DWARF 5 inside the ELF file, the
DWARF verifier accepts it and the line table names its NativeSharp sources.

Usage: debug_info.py --nsc <nsc> --dwarfdump <llvm-dwarfdump> --stdlib <stdlib O0 folder> --work <folder>
                     --project <nsproj> --source <file name> [--link-lib <library>]...
"""

import argparse
import pathlib
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--dwarfdump", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--source", required=True)
    parser.add_argument("--link-lib", action="append", default=[])
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    failures = []
    for level in ("O0", "O1", "O2", "O3"):
        program = work / ("program-" + level)
        command = [arguments.nsc, "--emit-project-oop-exe", arguments.project, "-" + level, "-g", "-o",
                   str(program), "--library-reference-root", arguments.stdlib, "--no-error-log",
                   "--artifact-cache=" + str(work / "artifact-cache")]
        for library in arguments.link_lib:
            command += ["--link-lib", library]
        code, text = linux_test_support.run(command, timeout=1800)
        if code != 0:
            failures.append("%s build failed:\n%s" % (level, text[-1500:]))
            continue
        code, text = linux_test_support.run([arguments.dwarfdump, "--verify", str(program)])
        if code != 0:
            failures.append("%s DWARF verification failed:\n%s" % (level, text[-1500:]))
            continue
        code, text = linux_test_support.run([arguments.dwarfdump, "--debug-info", str(program)])
        if "version = 0x0005" not in text:
            failures.append("%s the debug information is not DWARF 5" % level)
            continue
        code, text = linux_test_support.run([arguments.dwarfdump, "--debug-line", str(program)])
        if arguments.source not in text:
            failures.append("%s the line table does not name %s" % (level, arguments.source))
            continue
        print("%s DWARF 5 verified" % level)
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
