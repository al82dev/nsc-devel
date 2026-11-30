"""One case of the libraries regression suite: build it against the built libraries and run it; exit 0 passes.

Usage: regression_case.py --nsc <nsc> --project <Case.nsproj> --libraries-output <folder with the level>
                          --work <folder> --cache <folder> [--level O0] [--run-timeout 120]
"""

import argparse
import pathlib
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--libraries-output", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--cache", required=True)
    parser.add_argument("--level", default="O0")
    parser.add_argument("--run-timeout", type=int, default=120)
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    program = work / "prog"
    code, text = linux_test_support.run(
        [arguments.nsc, "--emit-project-oop-exe", arguments.project, "-" + arguments.level, "-o", str(program),
         "--library-reference-root", str(pathlib.Path(arguments.libraries_output) / arguments.level),
         "--artifact-cache=" + arguments.cache, "--no-error-log"], cwd=work, timeout=1800)
    (work / "build.log").write_text(text)
    if code != 0:
        errors = [line for line in text.splitlines() if "error" in line]
        print("BUILD_FAIL " + (errors[0] if errors else "exit %s" % code))
        return 1
    code, output = linux_test_support.run([str(program)], cwd=work, timeout=arguments.run_timeout)
    (work / "run.log").write_text(output)
    if code is None:
        print("TIMEOUT after %d s" % arguments.run_timeout)
        return 1
    code = linux_test_support.exit_code(code)
    print("exit %d" % code)
    return 0 if code == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
