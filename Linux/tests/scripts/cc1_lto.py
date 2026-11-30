"""ThinLTO check: the stdlib packages built with -flto=thin at one level, then the cc1 correctness fixtures of the
compiler tree built with -flto=thin against them; each fixture must exit with its expected code.

The fixtures and their expected codes come from tests/unit/Cc1CorrectnessTests.cpp of the tree given by --tree.
Fixtures named by --expected-failure are reported and do not fail the test.

Usage: cc1_lto.py --nsc <nsc> --libraries <checkout> --tree <compiler tree> --work <folder> [--level O2]
                  [--expected-failure <label>]...
"""

import argparse
import pathlib
import re
import sys

import linux_test_support

FIXTURE = re.compile(r'checkFixture\(\s*tests,\s*root,\s*"([^"]+)",\s*"([^"]+)",\s*(-?\d+)\s*\)')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--libraries", required=True)
    parser.add_argument("--tree", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--level", default="O2")
    parser.add_argument("--expected-failure", action="append", default=[])
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    cache = work / "artifact-cache"
    stdlib = work / ("stdlib-lto-" + arguments.level)
    failed = linux_test_support.build_stdlib(arguments.nsc, arguments.libraries, stdlib, arguments.level, cache,
                                             lto=True)
    if failed:
        for package in failed:
            print("FAIL stdlib " + package)
        return 1
    tree = pathlib.Path(arguments.tree)
    text = (tree / "tests" / "unit" / "Cc1CorrectnessTests.cpp").read_text(encoding="utf-8")
    fixtures = FIXTURE.findall(text)
    unexpected = []
    expected_failures = 0
    for project, label, expected in fixtures:
        directory = work / label
        directory.mkdir()
        program = directory / "prog"
        code, output = linux_test_support.run(
            [arguments.nsc, "--emit-project-oop-exe", str(tree / project), "-" + arguments.level, "-flto=thin",
             "-o", str(program), "--library-reference-root", str(stdlib), "--artifact-cache=" + str(cache),
             "--no-error-log"], cwd=directory, timeout=1800)
        (directory / "build.log").write_text(output)
        status = "PASS"
        if code != 0:
            status = "BUILD_FAIL"
        else:
            code, output = linux_test_support.run([str(program)], cwd=directory, timeout=60)
            code = linux_test_support.exit_code(code)
            if code != int(expected):
                status = "FAIL exit=%s expected=%s" % (code, expected)
        if status == "PASS":
            continue
        if label in arguments.expected_failure:
            expected_failures += 1
            print("EXPECTED %s %s" % (label, status))
            continue
        unexpected.append(label)
        print("%s %s" % (label, status))
    print("cc1 %s ThinLTO: %d fixtures, %d expected failures, %d unexpected failures" %
          (arguments.level, len(fixtures), expected_failures, len(unexpected)))
    return 1 if unexpected or not fixtures else 0


if __name__ == "__main__":
    sys.exit(main())
