"""System V probe: records by value across `extern C` in both directions, against the C compiler.

sysvprobe.c is compiled by the C compiler into a static library; the NativeSharp program calls its functions,
passes callbacks to it, calls the function pointers it returns, and exports functions that the C side calls and
checks. The program prints its failures and exits with their count.

Usage: sysv_probe.py --nsc <nsc> --cc <clang> --ar <llvm-ar> --stdlib <stdlib O0 folder> --work <folder>
                     [--levels O0 O1 O2 O3] [--probe <folder>] [--project <nsproj>] [--source <c file>]
                     [--cflag <flag>]... [--nsc-flag <flag>]...
"""

import argparse
import pathlib
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--ar", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--levels", nargs="+", default=["O0", "O1", "O2", "O3"])
    parser.add_argument("--probe", default=str(pathlib.Path(__file__).resolve().parent.parent / "sysv"))
    parser.add_argument("--project", default="SysVProbe.nsproj")
    parser.add_argument("--source", default="sysvprobe.c")
    parser.add_argument("--cflag", action="append", default=[])
    parser.add_argument("--nsc-flag", action="append", default=[])
    arguments = parser.parse_args()
    probe = pathlib.Path(arguments.probe)
    work = linux_test_support.fresh_directory(arguments.work)
    code, text = linux_test_support.run(
        [arguments.cc, "-O2", "-fPIC"] + arguments.cflag +
        ["-c", str(probe / arguments.source), "-o", str(work / "sysvprobe.o")])
    if code != 0:
        print(text)
        return 1
    code, text = linux_test_support.run([arguments.ar, "rcs", str(work / "libsysvprobe.a"), str(work / "sysvprobe.o")])
    if code != 0:
        print(text)
        return 1
    failed = []
    for level in arguments.levels:
        program = work / ("probe-" + level)
        code, text = linux_test_support.run(
            [arguments.nsc, "--emit-project-oop-exe", str(probe / arguments.project), "-" + level, "-o",
             str(program), "--library-reference-root", arguments.stdlib, "--link-lib",
             str(work / "libsysvprobe.a"), "--artifact-cache=" + str(work / "artifact-cache"), "--no-error-log"] + arguments.nsc_flag,
            timeout=1800)
        (work / ("build-" + level + ".log")).write_text(text)
        if code != 0:
            print("%s BUILD_FAIL" % level)
            print(text[-2000:])
            failed.append(level)
            continue
        code, output = linux_test_support.run([str(program)], cwd=work, timeout=60)
        code = linux_test_support.exit_code(code)
        print("%s exit=%s %s" % (level, code, output.strip().splitlines()[-1] if output.strip() else ""))
        if code != 0:
            print(output)
            failed.append(level)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
