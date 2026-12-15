"""Regression tests for Builder identity timings without launching the compiler."""
from __future__ import annotations

import hashlib
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

MODULAR_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULAR_ROOT))

from nsc_builder import execution as ex
from nsc_builder import history


class IdentityTimingTests(unittest.TestCase):
    def test_identity_timing_and_receipt_validation(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            self._exercise(Path(directory).resolve())

    def _exercise(self, run: Path) -> None:
        primary = run / "sample.bin"
        secondary = run / "peer.bin"
        header = run / "receipt.h"
        primary.write_bytes(bytes(range(256)) * 4096)
        secondary.write_bytes(b"peer")
        header.write_bytes(b"header")
        original = os.environ.get("PATH", "")
        variant = ex.RunVariant(SimpleNamespace(
            case_id="TB-BAS-020", contract_id="CB-BAS-006", wave=1,
            component="Host.Basic", profile="NIGHTLY", executor="nsc_suite_controller+nsc"
        ), "Debug", "NA")
        config = SimpleNamespace(nsc_executable=primary, comparison_nsc=None, build_id_header=None)
        keys = ["preparation_ns", "builder_sha256_ns", "controller_wall_ns", "evaluation_ns"]
        receipts = []

        def digest(path):
            with path.open("rb") as f:
                value = hashlib.sha256()
                for chunk in iter(lambda: f.read(1024 * 1024), b""):
                    value.update(chunk)
                return value.hexdigest()

        def check(mode, expected="PASS", clock=False):
            store = history.EvidenceStore.__new__(history.EvidenceStore)
            store.root = run / mode
            store.root.mkdir()
            messages = []
            engine = ex.ExecutionEngine(config, store, messages.append, lambda *args: None, lambda *args: None)
            operation = 0.00000005 if clock else 0.000001
            ended = False
            finish = engine.process.end_variant
            write = store.event
            def end_variant(generation):
                nonlocal ended
                result = finish(generation)
                ended = True
                return result
            def event(kind, payload):
                self.assertTrue(ended, "timing written inside the variant timeout")
                if mode == "sink_failure":
                    raise OSError("timing disk full")
                if mode == "closed_on_launch_failure":
                    raise ValueError("timing stream closed")
                write(kind, payload)
            engine.process.end_variant = end_variant
            store.event = event
            engine._nsc_environment = lambda root: {"PATH": original}
            paths = [("nsc", config.nsc_executable, "--nsc-executable")]
            if config.comparison_nsc:
                paths.append(("comparison-nsc", secondary, "--comparison-nsc-executable"))
            if config.build_id_header:
                paths.append(("build-id-header", header, "--build-id-header"))
            def controller(command, cwd, env):
                self.assertTrue(cwd == ex.SOURCE_ROOT and env["PATH"] == original)
                def arg(flag):
                    return command[command.index(flag) + 1]
                if mode in ("launch_failure", "closed_on_launch_failure"):
                    raise OSError("isolated launch failure")
                if mode == "no_result":
                    return 1, "isolated missing result"
                result_root = Path(arg("--work-root")) / arg("--run-id")
                result_root.mkdir()
                for _, path, flag in paths:
                    self.assertTrue(Path(arg(flag)) == path)
                tools = [dict(name=name, path=str(path), sha256=digest(path)) for name, path, _ in paths]
                if mode == "changed_stale":
                    self.assertTrue(receipts[-1] != tools)
                    tools = receipts[-1]
                else:
                    receipts.append(tools)
                counts = dict.fromkeys(ex.IDENTITY_COUNT_STATUSES, 0)
                counts["PASS"] = 1
                report = dict(schema=1, counts=counts, run=dict(
                    run_id=arg("--run-id"), revision=arg("--revision"), build_mode=arg("--build-mode"),
                    optimization=arg("--optimization"), profile="explicit", scope="focused", selected=1,
                    tools=tools), results=[dict(case_id=arg("--case"), status="PASS", duration_seconds=operation,
                                                failures=[], blocked_by=[])])
                output = json.dumps(report) if mode != "malformed" else "{"
                (result_root / "results.json").write_text(output, encoding="utf-8")
                return 0, "isolated controller"
            engine.process.run = controller
            if clock:
                # Three hashes with durations 10, 20 and 30 ticks. Preparation 40.
                stamps = iter([0, 5, 15, 20, 40, 50, 80, 100, 187, 220])
            else:
                stamps = None
            with (store.root / "events.jsonl").open("w", encoding="utf-8") as store._event_stream, \
                    patch.object(ex, "current_revision", return_value="a" * 40), \
                    patch.object(ex, "sha256_file", wraps=ex.sha256_file) as tracked, \
                    patch.object(ex, "time", SimpleNamespace(
                        monotonic=ex.time.monotonic, perf_counter_ns=(stamps.__next__ if clock else ex.time.perf_counter_ns)
                    )):
                outcome = engine._run_controlled_variant(variant)
                self.assertTrue([x.args[0] for x in tracked.call_args_list] == [p for _, p, _ in paths])
            self.assertTrue(outcome.status == expected, (mode, outcome))
            self.assertTrue(os.environ.get("PATH", "") == original)
            if mode in ("sink_failure", "closed_on_launch_failure"):
                self.assertTrue(len(messages) == 1 and "[IDENTITY_TIMING]" in messages[0])
                if mode == "sink_failure":
                    self.assertTrue(Path(outcome.evidence).is_file())
                else:
                    self.assertTrue("isolated launch failure" in outcome.detail)
                return
            record, = [json.loads(line) for line in (store.root / "events.jsonl").read_text(encoding="utf-8").splitlines()]
            data = record["payload"]
            self.assertTrue(record["kind"] == "IDENTITY_TIMING" and data["key"] == variant.key)
            self.assertTrue(data["controller_operation_seconds"] == (operation if expected == "PASS" else None))
            if expected == "PASS":
                self.assertTrue(operation * 1e9 <= data["controller_wall_ns"])
            self.assertTrue(all(type(data[k]) == int and data[k] >= 0 for k in keys))
            self.assertTrue(sum(data[k] for k in keys) == data["total_ns"])
            self.assertTrue(0 < data["total_ns"] <= outcome.duration_seconds * 1e9)
            if clock:
                self.assertTrue([data[k] for k in keys] == [40, 60, 87, 33])
            if mode == "changed_stale":
                self.assertTrue("tool receipts do not match" in outcome.detail)
            if mode == "missing_tool":
                self.assertTrue(data["controller_wall_ns"] == data["evaluation_ns"] == 0)
            if mode == "launch_failure":
                self.assertTrue(data["controller_wall_ns"] > 0 and data["evaluation_ns"] == 0)

        check("same1")
        check("same2")
        self.assertTrue(receipts[-1] == receipts[-2])
        before = primary.stat()
        with primary.open("r+b") as f:
            f.write(b"X")
        os.utime(primary, ns=(before.st_atime_ns, before.st_mtime_ns))
        check("changed_stale", "INFRASTRUCTURE_ERROR")
        check("changed_new")
        self.assertTrue(receipts[-1] != receipts[-2])
        config.comparison_nsc = secondary
        config.build_id_header = header
        check("all_receipts")
        check("clock", clock=True)
        check("no_result", "INFRASTRUCTURE_ERROR")
        check("malformed", "INFRASTRUCTURE_ERROR")
        check("launch_failure", "INFRASTRUCTURE_ERROR")
        check("sink_failure")
        check("closed_on_launch_failure", "INFRASTRUCTURE_ERROR")
        config.comparison_nsc = config.build_id_header = None
        config.nsc_executable = run / "absent.bin"
        check("missing_tool", "INFRASTRUCTURE_ERROR")

        # The same full-file check can run against a local compiler when present.
        compiler = MODULAR_ROOT.parents[1] / "build-clang/bin/nsc.exe"
        if compiler.is_file():
            config.nsc_executable = compiler
            check("local_binary1")
            check("local_binary2")
            self.assertEqual(receipts[-1], receipts[-2])


if __name__ == "__main__":
    unittest.main()
