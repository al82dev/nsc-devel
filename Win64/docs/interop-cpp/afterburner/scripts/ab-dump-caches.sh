#!/usr/bin/env bash
# AB0 T173: dumps every .nscppidx and .nscppinc of the reference projects' caches with --dump-cpp-index, one nsc
# run per file through ab-run.sh (lock, TEMP). Output: runs/T173-dumps/<project>-<file>.log.
AB=/a/nsc-devel/Win64/docs/interop-cpp/afterburner
for proj in 002_SimpleOpenGL3 019_VoronoiFracture 039_ExampleBrowser; do
    dir="Z:/nsc-tutorials/Bullet3-Samples/$proj/obj/nativesharp/cpp-cache"
    for f in /z/nsc-tutorials/Bullet3-Samples/$proj/obj/nativesharp/cpp-cache/*.nscppidx \
             /z/nsc-tutorials/Bullet3-Samples/$proj/obj/nativesharp/cpp-cache/*.nscppinc; do
        [ -f "$f" ] || continue
        name=$(basename "$f")
        bash "$AB/scripts/ab-run.sh" "T173-dumps/$proj-$name" "$dir" "--dump-cpp-index $name" | cut -c1-40
    done
done
