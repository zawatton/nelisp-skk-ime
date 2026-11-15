# windows/scripts

Maintained deployment tooling for the live DDSKK IME installation. This
replaces four session-only scratchpad scripts that had accumulated the
real deployment procedure ad hoc; `deploy-live.ps1` is the single
supported entry point going forward.

## Bound-policy host updates and complete release rollback

Obtain approval for each live deployment. Before replacing a running host,
commit or cancel composition and registration in every client and pause IME
input until the operation completes. `-IdleConfirmed` records that operator
assertion; approval, `STATUS`, `-Force`, or a pipe connection does not imply
idle input. Without the assertion, an occupied host singleton is refused.
With it, the script verifies the registered pipe peer, requests `SHUTDOWN`,
and waits on that same singleton before publishing pointers. It never kills
the host. Private prewarm and verified HP2 policy inputs remain required.

Keep a new backup directory for each release. Before publication, save the
application's two string overrides, preserving absent properties:

```powershell
$appKey = 'HKCU:\Software\NativeIME\Apps\notepad.exe'
$appBefore = [ordered]@{}
if (Test-Path -LiteralPath $appKey) {
  $app = Get-ItemProperty -LiteralPath $appKey
  foreach ($name in 'InputMethodBackend', 'InputMethodModule') {
    if ($app.PSObject.Properties[$name]) { $appBefore[$name] = $app.$name }
  }
}
# $backupDirectory is a fresh operator-selected directory.
$appBackup = Join-Path $backupDirectory 'notepad-before.json'
if (Test-Path -LiteralPath $appBackup) { throw 'Application backup already exists' }
$appBefore | ConvertTo-Json | Set-Content -LiteralPath $appBackup -Encoding UTF8
```

Use independently verified build/package paths. The framework publisher is
`platform/windows/input-methods.ps1` in the **nelisp-ime** repository, while
these deployment scripts belong to **nelisp-skk-ime**. Supply those paths
explicitly; a linked worktree does not have to sit inside the framework.

```powershell
# $build, $payload and $publisher are reviewed paths supplied by the operator.
.\windows\scripts\deploy-live.ps1 -Core -BuildDirectory $build
$settings = Get-ItemProperty -LiteralPath 'HKCU:\Software\NativeIME'
$coreManifest = Join-Path (Split-Path -Parent $settings.CoreDll) 'rollback.json'
$policy = $settings.HostPolicyExecutable
.\windows\scripts\deploy-live.ps1 -HostExe -BuildDirectory $build `
  -PolicyExecutable $policy -IdleConfirmed
$settings = Get-ItemProperty -LiteralPath 'HKCU:\Software\NativeIME'
$hostManifest = Join-Path (Split-Path -Parent $settings.EngineHost) 'rollback.json'
& $publisher -Action Publish -Payload $payload
& $publisher -Action Select -Method skkmin -App notepad.exe
$catalog = (Get-ItemProperty -LiteralPath 'HKCU:\Software\NativeIME').InputMethodCatalog
$packageBackup = Join-Path (Split-Path -Parent (Split-Path -Parent $catalog)) 'rollback.json'
```

The adjacent policy `.build.json` receipt is used by default. Use
`-PolicyBuildReceipt` only when the independently verified receipt is elsewhere.
Policy enable flags and the native policy executable are preserved; a fresh
binding manifest records the new host hash. Core replacement takes effect when
each client's loader is idle. An app-specific method change takes effect when
that application's text service is next created.

The backup formats are different: host deployment uses schema 1, core-only
rollback uses schema 2, and the framework publisher saves a settings array.
Do not pass the publisher array directly to `rollback-live.ps1`. Build one
guarded schema-1 release manifest immediately after successful publication:

```powershell
. .\windows\scripts\release-rollback.ps1
$releaseManifest = Join-Path $backupDirectory 'release-rollback.json'
New-NativeImeReleaseRollbackManifest -HostManifest $hostManifest `
  -CoreManifest $coreManifest -PackageBackup $packageBackup `
  -ApplicationBackup $appBackup -Application notepad.exe `
  -InstalledCatalog $catalog -OutputPath $releaseManifest
```

The builder checks the installed catalog, current host/core guards, exact
allowed registry paths, string value kinds and the application's native module.
It refuses conflicting entries and existing output. Absent original values
remain absent on restore. Unchanged DWORDs such as application `PublishState`
and the five policy flags are deliberately outside this string-pointer bundle.

For an approved rollback, confirm idle input again, inspect a dry run, then
restore the complete bundle under one graceful host gate:

```powershell
.\windows\scripts\rollback-live.ps1 -Manifest $releaseManifest -DryRun
.\windows\scripts\rollback-live.ps1 -Manifest $releaseManifest -IdleConfirmed
```

Any stale guarded value aborts before shutdown or writes. `-Force` only
overrides the value comparison; it never supplies idle confirmation. The host
starts with the restored package/policy/application settings after the mutex
is released. A schema-2 core-only rollback does not restart a process.
Indicator/UI restart is outside this safe rollback path and is refused before
changes. No deployed directory is overwritten or deleted.

`-RegistryKey` and `-PipeName` on rollback support private tests: the production
registry and production pipe must be paired, or both must be private. Default
pipe spelling is canonicalized before constructing the singleton name.
The private gates are `test-live-host-switch.ps1`,
`test-graceful-deployment.ps1`, `test-graceful-rollback.ps1`, and
`test-release-rollback.ps1` under `windows/test-host/`. CTest registers all four,
so `verify-v1.ps1` includes them. Their common Windows PowerShell bootstrap
restores its built-in module path when invoked through MSYS.

## v1 automated verification

From the repository root, the single command of record is:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\verify-v1.ps1
```

It builds the Windows components, runs CTest (including real-provider E2E
and provider-kill/host-restart recovery), framework/Lattice ERT, DDSKK and
Lattice TSF behavior suites, two-document focus/stale-reply isolation, the
conversion acknowledgement/first-candidate timing, the 10,000-key
latency/integrity run, and all Sumi/settings checks. It uses private
pipes and dictionaries and does not modify the live installation.
`-SkipLongRun` substitutes the 1,000-key run for a quick development check.
The elapsed 24-hour and seven-day release gates in `docs/v1-goals.md` remain
separate recorded-use gates.

## deploy-live.ps1

```powershell
pwsh -File windows\scripts\deploy-live.ps1 [-Dll] [-HostExe] [-Engine] [-Indicator] [-Runtime] [-DryRun]
```

Five independently combinable switches:

| Switch       | Effect |
|--------------|--------|
| `-Dll`       | Copy `windows\build\Release\ddskk-ime.dll` into a new timestamped `%LOCALAPPDATA%\DDSKK\<stamp>` directory and repoint **only** the CLSID `InprocServer32` default value at it. |
| `-HostExe`   | Copy `windows\build\Release\ddskk-engine-host.exe` into the timestamped directory. Combined with the shared restart step, this updates `EngineHost` in the registry and restarts the live host. Named `-HostExe` rather than `-Host`: PowerShell's automatic `$Host` variable is read-only/constant, so a script parameter literally cannot be named `-Host` -- this failed at runtime (not at parse time) the first time this script was validated with `-DryRun`, which is exactly why that validation step exists. |
| `-Engine`    | Refresh the frozen live engine snapshot: robocopy the repository into a new `live-<stamp>` directory, prewarm it privately, then (via the shared restart step) update `Repository` and restart the live host onto it. |
| `-Indicator` | Copy `sumi-ui/target/sumi-skk-ui.exe` into the timestamped runtime directory, update `SettingsExe` and the per-user login startup entry, then restart the resident Sumi candidate/registration UI. |
| `-Runtime` | Copy the complete verified NeLisp runtime into the timestamped directory, privately prewarm the current engine snapshot, capture rollback, update only `EngineExecutable`, and restart the host. |

Runtime selection is `-RuntimeExecutable`, then `NELISP_BIN`, then sibling
`../nelisp/target/nelisp.exe`. Both `.cold` and `.native-startup.el` companions
are required. `-RuntimeSha256` checks the executable against an expected build;
`-RuntimeManifest` checks all three files against a previous `runtime.json`.
`-RuntimeRevision` records the independently verified source revision. The
immutable destination contains all three files plus their SHA-256 manifest.
The startup companions retain the runtime's own provider load paths; this is
a matched runtime update, not a claim of a fully self-contained installation.

Prepare and validate a runtime without changing registry or processes:

```powershell
. windows/scripts/runtime-bundle.ps1
$runtime = Copy-NativeImeRuntime -Executable ../nelisp/target/nelisp.exe -Directory build/runtime-candidate
Get-NativeImeRuntimeFiles -Executable $runtime -Manifest build/runtime-candidate/runtime.json
```

`-Runtime -DryRun` verifies the selected source runtime and previews the
complete cutover without writing files, registry or pipes, or stopping hosts.
For a runtime requiring a small compatibility fix in a frozen engine, prepare
an immutable copy of that exact snapshot and apply only the required changes.
Pass its repository directory as `-PreparedRepository`; this excludes `-Engine`
and prewarms the prepared copy before updating `Repository` and `EngineExecutable`
together. The existing host, dictionaries, DLL and UI settings remain in use.
The rollback manifest restores only those selected pointers and restarts the host.

Focused checks are `windows/test-host/test-runtime-bundle.ps1` (hash/missing-file
negative controls, overrides, private registry rollback and dry run), and
`windows/test-host/test-runtime-engine.py --runtime EXE --host HOST --repository REPO
--artifacts NEW_DIRECTORY` (owned private host, actual kana conversion and commit).
The latter saves request/reply and result JSON receipts; every child is contained
in a kill-on-close job. It uses its own pipe, dictionary and registry namespace.

The indicator restart sets `DDSKK_ALLOW_MULTIPLE_INSTANCES=1` only in the
new Sumi process. This bypasses a stale GTK/GApplication session registration
that can otherwise absorb the replacement launch after the old process has
already exited. The script stops all resident Sumi processes first, so this
does not create a duplicate pill during deployment.

`-HostExe` and `-Engine` share a single restart-and-verify step, so
`-HostExe -Engine` together restart the live host exactly once, already
pointed at both the new exe and the new snapshot. Passing none of the
four switches prints usage and does nothing.

### -DryRun

```powershell
pwsh -File windows\scripts\deploy-live.ps1 -Dll -HostExe -Engine -Indicator -DryRun
```

Prints every action the script would take -- file copies, registry
reads/writes, process stop/start, and live-pipe round trips -- and
performs none of them. It never touches the registry or stops processes,
and never opens a named pipe. Host restart previews enumerate executable
paths and list every selected PID, path, and reason, plus protected hosts.
Only `ddskk-engine-host.exe` executables under `%LOCALAPPDATA%\DDSKK` are
eligible; outside-root hosts (including private worktree hosts) and hosts
with unreadable paths are protected. The root comparison ignores case,
normalizes separators and dot segments, and requires a directory boundary.
The live pipe is not opened to infer ownership of outside-root hosts. This
is also how the script itself is validated: a syntax parse plus several
`-DryRun` invocations covering each switch and combination, run before
any real deployment.

Always run with `-DryRun` first when in doubt about what a given
combination of switches will do.

## Deployment model

**Timestamped, immutable directories.** Every deploy writes into a fresh
`%LOCALAPPDATA%\DDSKK\<yyyyMMdd-HHmmss>` directory; nothing is ever
copied over a previous deployment's files. This means:

- A previously deployed binary or snapshot is never mutated out from
  under a process that already has it open (loaded DLL, running host,
  in-flight `robocopy`-read engine files).
- Rolling back is just pointing the relevant registry value at an older
  timestamped directory that is still sitting on disk -- no rebuild or
  re-copy required.
- Old directories are not cleaned up by this script; that is a separate,
  deliberate decision left to the operator (or a future retention-policy
  script), not something a deploy script should do implicitly.

Immediately before registry pointers change, deployment writes
`rollback.json` in the new immutable directory. Restore it with:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\rollback-live.ps1 `
  -Manifest C:\Users\...\AppData\Local\DDSKK\<stamp>\rollback.json
```

Rollback repoints the prior DLL, host, repository and Sumi values, restarts
only the host/Sumi processes, and requires a valid live `STATUS` response.

## Elapsed release monitor

`monitor-v1.ps1` records the remaining 24-hour active soak and seven-day
normal-use evidence without sending requests to the engine:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\monitor-v1.ps1
```

For the release run, register the same monitor for logon-time recovery:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\monitor-v1.ps1 -RegisterStartup
```

The monitor freezes a copy of itself in the evidence directory and registers
that copy with `-Resume`, so later working-tree edits cannot change an active
release run. Resume preserves the original start time,
failure count, memory maxima, sample count, log, and application coverage after
a reboot or logoff. The 24-hour soak counter deliberately restarts at zero so
that this gate still represents one uninterrupted powered session. A named
mutex prevents duplicate monitors, and the Run entry is removed only after all
elapsed and application-coverage gates pass. At logon the monitor waits without
counting a failure until TSF has started one complete host/engine/Sumi runtime.

After every elapsed and application gate is complete, run the final command of
record. It validates the immutable JSONL/status evidence and current registered
runtime, then reruns the complete automated suite:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\verify-v1-release.ps1
```

JSONL evidence and a current summary are written under
`%LOCALAPPDATA%\DDSKK\verification`. Process loss/restart, wrong runtime
paths, and private memory above 768 MiB are recorded as failures. The summary
also records when actual Notepad, Edge, Windows Terminal, and Emacs processes
have each loaded the exact versioned DLL under test; all four are required for
the completed seven-day evidence. User-visible P0/P1 reports still have to be
correlated with this record; a process monitor cannot prove that text was
semantically correct.

Record every user-visible defect during the run immediately. P0/P1 definitions
come from `docs/v1-goals.md`:

```powershell
powershell -ExecutionPolicy Bypass -File windows\scripts\record-v1-incident.ps1 `
  -Severity P1 -Title "candidate window failed to open" -Note "Edge"

powershell -ExecutionPolicy Bypass -File windows\scripts\record-v1-incident.ps1 `
  -Resolve -Id P1-... -Note "fixed and redeployed"
```

The final release verifier rejects a missing ledger or any open P0/P1 entry.

**Live snapshot frozen from the repository.** The engine host walks the
`Repository` directory to load Elisp sources at boot. Pointing it
directly at the working repository would mean any further work in that
repository (an in-progress edit, a `git checkout`, a merge) could
silently perturb a live IME session mid-use. `-Engine` instead robocopies
the repository (excluding `.git`, build output, and other VCS/build
noise) into an immutable `live-<stamp>` snapshot directory, plus its
`..\nelisp\src\nelisp-buffer.el` sibling dependency copied alongside it
at the same relative path the engine expects (the two source repositories
are normally siblings under `dev\`). The live host only ever points at
one of these frozen snapshots, never at the working tree.

**Why prewarm.** A freshly `robocopy`'d tree is, from Windows' point of
view, a large batch of brand-new files. The very first process to touch
each of those files pays real-time antivirus scanning on top of the
engine's own cold-load cost -- this was observed once to take roughly 38
minutes under concurrent build load, compared to a normal cold boot of a
few seconds. `-Engine` therefore boots the fresh snapshot once, before
switching anything live to it: on a **private** named pipe (a random
`ddskk-prewarm-<8 hex>` name) with a **private, temporary** user
dictionary (so it never touches the real one), it starts the host,
waits for `STATUS` to answer, then shuts that instance down. By the time
the live restart happens in step 5, every file in the snapshot has
already been scanned and the engine's own load path has already run
once, so the actual user-visible restart is fast.

## Constraints preserved from the original ad-hoc procedure

These were hard-won operational rules (one of them from an incident) and
are enforced structurally in the script, not just documented:

- **Only `ddskk-engine-host.exe` and `sumi-skk-ui.exe` processes are ever
  stopped.** No other NeLisp process, and no application that merely has
  the DLL loaded, is ever touched.
- **The DLL change requires an application restart.** `-Dll` cannot force
  running applications to reload an in-process COM server; it prints a
  reminder instead. `DllRegisterServer` is never invoked -- its
  `Repository` derivation logic corrupted the registry once in the past.
- **Registry writes are limited to four values**:
  `HKCU\Software\NativeIME\EngineHost`,
  `HKCU\Software\NativeIME\Repository`,
  `HKCU\Software\NativeIME\SettingsExe`, and the CLSID `InprocServer32`
  default value. `SettingsExe` is written only for `-Indicator`.
- **Env vars are explicitly cleared before starting the live host.**
  `DDSKK_PIPE_NAME`, `DDSKK_USER_JISYO`,
  `DDSKK_USER_JISYO_SAVE_BATCH_SIZE`, and `DDSKK_ENGINE_IDLE_GC_MS` are
  removed from the environment right before the live host is started, so
  it always serves the default pipe, default user dictionary, default
  save-batch size, and default idle-GC interval -- never a leftover
  probe/test override left behind by this or a parent shell.

## Superseded scratchpad scripts

`deploy-dll.ps1`, `deploy-host.ps1`, `deploy-jisyo-pipeline.ps1`, and
`refresh-live-snapshot.ps1` were session-scoped scripts written to work
out this procedure interactively. `deploy-live.ps1` supersedes all four;
new deployment work should extend this script (and this README) rather
than growing another scratchpad variant.
