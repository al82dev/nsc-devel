"""Builds the C++ library of the case as a shared library and a static archive with the configured Clang."""
import pathlib
import subprocess
import sys

compiler = sys.argv[1] + "++"
case = pathlib.Path(sys.argv[2])
output = pathlib.Path(sys.argv[3])
name = "visitor"
source = str(case / (name + ".cpp"))
subprocess.run([compiler, "-O2", "-fPIC", "-shared", "-Wl,-soname,lib%s.so" % name, "-o",
                str(output / ("lib%s.so" % name)), source], check=True)
subprocess.run([compiler, "-O2", "-fPIC", "-c", "-o", str(output / (name + ".o")), source], check=True)
archiver = str(pathlib.Path(sys.argv[1]).parent / "llvm-ar")
subprocess.run([archiver, "rcs", str(output / ("lib%s.a" % name)), str(output / (name + ".o"))], check=True)
