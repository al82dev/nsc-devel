"""Examples matrix of the project examples: every example of the examples folder that is not a tutorial, at O0-O3.

An example is a project folder (its program is the .nsproj at its top or in App/; a folder with only library
projects, and a compiler fixture without Main, has the LLVM of each project generated and verified) or a single .ns
file (built with --emit-exe). Each one is built against the stdlib built for its level and its program is run with no
input. The build result, the exit code, the line count
and the MD5 of the output of every example must equal the baseline. --nsc-flag passes a flag to every executable
build (-static for static executables).

Usage: examples_projects.py --nsc <nsc> --libraries <checkout> --examples <folder> --work <folder>
                            --baseline <file> [--nsc-flag <flag>]... [--write-baseline]
"""

import argparse
import hashlib
import pathlib
import sys

import linux_test_support

LEVELS = ("O0", "O1", "O2", "O3")
NO_ENTRY_POINT = "OOP executable requires exactly one int Main()"
VERIFIED = "project OOP LLVM verification: ok"
# Examples whose run result depends on timing; only that they build and run is recorded.
TIMING_DEPENDENT = {
    # The Stopwatch check measures a busy loop that the optimizer removes at O1-O3, so the elapsed time can be 0.
    "project_stage53_1",
}


def program_projects(example):
    """The program project of a project example, or an empty list and its library projects."""
    top = sorted(example.glob("*.nsproj"))
    if top:
        return top, []
    app = sorted(example.glob("App/*.nsproj"))
    if app:
        return app, []
    return [], sorted(example.glob("*/*.nsproj"))


def describe_run(program, directory):
    code, output = linux_test_support.run([str(program)], cwd=directory, timeout=60)
    code = linux_test_support.exit_code(code)
    if program.parent.parent.name in TIMING_DEPENDENT:
        return "run=timing-dependent"
    data = output.encode("utf-8")
    lines = data.count(b"\n")
    digest = hashlib.md5(data).hexdigest()[:8]
    return "run=%s lines=%d md5=%s" % (code, lines, digest)


def build_example(arguments, example, level, stdlib, work):
    directory = work / "examples" / example.name / level
    directory.mkdir(parents=True)
    cache = "--artifact-cache=" + str(work / "artifact-cache")
    common = ["-" + level, "--library-reference-root", str(stdlib), "--no-error-log", cache]
    program = directory / "prog"
    if example.is_file():
        environment = linux_test_support.environment_with(NSC_CORE_LIBRARY_ROOT=str(stdlib))
        command = [arguments.nsc, "--emit-exe", str(example), "-" + level, "-o", str(program), "--no-error-log"]
        code, text = linux_test_support.run(command + arguments.nsc_flag, timeout=900, environment=environment)
        (directory / "build.log").write_text(text)
        if code != 0:
            return "build=fail"
        return "build=ok " + describe_run(program, directory)
    programs, libraries = program_projects(example)
    if programs:
        command = [arguments.nsc, "--emit-project-oop-exe", str(programs[0]), "-o", str(program)] + common
        code, text = linux_test_support.run(command + arguments.nsc_flag, timeout=1800)
        (directory / "build.log").write_text(text)
        if code == 0:
            return "build=ok " + describe_run(program, directory)
        if NO_ENTRY_POINT not in text:
            return "build=fail"
        # A compiler fixture without Main (the stage examples): its LLVM is generated and verified instead.
        return "verify " + verify_projects(arguments, programs, level, common, directory)
    return "verify " + verify_projects(arguments, libraries, level, common, directory)


def verify_projects(arguments, projects, level, common, directory):
    """Generates and verifies the LLVM of each project; returns '<project>=ok|fail' for each."""
    results = []
    for project in projects:
        command = [arguments.nsc, "--verify-project-oop-llvm", str(project), "-" + level, "--library-reference-root",
                   str(directory.parent.parent.parent / ("stdlib-" + level)), "--no-error-log"]
        code, text = linux_test_support.run(command, timeout=1800)
        (directory / (project.stem + ".verify.log")).write_text(text)
        passed = code == 0
        if VERIFIED not in text:
            passed = False
        results.append("%s=%s" % (project.stem, "ok" if passed else "fail"))
    return " ".join(results)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--libraries", required=True)
    parser.add_argument("--examples", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--baseline", required=True)
    parser.add_argument("--nsc-flag", action="append", default=[])
    parser.add_argument("--write-baseline", action="store_true")
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    failures = 0
    stdlibs = {}
    for level in LEVELS:
        stdlibs[level] = work / ("stdlib-" + level)
        failed = linux_test_support.build_stdlib(arguments.nsc, arguments.libraries, stdlibs[level], level,
                                                 work / "artifact-cache")
        for package in failed:
            print("FAIL stdlib %s %s" % (level, package))
            failures += 1
    examples = []
    for entry in sorted(pathlib.Path(arguments.examples).iterdir()):
        if entry.name.startswith("tutorial_"):
            continue
        if entry.is_dir():
            examples.append(entry)
            continue
        if entry.suffix == ".ns":
            examples.append(entry)
    results = []
    for example in examples:
        for level in LEVELS:
            result = build_example(arguments, example, level, stdlibs[level], work)
            results.append("%s %s %s" % (example.name, level, result))
    if arguments.write_baseline:
        pathlib.Path(arguments.baseline).write_text("\n".join(results) + "\n")
        print("examples: wrote %d results" % len(results))
        return 0
    expected = [line.strip() for line in open(arguments.baseline) if line.strip()]
    missing = sorted(set(expected) - set(results))
    extra = sorted(set(results) - set(expected))
    for line in missing:
        print("EXPECTED " + line)
    for line in extra:
        print("GOT      " + line)
    print("examples: %d results, %d expected, %d differences" % (len(results), len(expected),
                                                                 len(missing) + len(extra)))
    if missing or extra:
        failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
