"""One diagnostic case: check the project's method bodies and compare the reported errors and warnings with
expected.txt in the case folder. Every expected diagnostic must carry the expected message text.

Usage: diagnostic_case.py --nsc <nsc> --case <folder> --project <name.nsproj> [--message <text>]
                          [--library-reference-root <folder with the built libraries the project references>]
"""

import argparse
import pathlib
import re
import sys

import linux_test_support

DIAGNOSTIC = re.compile(r"^(?P<path>[^\s:][^:]*):(?P<line>\d+):(?P<column>\d+): "
                        r"(?P<severity>error|warning)(\[(?P<id>[A-Z0-9]+)\])?: (?P<text>.*)$")


def read_expected(path):
    expected = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("#"):
            continue
        expected.add(line)
    return expected


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--case", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--message", default="")
    parser.add_argument("--library-reference-root", default="")
    arguments = parser.parse_args()
    case = pathlib.Path(arguments.case).resolve()
    expected = read_expected(case / "expected.txt")
    command = [arguments.nsc, "--check-project-method-bodies", str(case / arguments.project)]
    if arguments.library_reference_root:
        command += ["--library-reference-root", arguments.library_reference_root]
    code, output = linux_test_support.run(command, cwd=case, timeout=600)
    if code is None:
        print("timed out")
        return 1
    reported = set()
    wrong_text = []
    for line in output.splitlines():
        match = DIAGNOSTIC.match(line)
        if match is None:
            continue
        key = "%s:%s:%s:%s" % (pathlib.Path(match.group("path")).name, match.group("line"), match.group("column"),
                               match.group("id") or match.group("severity"))
        reported.add(key)
        if arguments.message:
            if arguments.message not in match.group("text"):
                wrong_text.append(line)
    missing = sorted(expected - reported)
    extra = sorted(reported - expected)
    for key in missing:
        print("missing:", key)
    for key in extra:
        print("unexpected:", key)
    for line in wrong_text:
        print("wrong message:", line)
    if missing:
        return 1
    if extra:
        return 1
    if wrong_text:
        return 1
    print("diagnostics match: %d" % len(reported))
    return 0


if __name__ == "__main__":
    sys.exit(main())
