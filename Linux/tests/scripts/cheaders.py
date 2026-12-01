"""C and C++ headers on linux-x64 (<suite>/<case>, suite cheaders or cppheaders): a NativeSharp project that uses a
C or C++ library through its headers, built and run at O0, O1, O2 and O3 as a PIE and as a static executable. A case whose static archives are
not all installed lists that in a file named `dynamic-only` (its reason), and runs as a PIE only. A case with a
`prepare.py` builds its own library first (python3 prepare.py <clang> <case folder> <output folder>). The program
passes when it exits with the code of `expected-exit` (0 without the file) and its output contains the text of
`expected-text`, when the case has one.

Usage: cheaders.py --nsc <nsc> --cc <clang> --stdlib <stdlib O0 folder> --work <folder> --case <case>
                   [--suite cheaders|cppheaders] [--levels O0 O1 O2 O3]
"""

import argparse
import os
import pathlib
import sys

import linux_test_support

TESTS = pathlib.Path(__file__).resolve().parent.parent


def link_stdlib(stdlib, folder):
    for entry in pathlib.Path(stdlib).iterdir():
        target = folder / entry.name
        if not target.exists():
            os.symlink(entry, target)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--case", required=True)
    parser.add_argument("--suite", default="cheaders", choices=["cheaders", "cppheaders"])
    parser.add_argument("--levels", nargs="+", default=["O0", "O1", "O2", "O3"])
    arguments = parser.parse_args()
    case = TESTS / arguments.suite / arguments.case
    expected_exit = 0
    if (case / "expected-exit").is_file():
        expected_exit = int((case / "expected-exit").read_text().split()[0])
    expected_text = ""
    if (case / "expected-text").is_file():
        expected_text = (case / "expected-text").read_text().strip()
    projects = sorted(case.glob("*.nsproj"))
    if len(projects) != 1:
        print("FAIL the case needs exactly one project")
        return 1
    work = linux_test_support.fresh_directory(arguments.work)
    link_stdlib(arguments.stdlib, work)
    environment = dict(os.environ)
    environment["NSC_TEST_CASE_OUTPUT"] = str(work)
    if (case / "prepare.py").is_file():
        code, text = linux_test_support.run([sys.executable, str(case / "prepare.py"), arguments.cc, str(case),
                                             str(work)], cwd=work, timeout=600)
        (work / "prepare.log").write_text(text)
        if code != 0:
            print("FAIL prepare:\n" + text[-1500:])
            return 1
    modes = [("dynamic", [])]
    if not (case / "dynamic-only").is_file():
        modes.append(("static", ["-static"]))
    failures = []
    for level in arguments.levels:
        for mode, flags in modes:
            program = work / ("program-%s-%s" % (mode, level))
            code, text = linux_test_support.run(
                [arguments.nsc, "--emit-project-oop-exe", str(projects[0]), "-" + level, "-o", str(program),
                 "--library-reference-root", str(work), "--no-error-log",
                 "--artifact-cache=" + str(work / "artifact-cache")] + flags,
                cwd=work, timeout=1800, environment=environment)
            (work / ("build-%s-%s.log" % (mode, level))).write_text(text)
            if code != 0:
                failures.append("%s %s build failed:\n%s" % (mode, level, text[-2000:]))
                continue
            code, output = linux_test_support.run([str(program)], cwd=work, timeout=120)
            code = linux_test_support.exit_code(code)
            lines = output.strip().splitlines()
            print("%s %s exit=%s %s" % (mode, level, code, lines[-1] if lines else ""))
            if code != expected_exit:
                failures.append("%s %s exit %s, expected %s:\n%s" % (mode, level, code, expected_exit, output[-1500:]))
            elif expected_text and expected_text not in output:
                failures.append("%s %s output lacks '%s':\n%s" % (mode, level, expected_text, output[-1500:]))
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
