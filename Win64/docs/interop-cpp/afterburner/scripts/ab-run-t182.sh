#!/usr/bin/env bash
# T182 (final phase): cold, hot and hot-without-artifact-cache builds of the two reference projects, with the final
# nsc (afterburner prefix) and the frozen one (C:\native-sharp), each on its own cold copy (ab-copy-project.py).
set -u
root=A:/nsc-devel/Win64/docs/interop-cpp/afterburner
for variant in new before; do
    if [ "$variant" = before ]; then export AB_NSC='C:\native-sharp\bin\nsc.exe'; else unset AB_NSC; fi
    for pair in 019_VoronoiFracture:VoronoiFractureDemo 002_SimpleOpenGL3:SimpleOpenGL3; do
        folder=${pair%%:*}; name=${pair##*:}
        work="$root/probe-work/T182-$variant-$folder/$folder"
        mkdir -p "$root/out/T182-$variant-$name"
        # The whole output path is built by cygpath: a backslash written before `$name` in this line reached nsc as
        # a literal `$name` (the T182 executables landed as out\T182-<variant>-<project>$name.exe).
        exe="$(cygpath -w "$root/out/T182-$variant-$name/$name.exe")"
        base="--emit-project-oop-exe $name.nsproj -O3 -o $exe --cpp-clang-root=C:\clang-llvm --time"
        bash "$root/scripts/ab-run.sh" "T182-$variant-$name-cold" "$work" "$base"
        bash "$root/scripts/ab-run.sh" "T182-$variant-$name-hot" "$work" "$base"
        bash "$root/scripts/ab-run.sh" "T182-$variant-$name-hot-noartifact" "$work" "$base --no-artifact-cache"
    done
done
echo "T182 done"
