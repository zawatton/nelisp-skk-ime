"""Qualify the real HP2 process against the canonical GNU source oracle."""
import argparse
import ctypes
from ctypes import wintypes
import hashlib
import itertools
import json
import os
from pathlib import Path
import queue
import random
import statistics
import subprocess
import threading
import time

ROOT = Path(__file__).resolve().parents[2]


def run(command, **kwargs):
    result = subprocess.run(command, capture_output=True, timeout=120, **kwargs)
    if result.returncode:
        raise AssertionError((command, result.returncode, result.stdout[-2000:], result.stderr[-2000:]))
    return result


def digits(value, width):
    return bytes(32 + ((value >> (6 * index)) & 63) for index in reversed(range(width)))


def frame(identifier, kind, a, b, c):
    scalar = b if kind == 4 else a if kind in (3, 8) else 0
    return b"HP2Q" + digits(identifier, 11) + bytes((32 + kind, 32 + min(a, 2),
                                                 32 + min(b, 2), 32 + min(c, 2))) + digits(scalar, 3) + b"\n"


class Child:
    def __init__(self, executable):
        self.process = subprocess.Popen([str(executable)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.chunks = queue.Queue()
        self.pending = bytearray()

        def receive():
            while True:
                chunk = os.read(self.process.stdout.fileno(), 4096)
                self.chunks.put(chunk)
                if not chunk:
                    return
        self.reader = threading.Thread(target=receive, daemon=True)
        self.reader.start()
        assert self.read(10) == b"HP2 READY\n"

    def read(self, size):
        deadline = time.monotonic() + 5
        while len(self.pending) < size:
            chunk = self.chunks.get(timeout=max(0.01, deadline - time.monotonic()))
            assert chunk, ("premature EOF", self.process.poll(), bytes(self.pending))
            self.pending.extend(chunk)
        result = bytes(self.pending[:size])
        del self.pending[:size]
        return result

    def send(self, data):
        self.process.stdin.write(data)

    def finish(self, expected=0):
        self.process.stdin.close()
        assert self.process.wait(timeout=5) == expected
        self.reader.join(timeout=5)
        assert not self.reader.is_alive()
        assert not self.pending
        while not self.chunks.empty():
            assert self.chunks.get() == b""
        assert self.process.stderr.read() == b""

    def kill(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=5)


def counters(process):
    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (name, ctypes.c_size_t) for name in ("peak_rss", "rss", "peak_paged", "paged",
                                               "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile", "private")]
    memory = Counters()
    memory.cb = ctypes.sizeof(memory)
    function = ctypes.windll.psapi.GetProcessMemoryInfo
    function.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
    assert function(wintypes.HANDLE(int(process._handle)), ctypes.byref(memory), memory.cb)
    return {"resident": memory.rss, "private_commit": memory.private, "peak_resident": memory.peak_rss}


def qualify(executable, frames, expected):
    child = Child(executable)
    try:
        # Split every byte and every possible boundary of a full request.
        for split in range(1, 23):
            child.send(frames[:split])
            child.send(frames[split:23])
            assert child.read(19) == expected[:19]
        for byte in frames[:23]:
            child.send(bytes((byte,)))
        assert child.read(19) == expected[:19]
        # Coalesced frames cross both OS reads and pipe capacities.
        writer = threading.Thread(target=child.send, args=(frames,))
        writer.start()
        actual = child.read(len(expected))
        writer.join(timeout=5)
        assert not writer.is_alive()
        assert actual == expected, "GNU HP2 oracle mismatch"
        elapsed = []
        before = counters(child.process)
        for _ in range(10000):
            started = time.perf_counter_ns()
            child.send(frames[:23])
            assert child.read(19) == expected[:19]
            elapsed.append((time.perf_counter_ns() - started) / 1e6)
        after = counters(child.process)
        assert after["resident"] <= 20 * 1024 * 1024, after
        assert after["private_commit"] <= 32 * 1024 * 1024, after
        child.finish()
        return {"before": before, "after_10000": after,
                "latency_ms": {"median": statistics.median(elapsed),
                               "p99": sorted(elapsed)[9899], "maximum": max(elapsed)}}
    finally:
        child.kill()


def errors(executable, valid):
    # Clean EOF, every truncated prefix, and corrupt bytes at every position.
    child = Child(executable)
    child.finish()
    count = 1
    for length in range(1, 23):
        child = Child(executable)
        try:
            child.send(valid[:length])
            child.finish(2)
        finally:
            child.kill()
        count += 1
    corruptions = [(index, 0) for index in range(23)]
    corruptions += [(4, 48), (15, 45), (16, 35), (17, 35), (18, 35), (19, 96), (21, 96)]
    for index, value in corruptions:
        child = Child(executable)
        try:
            corrupted = bytearray(valid)
            corrupted[index] = value
            child.send(corrupted + valid)
            child.finish(3)
        finally:
            child.kill()
        count += 1
    # A lost output consumer must terminate with the explicit I/O status.
    process = subprocess.Popen([str(executable)], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    try:
        process.stdout.close()
        process.stdin.write(valid)
        assert process.wait(timeout=5) == 4
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=5)
    count += 1
    return count


def validate_receipt(receipt, executable, source):
    digest = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
    assert receipt["protocol"] == "HP2"
    assert digest(executable) == receipt["executable_sha256"]
    assert digest(source) == receipt["canonical_source_sha256"]
    for item in receipt["build_inputs"]:
        assert digest(ROOT / item["path"]) == item["sha256"]
    compiler = ROOT.parent / "nelisp"
    for item in receipt["compiler_inputs"]:
        assert digest(compiler / item["path"]) == item["sha256"]
    summary = "\n".join(item["path"] + ":" + item["sha256"]
                        for item in sorted(receipt["compiler_inputs"], key=lambda item: item["path"]))
    assert hashlib.sha256(summary.encode()).hexdigest() == receipt["compiler_sha256"]
    assert hashlib.sha256(receipt["protocol_contract"].encode()).hexdigest() == receipt["protocol_sha256"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--directory", type=Path, default=ROOT / "target/policy-native")
    parser.add_argument("--emacs", default="emacs")
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--pwsh", default="pwsh")
    parser.add_argument("--skip-negative-build", action="store_true")
    args = parser.parse_args()
    directory = args.directory.resolve()
    executable = directory / "host-policy-native.exe"
    rng = random.Random(20261026)
    numeric = [[kind, *values] for kind in range(14) for values in itertools.product(range(3), repeat=3)]
    edges = [0, 1, 2, 255, 256, 257, 999, 1000, 1999, 2000, 2001, 14999, 15000,
             15001, 29999, 30000, 59999, 60000, 60001, 262143]
    numeric += [[kind, a, b, c] for kind in range(1, 13) for a in edges
                for b, c in ((0, 0), (1, 1), (a, 2))]
    while len(numeric) < 2000:
        numeric.append([rng.randrange(14), *(rng.randrange(262144) for _ in range(3))])
    numeric = numeric[:2000]
    wire_cases = [[kind, a if kind != 1 else a % 2, b, c]
                  for kind, a, b, c in numeric if 1 <= kind <= 12]
    ids = [0, 1, 63, 64, (1 << 63) - 1, 1 << 63, (1 << 64) - 1]
    frames = b"".join(frame(ids[index % len(ids)], *case) for index, case in enumerate(wire_cases))
    (directory / "numeric-cases.json").write_text(json.dumps(numeric), encoding="utf-8")
    (directory / "frames.bin").write_bytes(frames)
    environment = dict(os.environ, HP_NATIVE_ORACLE_SOURCE=str(ROOT / "engine/host-policy.el"),
                       HP_NATIVE_ORACLE_DIR=str(directory))
    run([args.emacs, "-Q", "--batch", "-l", str(ROOT / "windows/test-host/host-policy-native-oracle.el")], env=environment)
    expected = (directory / "gnu-replies.bin").read_bytes()
    probe = directory / "host-policy-native-probe.exe"
    run([args.cc, "-Os", "-DHP_NATIVE_NO_ENTRY", str(ROOT / "windows/host/host-policy-native-entry.c"),
         str(ROOT / "windows/test-host/host-policy-native-probe.c"),
         str(directory / "host-policy-native.o"), "-o", str(probe)])
    numeric_input = "".join(" ".join(map(str, case)) + "\n" for case in numeric).encode()
    result = run([str(probe)], input=numeric_input).stdout.replace(b"\r\n", b"\n")
    assert result == (directory / "gnu-numeric.txt").read_bytes().replace(b"\r\n", b"\n")
    measurements = qualify(executable, frames, expected)
    error_count = errors(executable, frames[:23])
    short_io_exe = directory / "host-policy-native-short-io.exe"
    run([args.cc, "-Os", "-nostdlib", "-fno-stack-protector", "-DHP_NATIVE_TEST_IO_MAX=1",
         "-Wl,--entry=mainCRTStartup", "-Wl,--subsystem,console",
         str(ROOT / "windows/host/host-policy-native-entry.c"),
         str(directory / "host-policy-native.o"), "-lkernel32", "-o", str(short_io_exe)])
    child = Child(short_io_exe)
    try:
        writer = threading.Thread(target=child.send, args=(frames,))
        writer.start()
        assert child.read(len(expected)) == expected
        writer.join(timeout=5)
        assert not writer.is_alive()
        child.finish()
    finally:
        child.kill()
    negative = None
    source_controls = []
    if not args.skip_negative_build:
        mutated = directory / "host-policy-native-mutated.el"
        source = (ROOT / "engine/host-policy.el").read_text(encoding="utf-8")
        assert source.count("(min 30000 (* a 2))") == 1
        mutated.write_text(source.replace("(min 30000 (* a 2))", "(min 29999 (* a 2))"), encoding="utf-8")
        bad_directory = directory / "wrong-compiled-constant"
        run([args.pwsh, "-NoProfile", "-File", str(ROOT / "tools/build-host-policy-native.ps1"),
             "-OutputDirectory", str(bad_directory), "-PolicySource", str(mutated)])
        wrong_receipt = json.loads((bad_directory / "host-policy-native.build.json").read_text(encoding="utf-8-sig"))
        validate_receipt(wrong_receipt, bad_directory / "host-policy-native.exe", mutated)
        # Re-run the real qualification entry with the changed object. Its
        # source oracle remains canonical, so a genuine test failure is required.
        rejected_rule = subprocess.run([os.sys.executable, str(Path(__file__).resolve()),
                                        "--directory", str(bad_directory), "--skip-negative-build"],
                                       capture_output=True, timeout=120)
        (directory / "wrong-compiled-control.log").write_bytes(rejected_rule.stdout + rejected_rule.stderr)
        assert rejected_rule.returncode != 0 and b"AssertionError" in rejected_rule.stderr
        child = Child(bad_directory / "host-policy-native.exe")
        try:
            case_index = wire_cases.index([3, 15000, 0, 0])
            child.send(frames[case_index * 23:(case_index + 1) * 23])
            wrong = child.read(19)
            correct = expected[case_index * 19:(case_index + 1) * 19]
            assert wrong != correct, "Changed compiled constant escaped oracle"
            child.finish()
            negative = {"changed_constant": "30000 -> 29999", "rejected": True,
                        "qualification_exit": rejected_rule.returncode,
                        "actual": wrong.hex(), "expected": correct.hex()}
        finally:
            child.kill()
        mutants = {
            "unknown_operator": source.replace("(min 30000 (* a 2))", "(unsupported-policy a)"),
            "symbol_truthiness": source.replace("(if (= a 0) 0", "(if a 0"),
            "numeric_truthiness": source.replace("(or (= a 0) (= b 1))", "(or 0 (= b 1))"),
            "cond_truthiness": source.replace("(cond ((= kind 1)", "(cond (0"),
            "nil_result": source.replace("(if (= a 0) 0", "(if (= a 0) nil"),
            "boolean_result": source.replace("(if (= a 0) 0", "(if (= a 0) (= a 0)"),
            "side_effect": source.replace("(min 30000 (* a 2))", "(setq a 0)"),
            "truncated_source": source + "\n(",
        }
        # Reject unsupported rebuilds while retaining the last verified pair.
        pair_before = (executable.read_bytes(), (directory / "host-policy-native.build.json").read_bytes())
        for name, contents in mutants.items():
            assert contents != source
            unsupported = directory / ("host-policy-native-" + name + ".el")
            unsupported.write_text(contents, encoding="utf-8")
            rejected = subprocess.run([args.pwsh, "-NoProfile", "-File", str(ROOT / "tools/build-host-policy-native.ps1"),
                                       "-OutputDirectory", str(directory), "-PolicySource", str(unsupported)],
                                      capture_output=True, timeout=120)
            (directory / ("source-control-" + name + ".log")).write_bytes(rejected.stdout + rejected.stderr)
            assert rejected.returncode != 0, name
            assert pair_before == (executable.read_bytes(), (directory / "host-policy-native.build.json").read_bytes()), name
            source_controls.append(name)
        assert wrong_receipt["canonical_source_sha256"] != hashlib.sha256((ROOT / "engine/host-policy.el").read_bytes()).hexdigest()
        assert wrong_receipt["executable_sha256"] != hashlib.sha256(executable.read_bytes()).hexdigest()
    imports = run(["objdump", "-p", str(executable)]).stdout.decode(errors="replace")
    dlls = [line.split("DLL Name:", 1)[1].strip().lower() for line in imports.splitlines() if "DLL Name:" in line]
    assert dlls == ["kernel32.dll"], dlls
    receipt = json.loads((directory / "host-policy-native.build.json").read_text(encoding="utf-8-sig"))
    validate_receipt(receipt, executable, ROOT / "engine/host-policy.el")
    for key in ("executable_sha256", "canonical_source_sha256", "compiler_sha256", "protocol_sha256"):
        invalid_receipt = dict(receipt, **{key: "0" * 64})
        try:
            validate_receipt(invalid_receipt, executable, ROOT / "engine/host-policy.el")
        except AssertionError:
            pass
        else:
            raise AssertionError("Invalid receipt escaped validation: " + key)
    report = {"numeric_oracle_cases": len(numeric), "hp2_oracle_cases": len(wire_cases),
              "fresh_error_processes": error_count, "memory_and_latency": measurements,
              "compiled_rule_negative_control": negative, "dll_imports": dlls,
              "short_os_read_write_maximum": 1, "short_io_oracle_cases": len(wire_cases),
              "invalid_receipt_controls_rejected": 4,
              "source_controls_rejected_with_previous_pair_preserved": source_controls,
              "executable_bytes": executable.stat().st_size, "receipt": receipt,
              "strict_envelope": "Reject non-u64 IDs, non-0..2 flags and invalid scalar digits; production encoder already enforces these ranges."}
    (directory / "qualification.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps({key: value for key, value in report.items() if key != "receipt"}, indent=2))


if __name__ == "__main__":
    main()
