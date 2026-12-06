#!/usr/bin/env bash
# AB0 T165: the seven probes (final-checks.md section 4) with `nsc build`, the new nsc and the frozen
# C:/native-sharp/bin/nsc.exe as the "before the plan" reference. `nsc build` does not run the program
# (ProjectCommands.cpp: only `run` launches it).
AB=/a/nsc-devel/Win64/docs/interop-cpp/afterburner
P='Z:/temp/b3port/probe'
for item in x3:x3 x3a:x3a x3c:ProbeX3c dc1:ProbeDc1 tr1:tr1 si2:si2 ba1:ba1; do
    IFS=: read -r name proj <<< "$item"
    line="build $proj.nsproj --cpp-clang-root=A:/al82dev-clang"
    echo "probe $name new: $(bash "$AB/scripts/ab-run.sh" "T165-$name" "$P/$name" "$line")"
    echo "probe $name before: $(AB_NSC='C:\native-sharp\bin\nsc.exe' bash "$AB/scripts/ab-run.sh" "T165-$name-before" "$P/$name" "$line")"
done
echo "probes done"
