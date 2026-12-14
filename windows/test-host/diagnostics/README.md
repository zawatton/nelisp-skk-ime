# Read-only Windows input-stall diagnostics

These tools collect metadata, not buffer contents. They do not attach a
debugger, suspend threads, dump memory, send input, restart Emacs, or change
settings. A completed sample is an observation, not proof that no hang exists.
Access failures, unsupported wait information, omitted threads and timeouts
remain UNKNOWN. The hang verdict is always UNDETERMINED.

Build from the repository root using native Windows CMake and Visual Studio:

```text
cmake -S windows/test-host/diagnostics -B build/ctrl-g/maintained -G "Visual Studio 17 2022" -A x64
cmake --build build/ctrl-g/maintained --config Release
```

The sampler emits JSONL. Supply an explicit process ID and optionally a thread:

```text
build/ctrl-g/maintained/Release/wait-chain-sampler.exe --pid PID --thread TID
```

The monitor only asks the existing Emacs server for `(emacs-pid)`, checks the
requested PID, then samples wait chains at start and on a probe timeout.
Supply real executable paths and a new private artifact directory:

```text
python windows/test-host/diagnostics/monitor-emacs.py --sampler SAMPLER_EXE --pid PID --emacsclient EMACSCLIENT_EXE --server-file SERVER_FILE --duration 30 --interval 2 --artifacts NEW_DIRECTORY
```

Duration is 2–120 seconds and interval is at least two seconds. Each probe and
sampler child has a three-second timeout; only those owned children may be
terminated. A final timeout capture can extend the observation window by at
most three seconds. Process creation identity is recorded to expose PID reuse.
The operator should start a bounded observation before attempting reproduction.
No persistent monitor is installed.

Controls use only owned processes:

```text
build/ctrl-g/maintained/Release/wait-chain-sampler.exe --self-test
build/ctrl-g/maintained/Release/wait-chain-sampler.exe --self-test-negative
python windows/test-host/diagnostics/test-monitor-emacs.py build/ctrl-g/maintained/Release/wait-chain-sampler.exe
```

The first control requires a real blocked critical-section edge which vanishes
after release. The deliberate negative requires that removed edge to remain
and must exit 1. The Python tests launch owned healthy, timed-out and mismatched
PID probes and verify the target process remains alive. Exit 0 means successful
metadata acquisition/control only; it does not diagnose or fix an input freeze.
