"""Linux test program of a library package: built at one level against the libraries built at that level and run;
it passes when it exits with 0. When the folder has a driver.py, the driver runs the program (for example in a
pseudo-terminal) and its exit code decides.

Usage: library_program.py --nsc <nsc> --program <folder with Case.nsproj> --libraries-output <folder with the level>
                          --work <folder> --cache <folder> [--level O0] [--timeout 120]
"""

import argparse
import pathlib
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--program", required=True)
    parser.add_argument("--libraries-output", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--cache", required=True)
    parser.add_argument("--level", default="O0")
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--python", default=sys.executable)
    arguments = parser.parse_args()
    folder = pathlib.Path(arguments.program)
    work = linux_test_support.fresh_directory(arguments.work)
    program = work / "prog"
    code, text = linux_test_support.run(
        [arguments.nsc, "--emit-project-oop-exe", str(folder / "Case.nsproj"), "-" + arguments.level, "-o",
         str(program), "--library-reference-root", str(pathlib.Path(arguments.libraries_output) / arguments.level),
         "--artifact-cache=" + arguments.cache, "--no-error-log"], cwd=work, timeout=1800)
    (work / "build.log").write_text(text)
    if code != 0:
        errors = [line for line in text.splitlines() if "error" in line]
        print("BUILD_FAIL " + "\n".join(errors[:5] if errors else ["exit %s" % code]))
        return 1
    driver = folder / "driver.py"
    if driver.is_file():
        code, output = linux_test_support.run([arguments.python, str(driver), str(program)], cwd=work,
                                              timeout=arguments.timeout)
    else:
        code, output = linux_test_support.run([str(program)], cwd=work, timeout=arguments.timeout)
    (work / "run.log").write_text(output)
    print(output.strip())
    if code is None:
        print("TIMEOUT after %d s" % arguments.timeout)
        return 1
    code = linux_test_support.exit_code(code)
    print("exit %d" % code)
    return 0 if code == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
