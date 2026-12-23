"""Regression coverage for cross-module binding of overloads and field initializers."""
from html import escape
from pathlib import Path
import subprocess
import sys
from textwrap import indent

from isolated_a_runner import absolute_a, setup

ROOT = Path(__file__).resolve().parents[2]
PRODUCER = {
    "Outcome": """public class Outcome
{
    public int Code = 1;
}""",
    "TypedOutcome": """public class TypedOutcome<T> where T : copy
{
    public int Code = 2;
}""",
    "Dialog": """public class Dialog
{
    public owned Outcome Show(Dialog owner)
    {
        return new Outcome();
    }

    public owned TypedOutcome<T> Show<T>(Dialog owner) where T : copy
    {
        return new TypedOutcome<T>();
    }

    public static owned Outcome Show(owned Dialog view, Dialog owner)
    {
        return new Outcome();
    }

    public static owned TypedOutcome<T> Show<T>(owned Dialog view, Dialog owner) where T : copy
    {
        return new TypedOutcome<T>();
    }

    public static owned TypedOutcome<T> OnlyTyped<T>(Dialog owner) where T : copy
    {
        return new TypedOutcome<T>();
    }
}""",
    "Notice": "public delegate void Notice();",
    "Check": "public delegate bool Check(int value);",
    "Rule": """public static class Rule<T> where T : copy
{
    public static bool Matches(int value)
    {
        return value == 42;
    }
}""",
    "EventSource": """public class EventSource
{
    internal event Notice Changed;

    public void Notify()
    {
        Changed();
    }

    public int After = 37;
}""",
    "Stamp": """internal class Stamp
{
    public int Version = 17;
}""",
    "Columns": """public class Columns<T> where T : copy
{
    private owned Stamp stamp = new Stamp();

    public int Read()
    {
        return stamp.Version;
    }
}""",
}
CONSUMER = """using NativeSharp.Core;
using Library;

class Program
{
    private static readonly Check Predicate = Rule<int>.Matches;

    public static int Main()
    {
        raii Dialog owner = new Dialog();
        raii Dialog dialog = new Dialog();
        raii Outcome first = dialog.Show(owner);
        raii Outcome second = Dialog.Show(new Dialog(), owner);
        raii TypedOutcome<int> third = dialog.Show<int>(owner);
        raii TypedOutcome<int> fourth = Dialog.Show<int>(new Dialog(), owner);
        if (first.Code != 1 || second.Code != 1 || third.Code != 2 || fourth.Code != 2)
        {
            return 1;
        }
        if (!Predicate(42) || Predicate(43))
        {
            return 2;
        }
        raii EventSource events = new EventSource();
        events.Notify();
        if (events.After != 37)
        {
            return 3;
        }
        raii Columns<int> columns = new Columns<int>();
        return columns.Read() == 17 ? 0 : 4;
    }
}
"""


def main():
    compiler, core, metadata, work = (absolute_a(x) for x in sys.argv[1:])
    env = setup(work, ROOT)
    env["NS_LIB_ROOT"] = str(core.parent)

    def project(name, sources, references, kind):
        items = []
        for stem, body in sources.items():
            (work / (stem + ".ns")).write_text(body, encoding="utf-8")
            items.append(f'<Compile Include="{stem}.ns"/>')
        for lib, meta in references:
            items.append(f'<LibraryReference Include="{escape(lib.as_posix())}" '
                         f'Metadata="{escape(meta.as_posix())}"/>')
        path = work / (name + ".nsproj")
        path.write_text(f'<Project><PropertyGroup><Name>{name}</Name>{kind}</PropertyGroup>'
                        f'<ItemGroup>{"".join(items)}</ItemGroup></Project>', encoding="utf-8")
        return path

    def build(path, output, mode, expect_failure=False):
        command = [compiler, "--emit-project-oop-" + mode, path, "-O3", "-o", output,
                   "--no-artifact-cache", "--no-error-log"]
        result = subprocess.run(command, cwd=ROOT, env=env, capture_output=True,
                                text=True, errors="replace", timeout=180)
        log = result.stdout + result.stderr
        if expect_failure:
            if not result.returncode or "OnlyTyped" not in log or "cannot be inferred" not in log:
                raise RuntimeError("Expected failed result-only inference\n" + log)
        elif result.returncode:
            raise RuntimeError(log)

    sources = {name: "using NativeSharp.Core;\n\nnamespace Library\n{\n" +
               indent(body, "    ") + "\n}\n" for name, body in PRODUCER.items()}
    references = [(core, metadata)]
    producer = project("Bindings", sources, references, "<OutputType>StaticLibrary</OutputType>")
    lib = work / "Bindings.lib"
    build(producer, lib, "lib")
    references.append((lib, lib.with_suffix(".nsmeta")))
    consumer = project("Consumer", {"Program": CONSUMER}, references, "")
    exe = work / "Consumer.exe"
    build(consumer, exe, "exe")
    subprocess.run([exe], cwd=work, env=env, check=True, timeout=30)
    invalid = CONSUMER.replace("raii Outcome first = dialog.Show(owner);",
                               "raii Outcome first = Dialog.OnlyTyped(owner);")
    negative = project("Negative", {"Negative": invalid}, references, "")
    build(negative, work / "Negative.exe", "exe", expect_failure=True)


if __name__ == "__main__":
    main()
