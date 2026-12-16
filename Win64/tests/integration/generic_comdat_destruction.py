"""A consumer must destroy a generic instance constructed by a different library."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


SOURCES = {
    "Generic": """namespace Test {
    public static class Stats { public static int drops; }
    public class Box<T> {
        public T Value;
        ~Box() { Stats.drops = Stats.drops + 1; }
    }
}""",
    "Maker": """using Test;
public class Owner {
    private owned Box<int> item;
    public Owner() { item = new Box<int>(); }
    public Box<int> Peek() { return item; }
}""",
    "App": """using Test;
public static class Program {
    // Keep pruning active. The executable never constructs Box<int> directly.
    private static int Never() { return 3; }
    public static void Touch() {
        raii Owner o = new Owner();
        Box<int> b = o.Peek();
        b.Value = 7;
    }
    public static int Main() { Touch(); return Stats.drops; }
}""",
}


def run_level(compiler, root, level):
    references = ""
    for name, source in SOURCES.items():
        executable = name == "App"
        kind = "Exe" if executable else "Library"
        action = "--emit-project-oop-exe" if executable else "--emit-project-oop-lib"
        output = name + (".exe" if executable else ".lib")
        (root / (name + ".ns")).write_text(source, encoding="utf-8")
        project = root / (name + ".nsproj")
        project.write_text(
            f"<Project><PropertyGroup><Name>{name}</Name><OutputType>{kind}</OutputType>"
            f'</PropertyGroup><ItemGroup><Compile Include="{name}.ns" />{references}'
            "</ItemGroup></Project>", encoding="utf-8")
        subprocess.run([compiler, action, project, "-" + level, "-o", output],
                       cwd=root, timeout=120, check=True)
        references += f'<LibraryReference Include="{name}.lib" Metadata="{name}.nsmeta" />'
    count = subprocess.run([root / "App.exe"], cwd=root, timeout=30).returncode
    print(f"{level} Box<int> destructor calls = {count}, expected 1", flush=True)
    return count == 1


def main():
    if os.name != "nt":
        return 77
    compiler = Path(sys.argv[1]).resolve()
    passed = []
    for level in ("O0", "O1", "O2", "O3"):
        with tempfile.TemporaryDirectory(prefix="nsc-generic-drop-") as tmp:
            passed.append(run_level(compiler, Path(tmp), level))
    return 0 if all(passed) else 1


if __name__ == "__main__":
    sys.exit(main())
