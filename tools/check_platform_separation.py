"""Checks the separation between the common code of nsc and its platform boxes.

The common code (src/ and include/ outside the box folders) must not gain preprocessor conditions on the
platform: every #if, #ifdef, #ifndef or #elif that names a platform symbol must already exist, with the same
text, in the base commit. Common code must not include the headers of a box either.

Usage: python3 tools/check_platform_separation.py [--base <commit>]
Exit code 0 when the separation holds, 1 otherwise.
"""

import argparse
import collections
import os
import re
import subprocess
import sys

BOX_PREFIXES = (
    "src/Platform/",
    "include/nativesharp/Platform/",
    "src/Basic/Host/",
)
SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".h", ".hpp", ".inc")
PLATFORM_SYMBOLS = re.compile(
    r"\b(_WIN32|_WIN64|WIN32|_MSC_VER|__linux__|__linux|__unix__|__APPLE__|__gnu_linux__|LINUX"
    r"|NSC_DEFAULT_TARGET\w*|NSC_PLATFORM\w*)\b")
CONDITION = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif)\b(.*)$")
BOX_INCLUDE = re.compile(r'^\s*#\s*include\s*"(nativesharp/Platform/[^"]+|[^"]*Platform/(Windows|Linux)/[^"]+)"')


def is_common(path):
    if not path.endswith(SOURCE_SUFFIXES):
        return False
    if not (path.startswith("src/") or path.startswith("include/")):
        return False
    for prefix in BOX_PREFIXES:
        if path.startswith(prefix):
            return False
    return True


def tracked_files(revision):
    output = subprocess.check_output(["git", "ls-tree", "-r", "--name-only", revision], text=True)
    return [line for line in output.splitlines() if line]


def file_text(revision, path):
    if revision is None:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    result = subprocess.run(["git", "show", revision + ":" + path], capture_output=True)
    if result.returncode != 0:
        return ""
    return result.stdout.decode("utf-8", errors="replace")


def platform_conditions(text):
    found = collections.Counter()
    for line in text.splitlines():
        match = CONDITION.match(line)
        if match is None:
            continue
        if PLATFORM_SYMBOLS.search(match.group(2)) is None:
            continue
        found[" ".join(line.split())] += 1
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", default="cb67d3bf8")
    arguments = parser.parse_args()
    root = subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True).strip()
    os.chdir(root)
    current = subprocess.check_output(["git", "ls-files"], text=True).splitlines()
    base_files = set(tracked_files(arguments.base))
    problems = []
    checked = 0
    for path in current:
        if not is_common(path):
            continue
        if not os.path.exists(path):
            continue
        checked += 1
        text = file_text(None, path)
        base_text = file_text(arguments.base, path) if path in base_files else ""
        now = platform_conditions(text)
        before = platform_conditions(base_text)
        for condition, count in now.items():
            if count > before.get(condition, 0):
                problems.append("%s: new platform condition '%s'" % (path, condition))
        for line in text.splitlines():
            if BOX_INCLUDE.match(line):
                problems.append("%s: includes a box header: %s" % (path, line.strip()))
    for problem in problems:
        print(problem)
    print("common files checked: %d, problems: %d" % (checked, len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
