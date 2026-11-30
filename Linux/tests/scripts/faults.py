"""Hardware faults (faults/): at O0-O3, as a PIE and statically linked, a stack overflow and a write through a null
pointer end the program with SIGSEGV; only the stack overflow writes "Stack overflow." to standard error.

Usage: faults.py --nsc <nsc> --stdlib <stdlib O0 folder> --work <folder>
"""

import argparse
import pathlib
import signal
import subprocess
import sys

import linux_test_support

HERE = pathlib.Path(__file__).resolve().parent.parent / "faults"
MESSAGE = "Stack overflow."


def run_case(program, case):
    try:
        result = subprocess.run([str(program), case], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, timeout=60)
    except subprocess.TimeoutExpired:
        return None, ""
    return result.returncode, result.stderr.decode("utf-8", errors="replace")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    arguments = parser.parse_args()
    work = linux_test_support.fresh_directory(arguments.work)
    failures = []
    for mode, flags in (("dynamic", []), ("static", ["-static"])):
        for level in ("O0", "O1", "O2", "O3"):
            program = work / ("faults-%s-%s" % (mode, level))
            code, text = linux_test_support.run(
                [arguments.nsc, "--emit-project-oop-exe", str(HERE / "Faults.nsproj"), "-" + level, "-o",
                 str(program), "--library-reference-root", arguments.stdlib, "--no-error-log",
                 "--artifact-cache=" + str(work / "artifact-cache")] + flags, timeout=1800)
            if code != 0:
                failures.append("%s %s build failed:\n%s" % (mode, level, text[-1500:]))
                continue
            for case in ("overflow", "null"):
                code, error = run_case(program, case)
                expected_message = case == "overflow"
                if code != -signal.SIGSEGV:
                    failures.append("%s %s %s: exit %s, expected SIGSEGV" % (mode, level, case, code))
                    continue
                if (MESSAGE in error) != expected_message:
                    failures.append("%s %s %s: standard error %r" % (mode, level, case, error))
                    continue
                print("%s %s %s: SIGSEGV%s" % (mode, level, case, " with the message" if expected_message else ""))
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
