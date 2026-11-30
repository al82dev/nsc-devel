"""Runs the linux-x64 runtime probe at O0, O1, O2 and O3.

The runtime IR comes from `nsc --dump-runtime-llvm`, so the probe checks the module nsc embeds and
verifies against the runtime ABI contract. For each level the IR is compiled with Clang, linked with
LinuxRuntimeProbe.c (statically, or as a PIE against the C library of the system with "dynamic") and run with a
fixed command line and standard input.

Usage: run_linux_runtime_probe.py <nsc> <clang> <work directory> [static|dynamic]
"""

import pathlib
import shutil
import subprocess
import sys


def run(command, **options):
    return subprocess.run(command, check=False, capture_output=True, text=True, **options)


def main():
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        return 2
    mode = sys.argv[4] if len(sys.argv) == 5 else "static"
    link_flags = ["-static", "-fuse-ld=bfd"]
    compile_flags = []
    if mode == "dynamic":
        link_flags = ["-pie", "-fuse-ld=bfd"]
        compile_flags = ["-fPIE"]
    nsc = sys.argv[1]
    clang = sys.argv[2]
    work = pathlib.Path(sys.argv[3]).resolve()
    work.mkdir(parents=True, exist_ok=True)
    here = pathlib.Path(__file__).resolve().parent
    dumped = run([nsc, "--dump-runtime-llvm"])
    if dumped.returncode != 0:
        print("nsc --dump-runtime-llvm failed:", dumped.stderr)
        return 1
    runtime_ir = work / "runtime.ll"
    runtime_ir.write_text(dumped.stdout)
    failed_levels = []
    for level in ("O0", "O1", "O2", "O3"):
        level_directory = work / level
        if level_directory.exists():
            shutil.rmtree(level_directory)
        level_directory.mkdir()
        runtime_object = level_directory / "runtime.o"
        probe = level_directory / "probe"
        steps = [
            [clang, "-" + level] + compile_flags + ["-c", str(runtime_ir), "-o", str(runtime_object)],
            [clang, "-" + level] + compile_flags + link_flags + ["-o", str(probe), str(here / "LinuxRuntimeProbe.c"),
                                                                 str(runtime_object)],
        ]
        built = True
        for step in steps:
            result = run(step)
            if result.returncode != 0:
                print(level, "build failed:", " ".join(step))
                print(result.stdout, result.stderr)
                built = False
                break
        if not built:
            failed_levels.append(level)
            continue
        scratch = level_directory / "scratch"
        scratch.mkdir()
        result = run([str(probe), str(scratch), "second"], input="first line\r\nlast")
        failures = [line for line in result.stdout.splitlines() if line.startswith("FAIL")]
        passes = [line for line in result.stdout.splitlines() if line.startswith("PASS")]
        print(f"{level}: exit {result.returncode}, {len(passes)} passed, {len(failures)} failed")
        for line in failures:
            print("  " + line)
        if result.returncode != 0:
            failed_levels.append(level)
    if failed_levels:
        print("failed levels:", ", ".join(failed_levels))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
