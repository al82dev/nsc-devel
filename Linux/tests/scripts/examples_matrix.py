"""Examples matrix: NativeSharp.Core and every tutorial example at O0, O1, O2 and O3.

Each example is compiled with --emit-exe against the Core built for its level and run with no input. The exit
code, the line count and the MD5 of the output of every example that runs must equal the baseline. --nsc-flag
passes a flag to every executable build (-static for static executables).

Usage: examples_matrix.py --nsc <nsc> --libraries <checkout> --examples <folder> --work <folder>
                          --baseline <file> [--nsc-flag <flag>]...
"""

import argparse
import hashlib
import pathlib
import sys

import linux_test_support

LEVELS = ("O0", "O1", "O2", "O3")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--libraries", required=True)
    parser.add_argument("--examples", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--baseline", required=True)
    parser.add_argument("--nsc-flag", action="append", default=[])
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    core_project = linux_test_support.stdlib_project(arguments.libraries, "NativeSharp.Core")
    failures = 0
    for level in LEVELS:
        core = work / ("core-" + level)
        core.mkdir()
        code, text = linux_test_support.run(
            [arguments.nsc, "--emit-project-oop-lib", str(core_project), "-" + level, "-o",
             str(core / "NativeSharpCore.lib"), "--no-error-log",
             "--artifact-cache=" + str(work / "artifact-cache")], timeout=1800)
        (core / "build.log").write_text(text)
        if code != 0:
            print("FAIL core %s" % level)
            failures += 1
    results = []
    for example in sorted(pathlib.Path(arguments.examples).glob("tutorial_*")):
        for level in LEVELS:
            directory = work / "tutorials" / example.name / level
            directory.mkdir(parents=True)
            program = directory / "prog"
            environment = linux_test_support.environment_with(NSC_CORE_LIBRARY_ROOT=str(work / ("core-" + level)))
            code, text = linux_test_support.run(
                [arguments.nsc, "--emit-exe", str(example / "Main.ns"), "-" + level, "-o", str(program),
                 "--no-error-log"] + arguments.nsc_flag, timeout=600, environment=environment)
            (directory / "build.log").write_text(text)
            if code != 0:
                continue
            code, output = linux_test_support.run([str(program)], cwd=directory, timeout=30)
            code = linux_test_support.exit_code(code)
            data = output.encode("utf-8")
            lines = data.count(b"\n")
            digest = hashlib.md5(data).hexdigest()[:8]
            results.append("%s %s run=%s lines=%d md5=%s" % (example.name, level, code, lines, digest))
    expected = [line.strip() for line in open(arguments.baseline) if line.strip()]
    missing = sorted(set(expected) - set(results))
    extra = sorted(set(results) - set(expected))
    for line in missing:
        print("EXPECTED " + line)
    for line in extra:
        print("GOT      " + line)
    print("examples: %d runs, %d expected, %d differences" % (len(results), len(expected), len(missing) + len(extra)))
    if missing or extra:
        failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
