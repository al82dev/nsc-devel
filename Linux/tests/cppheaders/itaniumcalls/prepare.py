"""Builds the C++ library of the case as a shared library and a static archive with the configured Clang."""
import pathlib
import subprocess
import sys

compiler = sys.argv[1] + "++"
case = pathlib.Path(sys.argv[2])
output = pathlib.Path(sys.argv[3])
source = str(case / "calls.cpp")
subprocess.run([compiler, "-O2", "-fPIC", "-shared", "-Wl,-soname,libcalls.so", "-o", str(output / "libcalls.so"), source],
               check=True)
subprocess.run([compiler, "-O2", "-fPIC", "-c", "-o", str(output / "calls.o"), source], check=True)
archiver = str(pathlib.Path(sys.argv[1]).parent / "llvm-ar")
subprocess.run([archiver, "rcs", str(output / "libcalls.a"), str(output / "calls.o")], check=True)
