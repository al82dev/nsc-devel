#!/usr/bin/env bash
# T188 (authorized 2026-12-06): build every Bullet3 tutorial with the installed C:\native-sharp nsc through the
# tutorials' own build_tutorials.py (outputs in bin-O3 and results-compilation), under the nsc lock.
set -u
root=A:/nsc-devel/Win64/docs/interop-cpp/afterburner
export TEMP='Z:\temp\afterburner' TMP='Z:\temp\afterburner'
powershell -NoProfile -ExecutionPolicy Bypass -File "$root/scripts/ab-lock.ps1" || exit 2
start=$(date +%s)
# AB0 T231: the tutorials are copied (without obj, bin and bin-O3) to afterburner/probe-work/demos-<stamp> and
# built there, so a run never writes into Z:/nsc-tutorials.
copy="$root/probe-work/demos-$(date +%Y%m%d-%H%M%S)"
python -I -c "import shutil, sys; shutil.copytree(sys.argv[1], sys.argv[2], \
    ignore=shutil.ignore_patterns('obj', 'bin', 'bin-O3'))" 'Z:/nsc-tutorials/Bullet3-Samples' "$copy" || exit 2
echo "build_tutorials copy: $copy"
cd "$copy" && python -I build_tutorials.py "$@"
code=$?
echo "build_tutorials exit=$code seconds=$(( $(date +%s) - start ))"
powershell -NoProfile -ExecutionPolicy Bypass -File "$root/scripts/ab-unlock.ps1"
exit $code
