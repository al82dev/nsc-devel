"""Parity table of the Linux copy of the compiler suite, from a CTest JUnit report.

Usage: parity_report.py --junit <ctest --output-junit file> --status <tsv> [--output <markdown file>]

The tests are grouped by area (the first parts of their name). The status file (tests/baselines/parity-status.tsv)
lists the tests that are not in the CTest run, one per line: name, status, reason and Linux destination. Status
"n/a" is a Windows mechanism that was not copied (it counts as n/a); status "not-built" is a copied test whose
executable does not build on Linux yet (it counts as a failure). The binary-current guards are infrastructure and are
not counted.
"""

import argparse
import collections
import re
import sys
import xml.etree.ElementTree as ElementTree

AREAS = (
    (r"nsc\.language-service\.", "language service"),
    (r"nsc\.language\.", "language (T00-T45 contracts and fixtures)"),
    (r"nsc\.bug-triage\.", "bug triage"),
    (r"nsc\.integration\.", "integration scripts"),
    (r"nsc\.harness\.", "manifest cases (tests/cases)"),
    (r"nsc\.compiler-suite\.", "compiler-suite"),
    (r"nsc\.selfhost\.", "self-hosting"),
    (r"nsc\.cc1\.", "cc1 fixtures"),
    (r"nsc\.sdk\.", "SDK"),
    (r"nsc\.stage[0-9]", "stages"),
    (r"nsc\.item[0-9]", "items"),
    (r"nsc\.compiler\.", "compiler"),
    (r"nsc\.(driver|invalid|version|debug|compilation|generics|main-fixes)", "driver, diagnostics and debug"),
    (r"nsc\.", "frontend, IR and backend units"),
)


def area_of(name):
    for pattern, area in AREAS:
        if re.match(pattern, name):
            return area
    return "other"


def read_junit(path):
    results = {}
    tree = ElementTree.parse(path)
    for case in tree.iter("testcase"):
        name = case.get("name")
        status = case.get("status", "")
        if case.find("failure") is not None or case.find("error") is not None:
            status = "fail"
        elif case.find("skipped") is not None or status in ("notrun", "disabled"):
            status = "notrun"
        else:
            status = "pass"
        results[name] = status
    return results


def read_statuses(path):
    items = {}
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        items[parts[0]] = parts[1] if len(parts) > 1 else "n/a"
    return items


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--junit", required=True)
    parser.add_argument("--status", required=True)
    parser.add_argument("--output")
    arguments = parser.parse_args()
    results = read_junit(arguments.junit)
    statuses = read_statuses(arguments.status)
    table = collections.OrderedDict()
    for _, area in AREAS:
        table[area] = collections.Counter()
    failing = collections.defaultdict(list)
    for name in sorted(set(results) | set(statuses)):
        if name.startswith("nsc.binary-current.") or not name.startswith("nsc."):
            continue
        area = area_of(name)
        row = table.setdefault(area, collections.Counter())
        row["tests"] += 1
        if statuses.get(name) == "n/a":
            row["n/a"] += 1
            continue
        status = results.get(name, "notrun")
        if name not in results and statuses.get(name) == "not-built":
            status = "fail"
        row[status] += 1
        if status != "pass":
            failing[area].append((name, status))
    lines = ["| Area | Tests | Pass | Fail | Not run | n/a on Linux |", "|---|---:|---:|---:|---:|---:|"]
    total = collections.Counter()
    for area, row in table.items():
        if not row["tests"]:
            continue
        total.update(row)
        lines.append("| %s | %d | %d | %d | %d | %d |" % (area, row["tests"], row["pass"], row["fail"],
                                                        row["notrun"], row["n/a"]))
    lines.append("| **total** | **%d** | **%d** | **%d** | **%d** | **%d** |" % (
        total["tests"], total["pass"], total["fail"], total["notrun"], total["n/a"]))
    text = "\n".join(lines) + "\n"
    if arguments.output:
        with open(arguments.output, "w", encoding="utf-8") as stream:
            stream.write(text)
            for area, names in failing.items():
                stream.write("\n%s:\n" % area)
                for name, status in names:
                    stream.write("  %s %s\n" % (status, name))
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
