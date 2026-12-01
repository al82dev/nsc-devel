"""A whole program built from start to end on linux-x64: as a PIE and statically linked, at O0-O3. The project is
read from its folder and never changed; the program checks itself and passes when it exits with the expected code
(0 unless --expected-exit says otherwise).

Usage: real_program.py --nsc <nsc> --project <nsproj> --stdlib <stdlib O0 folder> --work <folder> [--expected-exit N]
"""

import argparse
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--expected-exit", type=int, default=0)
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    failures = []
    for mode, flags in (("dynamic", []), ("static", ["-static"])):
        for level in ("O0", "O1", "O2", "O3"):
            program = work / ("program-%s-%s" % (mode, level))
            code, text = linux_test_support.run(
                [arguments.nsc, "--emit-project-oop-exe", arguments.project, "-" + level, "-o", str(program),
                 "--library-reference-root", arguments.stdlib, "--no-error-log",
                 "--artifact-cache=" + str(work / "artifact-cache")] + flags, timeout=1800)
            if code != 0:
                failures.append("%s %s build failed:\n%s" % (mode, level, text[-1500:]))
                continue
            code, output = linux_test_support.run([str(program)], cwd=work, timeout=120)
            code = linux_test_support.exit_code(code)
            print("%s %s exit=%s" % (mode, level, code))
            if code != arguments.expected_exit:
                failures.append("%s %s exit %s:\n%s" % (mode, level, code, output[-1500:]))
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
