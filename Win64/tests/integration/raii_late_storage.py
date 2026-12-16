"""A late RAII heap transfer must free storage. Raw placement destroys in place."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

SOURCE = """public class Value {
    public static int count;
    ~Value() { count = count + 1; }
}
public static class Program {
    public static owned Value Make() { return new Value(); }
    public static void Test(bool create) {
        BODY
    }
    public static int Main() { Test(true); Test(false); return Value.count; }
}
"""

CASES = {
    "Heap": ("raii Value late = null; if (create) { late = Make(); }", 5),
    "Placement": ("""long* words = stackalloc long[8];
        Value* storage = (Value*)words;
        if (create) { raii Value placed = new (storage) Value(); }""", 7),
}


def check(compiler, root, name, body, slot):
    project = root / (name + ".nsproj")
    project.write_text(
        f"<Project><PropertyGroup><Name>{name}</Name><OutputType>Exe</OutputType>"
        f'</PropertyGroup><ItemGroup><Compile Include="{name}.ns" /></ItemGroup></Project>',
        encoding="utf-8")
    (root / (name + ".ns")).write_text(SOURCE.replace("BODY", body), encoding="utf-8")
    ir = subprocess.check_output([compiler, "--dump-project-oop-llvm", project],
                                 cwd=root, timeout=120, text=True)
    # A destructor count alone would also pass if the heap object leaked.
    entries = [line.strip() for line in ir.splitlines()
               if "getelementptr" in line and "ptr %raii.descriptor" in line]
    if not entries or any(not line.endswith(f"i32 {slot}") for line in entries):
        raise AssertionError((name, slot, entries))
    for level in ("O0", "O1", "O2", "O3"):
        exe = root / f"{name}-{level}.exe"
        subprocess.run([compiler, "--emit-project-oop-exe", project, "-" + level, "-o", exe],
                       cwd=root, check=True, timeout=120)
        result = subprocess.run([exe], cwd=root, timeout=30)
        if result.returncode != 1:
            raise AssertionError((name, level, result.returncode))
        print(name, level, "PASS", flush=True)


if __name__ == "__main__":
    if os.name != "nt":
        sys.exit(77)
    with tempfile.TemporaryDirectory(prefix="nsc-raii-storage-") as directory:
        for case, (source, expected) in CASES.items():
            check(Path(sys.argv[1]).resolve(), Path(directory), case, source, expected)
