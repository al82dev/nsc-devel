"""Builds every package of the libraries catalog at one level with the Linux build script of the checkout.

Usage: libraries_build.py --nsc <nsc> --libraries <checkout> --output <folder> --level O0 --cache <folder>
"""

import argparse
import pathlib
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--libraries", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--level", default="O0")
    parser.add_argument("--cache", required=True)
    parser.add_argument("--python", default=sys.executable)
    arguments = parser.parse_args()
    script = pathlib.Path(arguments.libraries) / "Linux" / "nativesharp_libraries.py"
    output = pathlib.Path(arguments.output)
    if (output / arguments.level).exists():
        linux_test_support.fresh_directory(output / arguments.level)
    code, text = linux_test_support.run(
        [arguments.python, str(script), "--compiler", arguments.nsc, "--build-root", str(output), "build",
         "--opt", arguments.level, "--artifact-cache", arguments.cache], cwd=arguments.libraries, timeout=7200)
    lines = text.splitlines()
    for line in lines:
        if line.startswith("FAIL") or line.startswith("SKIP"):
            print(line)
    passed = len([line for line in lines if line.startswith("PASS ")])
    print("libraries %s: %d packages passed, exit %s" % (arguments.level, passed, code))
    return 0 if code == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
