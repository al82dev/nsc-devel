#!/usr/bin/env bash
# AB0 final phase: ab-run.sh <tag> <workdir (Windows)> <nsc argument line> -> runs/<tag>.log via ab-run-nsc.ps1.
# AB_NSC=<nsc.exe> runs another nsc (the frozen C:/native-sharp/bin/nsc.exe as the "before the plan" reference).
AB=/a/nsc-devel/Win64/docs/interop-cpp/afterburner
W=$(cygpath -w "$AB")
tag="$1"; work="$2"; line="$3"
powershell -NoProfile -ExecutionPolicy Bypass -File "$AB/scripts/ab-run-nsc.ps1" -WorkDir "$work" \
    -LogPath "A:/nsc-devel/Win64/docs/interop-cpp/afterburner/runs/${tag}.log" -ArgumentLine "$line" ${AB_NSC:+-Nsc "$AB_NSC"} 2>&1 | grep 'ab-run-nsc' | cut -c1-90
