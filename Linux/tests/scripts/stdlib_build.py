"""Builds the five stdlib packages at one level (the Linux copy of a package when it exists).

Usage: stdlib_build.py --nsc <nsc> --libraries <libraries checkout> --output <folder> --level O0 --cache <folder>
"""

import argparse
import sys

import linux_test_support


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--libraries", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--level", default="O0")
    parser.add_argument("--cache", required=True)
    parser.add_argument("--lto", action="store_true")
    arguments = parser.parse_args()
    failed = linux_test_support.build_stdlib(arguments.nsc, arguments.libraries, arguments.output,
                                             arguments.level, arguments.cache, arguments.lto)
    for package in failed:
        print("FAIL " + package)
    print("stdlib %s: %d packages, %d failed" % (arguments.level, len(linux_test_support.STDLIB_PACKAGES),
                                                 len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
