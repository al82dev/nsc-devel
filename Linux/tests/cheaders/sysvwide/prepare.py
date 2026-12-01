"""Builds the C library of the case as a shared library and a static archive with the configured Clang."""
import pathlib
import subprocess
import sys

clang = sys.argv[1]
case = pathlib.Path(sys.argv[2])
output = pathlib.Path(sys.argv[3])
source = str(case / "sysvwide.c")
subprocess.run([clang, "-O2", "-fPIC", "-shared", "-Wl,-soname,libsysvwide.so", "-o", str(output / "libsysvwide.so"),
                source], check=True)
subprocess.run([clang, "-O2", "-fPIC", "-c", "-o", str(output / "sysvwide.o"), source], check=True)
archiver = str(pathlib.Path(clang).parent / "llvm-ar")
subprocess.run([archiver, "rcs", str(output / "libsysvwide.a"), str(output / "sysvwide.o")], check=True)
