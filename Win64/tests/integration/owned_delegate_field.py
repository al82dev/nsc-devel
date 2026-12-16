"""Drop an owned generic delegate once, even with a borrowed alias in the class."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


SOURCE = """public delegate int Callback<T>(T value);
public class Holder {
    private owned Callback<int> transform;
    private Callback<int> viewFn;
    public Holder() { transform = Twice; viewFn = transform; }
    private static int Twice(int value) { return value * 2; }
    public int Run() { return viewFn(21); }
}
public static class Program {
    public static int Main() { raii Holder h = new Holder(); return h.Run(); }
}
"""


def check(compiler, root):
    project = root / "App.nsproj"
    project.write_text(
        "<Project><PropertyGroup><Name>App</Name><OutputType>Exe</OutputType></PropertyGroup>"
        '<ItemGroup><Compile Include="App.ns" /></ItemGroup></Project>', encoding="utf-8")
    (root / "App.ns").write_text(SOURCE, encoding="utf-8")
    ir = subprocess.check_output([compiler, "--dump-project-oop-llvm", project],
                                 cwd=root, timeout=120, text=True)
    drops = [line for line in ir.splitlines()
             if "delegate.destroy.cell.callback.addr" in line and "getelementptr" in line]
    if len(drops) != 1:
        raise AssertionError(f"expected one delegate cell release, found {len(drops)}")
    for level in ("O0", "O1", "O2", "O3"):
        exe = root / f"App-{level}.exe"
        subprocess.run([compiler, "--emit-project-oop-exe", project, "-" + level, "-o", exe],
                       cwd=root, check=True, timeout=120)
        result = subprocess.run([exe], cwd=root, timeout=30)
        if result.returncode != 42:
            raise AssertionError((level, result.returncode))
        print("Delegate", level, "PASS", flush=True)


if __name__ == "__main__":
    if os.name != "nt":
        sys.exit(77)
    with tempfile.TemporaryDirectory(prefix="nsc-delegate-drop-") as directory:
        check(Path(sys.argv[1]).resolve(), Path(directory))
