#!/usr/bin/env bash
# AB0 T163: the semantic check of the Bullet groups (final-checks.md section 2), with the new nsc and with the frozen
# C:/native-sharp/bin/nsc.exe as the "before the plan" reference. One nsc at a time (ab-run.sh takes the lock).
AB=/a/nsc-devel/Win64/docs/interop-cpp/afterburner
S='Z:/nsc-tutorials/Bullet3-Samples'
groups="A:001_BasicDemo:BasicExampleGui B:037_SharedMemory:PhysicsServerExampleBullet2
D:005_Tutorial:TutorialConstantVelocity E:021_DeformableDemo:DeformableSelfCollision F:020_SoftDemo:SoftDemoCloth
G:033_Benchmarks:Benchmark3000Boxes H:013_Heightfield:HeightfieldExample I:015_Vehicles:Hinge2Vehicle
J:037_SharedMemory:PhysicsClientExampleRobotControl"
for g in $groups; do
    IFS=: read -r name dir proj <<< "$g"
    line="--error-limit=0 --check-project-method-bodies --progress $proj.nsproj --cpp-clang-root=A:/al82dev-clang --time"
    echo "group $name new: $(bash "$AB/scripts/ab-run.sh" "T163-$name" "$S/$dir" "$line")"
    echo "group $name before: $(AB_NSC='C:\native-sharp\bin\nsc.exe' bash "$AB/scripts/ab-run.sh" "T163-$name-before" "$S/$dir" "$line")"
done
echo "groups done"
