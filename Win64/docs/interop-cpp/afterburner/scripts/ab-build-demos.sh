#!/usr/bin/env bash
# T188 (authorized 2026-12-06): build every Bullet3 tutorial with the installed C:\native-sharp nsc through the
# tutorials' own build_tutorials.py (outputs in bin-O3 and results-compilation), under the nsc lock.
set -u
root=A:/nsc-devel/Win64/docs/interop-cpp/afterburner
export TEMP='Z:\temp\afterburner' TMP='Z:\temp\afterburner'
powershell -NoProfile -ExecutionPolicy Bypass -File "$root/scripts/ab-lock.ps1" || exit 2
start=$(date +%s)
cd /z/nsc-tutorials/Bullet3-Samples && python -I build_tutorials.py "$@"
code=$?
echo "build_tutorials exit=$code seconds=$(( $(date +%s) - start ))"
powershell -NoProfile -ExecutionPolicy Bypass -File "$root/scripts/ab-unlock.ps1"
exit $code
